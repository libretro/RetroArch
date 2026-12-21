/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file
 * (sinc_resampler_int16.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation
 * files (the "Software"), to deal in the Software without restriction,
 * including without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to permit
 * persons to whom the Software is furnished to do so, subject to the following
 * conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 */

/* Fixed-point (integer-only) windowed-SINC resampler.
 *
 * This is a bit-transparent counterpart to the float "sinc" driver in
 * drivers/sinc_resampler.c.  It exists for two reasons:
 *
 *   1) Determinism.  The float driver is compiled with -ffast-math and its
 *      output is therefore not bit-reproducible across compilers, archs or
 *      FMA-contraction settings.  This driver uses integer MACs only and is
 *      bit-identical everywhere, which matters for netplay / rewind.
 *
 *   2) It removes the s16->float->s16 round-trip on the (universal) libretro
 *      int16 audio path, and runs with no FPU dependency at all, which helps
 *      on FPU-poor targets (PS2, 3DS, older ARM).
 *
 * The control flow (ring push, phase = time >> subphase_bits, subphase delta,
 * time += ratio) is identical to the float driver; only the coefficients and
 * samples are integer.  Coefficients are Q1.30 in int32; samples are int16;
 * products accumulate in int64 and are round-half-away-from-zero shifted back
 * to int16 with saturation.
 *
 * NB: everything here is written to C89 / MSVC rules (declarations at the top
 * of each block, no // comments) and avoids implementation-defined signed
 * right shifts so the result is portable and deterministic.
 */

#include <audio/conversion/simd.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <memalign.h>
#include <math.h>
#include <retro_atomic.h>

#include "sinc_resampler_internal.h"

#include <audio/audio_resampler.h>
#include <audio/sinc_resampler_int16.h>
#include <audio/sinc_resampler.h>

/* The vector kernels. Each is chosen at init from the resampler_simd_mask_t
 * the caller passes, and its output is bit-identical to the scalar
 * kernel's: the arithmetic is the same integer arithmetic, in lanes.
 *
 * SSE2 and AVX2 are built whenever the compiler can emit them for a single
 * function, whatever the build's baseline, as the float driver's AVX
 * tiers are; MSVC needs no attribute. NEON is built where the target has
 * it. */
#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64) || defined(_M_IX86)
#if defined(_MSC_VER) && !defined(__clang__)
/* emmintrin.h from VS2005, the AVX2 intrinsics from VS2012 */
#if _MSC_VER >= 1400
#define SINC_I16_HAVE_SSE2 1
#define SINC_I16_TARGET_SSE2
#endif
#if _MSC_VER >= 1700
#define SINC_I16_HAVE_AVX2 1
#define SINC_I16_TARGET_AVX2
#endif
#if _MSC_VER >= 1911
#define SINC_I16_HAVE_AVX512 1
#define SINC_I16_TARGET_AVX512
#endif
#elif defined(__clang__) && (defined(__SCE__) || defined(_MSC_VER))
/* These immintrin.h only declare what the whole build enables. */
#ifdef __SSE2__
#define SINC_I16_HAVE_SSE2 1
#define SINC_I16_TARGET_SSE2
#endif
#ifdef __AVX2__
#define SINC_I16_HAVE_AVX2 1
#define SINC_I16_TARGET_AVX2
#endif
#ifdef __AVX512F__
#define SINC_I16_HAVE_AVX512 1
#define SINC_I16_TARGET_AVX512
#endif
#elif (defined(__clang__) && __clang_major__ >= 4) \
   || (defined(__GNUC__) && !defined(__clang__) \
      && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 9)))
#define SINC_I16_HAVE_SSE2 1
#define SINC_I16_HAVE_AVX2 1
#define SINC_I16_HAVE_AVX512 1
#define SINC_I16_TARGET_SSE2   __attribute__((target("sse2")))
#define SINC_I16_TARGET_AVX2   __attribute__((target("avx2")))
#define SINC_I16_TARGET_AVX512 __attribute__((target("avx512f")))
#elif defined(__SSE2__)
#define SINC_I16_HAVE_SSE2 1
#define SINC_I16_TARGET_SSE2
#endif
#endif

#if defined(SINC_I16_HAVE_AVX2) || defined(SINC_I16_HAVE_AVX512)
#include <immintrin.h>
#elif defined(SINC_I16_HAVE_SSE2)
#include <emmintrin.h>
#endif

#if defined(AUDIO_HAVE_NEON) || defined(HAVE_NEON)
#define SINC_I16_HAVE_NEON 1
#include <arm_neon.h>
#endif

/* The x86 kernels multiply with pmaddwd, which takes int16 pairs, so a
 * Q1.30 coefficient c goes in as three limbs:
 *
 *    c = a * 2^20 + b * 2^10 + d,   a = c >> 20, b and d in [0, 1023]
 *
 * With |c| < 2^30, a is in [-1024, 1023]. A sample times a limb is under
 * 2^25 in magnitude and a pmaddwd pair under 2^26, so an int32 lane
 * holds the sum of SINC_I16_X86_BLOCK of them and a horizontal sum of
 * four lanes (two pairs of lanes for AVX2's eight, see
 * SINC_I16_AVX2_BLOCK) stays below 2^31: every partial sum is exact, and
 * the int64 total is the scalar kernel's. init() checks the bound on the
 * table and keeps the scalar kernel for a table outside it. */
#define SINC_I16_LIMB_BOUND  ((int64_t)1 << 30)
#define SINC_I16_X86_BLOCK   7 /* pmaddwd per lane: 4 * 7 * 2^26 < 2^31 */
#define SINC_I16_AVX2_BLOCK  3 /* 8 * 3 * 2^26 < 2^31 */

/* Where the vector kernels beat the scalar one. Without the Kaiser
 * interpolation to take over, the scalar int64 multiply wins below 24
 * taps (16-tap Lanczos: scalar 13.3 ns an output frame, SSE2 16.6); with
 * it, from 16 (Normal: 20.1 against 17.0). AVX2 gains on SSE2 only for a
 * Kaiser table past 16 taps; on the 40-tap decimation stages its 16-wide
 * steps and 8-tap tail lose to SSE2's five 8-wide ones. AVX-512 takes the
 * same Kaiser tables (Higher: AVX2 40.7 ns, AVX-512 24.7; Highest 132
 * against 68) and loses on every Lanczos one, the stages included. */
#define SINC_I16_SSE2_MIN_TAPS_LANCZOS 24u
#define SINC_I16_SSE2_MIN_TAPS_KAISER  16u
#define SINC_I16_AVX2_MIN_TAPS_KAISER  24
#define SINC_I16_AVX512_MIN_TAPS_KAISER 24

/* On targets whose compiler can auto-vectorize an int16*int32->int64 MAC
 * (e.g. AArch64/NEON via smlal), splitting the Kaiser inner loop into a
 * branchless interpolation pass and a pure MAC pass lets the vectorizer take
 * the MAC. On targets without that primitive (e.g. x86 SSE2) the fused loop is
 * faster (no scratch round-trip), so this is gated to NEON only. */
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#define SINC_I16_KAISER_FISSION 1
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* Coefficient-row prefetch.
 *
 * The phase advance is fully determined (time += ratio), so the row the next
 * output sample will read is known one iteration ahead. The table is swept
 * pseudo-randomly -- for any non-integer ratio consecutive outputs land in
 * unrelated rows -- so the row base is exactly the access the hardware
 * prefetcher cannot predict, while the run *within* a row is sequential and
 * needs no help.
 *
 * This is a hint only: it changes no arithmetic, the index is masked into
 * range, and the no-op fallback is equally correct. Output stays bit-exact. */
#if defined(__GNUC__) || defined(__clang__)
#define SINC_I16_PREFETCH(addr) __builtin_prefetch((const void*)(addr), 0, 3)
#elif defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
#include <intrin.h>
#define SINC_I16_PREFETCH(addr) _mm_prefetch((const char*)(addr), _MM_HINT_T0)
#else
#define SINC_I16_PREFETCH(addr) ((void)0)
#endif

/* Decimation by two ahead of the kernel when fast-forward takes the live
 * ratio below what the table rejects images for, as in the float driver:
 * each stage is the preset's table for a ratio of SINC_I16_DEC_ENGAGE / 2
 * at its single phase, with the same thresholds and crossfade. Decisions
 * run only when the ratio's bit pattern changes, so a stable ratio stays
 * integer-only. */
#define SINC_I16_DEC_STAGES       4
#define SINC_I16_DEC_BLOCK        256
#define SINC_I16_DEC_HALF         (2 * (SINC_I16_DEC_BLOCK / 2 + 1))
#define SINC_I16_DEC_ENGAGE_FIRST 0.97
#define SINC_I16_DEC_ENGAGE       0.9
#define SINC_I16_DEC_RELEASE_LAST 0.975
#define SINC_I16_DEC_RELEASE      1.25
#define SINC_I16_FADE_FRAMES      256

enum sinc_i16_window
{
   SINC_I16_WINDOW_LANCZOS = 0,
   SINC_I16_WINDOW_KAISER
};

/* Leads the block that holds the immutable tables, which every sibling
 * of an instance reads; the last one out frees it. */
typedef struct sinc_i16_tables
{
   retro_atomic_int_t refs;
} sinc_i16_tables_t;

#define SINC_I16_TABLES_OFFSET 128
#define SINC_I16_ALIGN64(n) (((n) + 63) & ~(size_t)63)

struct rarch_sinc_resampler_int16;
struct resampler_data_int16;
typedef void (*sinc_i16_kernel_t)(struct rarch_sinc_resampler_int16 *re,
      struct resampler_data_int16 *data);

typedef struct rarch_sinc_resampler_int16
{
   /* buffer_l owns the stream state - the rings, on NEON the coefficient
    * scratch, the stages' rings, the shadow's and the blocks - each on a
    * 64-byte boundary; tables owns the shared coefficients. */
   sinc_i16_tables_t *tables;
   sinc_i16_kernel_t  kernel;   /* scalar or vector, chosen at init */
   int32_t  *phase_table; /* Q1.30 coefficients (+ interleaved deltas for Kaiser) */
   int16_t  *buffer_l;    /* 2 * taps int16 ring (doubled to stay contiguous)     */
   int16_t  *buffer_r;
   unsigned  phase_bits;
   unsigned  subphase_bits;
   uint32_t  subphase_mask;
   unsigned  taps;
   unsigned  window;      /* enum sinc_i16_window */
#ifdef SINC_I16_KAISER_FISSION
   int32_t  *coef_scratch;/* per-output effective Kaiser coeffs (NEON fission) */
#endif
   unsigned  ptr;
   uint32_t  time;
   uint32_t  ratio_fixed; /* cached (uint32)(phases / ratio); recomputed only  */
   uint64_t  ratio_bits;  /* when the double ratio's bit pattern changes        */
   uint64_t  dec_bits;    /* ratio the stage decision was last taken for        */
   double    kaiser_beta;
   double    design_ratio;
   /* SINC_I16_DEC_STAGES one-phase stages, then the kernel's shadow. */
   struct rarch_sinc_resampler_int16 *dec;
   int16_t  *dec_block;
   int16_t  *fade_block;
   unsigned  dec_stages;
   unsigned  fade_stages;
   unsigned  fade_left;
   unsigned  fade_len;
} rarch_sinc_resampler_int16_t;

/* ------------------------------------------------------------------------- */
/* Local math helpers (kept local so the module is self-contained).          */
/* ------------------------------------------------------------------------- */

static double sinc_i16_sinc(double val)
{
   if (fabs(val) < 0.00000000001)
      return 1.0;
   return sin(val) / val;
}

static double sinc_i16_besseli0(double x)
{
   double sum     = 1.0;
   double term    = 1.0;
   double half_sq = (x * 0.5) * (x * 0.5);
   int    k       = 1;
   for (;;)
   {
      term *= half_sq / ((double)k * (double)k);
      sum  += term;
      if (term < 1.0e-21 * sum)
         break;
      k++;
   }
   return sum;
}

/* Round a real coefficient to Q1.30, round-half-away-from-zero. */
static int32_t sinc_i16_to_q30(double val)
{
   double scale = (double)((int64_t)1 << SINC_INT16_COEFF_BITS);
   double s     = val * scale;
   if (s >= 0.0)
      return (int32_t)floor(s + 0.5);
   return (int32_t)ceil(s - 0.5);
}

/* Round-half-away-from-zero shift of a signed int64 by COEFF_BITS.
 * Only shifts non-negative values, so it is fully defined in C89. */
static int64_t sinc_i16_round_shift(int64_t acc)
{
   int64_t half = (int64_t)1 << (SINC_INT16_COEFF_BITS - 1);
   if (acc >= 0)
      return  ( acc + half) >> SINC_INT16_COEFF_BITS;
   return    -((-acc + half) >> SINC_INT16_COEFF_BITS);
}

static int16_t sinc_i16_sat(int64_t v)
{
   if (v >  32767)
      return  32767;
   if (v < -32768)
      return -32768;
   return (int16_t)v;
}

/* ------------------------------------------------------------------------- */
/* Table generation.                                                         */
/* ------------------------------------------------------------------------- */

static void sinc_i16_init_table_kaiser(rarch_sinc_resampler_int16_t *re,
      double cutoff, int32_t *table, int phases, int taps)
{
   int    i, j, p;
   double beta      = re->kaiser_beta;
   double window_mod = sinc_i16_besseli0(beta);
   double sidelobes = taps / 2.0;
   int    stride    = 2; /* coeff + delta interleaved per phase */

   for (i = 0; i < phases; i++)
   {
      for (j = 0; j < taps; j++)
      {
         double sinc_phase;
         double arg;
         double val;
         int    n            = j * phases + i;
         double window_phase = (double)n / (phases * taps);
         window_phase        = 2.0 * window_phase - 1.0;
         sinc_phase          = sidelobes * window_phase;
         arg                 = 1.0 - window_phase * window_phase;
         if (arg < 0.0)
            arg = 0.0;
         val = cutoff * sinc_i16_sinc(M_PI * sinc_phase * cutoff) *
               sinc_i16_besseli0(beta * sqrt(arg)) / window_mod;
         table[i * stride * taps + j] = sinc_i16_to_q30(val);
      }
   }

   /* Deltas between adjacent phases (for subphase linear interpolation). */
   for (p = 0; p < phases - 1; p++)
   {
      for (j = 0; j < taps; j++)
         table[(p * stride + 1) * taps + j] =
              table[(p + 1) * stride * taps + j]
            - table[ p      * stride * taps + j];
   }

   /* Final phase: delta towards the coefficients at phase == phases. */
   for (j = 0; j < taps; j++)
   {
      double sinc_phase;
      double arg;
      double val;
      int32_t v;
      int    n            = j * phases + phases;
      double window_phase = (double)n / (phases * taps);
      window_phase        = 2.0 * window_phase - 1.0;
      sinc_phase          = sidelobes * window_phase;
      arg                 = 1.0 - window_phase * window_phase;
      if (arg < 0.0)
         arg = 0.0;
      val = cutoff * sinc_i16_sinc(M_PI * sinc_phase * cutoff) *
            sinc_i16_besseli0(beta * sqrt(arg)) / window_mod;
      v   = sinc_i16_to_q30(val);
      table[((phases - 1) * stride + 1) * taps + j] =
         v - table[(phases - 1) * stride * taps + j];
   }
}

static void sinc_i16_init_table_lanczos(rarch_sinc_resampler_int16_t *re,
      double cutoff, int32_t *table, int phases, int taps)
{
   int    i, j;
   double sidelobes = taps / 2.0;
   (void)re;

   for (i = 0; i < phases; i++)
   {
      for (j = 0; j < taps; j++)
      {
         double sinc_phase;
         double val;
         int    n            = j * phases + i;
         double window_phase = (double)n / (phases * taps);
         window_phase        = 2.0 * window_phase - 1.0;
         sinc_phase          = sidelobes * window_phase;
         val = cutoff * sinc_i16_sinc(M_PI * sinc_phase * cutoff) *
               sinc_i16_sinc(M_PI * window_phase);
         table[i * taps + j] = sinc_i16_to_q30(val);
      }
   }
}

/* ------------------------------------------------------------------------- */
/* Processing.                                                               */
/* ------------------------------------------------------------------------- */

/* Specialize the same arithmetic for stereo playback and bounded mono
 * capture. With no right store the compiler drops the right dot product. */
#if defined(__GNUC__) || defined(__clang__)
#define SINC_I16_INLINE __inline__ __attribute__((always_inline))
#elif defined(_MSC_VER)
#define SINC_I16_INLINE __forceinline
#else
#define SINC_I16_INLINE INLINE
#endif

#define SINC_I16_PUSH(re, input, taps, phases, frames, mono) \
   do { \
      while ((frames) && (re)->time >= (phases)) \
      { \
         if (!(re)->ptr) \
            (re)->ptr = (taps); \
         (re)->ptr--; \
         (re)->buffer_l[(re)->ptr + (taps)] = \
            (re)->buffer_l[(re)->ptr]       = (input)[0]; \
         if (!(mono)) \
            (re)->buffer_r[(re)->ptr + (taps)] = \
               (re)->buffer_r[(re)->ptr] = (input)[1]; \
         (input) += (mono) ? 1 : 2; \
         (re)->time -= (phases); \
         (frames)--; \
      } \
   } while (0)

/* A span may end after the last input was consumed but before its
 * last output. Keep a non-NULL input cursor until the clock catches up. */
#define SINC_I16_CHECK_OUTPUT() \
   if (mono) { \
      if (out_frames == data->output_frames) \
      { \
         data->data_in = in; \
         data->input_frames = frames; \
         return; \
      } \
   }

/* Convert the (double) ratio to the fixed-point time step. This is the only
 * floating-point operation in the whole runtime path, and it is skipped unless
 * the ratio actually changes: the double's bit pattern is compared as an
 * integer, so a stable ratio (the common case, and the only one used for
 * deterministic netplay) touches no FP after the first flush. Bit-exact with
 * the previous inline (uint32_t)(phases / data->ratio). */
static uint32_t sinc_i16_time_step(rarch_sinc_resampler_int16_t *re,
      unsigned phases, double ratio)
{
   uint64_t bits;
   memcpy(&bits, &ratio, sizeof(bits));
   if (bits != re->ratio_bits)
   {
      re->ratio_bits  = bits;
      re->ratio_fixed = (uint32_t)(phases / ratio);
   }
   return re->ratio_fixed;
}

static SINC_I16_INLINE void sinc_i16_process_kaiser_impl(rarch_sinc_resampler_int16_t *re,
      struct resampler_data_int16 *data, int mono)
{
   unsigned phases   = 1u << (re->phase_bits + re->subphase_bits);
   uint32_t ratio    = sinc_i16_time_step(re, phases, data->ratio);
   const int16_t *in = data->data_in;
   int16_t *output   = data->data_out;
   size_t frames     = data->input_frames;
   size_t out_frames = 0;
   unsigned taps     = re->taps;
   unsigned taps2    = taps * 2;
   unsigned sb       = re->subphase_bits;
   uint32_t sub_mask = re->subphase_mask;
   uint32_t row_mask = (1u << re->phase_bits) - 1u;

   while (frames || (mono && re->time < phases))
   {
      SINC_I16_PUSH(re, in, taps, phases, frames, mono);

      {
         const int16_t *buffer_l = re->buffer_l + re->ptr;
         const int16_t *buffer_r = re->buffer_r + re->ptr;
         while (re->time < phases)
         {
            unsigned i;
            int64_t  sum_l    = 0;
            int64_t  sum_r    = 0;
            unsigned phase    = re->time >> sb;
            const int32_t *pt = re->phase_table + phase * taps2;
            const int32_t *dt = pt + taps;
            uint32_t dsub     = re->time & sub_mask;
            const int32_t *np = re->phase_table
                              + (((re->time + ratio) >> sb) & row_mask) * taps2;

            SINC_I16_CHECK_OUTPUT();
            SINC_I16_PREFETCH(np);
            /* Exact table phases need neither delta reads nor interpolation. */
            if (!dsub)
            {
               for (i = 0; i < taps; i++)
               {
                  sum_l += (int64_t)buffer_l[i] * pt[i];
                  sum_r += (int64_t)buffer_r[i] * pt[i];
               }
            }
            else
            {
               /* Both halves of the next row: the delta half is read first. */
               SINC_I16_PREFETCH(np + taps);

#ifdef SINC_I16_KAISER_FISSION
               {
                  int32_t *cs = re->coef_scratch;
                  /* Interp pass: coeff = pt[i] + trunc(dsub*dt[i] / 2^sb).
                   * Adding (2^sb-1) to negative products before the arithmetic
                   * shift turns floor into truncate-toward-zero (branchless, so
                   * the following MAC pass auto-vectorizes; bit-exact). */
                  for (i = 0; i < taps; i++)
                  {
                     int64_t prod = (int64_t)dsub * dt[i];
                     int64_t bias = (prod >> 63) & (((int64_t)1 << sb) - 1);
                     cs[i]        = pt[i] + (int32_t)((prod + bias) >> sb);
                  }
                  for (i = 0; i < taps; i++)
                  {
                     sum_l += (int64_t)buffer_l[i] * cs[i];
                     sum_r += (int64_t)buffer_r[i] * cs[i];
                  }
               }
#else
               for (i = 0; i < taps; i++)
               {
                  /* coeff = pt[i] + trunc(dsub * dt[i] / 2^sb); dsub >= 0. */
                  int64_t prod = (int64_t)dsub * dt[i];
                  int32_t c;
                  if (prod >= 0)
                     c = pt[i] + (int32_t)( prod >> sb);
                  else
                     c = pt[i] - (int32_t)((-prod) >> sb);
                  sum_l += (int64_t)buffer_l[i] * c;
                  sum_r += (int64_t)buffer_r[i] * c;
               }
#endif
            }

            output[0] = sinc_i16_sat(sinc_i16_round_shift(sum_l));
            if (!mono)
               output[1] = sinc_i16_sat(sinc_i16_round_shift(sum_r));
            output += mono ? 1 : 2;
            out_frames++;
            re->time += ratio;
         }
      }
   }

   if (mono)
   {
      data->data_in = NULL;
      data->input_frames = 0;
   }
   data->output_frames = out_frames;
}

static void sinc_i16_process_kaiser(rarch_sinc_resampler_int16_t *re,
      struct resampler_data_int16 *data)
{
   sinc_i16_process_kaiser_impl(re, data, 0);
}

static void sinc_i16_process_kaiser_mono(rarch_sinc_resampler_int16_t *re,
      struct resampler_data_int16 *data)
{
   sinc_i16_process_kaiser_impl(re, data, 1);
}

static SINC_I16_INLINE void sinc_i16_process_lanczos_impl(rarch_sinc_resampler_int16_t *re,
      struct resampler_data_int16 *data, int mono)
{
   unsigned phases   = 1u << (re->phase_bits + re->subphase_bits);
   uint32_t ratio    = sinc_i16_time_step(re, phases, data->ratio);
   const int16_t *in = data->data_in;
   int16_t *output   = data->data_out;
   size_t frames     = data->input_frames;
   size_t out_frames = 0;
   unsigned taps     = re->taps;
   unsigned sb       = re->subphase_bits;
   uint32_t row_mask = (1u << re->phase_bits) - 1u;

   while (frames || (mono && re->time < phases))
   {
      SINC_I16_PUSH(re, in, taps, phases, frames, mono);

      {
         const int16_t *buffer_l = re->buffer_l + re->ptr;
         const int16_t *buffer_r = re->buffer_r + re->ptr;
         while (re->time < phases)
         {
            unsigned i;
            int64_t  sum_l    = 0;
            int64_t  sum_r    = 0;
            unsigned phase    = re->time >> sb;
            const int32_t *pt = re->phase_table + phase * taps;
            const int32_t *np = re->phase_table
                              + (((re->time + ratio) >> sb) & row_mask) * taps;

            SINC_I16_CHECK_OUTPUT();
            SINC_I16_PREFETCH(np);

            for (i = 0; i < taps; i++)
            {
               sum_l += (int64_t)buffer_l[i] * pt[i];
               sum_r += (int64_t)buffer_r[i] * pt[i];
            }

            output[0] = sinc_i16_sat(sinc_i16_round_shift(sum_l));
            if (!mono)
               output[1] = sinc_i16_sat(sinc_i16_round_shift(sum_r));
            output += mono ? 1 : 2;
            out_frames++;
            re->time += ratio;
         }
      }
   }

   if (mono)
   {
      data->data_in = NULL;
      data->input_frames = 0;
   }
   data->output_frames = out_frames;
}

static void sinc_i16_process_lanczos(rarch_sinc_resampler_int16_t *re,
      struct resampler_data_int16 *data)
{
   sinc_i16_process_lanczos_impl(re, data, 0);
}

static void sinc_i16_process_lanczos_mono(rarch_sinc_resampler_int16_t *re,
      struct resampler_data_int16 *data)
{
   sinc_i16_process_lanczos_impl(re, data, 1);
}

/* ------------------------------------------------------------------------- */
/* Vector kernels. One function per ISA serves both windows: a Lanczos     */
/* table is a Kaiser one with no delta rows and no subphase.               */
/* ------------------------------------------------------------------------- */

#if defined(SINC_I16_HAVE_SSE2) || defined(SINC_I16_HAVE_AVX2)
/* Four Kaiser coefficients between two rows, as the scalar kernel takes
 * them: pt + trunc(dsub * dt / 2^sb). dsub is below 2^sb, so |dt| times
 * dsub fits a pmuludq lane and, shifted down, 31 bits; the sign goes
 * back on after the shift, which is the truncation toward zero. */
#define SINC_I16_SSE2_INTERP(c, dt4, vds, vsb) do { \
   __m128i s_ = _mm_srai_epi32((dt4), 31); \
   __m128i m_ = _mm_sub_epi32(_mm_xor_si128((dt4), s_), s_); \
   __m128i e_ = _mm_srl_epi64(_mm_mul_epu32(m_, (vds)), (vsb)); \
   __m128i o_ = _mm_srl_epi64(_mm_mul_epu32(_mm_srli_epi64(m_, 32), \
         (vds)), (vsb)); \
   __m128i q_ = _mm_or_si128(e_, _mm_slli_epi64(o_, 32)); \
   (c) = _mm_add_epi32((c), _mm_sub_epi32(_mm_xor_si128(q_, s_), s_)); \
} while (0)

/* Eight coefficients into their three limbs, as int16 lanes in tap order */
#define SINC_I16_SSE2_LIMBS(c0, c1, a, b, d, m10) do { \
   (a) = _mm_packs_epi32(_mm_srai_epi32((c0), 20), _mm_srai_epi32((c1), 20)); \
   (b) = _mm_packs_epi32( \
         _mm_and_si128(_mm_srli_epi32((c0), 10), (m10)), \
         _mm_and_si128(_mm_srli_epi32((c1), 10), (m10))); \
   (d) = _mm_packs_epi32(_mm_and_si128((c0), (m10)), \
         _mm_and_si128((c1), (m10))); \
} while (0)

/* The six accumulators' lane sums at once: al..dr transposed and added,
 * left in sums[0..5] as A, B, D of the left channel, then of the right. */
#define SINC_I16_SSE2_REDUCE(sums, al, bl, dl, ar, br, dr) do { \
   __m128i u0_ = _mm_add_epi32(_mm_unpacklo_epi32((al), (bl)), \
         _mm_unpackhi_epi32((al), (bl))); \
   __m128i u1_ = _mm_add_epi32(_mm_unpacklo_epi32((dl), (ar)), \
         _mm_unpackhi_epi32((dl), (ar))); \
   __m128i u2_ = _mm_add_epi32(_mm_unpacklo_epi32((br), (dr)), \
         _mm_unpackhi_epi32((br), (dr))); \
   _mm_storeu_si128((__m128i*)(sums), _mm_add_epi32( \
         _mm_unpacklo_epi64(u0_, u1_), _mm_unpackhi_epi64(u0_, u1_))); \
   _mm_storel_epi64((__m128i*)((sums) + 4), _mm_add_epi32(u2_, \
         _mm_unpackhi_epi64(u2_, u2_))); \
} while (0)

/* The limbs' three sums put back together, in the int64 the scalar
 * kernel accumulates in */
#define SINC_I16_JOIN(sum, a, b, d) \
   ((sum) += (int64_t)(a) * 1048576 + (int64_t)(b) * 1024 + (int64_t)(d))
#endif

#ifdef SINC_I16_HAVE_SSE2
static SINC_I16_TARGET_SSE2 SINC_I16_INLINE void sinc_i16_process_sse2_impl(
      rarch_sinc_resampler_int16_t *re, struct resampler_data_int16 *data, int mono)
{
   unsigned phases   = 1u << (re->phase_bits + re->subphase_bits);
   uint32_t ratio    = sinc_i16_time_step(re, phases, data->ratio);
   const int16_t *in = data->data_in;
   int16_t *output   = data->data_out;
   size_t frames     = data->input_frames;
   size_t out_frames = 0;
   unsigned taps     = re->taps;
   int kaiser        = (re->window == SINC_I16_WINDOW_KAISER);
   unsigned stride   = kaiser ? taps * 2 : taps;
   unsigned sb       = re->subphase_bits;
   uint32_t sub_mask = kaiser ? re->subphase_mask : 0;
   uint32_t row_mask = (1u << re->phase_bits) - 1u;
   __m128i m10       = _mm_set1_epi32(1023);
   __m128i vsb       = _mm_cvtsi32_si128((int)sb);

   while (frames || (mono && re->time < phases))
   {
      SINC_I16_PUSH(re, in, taps, phases, frames, mono);

      {
         const int16_t *buffer_l = re->buffer_l + re->ptr;
         const int16_t *buffer_r = re->buffer_r + re->ptr;
         while (re->time < phases)
         {
            unsigned i        = 0;
            int64_t  sum_l    = 0;
            int64_t  sum_r    = 0;
            const int32_t *pt = re->phase_table + (re->time >> sb) * stride;
            const int32_t *dt = pt + taps;
            uint32_t dsub     = re->time & sub_mask;
            const int32_t *np = re->phase_table
                              + (((re->time + ratio) >> sb) & row_mask) * stride;
            __m128i vds       = _mm_set_epi32(0, (int)dsub, 0, (int)dsub);

            SINC_I16_CHECK_OUTPUT();
            SINC_I16_PREFETCH(np);
            if (dsub)
               SINC_I16_PREFETCH(np + taps);

            while (i < taps)
            {
               int32_t  sums[6];
               unsigned end = i + 8 * SINC_I16_X86_BLOCK;
               __m128i  al  = _mm_setzero_si128();
               __m128i  bl  = _mm_setzero_si128();
               __m128i  dl  = _mm_setzero_si128();
               __m128i  ar  = _mm_setzero_si128();
               __m128i  br  = _mm_setzero_si128();
               __m128i  dr  = _mm_setzero_si128();
               if (end > taps)
                  end = taps;
               for (; i < end; i += 8)
               {
                  __m128i a, b, d, xl, xr;
                  __m128i c0 = _mm_loadu_si128((const __m128i*)(pt + i));
                  __m128i c1 = _mm_loadu_si128((const __m128i*)(pt + i + 4));
                  if (dsub)
                  {
                     __m128i d0 = _mm_loadu_si128((const __m128i*)(dt + i));
                     __m128i d1 = _mm_loadu_si128((const __m128i*)(dt + i + 4));
                     SINC_I16_SSE2_INTERP(c0, d0, vds, vsb);
                     SINC_I16_SSE2_INTERP(c1, d1, vds, vsb);
                  }
                  SINC_I16_SSE2_LIMBS(c0, c1, a, b, d, m10);
                  xl = _mm_loadu_si128((const __m128i*)(buffer_l + i));
                  xr = _mm_loadu_si128((const __m128i*)(buffer_r + i));
                  al = _mm_add_epi32(al, _mm_madd_epi16(xl, a));
                  bl = _mm_add_epi32(bl, _mm_madd_epi16(xl, b));
                  dl = _mm_add_epi32(dl, _mm_madd_epi16(xl, d));
                  ar = _mm_add_epi32(ar, _mm_madd_epi16(xr, a));
                  br = _mm_add_epi32(br, _mm_madd_epi16(xr, b));
                  dr = _mm_add_epi32(dr, _mm_madd_epi16(xr, d));
               }
               /* The transpose pairs dl with ar. Duplicate dl into the
                * unused lane so mono never needs the right accumulator. */
               SINC_I16_SSE2_REDUCE(sums, al, bl, dl, mono ? dl : ar, br, dr);
               SINC_I16_JOIN(sum_l, sums[0], sums[1], sums[2]);
               SINC_I16_JOIN(sum_r, sums[3], sums[4], sums[5]);
            }

            output[0] = sinc_i16_sat(sinc_i16_round_shift(sum_l));
            if (!mono)
               output[1] = sinc_i16_sat(sinc_i16_round_shift(sum_r));
            output += mono ? 1 : 2;
            out_frames++;
            re->time += ratio;
         }
      }
   }

   if (mono)
   {
      data->data_in = NULL;
      data->input_frames = 0;
   }
   data->output_frames = out_frames;
}

static SINC_I16_TARGET_SSE2 void sinc_i16_process_sse2(
      rarch_sinc_resampler_int16_t *re, struct resampler_data_int16 *data)
{
   sinc_i16_process_sse2_impl(re, data, 0);
}

static SINC_I16_TARGET_SSE2 void sinc_i16_process_sse2_mono(
      rarch_sinc_resampler_int16_t *re, struct resampler_data_int16 *data)
{
   sinc_i16_process_sse2_impl(re, data, 1);
}
#endif

#ifdef SINC_I16_HAVE_AVX2
#if defined(_MSC_VER) && !defined(__clang__)
/* Runtime dispatch guards these intrinsics. /arch:AVX would raise
 * the baseline for the entire Griffin translation unit. */
#pragma warning(push)
#pragma warning(disable: 4752)
#endif
/* The 256-bit forms of the SSE2 macros above */
#define SINC_I16_AVX2_INTERP(c, dt8, vds, vsb) do { \
   __m256i s_ = _mm256_srai_epi32((dt8), 31); \
   __m256i m_ = _mm256_sub_epi32(_mm256_xor_si256((dt8), s_), s_); \
   __m256i e_ = _mm256_srl_epi64(_mm256_mul_epu32(m_, (vds)), (vsb)); \
   __m256i o_ = _mm256_srl_epi64(_mm256_mul_epu32( \
         _mm256_srli_epi64(m_, 32), (vds)), (vsb)); \
   __m256i q_ = _mm256_or_si256(e_, _mm256_slli_epi64(o_, 32)); \
   (c) = _mm256_add_epi32((c), \
         _mm256_sub_epi32(_mm256_xor_si256(q_, s_), s_)); \
} while (0)

/* vpackssdw packs within each 128-bit half, so the limbs of taps 0-15
 * come out in the order 0-3, 8-11, 4-7, 12-15; the samples are put in
 * that order to meet them (vpermq 0xD8), as the sum does not care. */
#define SINC_I16_AVX2_LIMBS(c0, c1, a, b, d, m10) do { \
   (a) = _mm256_packs_epi32(_mm256_srai_epi32((c0), 20), \
         _mm256_srai_epi32((c1), 20)); \
   (b) = _mm256_packs_epi32( \
         _mm256_and_si256(_mm256_srli_epi32((c0), 10), (m10)), \
         _mm256_and_si256(_mm256_srli_epi32((c1), 10), (m10))); \
   (d) = _mm256_packs_epi32(_mm256_and_si256((c0), (m10)), \
         _mm256_and_si256((c1), (m10))); \
} while (0)

#define SINC_I16_AVX2_FOLD(v) \
   _mm_add_epi32(_mm256_castsi256_si128(v), _mm256_extracti128_si256((v), 1))

static SINC_I16_TARGET_AVX2 SINC_I16_INLINE void sinc_i16_process_avx2_impl(
      rarch_sinc_resampler_int16_t *re, struct resampler_data_int16 *data, int mono)
{
   unsigned phases   = 1u << (re->phase_bits + re->subphase_bits);
   uint32_t ratio    = sinc_i16_time_step(re, phases, data->ratio);
   const int16_t *in = data->data_in;
   int16_t *output   = data->data_out;
   size_t frames     = data->input_frames;
   size_t out_frames = 0;
   unsigned taps     = re->taps;
   int kaiser        = (re->window == SINC_I16_WINDOW_KAISER);
   unsigned stride   = kaiser ? taps * 2 : taps;
   unsigned sb       = re->subphase_bits;
   uint32_t sub_mask = kaiser ? re->subphase_mask : 0;
   uint32_t row_mask = (1u << re->phase_bits) - 1u;
   __m256i m10       = _mm256_set1_epi32(1023);
   __m128i m10x      = _mm_set1_epi32(1023);
   __m128i vsb       = _mm_cvtsi32_si128((int)sb);

   while (frames || (mono && re->time < phases))
   {
      SINC_I16_PUSH(re, in, taps, phases, frames, mono);

      {
         const int16_t *buffer_l = re->buffer_l + re->ptr;
         const int16_t *buffer_r = re->buffer_r + re->ptr;
         while (re->time < phases)
         {
            unsigned i        = 0;
            int64_t  sum_l    = 0;
            int64_t  sum_r    = 0;
            const int32_t *pt = re->phase_table + (re->time >> sb) * stride;
            const int32_t *dt = pt + taps;
            uint32_t dsub     = re->time & sub_mask;
            const int32_t *np = re->phase_table
                              + (((re->time + ratio) >> sb) & row_mask) * stride;
            __m256i vds       = _mm256_set_epi32(0, (int)dsub, 0, (int)dsub,
                  0, (int)dsub, 0, (int)dsub);
            __m128i vdsx      = _mm_set_epi32(0, (int)dsub, 0, (int)dsub);

            SINC_I16_CHECK_OUTPUT();
            SINC_I16_PREFETCH(np);
            if (dsub)
               SINC_I16_PREFETCH(np + taps);

            while (i < taps)
            {
               int32_t  sums[6];
               unsigned end = i + 16 * SINC_I16_AVX2_BLOCK;
               __m256i  al  = _mm256_setzero_si256();
               __m256i  bl  = _mm256_setzero_si256();
               __m256i  dl  = _mm256_setzero_si256();
               __m256i  ar  = _mm256_setzero_si256();
               __m256i  br  = _mm256_setzero_si256();
               __m256i  dr  = _mm256_setzero_si256();
               __m128i  fal, fbl, fdl, far_, fbr, fdr;
               if (end > taps)
                  end = taps;
               for (; i + 16 <= end; i += 16)
               {
                  __m256i a, b, d, xl, xr;
                  __m256i c0 = _mm256_loadu_si256((const __m256i*)(pt + i));
                  __m256i c1 = _mm256_loadu_si256((const __m256i*)(pt + i + 8));
                  if (dsub)
                  {
                     __m256i d0 = _mm256_loadu_si256((const __m256i*)(dt + i));
                     __m256i d1 = _mm256_loadu_si256((const __m256i*)(dt + i + 8));
                     SINC_I16_AVX2_INTERP(c0, d0, vds, vsb);
                     SINC_I16_AVX2_INTERP(c1, d1, vds, vsb);
                  }
                  SINC_I16_AVX2_LIMBS(c0, c1, a, b, d, m10);
                  xl = _mm256_permute4x64_epi64(_mm256_loadu_si256(
                           (const __m256i*)(buffer_l + i)), 0xD8);
                  xr = _mm256_permute4x64_epi64(_mm256_loadu_si256(
                           (const __m256i*)(buffer_r + i)), 0xD8);
                  al = _mm256_add_epi32(al, _mm256_madd_epi16(xl, a));
                  bl = _mm256_add_epi32(bl, _mm256_madd_epi16(xl, b));
                  dl = _mm256_add_epi32(dl, _mm256_madd_epi16(xl, d));
                  ar = _mm256_add_epi32(ar, _mm256_madd_epi16(xr, a));
                  br = _mm256_add_epi32(br, _mm256_madd_epi16(xr, b));
                  dr = _mm256_add_epi32(dr, _mm256_madd_epi16(xr, d));
               }
               fal  = SINC_I16_AVX2_FOLD(al);
               fbl  = SINC_I16_AVX2_FOLD(bl);
               fdl  = SINC_I16_AVX2_FOLD(dl);
               far_ = SINC_I16_AVX2_FOLD(ar);
               fbr  = SINC_I16_AVX2_FOLD(br);
               fdr  = SINC_I16_AVX2_FOLD(dr);
               /* taps are a multiple of 8: at most one half step left */
               if (i < end)
               {
                  __m128i a, b, d, xl, xr;
                  __m128i c0 = _mm_loadu_si128((const __m128i*)(pt + i));
                  __m128i c1 = _mm_loadu_si128((const __m128i*)(pt + i + 4));
                  if (dsub)
                  {
                     __m128i d0 = _mm_loadu_si128((const __m128i*)(dt + i));
                     __m128i d1 = _mm_loadu_si128((const __m128i*)(dt + i + 4));
                     SINC_I16_SSE2_INTERP(c0, d0, vdsx, vsb);
                     SINC_I16_SSE2_INTERP(c1, d1, vdsx, vsb);
                  }
                  SINC_I16_SSE2_LIMBS(c0, c1, a, b, d, m10x);
                  xl   = _mm_loadu_si128((const __m128i*)(buffer_l + i));
                  xr   = _mm_loadu_si128((const __m128i*)(buffer_r + i));
                  fal  = _mm_add_epi32(fal,  _mm_madd_epi16(xl, a));
                  fbl  = _mm_add_epi32(fbl,  _mm_madd_epi16(xl, b));
                  fdl  = _mm_add_epi32(fdl,  _mm_madd_epi16(xl, d));
                  far_ = _mm_add_epi32(far_, _mm_madd_epi16(xr, a));
                  fbr  = _mm_add_epi32(fbr,  _mm_madd_epi16(xr, b));
                  fdr  = _mm_add_epi32(fdr,  _mm_madd_epi16(xr, d));
                  i   += 8;
               }
               SINC_I16_SSE2_REDUCE(sums, fal, fbl, fdl, mono ? fdl : far_, fbr, fdr);
               SINC_I16_JOIN(sum_l, sums[0], sums[1], sums[2]);
               SINC_I16_JOIN(sum_r, sums[3], sums[4], sums[5]);
            }

            output[0] = sinc_i16_sat(sinc_i16_round_shift(sum_l));
            if (!mono)
               output[1] = sinc_i16_sat(sinc_i16_round_shift(sum_r));
            output += mono ? 1 : 2;
            out_frames++;
            re->time += ratio;
         }
      }
   }

   if (mono)
   {
      data->data_in = NULL;
      data->input_frames = 0;
   }
   data->output_frames = out_frames;
}

static SINC_I16_TARGET_AVX2 void sinc_i16_process_avx2(
      rarch_sinc_resampler_int16_t *re, struct resampler_data_int16 *data)
{
   sinc_i16_process_avx2_impl(re, data, 0);
}

static SINC_I16_TARGET_AVX2 void sinc_i16_process_avx2_mono(
      rarch_sinc_resampler_int16_t *re, struct resampler_data_int16 *data)
{
   sinc_i16_process_avx2_impl(re, data, 1);
}
#if defined(_MSC_VER) && !defined(__clang__)
#pragma warning(pop)
#endif
#endif

#ifdef SINC_I16_HAVE_AVX512
/* AVX-512F multiplies signed int32 by int32 into int64 lanes (vpmuldq,
 * even lanes; the odd ones shifted down), so the coefficients go in whole,
 * the sums stay exact in int64 and no bound applies. Sixteen taps a step;
 * taps are a multiple of 8, and a tail of 8 is read with the upper
 * coefficient lanes masked to zero, which zeroes their products whatever
 * the upper sample lanes hold. */
#define SINC_I16_AVX512_INTERP(c, dt16, vds, vsb, zero) do { \
   __mmask16 n_ = _mm512_cmplt_epi32_mask((dt16), (zero)); \
   __m512i   m_ = _mm512_abs_epi32(dt16); \
   __m512i   e_ = _mm512_srl_epi64(_mm512_mul_epu32(m_, (vds)), (vsb)); \
   __m512i   o_ = _mm512_srl_epi64(_mm512_mul_epu32( \
         _mm512_srli_epi64(m_, 32), (vds)), (vsb)); \
   __m512i   q_ = _mm512_or_si512(e_, _mm512_slli_epi64(o_, 32)); \
   (c) = _mm512_add_epi32((c), _mm512_mask_sub_epi32(q_, n_, (zero), q_)); \
} while (0)

#define SINC_I16_AVX512_MAC(acc_e, acc_o, x, c, co) do { \
   (acc_e) = _mm512_add_epi64((acc_e), _mm512_mul_epi32((x), (c))); \
   (acc_o) = _mm512_add_epi64((acc_o), _mm512_mul_epi32( \
         _mm512_srli_epi64((x), 32), (co))); \
} while (0)

static SINC_I16_TARGET_AVX512 int64_t sinc_i16_avx512_sum(__m512i v)
{
   int64_t lanes[2];
   __m256i h = _mm256_add_epi64(_mm512_castsi512_si256(v),
         _mm512_extracti64x4_epi64(v, 1));
   _mm_storeu_si128((__m128i*)lanes, _mm_add_epi64(
            _mm256_castsi256_si128(h), _mm256_extracti128_si256(h, 1)));
   return lanes[0] + lanes[1];
}

static SINC_I16_TARGET_AVX512 SINC_I16_INLINE void sinc_i16_process_avx512_impl(
      rarch_sinc_resampler_int16_t *re, struct resampler_data_int16 *data, int mono)
{
   unsigned phases   = 1u << (re->phase_bits + re->subphase_bits);
   uint32_t ratio    = sinc_i16_time_step(re, phases, data->ratio);
   const int16_t *in = data->data_in;
   int16_t *output   = data->data_out;
   size_t frames     = data->input_frames;
   size_t out_frames = 0;
   unsigned taps     = re->taps;
   int kaiser        = (re->window == SINC_I16_WINDOW_KAISER);
   unsigned stride   = kaiser ? taps * 2 : taps;
   unsigned sb       = re->subphase_bits;
   uint32_t sub_mask = kaiser ? re->subphase_mask : 0;
   uint32_t row_mask = (1u << re->phase_bits) - 1u;
   __m512i  zero     = _mm512_setzero_si512();
   __m128i  vsb      = _mm_cvtsi32_si128((int)sb);

   while (frames || (mono && re->time < phases))
   {
      SINC_I16_PUSH(re, in, taps, phases, frames, mono);

      {
         const int16_t *buffer_l = re->buffer_l + re->ptr;
         const int16_t *buffer_r = re->buffer_r + re->ptr;
         while (re->time < phases)
         {
            unsigned i        = 0;
            __m512i  le       = zero;
            __m512i  lo       = zero;
            __m512i  re_      = zero;
            __m512i  ro       = zero;
            const int32_t *pt = re->phase_table + (re->time >> sb) * stride;
            const int32_t *dt = pt + taps;
            uint32_t dsub     = re->time & sub_mask;
            const int32_t *np = re->phase_table
                              + (((re->time + ratio) >> sb) & row_mask) * stride;
            __m512i  vds      = _mm512_set1_epi32((int)dsub);

            SINC_I16_CHECK_OUTPUT();
            SINC_I16_PREFETCH(np);
            if (dsub)
               SINC_I16_PREFETCH(np + taps);

            for (; i + 16 <= taps; i += 16)
            {
               __m512i co, xl, xr;
               __m512i c = _mm512_loadu_si512((const void*)(pt + i));
               if (dsub)
               {
                  __m512i d = _mm512_loadu_si512((const void*)(dt + i));
                  SINC_I16_AVX512_INTERP(c, d, vds, vsb, zero);
               }
               co = _mm512_srli_epi64(c, 32);
               xl = _mm512_cvtepi16_epi32(
                     _mm256_loadu_si256((const __m256i*)(buffer_l + i)));
               xr = _mm512_cvtepi16_epi32(
                     _mm256_loadu_si256((const __m256i*)(buffer_r + i)));
               SINC_I16_AVX512_MAC(le, lo, xl, c, co);
               SINC_I16_AVX512_MAC(re_, ro, xr, c, co);
            }
            if (i < taps)
            {
               __m512i co, xl, xr;
               __m512i c = _mm512_maskz_loadu_epi32(0x00FF, pt + i);
               if (dsub)
               {
                  __m512i d = _mm512_maskz_loadu_epi32(0x00FF, dt + i);
                  SINC_I16_AVX512_INTERP(c, d, vds, vsb, zero);
               }
               co = _mm512_srli_epi64(c, 32);
               xl = _mm512_cvtepi16_epi32(_mm256_castsi128_si256(
                        _mm_loadu_si128((const __m128i*)(buffer_l + i))));
               xr = _mm512_cvtepi16_epi32(_mm256_castsi128_si256(
                        _mm_loadu_si128((const __m128i*)(buffer_r + i))));
               SINC_I16_AVX512_MAC(le, lo, xl, c, co);
               SINC_I16_AVX512_MAC(re_, ro, xr, c, co);
            }

            output[0] = sinc_i16_sat(sinc_i16_round_shift(
                     sinc_i16_avx512_sum(_mm512_add_epi64(le, lo))));
            if (!mono)
               output[1] = sinc_i16_sat(sinc_i16_round_shift(
                        sinc_i16_avx512_sum(_mm512_add_epi64(re_, ro))));
            output += mono ? 1 : 2;
            out_frames++;
            re->time += ratio;
         }
      }
   }

   if (mono)
   {
      data->data_in = NULL;
      data->input_frames = 0;
   }
   data->output_frames = out_frames;
}

static SINC_I16_TARGET_AVX512 void sinc_i16_process_avx512(
      rarch_sinc_resampler_int16_t *re, struct resampler_data_int16 *data)
{
   sinc_i16_process_avx512_impl(re, data, 0);
}

static SINC_I16_TARGET_AVX512 void sinc_i16_process_avx512_mono(
      rarch_sinc_resampler_int16_t *re, struct resampler_data_int16 *data)
{
   sinc_i16_process_avx512_impl(re, data, 1);
}
#endif

#ifdef SINC_I16_HAVE_NEON
/* NEON multiplies int32 by int32 into int64 lanes (vmlal_s32), so the
 * coefficients go in whole and no bound applies. */
static AUDIO_NEON_TARGET SINC_I16_INLINE void sinc_i16_process_neon_impl(rarch_sinc_resampler_int16_t *re,
      struct resampler_data_int16 *data, int mono)
{
   unsigned phases   = 1u << (re->phase_bits + re->subphase_bits);
   uint32_t ratio    = sinc_i16_time_step(re, phases, data->ratio);
   const int16_t *in = data->data_in;
   int16_t *output   = data->data_out;
   size_t frames     = data->input_frames;
   size_t out_frames = 0;
   unsigned taps     = re->taps;
   int kaiser        = (re->window == SINC_I16_WINDOW_KAISER);
   unsigned stride   = kaiser ? taps * 2 : taps;
   unsigned sb       = re->subphase_bits;
   uint32_t sub_mask = kaiser ? re->subphase_mask : 0;
   uint32_t row_mask = (1u << re->phase_bits) - 1u;
   int64x2_t vnsb    = vdupq_n_s64(-(int64_t)sb);

   while (frames || (mono && re->time < phases))
   {
      SINC_I16_PUSH(re, in, taps, phases, frames, mono);

      {
         const int16_t *buffer_l = re->buffer_l + re->ptr;
         const int16_t *buffer_r = re->buffer_r + re->ptr;
         while (re->time < phases)
         {
            unsigned i;
            int64x2_t l0      = vdupq_n_s64(0);
            int64x2_t l1      = vdupq_n_s64(0);
            int64x2_t r0      = vdupq_n_s64(0);
            int64x2_t r1      = vdupq_n_s64(0);
            const int32_t *pt = re->phase_table + (re->time >> sb) * stride;
            const int32_t *dt = pt + taps;
            uint32_t dsub     = re->time & sub_mask;
            const int32_t *np = re->phase_table
                              + (((re->time + ratio) >> sb) & row_mask) * stride;
            uint32x2_t vds    = vdup_n_u32(dsub);

            SINC_I16_CHECK_OUTPUT();
            SINC_I16_PREFETCH(np);
            if (dsub)
               SINC_I16_PREFETCH(np + taps);

            for (i = 0; i < taps; i += 4)
            {
               int32x4_t c  = vld1q_s32(pt + i);
               int32x4_t xl = vmovl_s16(vld1_s16(buffer_l + i));
               int32x4_t xr = vmovl_s16(vld1_s16(buffer_r + i));
               if (dsub)
               {
                  int32x4_t  d  = vld1q_s32(dt + i);
                  int32x4_t  s  = vshrq_n_s32(d, 31);
                  uint32x4_t m  = vreinterpretq_u32_s32(
                        vsubq_s32(veorq_s32(d, s), s));
                  uint64x2_t pl = vshlq_u64(
                        vmull_u32(vget_low_u32(m), vds), vnsb);
                  uint64x2_t ph = vshlq_u64(
                        vmull_u32(vget_high_u32(m), vds), vnsb);
                  int32x4_t  q  = vreinterpretq_s32_u32(
                        vcombine_u32(vmovn_u64(pl), vmovn_u64(ph)));
                  c = vaddq_s32(c, vsubq_s32(veorq_s32(q, s), s));
               }
               l0 = vmlal_s32(l0, vget_low_s32(xl),  vget_low_s32(c));
               l1 = vmlal_s32(l1, vget_high_s32(xl), vget_high_s32(c));
               r0 = vmlal_s32(r0, vget_low_s32(xr),  vget_low_s32(c));
               r1 = vmlal_s32(r1, vget_high_s32(xr), vget_high_s32(c));
            }
            l0 = vaddq_s64(l0, l1);
            r0 = vaddq_s64(r0, r1);

            output[0] = sinc_i16_sat(sinc_i16_round_shift(
                     vgetq_lane_s64(l0, 0) + vgetq_lane_s64(l0, 1)));
            if (!mono)
               output[1] = sinc_i16_sat(sinc_i16_round_shift(
                        vgetq_lane_s64(r0, 0) + vgetq_lane_s64(r0, 1)));
            output += mono ? 1 : 2;
            out_frames++;
            re->time += ratio;
         }
      }
   }

   if (mono)
   {
      data->data_in = NULL;
      data->input_frames = 0;
   }
   data->output_frames = out_frames;
}

static AUDIO_NEON_TARGET void sinc_i16_process_neon(rarch_sinc_resampler_int16_t *re,
      struct resampler_data_int16 *data)
{
   sinc_i16_process_neon_impl(re, data, 0);
}

static AUDIO_NEON_TARGET void sinc_i16_process_neon_mono(rarch_sinc_resampler_int16_t *re,
      struct resampler_data_int16 *data)
{
   sinc_i16_process_neon_impl(re, data, 1);
}
#endif

/* Whether every coefficient the kernel can form from a table - each row,
 * and for Kaiser each row plus its delta, which bound the interpolated
 * ones - is inside the x86 limbs' range. */
static int sinc_i16_limbs_fit(const rarch_sinc_resampler_int16_t *re,
      unsigned rows)
{
   unsigned r, j;
   int kaiser      = (re->window == SINC_I16_WINDOW_KAISER);
   unsigned stride = kaiser ? 2 * re->taps : re->taps;
   for (r = 0; r < rows; r++)
   {
      const int32_t *row = re->phase_table + (size_t)r * stride;
      for (j = 0; j < re->taps; j++)
      {
         int64_t c = row[j];
         if (c < -SINC_I16_LIMB_BOUND || c >= SINC_I16_LIMB_BOUND)
            return 0;
         if (kaiser)
         {
            c += row[re->taps + j];
            if (c < -SINC_I16_LIMB_BOUND || c >= SINC_I16_LIMB_BOUND)
               return 0;
         }
      }
   }
   return 1;
}

/* The widest kernel both compiled in and allowed by the mask */
static sinc_i16_kernel_t sinc_i16_select(
      const rarch_sinc_resampler_int16_t *re, unsigned rows, unsigned mask)
{
   int kaiser = (re->window == SINC_I16_WINDOW_KAISER);
   sinc_i16_kernel_t kernel = kaiser
      ? sinc_i16_process_kaiser : sinc_i16_process_lanczos;
   int fit = (mask & (RESAMPLER_SIMD_SSE2 | RESAMPLER_SIMD_AVX2))
      && re->taps >= (kaiser ? SINC_I16_SSE2_MIN_TAPS_KAISER
                             : SINC_I16_SSE2_MIN_TAPS_LANCZOS)
      && sinc_i16_limbs_fit(re, rows);
   (void)fit;
#ifdef SINC_I16_HAVE_SSE2
   if (fit && (mask & RESAMPLER_SIMD_SSE2))
      kernel = sinc_i16_process_sse2;
#endif
#ifdef SINC_I16_HAVE_AVX2
   if (     fit && kaiser && (mask & RESAMPLER_SIMD_AVX2)
         && re->taps >= SINC_I16_AVX2_MIN_TAPS_KAISER)
      kernel = sinc_i16_process_avx2;
#endif
#ifdef SINC_I16_HAVE_AVX512
   if (     kaiser && (mask & RESAMPLER_SIMD_AVX512)
         && re->taps >= SINC_I16_AVX512_MIN_TAPS_KAISER)
      kernel = sinc_i16_process_avx512;
#endif
#ifdef SINC_I16_HAVE_NEON
   if (mask & RESAMPLER_SIMD_NEON)
      kernel = sinc_i16_process_neon;
#endif
   return kernel;
}

static void sinc_i16_kernel(rarch_sinc_resampler_int16_t *re,
      struct resampler_data_int16 *data)
{
   re->kernel(re, data);
}

static size_t sinc_i16_dec_run(rarch_sinc_resampler_int16_t *kernel,
      const int16_t *in, size_t frames, int16_t *out, double ratio)
{
   struct resampler_data_int16 chunk;
   chunk.data_in       = in;
   chunk.input_frames  = frames;
   chunk.data_out      = out;
   chunk.output_frames = 0;
   chunk.ratio         = ratio;
   sinc_i16_kernel(kernel, &chunk);
   return chunk.output_frames;
}

/* Runs stages [first, last) from in; returns where the output is. */
static const int16_t *sinc_i16_dec_chain(rarch_sinc_resampler_int16_t *re,
      unsigned first, unsigned last, const int16_t *in, size_t *frames)
{
   int16_t *out = (in == re->dec_block) ? re->dec_block + SINC_I16_DEC_HALF
                                        : re->dec_block;
   for (; first < last; first++)
   {
      *frames = sinc_i16_dec_run(&re->dec[first], in, *frames, out, 0.5);
      in      = out;
      out     = (out == re->dec_block)
         ? re->dec_block + SINC_I16_DEC_HALF : re->dec_block;
   }
   return in;
}

/* Clean rings, and a clock that takes input before it emits: a joining
 * path then produces no output ahead of the frames it was given. */
static void sinc_i16_dec_restart(rarch_sinc_resampler_int16_t *stage)
{
   memset(stage->buffer_l, 0, 4 * stage->taps * sizeof(*stage->buffer_l));
   stage->ptr  = 0;
   stage->time = 1u << (stage->phase_bits + stage->subphase_bits);
}

/* The kernel's rings move to the shadow, which carries on with the old
 * stages; the kernel and any stage joining start clean. */
static void sinc_i16_dec_switch(rarch_sinc_resampler_int16_t *re,
      unsigned stages, double ratio)
{
   unsigned s;
   double warm = re->taps * ratio * (double)(1u << stages);
   rarch_sinc_resampler_int16_t *shadow = &re->dec[SINC_I16_DEC_STAGES];
   memcpy(shadow->buffer_l, re->buffer_l,
         4 * re->taps * sizeof(*re->buffer_l));
   shadow->ptr  = re->ptr;
   shadow->time = re->time;
   sinc_i16_dec_restart(re);
   for (s = re->dec_stages; s < stages; s++)
   {
      sinc_i16_dec_restart(&re->dec[s]);
      warm += re->dec[s].taps * ratio * (double)(1u << s);
   }
   if (warm > 8192.0)
      warm = 8192.0;
   re->fade_len    = (warm < 256.0) ? 256 : (unsigned)warm + 1;
   re->fade_left   = (unsigned)warm + 1 + re->fade_len;
   re->fade_stages = re->dec_stages;
   re->dec_stages  = stages;
}

static int16_t sinc_i16_mix(int16_t old, int16_t now, int32_t w)
{
   int32_t prod = ((int32_t)now - old) * w;
   if (prod >= 0)
      return (int16_t)(old + ((prod + 16384) >> 15));
   return (int16_t)(old - (((-prod) + 16384) >> 15));
}

static void sinc_i16_dec_blend(rarch_sinc_resampler_int16_t *re,
      int16_t *out, size_t frames, const int16_t *old, size_t old_frames)
{
   size_t i;
   if (!old_frames)
      return;
   for (i = 0; i < frames && re->fade_left; i++, re->fade_left--)
   {
      size_t o  = (i < old_frames) ? i : old_frames - 1;
      int32_t w = (re->fade_left > re->fade_len) ? 0
         : (int32_t)(((uint32_t)(re->fade_len - re->fade_left) << 15)
               / re->fade_len);
      out[2 * i]     = sinc_i16_mix(old[2 * o],     out[2 * i],     w);
      out[2 * i + 1] = sinc_i16_mix(old[2 * o + 1], out[2 * i + 1], w);
   }
}

static void sinc_i16_process_decimated(rarch_sinc_resampler_int16_t *re,
      struct resampler_data_int16 *data)
{
   const int16_t *input = data->data_in;
   int16_t *output      = data->data_out;
   size_t frames        = data->input_frames;
   size_t produced      = 0;
   size_t step          = SINC_I16_DEC_BLOCK;
   double ratio         = data->ratio;

   if (re->fade_left)
      while (step > 1 && step * ratio + 4.0 > SINC_I16_FADE_FRAMES)
         step >>= 1;

   while (frames)
   {
      size_t n         = (frames < step) ? frames : step;
      size_t got;
      unsigned now_k   = re->dec_stages;
      int16_t *out     = output + 2 * produced;
      const int16_t *p = input;
      input           += 2 * n;
      frames          -= n;
      if (!re->fade_left)
      {
         p   = sinc_i16_dec_chain(re, 0, now_k, p, &n);
         got = sinc_i16_dec_run(re, p, n, out, ratio * (double)(1u << now_k));
      }
      else
      {
         rarch_sinc_resampler_int16_t *shadow = &re->dec[SINC_I16_DEC_STAGES];
         unsigned old_k  = re->fade_stages;
         unsigned common = (now_k < old_k) ? now_k : old_k;
         size_t old;
         p = sinc_i16_dec_chain(re, 0, common, p, &n);
         /* The path without stages of its own reads p before the other
          * path's stages reuse its block. */
         if (now_k == common)
         {
            got = sinc_i16_dec_run(re, p, n, out,
                  ratio * (double)(1u << now_k));
            p   = sinc_i16_dec_chain(re, common, old_k, p, &n);
            old = sinc_i16_dec_run(shadow, p, n, re->fade_block,
                  ratio * (double)(1u << old_k));
         }
         else
         {
            old = sinc_i16_dec_run(shadow, p, n, re->fade_block,
                  ratio * (double)(1u << old_k));
            p   = sinc_i16_dec_chain(re, common, now_k, p, &n);
            got = sinc_i16_dec_run(re, p, n, out,
                  ratio * (double)(1u << now_k));
         }
         sinc_i16_dec_blend(re, out, got, re->fade_block, old);
      }
      produced += got;
   }
   data->output_frames = produced;
}

void sinc_resampler_int16_process(void *re_, struct resampler_data_int16 *data)
{
   uint64_t bits;
   rarch_sinc_resampler_int16_t *re = (rarch_sinc_resampler_int16_t*)re_;
   if (!re->dec || !sinc_resampler_ratio_valid(data->ratio,
            re->phase_bits, re->subphase_bits))
   {
      data->output_frames = 0;
      return;
   }
   memcpy(&bits, &data->ratio, sizeof(bits));
   if (bits != re->dec_bits && !re->fade_left)
   {
      unsigned stages = re->dec_stages;
      double ratio    = data->ratio;
      while (     stages < SINC_I16_DEC_STAGES
            && ratio * (double)(1u << stages)
               < re->design_ratio
               * (stages ? SINC_I16_DEC_ENGAGE : SINC_I16_DEC_ENGAGE_FIRST))
         stages++;
      while (stages && ratio * (double)(1u << (stages - 1))
            >= re->design_ratio * ((stages == 1)
               ? SINC_I16_DEC_RELEASE_LAST : SINC_I16_DEC_RELEASE))
         stages--;
      if (stages != re->dec_stages)
         sinc_i16_dec_switch(re, stages, ratio);
      re->dec_bits = bits;
   }
   if (!re->dec_stages && !re->fade_left)
      sinc_i16_kernel(re, data);
   else
      sinc_i16_process_decimated(re, data);
}

/* Keep the discard path out of the regular dispatch stack frame. */
#if defined(__GNUC__)
__attribute__((noinline))
#elif defined(_MSC_VER)
__declspec(noinline)
#endif
static void sinc_i16_discard(rarch_sinc_resampler_int16_t *re,
      const int16_t *in, size_t n, double ratio)
{
   unsigned phases = 1u << (re->phase_bits + re->subphase_bits);
   uint32_t step = sinc_i16_time_step(re, phases, ratio);
   unsigned taps = re->taps;
   unsigned ptr = re->ptr;
   int16_t *history = re->buffer_l;
   size_t i;
   re->time = sinc_mono_discard_time(re->time, n, phases, step);

   /* Rebuild both mirrors newest-first when no old samples survive.
    * Shorter batches only overwrite the consumed slots. */
   if (n >= taps)
   {
      for (i = 0; i < taps; i++)
         history[i + taps] = history[i] = in[n - 1 - i];
      ptr = 0;
   }
   else
      for (i = 0; i < n; i++)
      {
         if (!ptr)
            ptr = taps;
         ptr--;
         history[ptr + taps] = history[ptr] = in[i];
      }
   re->ptr = ptr;
}

size_t sinc_resampler_int16_mono(void *state, const int16_t **input,
      size_t *frames, double ratio, int16_t *dst, size_t capacity)
{
   rarch_sinc_resampler_int16_t *re = (rarch_sinc_resampler_int16_t*)state;
   struct resampler_data_int16 data;
   sinc_i16_kernel_t kernel = re->window == SINC_I16_WINDOW_KAISER
      ? sinc_i16_process_kaiser_mono : sinc_i16_process_lanczos_mono;

   /* Capture runs at its design rates, so no adaptive decimation or
    * crossfade is needed. Match the runtime-selected stereo kernel. */
   if (!sinc_resampler_ratio_valid(ratio, re->phase_bits, re->subphase_bits))
   {
      *input = NULL;
      *frames = 0;
      return 0;
   }
   if (!dst)
   {
      sinc_i16_discard(re, *input, *frames, ratio);
      *input = NULL;
      *frames = 0;
      return 0;
   }
#ifdef SINC_I16_HAVE_SSE2
   if (re->kernel == sinc_i16_process_sse2)
      kernel = sinc_i16_process_sse2_mono;
#endif
#ifdef SINC_I16_HAVE_AVX2
   if (re->kernel == sinc_i16_process_avx2)
      kernel = sinc_i16_process_avx2_mono;
#endif
#ifdef SINC_I16_HAVE_AVX512
   if (re->kernel == sinc_i16_process_avx512)
      kernel = sinc_i16_process_avx512_mono;
#endif
#ifdef SINC_I16_HAVE_NEON
   if (re->kernel == sinc_i16_process_neon)
      kernel = sinc_i16_process_neon_mono;
#endif
   data.data_in       = *input;
   data.input_frames  = *frames;
   data.ratio         = ratio;
   data.data_out      = dst;
   data.output_frames = capacity;
   kernel(re, &data);
   *input  = data.data_in;
   *frames = data.input_frames;
   return data.output_frames;
}

/* ------------------------------------------------------------------------- */
/* Lifecycle.                                                                */
/* ------------------------------------------------------------------------- */

void sinc_resampler_int16_reset(void *re_)
{
   rarch_sinc_resampler_int16_t *re = (rarch_sinc_resampler_int16_t*)re_;
   if (!re)
      return;
   memset(re->buffer_l, 0, (re->dec ? 4 : 2) * re->taps * sizeof(*re->buffer_l));
   re->ptr         = 0;
   re->time        = 0;
   re->ratio_fixed = 0;
   re->ratio_bits  = 0;
   re->dec_bits    = 0;
   re->dec_stages  = 0;
   re->fade_left   = 0;
}

void sinc_resampler_int16_free(void *re_)
{
   rarch_sinc_resampler_int16_t *re = (rarch_sinc_resampler_int16_t*)re_;
   if (re)
   {
      memalign_free(re->buffer_l);
      free(re->dec);
      if (     re->tables
            && retro_atomic_fetch_sub_int(&re->tables->refs, 1) == 1)
         memalign_free(re->tables);
   }
   free(re);
}

/* The state block's size; with bind, lays this instance's views over
 * buffer_l. */
static size_t sinc_i16_state(rarch_sinc_resampler_int16_t *re,
      unsigned dec_taps, int bind)
{
   unsigned s;
   size_t o_dec, o_shadow, o_fade;
   size_t o_coef = SINC_I16_ALIGN64(sizeof(int16_t) * 4 * re->taps);
   o_dec         = o_coef;
#ifdef SINC_I16_KAISER_FISSION
   o_dec        += SINC_I16_ALIGN64(sizeof(int32_t) * (re->taps + 4u));
#endif
   o_shadow      = o_dec + SINC_I16_ALIGN64(sizeof(int16_t) * 4 * dec_taps
         * SINC_I16_DEC_STAGES);
   o_fade        = o_shadow + SINC_I16_ALIGN64(sizeof(int16_t) * 4 * re->taps);
   if (bind)
   {
      uint8_t *base = (uint8_t*)re->buffer_l;
      re->buffer_r  = re->buffer_l + 2 * re->taps;
#ifdef SINC_I16_KAISER_FISSION
      re->coef_scratch = (int32_t*)(base + o_coef);
#endif
      for (s = 0; s < SINC_I16_DEC_STAGES; s++)
      {
         re->dec[s].buffer_l = (int16_t*)(base + o_dec) + 4 * dec_taps * s;
         re->dec[s].buffer_r = re->dec[s].buffer_l + 2 * dec_taps;
      }
      re->fade_block = (int16_t*)(base + o_fade);
      re->dec_block  = re->fade_block + 2 * SINC_I16_FADE_FRAMES;
      re->dec[SINC_I16_DEC_STAGES]          = *re;
      re->dec[SINC_I16_DEC_STAGES].dec      = NULL;
      re->dec[SINC_I16_DEC_STAGES].buffer_l = (int16_t*)(base + o_shadow);
      re->dec[SINC_I16_DEC_STAGES].buffer_r =
         re->dec[SINC_I16_DEC_STAGES].buffer_l + 2 * re->taps;
   }
   return o_fade + sizeof(int16_t)
      * (2 * SINC_I16_FADE_FRAMES + 2 * SINC_I16_DEC_HALF);
}

/* Fixed-rate capture needs only a mirrored mono history. The shared
 * kernels form both channel pointers even when only the left is read. */
static int sinc_i16_alloc_mono(rarch_sinc_resampler_int16_t *re)
{
   size_t len = sizeof(int16_t) * 2 * re->taps;
#ifdef SINC_I16_KAISER_FISSION
   size_t offset = SINC_I16_ALIGN64(len);
   if (re->kernel == sinc_i16_process_kaiser)
      len = offset + sizeof(int32_t) * (re->taps + 4u);
#endif
   re->buffer_l = (int16_t*)memalign_alloc(128, len);
   if (!re->buffer_l)
      return 0;
   re->buffer_r = re->buffer_l;
#ifdef SINC_I16_KAISER_FISSION
   if (re->kernel == sinc_i16_process_kaiser)
      re->coef_scratch = (int32_t*)((uint8_t*)re->buffer_l + offset);
#endif
   sinc_resampler_int16_reset(re);
   return 1;
}

void *sinc_resampler_int16_sibling(void *re_)
{
   unsigned s;
   size_t len;
   rarch_sinc_resampler_int16_t *src = (rarch_sinc_resampler_int16_t*)re_;
   rarch_sinc_resampler_int16_t *re;
   if (!src || !(re = (rarch_sinc_resampler_int16_t*)calloc(1, sizeof(*re))))
      return NULL;
   *re          = *src;
   if (!src->dec)
   {
      if (!sinc_i16_alloc_mono(re))
      {
         free(re);
         return NULL;
      }
      retro_atomic_inc_int(&re->tables->refs);
      return re;
   }
   len          = sinc_i16_state(src, src->dec[0].taps, 0);
   re->buffer_l = (int16_t*)memalign_alloc(128, len);
   re->dec      = (rarch_sinc_resampler_int16_t*)
      calloc(SINC_I16_DEC_STAGES + 1, sizeof(*re->dec));
   if (!re->buffer_l || !re->dec)
   {
      memalign_free(re->buffer_l);
      free(re->dec);
      free(re);
      return NULL;
   }
   memset(re->buffer_l, 0, sizeof(int16_t) * 4 * re->taps);
   for (s = 0; s < SINC_I16_DEC_STAGES; s++)
   {
      re->dec[s]             = src->dec[s];
      re->dec[s].ptr         = 0;
      re->dec[s].time        = 0;
      re->dec[s].ratio_fixed = 0;
      re->dec[s].ratio_bits  = 0;
   }
   re->ptr         = 0;
   re->time        = 0;
   re->ratio_fixed = 0;
   re->ratio_bits  = 0;
   re->dec_bits    = 0;
   re->dec_stages  = 0;
   re->fade_left   = 0;
   sinc_i16_state(re, re->dec[0].taps, 1);
   retro_atomic_inc_int(&re->tables->refs);
   return re;
}

static void *sinc_i16_init_internal(double bandwidth_mod,
      enum sinc_int16_quality quality, int hq_oversampling,
      unsigned simd_mask, int capture)
{
   double   cutoff  = 0.0;
   unsigned sidelobes = 0;
   int      window  = SINC_I16_WINDOW_LANCZOS;
   int      stride;
   size_t   phase_elems, o_dec_table;
   int      phases;
   unsigned s, dec_taps;
   double   dec_cutoff, dec_beta;
   rarch_sinc_resampler_int16_t *re =
      (rarch_sinc_resampler_int16_t*)calloc(1, sizeof(*re));

   if (!re)
      return NULL;

   switch (quality)
   {
      case SINC_INT16_QUALITY_LOWEST:
         cutoff           = 0.98;
         sidelobes        = 2;
         re->phase_bits   = 12;
         re->subphase_bits = 10;
         window           = SINC_I16_WINDOW_LANCZOS;
         break;
      case SINC_INT16_QUALITY_LOWER:
         cutoff           = 0.98;
         sidelobes        = 4;
         re->phase_bits   = 12;
         re->subphase_bits = 10;
         window           = SINC_I16_WINDOW_LANCZOS;
         break;
      case SINC_INT16_QUALITY_HIGHER:
         cutoff           = 0.90;
         sidelobes        = 32;
         re->phase_bits   = 10;
         re->subphase_bits = 14;
         window           = SINC_I16_WINDOW_KAISER;
         re->kaiser_beta  = 10.5;
         break;
      case SINC_INT16_QUALITY_HIGHEST:
         cutoff           = 0.962;
         sidelobes        = 128;
         re->phase_bits   = 10;
         re->subphase_bits = 14;
         window           = SINC_I16_WINDOW_KAISER;
         re->kaiser_beta  = 14.5;
         break;
      case SINC_INT16_QUALITY_NORMAL:
      default:
         cutoff           = 0.825;
         sidelobes        = 8;
         re->phase_bits   = 8;
         re->subphase_bits = 16;
         window           = SINC_I16_WINDOW_KAISER;
         re->kaiser_beta  = 5.5;
         break;
   }

   if (hq_oversampling && bandwidth_mod >= 2.0)
   {
      cutoff            = SINC_HQ_CUTOFF;
      sidelobes         = SINC_HQ_SIDELOBES;
      re->phase_bits    = SINC_HQ_PHASE_BITS;
      re->subphase_bits = SINC_HQ_SUBPHASE_BITS;
      window            = SINC_I16_WINDOW_KAISER;
      re->kaiser_beta   = SINC_HQ_KAISER_BETA;
   }

   if (!sinc_resampler_ratio_valid(bandwidth_mod,
            re->phase_bits, re->subphase_bits))
      goto error;

   re->window        = (unsigned)window;
   re->subphase_mask = (1u << re->subphase_bits) - 1u;
   re->taps          = sidelobes * 2;
   re->design_ratio  = (bandwidth_mod < 1.0) ? bandwidth_mod : 1.0;
   /* The Lanczos presets decimate through Normal's filter. */
   if (window == SINC_I16_WINDOW_KAISER)
   {
      dec_cutoff = cutoff;
      dec_beta   = re->kaiser_beta;
      dec_taps   = 4 * sidelobes;
   }
   else
   {
      dec_cutoff = 0.825;
      dec_beta   = 5.5;
      dec_taps   = 32;
   }
   dec_taps = ((unsigned)ceil(dec_taps / SINC_I16_DEC_ENGAGE) + 7u) & ~7u;

   /* Downsampling: lower cutoff and extend taps to hold stopband. */
   if (bandwidth_mod < 1.0)
   {
      cutoff  *= bandwidth_mod;
      re->taps = (unsigned)ceil((double)re->taps / bandwidth_mod);
   }

   /* Keep taps a multiple of 8, matching the float driver's rounding so
    * the two drivers select the same filter on every platform.  (Also
    * satisfies the scalar unroll's multiple-of-4 requirement.) */
   re->taps = (re->taps + 7u) & ~7u;

   stride      = (window == SINC_I16_WINDOW_KAISER) ? 2 : 1;
   phases      = 1 << re->phase_bits;
   phase_elems = (size_t)phases * re->taps * stride;

   o_dec_table     = SINC_I16_TABLES_OFFSET
      + SINC_I16_ALIGN64(sizeof(int32_t) * phase_elems);
   re->tables      = (sinc_i16_tables_t*)memalign_alloc(128,
         o_dec_table + (capture ? 0 : sizeof(int32_t) * 2 * dec_taps));
   if (!re->tables)
      goto error;
   retro_atomic_int_init(&re->tables->refs, 1);
   re->phase_table = (int32_t*)((uint8_t*)re->tables
         + SINC_I16_TABLES_OFFSET);

   if (window == SINC_I16_WINDOW_KAISER)
      sinc_i16_init_table_kaiser(re, cutoff, re->phase_table,
            phases, (int)re->taps);
   else
      sinc_i16_init_table_lanczos(re, cutoff, re->phase_table,
            phases, (int)re->taps);

   re->kernel = sinc_i16_select(re, (unsigned)phases, simd_mask);
   if (capture)
   {
      if (!sinc_i16_alloc_mono(re))
         goto error;
      return re;
   }

   re->dec = (rarch_sinc_resampler_int16_t*)
      calloc(SINC_I16_DEC_STAGES + 1, sizeof(*re->dec));
   if (!re->dec)
      goto error;
   re->dec[0].taps = dec_taps;
   re->buffer_l    = (int16_t*)memalign_alloc(128,
         sinc_i16_state(re, dec_taps, 0));
   if (!re->buffer_l)
      goto error;
   memset(re->buffer_l, 0, sizeof(int16_t) * 4 * re->taps);

   /* The Kaiser builder's delta row follows the one the stages read. */
   for (s = 0; s < SINC_I16_DEC_STAGES; s++)
   {
      rarch_sinc_resampler_int16_t *stage = &re->dec[s];
      stage->phase_table   = (int32_t*)((uint8_t*)re->tables + o_dec_table);
      stage->taps          = dec_taps;
      stage->subphase_bits = 1;
      stage->subphase_mask = 1;
      stage->window        = SINC_I16_WINDOW_LANCZOS;
      stage->kaiser_beta   = dec_beta;
   }
   sinc_i16_init_table_kaiser(&re->dec[0],
         0.5 * SINC_I16_DEC_ENGAGE * dec_cutoff,
         re->dec[0].phase_table, 1, (int)dec_taps);
   for (s = 0; s < SINC_I16_DEC_STAGES; s++)
      re->dec[s].kernel = sinc_i16_select(&re->dec[s], 1, simd_mask);
   sinc_i16_state(re, dec_taps, 1);

   return re;

error:
   memalign_free(re->buffer_l);
   memalign_free(re->tables);
   free(re->dec);
   free(re);
   return NULL;
}

void *sinc_resampler_int16_init_capture(double ratio,
      enum sinc_int16_quality quality, unsigned simd_mask)
{
   return sinc_i16_init_internal(ratio, quality, 0, simd_mask, 1);
}

void *sinc_resampler_int16_init_simd(double bandwidth_mod,
      enum sinc_int16_quality quality, int hq_oversampling,
      unsigned simd_mask)
{
   return sinc_i16_init_internal(bandwidth_mod, quality, hq_oversampling,
         simd_mask, 0);
}

void *sinc_resampler_int16_init_hq(double bandwidth_mod,
      enum sinc_int16_quality quality, int hq_oversampling)
{
   return sinc_resampler_int16_init_simd(bandwidth_mod, quality,
         hq_oversampling, 0);
}

void *sinc_resampler_int16_init(double bandwidth_mod,
      enum sinc_int16_quality quality)
{
   return sinc_resampler_int16_init_simd(bandwidth_mod, quality, 0, 0);
}
