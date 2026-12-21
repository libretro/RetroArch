/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (sinc_resampler.c).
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

/* Bog-standard windowed SINC implementation. */

/* Check build flags before the local GCC fast-math pragma. */
/* The reversed scalar loop can use a different reduction tree when
 * reassociated, fused or evaluated with excess precision. GCC enables
 * fast-math locally below even for otherwise strict optimized builds. */
#if (defined(__clang__) || !defined(__GNUC__) || !defined(__OPTIMIZE__)) \
      && !defined(__FAST_MATH__) && !defined(__FP_FAST_FMAF) && !defined(__FMA__) && !defined(__FMA4__) \
      && (!defined(__FLT_EVAL_METHOD__) || __FLT_EVAL_METHOD__ == 0)
#define SINC_MONO_SCALAR
#endif
#if defined(__SSE__) && !defined(__FAST_MATH__) && !defined(__FMA__) && !defined(__FMA4__)
#define SINC_MONO_SSE
#elif !defined(__FAST_MATH__) && (defined(__arm__) || defined(__aarch64__))
#define SINC_MONO_ARM
#endif

#if defined(__GNUC__) && defined(__OPTIMIZE__) && !defined(__clang__)
#pragma GCC push_options
#pragma GCC optimize ("fast-math")
#endif

#include <audio/conversion/simd.h>
#if defined(SINC_MONO_ARM) && (defined(AUDIO_HAVE_NEON) || defined(HAVE_NEON))
#define SINC_MONO_NEON
#endif
#include <stdint.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

#include <retro_environment.h>
#include <retro_inline.h>
#include <retro_atomic.h>
#include <filters.h>
#include <memalign.h>

#include <audio/audio_resampler.h>
#include <audio/float_to_s16_sat.h>
#include "sinc_resampler_internal.h"

#include <audio/sinc_resampler.h>

#ifdef __SSE__
#include <xmmintrin.h>
#endif

/* The AVX and AVX-512 kernels are built whenever the compiler can emit
 * them for a single function, whatever the build's baseline, and are
 * only selected when cpu_features_get() reports the CPU and OS support
 * them. A build for a baseline CPU therefore still carries them, and a
 * compiler too old for per-function targets simply leaves them out.
 * MSVC allows any intrinsic in any function and needs no attribute. */
#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64) || defined(_M_IX86)
#if defined(_MSC_VER) && !defined(__clang__)
#if _MSC_VER >= 1600
#define SINC_HAVE_AVX 1
#define SINC_TARGET_AVX
#endif
#if _MSC_VER >= 1911
#define SINC_HAVE_AVX512 1
#define SINC_TARGET_AVX512
#endif
#elif defined(__clang__) && (defined(__SCE__) || defined(_MSC_VER))
/* Clang's immintrin.h for PlayStation and clang-cl only declares the
 * intrinsics of ISAs enabled for the whole build, so per-function
 * targets cannot reach them; build a tier only when the baseline has it. */
#ifdef __AVX__
#define SINC_HAVE_AVX 1
#define SINC_TARGET_AVX
#endif
#ifdef __AVX512F__
#define SINC_HAVE_AVX512 1
#define SINC_TARGET_AVX512
#endif
#elif (defined(__clang__) && __clang_major__ >= 4) \
   || (defined(__GNUC__) && !defined(__clang__) \
      && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 9)))
#define SINC_HAVE_AVX 1
#define SINC_HAVE_AVX512 1
#define SINC_TARGET_AVX    __attribute__((target("avx")))
#define SINC_TARGET_AVX512 __attribute__((target("avx512f")))
#elif defined(__AVX__)
#define SINC_HAVE_AVX 1
#define SINC_TARGET_AVX
#endif
#endif

#if defined(SINC_HAVE_AVX) || defined(SINC_HAVE_AVX512)
#include <immintrin.h>
#endif

/* MSVC leaves the upper YMM/ZMM halves dirty on return; clear them so
 * the SSE code that follows pays no transition penalty. GCC and Clang
 * insert this themselves for target functions. */
#if defined(_MSC_VER) && !defined(__clang__)
#define SINC_ZEROUPPER() _mm256_zeroupper()
#else
#define SINC_ZEROUPPER()
#endif

/* Rough SNR values for upsampling:
 * LOWEST: 40 dB
 * LOWER: 55 dB
 * NORMAL: 70 dB
 * HIGHER: 110 dB
 * HIGHEST: 140 dB
 */

/* TODO, make all this more configurable. */

enum sinc_window
{
   SINC_WINDOW_NONE   = 0,
   SINC_WINDOW_KAISER,
   SINC_WINDOW_LANCZOS
};

/* Decimation by two ahead of the kernel when fast-forward takes the
 * live ratio below what the table rejects images for. Each stage is the
 * preset's filter as its table would be built for a ratio of
 * SINC_DEC_ENGAGE / 2, at the one phase decimation needs, so behind a
 * stage the kernel may run down to SINC_DEC_ENGAGE of its design ratio.
 * The first stage joins below SINC_DEC_ENGAGE_FIRST, under every
 * preset's passband edge and over rate control's reach, and leaves
 * inside rate control's band; deeper ones leave well clear of where they
 * join, which keeps the powers of two mid-band against speed jitter. */
#define SINC_DEC_STAGES       4
#define SINC_DEC_BLOCK        256
#define SINC_DEC_ENGAGE_FIRST 0.97
#define SINC_DEC_ENGAGE       0.9
#define SINC_DEC_RELEASE_LAST 0.975
#define SINC_DEC_RELEASE      1.25
/* A change of stages renders the old path alongside until the new one
 * has filled its rings, then crossfades; this holds the old output. */
#define SINC_DEC_FADE_FRAMES  256
#define SINC_DEC_HALF         (2 * (SINC_DEC_BLOCK / 2 + 1))

/* For the little amount of taps we're using,
 * SSE1 is faster than AVX for some reason.
 * AVX code is kept here though as by increasing number
 * of sinc taps, the AVX code is clearly faster than SSE1.
 */

/* Leads the block that holds the immutable tables, which every sibling
 * of an instance reads; the last one out frees it. */
typedef struct sinc_tables
{
   retro_atomic_int_t refs;
} sinc_tables_t;

/* In floats: keeps the tables on the block's 128-byte alignment. */
#define SINC_TABLES_OFFSET 32

typedef struct rarch_sinc_resampler
{
   double design_ratio;
   /* The stream state - rings, the stages' rings, the shadow and the
    * blocks - in one block, and the shared tables in another. */
   float *main_buffer;
   sinc_tables_t *tables;
   float *phase_table;
   float *buffer_l;
   float *buffer_r;
   /* SINC_DEC_STAGES one-phase instances sharing one table, then the
    * kernel's shadow for a crossfade; two blocks stages hand through. */
   struct rarch_sinc_resampler *dec;
   float *dec_block;
   float *fade_block;
   unsigned dec_stages;
   unsigned fade_stages;
   unsigned fade_left;
   unsigned fade_len;
   unsigned phase_bits;
   unsigned subphase_bits;
   unsigned subphase_mask;
   unsigned taps;
   unsigned ptr;
   uint32_t time;
   float subphase_mod;
   float kaiser_beta;
   bool mono_table;
   /* Per-instance kernel. The global sinc_resampler vtable is shared by
    * every instance (game audio, microphone, mixer voices), so the kernel
    * choice must live here: window types lay out phase_table differently
    * (Kaiser interleaves coeff+delta rows at stride taps*2, Lanczos rows
    * are stride taps), and letting a later init of one window type rewrite
    * a shared function pointer makes an earlier instance of the other type
    * read its table at the wrong stride - deltas get used as coefficients,
    * collapsing output level on a per-phase basis. */
   void (*process)(void *re, struct resampler_data *data);
} rarch_sinc_resampler_t;

typedef void (*sinc_process_t)(void *re, struct resampler_data *data);

/*
 * Macro to handle the common "push input samples into ring buffer"
 * logic shared by every process function. Reduces code duplication and
 * ensures the input-feeding logic stays consistent across all paths.
 */
#define SINC_PUSH_INPUT_SAMPLES(resamp, input, taps, phases, frames) \
   do {                                                              \
      while ((frames) && (resamp)->time >= (phases))                 \
      {                                                              \
         if (!(resamp)->ptr)                                         \
            (resamp)->ptr = (taps);                                  \
         (resamp)->ptr--;                                            \
         (resamp)->buffer_l[(resamp)->ptr + (taps)] =                \
            (resamp)->buffer_l[(resamp)->ptr]       = *(input)++;    \
         (resamp)->buffer_r[(resamp)->ptr + (taps)] =                \
            (resamp)->buffer_r[(resamp)->ptr]       = *(input)++;    \
         (resamp)->time -= (phases);                                 \
         (frames)--;                                                 \
      }                                                              \
   } while (0)


#if (defined(AUDIO_HAVE_NEON) || defined(HAVE_NEON))

#ifdef HAVE_ARM_NEON_ASM_OPTIMIZATIONS
void process_sinc_neon_asm(float *out, const float *left,
      const float *right, const float *coeff, unsigned taps);
void process_sinc_neon_kaiser_asm(float *out, const float *left,
      const float *right, const float *coeff, unsigned taps,
      const float *frac);
#endif
#include <arm_neon.h>

/* Assumes that taps >= 8, and that taps is a multiple of 8. */
static AUDIO_NEON_TARGET void resampler_sinc_process_neon_kaiser(void *re_, struct resampler_data *data)
{
   rarch_sinc_resampler_t *resamp = (rarch_sinc_resampler_t*)re_;
   unsigned phases                = 1 << (resamp->phase_bits + resamp->subphase_bits);
   uint32_t ratio                 = phases / data->ratio;
   const float *input             = data->data_in;
   float *output                  = data->data_out;
   size_t frames                  = data->input_frames;
   size_t out_frames              = 0;
   unsigned taps                  = resamp->taps;
   unsigned taps2                 = taps * 2;

   while (frames)
   {
      SINC_PUSH_INPUT_SAMPLES(resamp, input, taps, phases, frames);

      {
         const float *buffer_l    = resamp->buffer_l + resamp->ptr;
         const float *buffer_r    = resamp->buffer_r + resamp->ptr;
         while (resamp->time < phases)
         {
            unsigned phase           = resamp->time >> resamp->subphase_bits;
            const float *phase_table = resamp->phase_table + phase * taps2;
#ifdef HAVE_ARM_NEON_ASM_OPTIMIZATIONS
            float frac               = (resamp->time & resamp->subphase_mask)
               * resamp->subphase_mod;
            process_sinc_neon_kaiser_asm(output, buffer_l, buffer_r,
                  phase_table, taps, &frac);
#else
            /* C89: all declarations at top of block */
            int i;
            float32x2_t p3, p4;
            const float *delta_table = phase_table + taps;
            float32x4_t delta        = vdupq_n_f32((resamp->time & resamp->subphase_mask) * resamp->subphase_mod);
            float32x4_t p1           = vdupq_n_f32(0.0f);
            float32x4_t p2           = vdupq_n_f32(0.0f);

            for (i = 0; i < (int)taps; i += 8)
            {
               float32x4x2_t coeff8  = vld2q_f32(&phase_table[i]);
               float32x4x2_t delta8  = vld2q_f32(&delta_table[i]);
               float32x4x2_t left8   = vld2q_f32(&buffer_l[i]);
               float32x4x2_t right8  = vld2q_f32(&buffer_r[i]);

               coeff8.val[0] = vmlaq_f32(coeff8.val[0], delta8.val[0], delta);
               coeff8.val[1] = vmlaq_f32(coeff8.val[1], delta8.val[1], delta);

               p1 = vmlaq_f32(p1,  left8.val[0], coeff8.val[0]);
               p2 = vmlaq_f32(p2, right8.val[0], coeff8.val[0]);
               p1 = vmlaq_f32(p1,  left8.val[1], coeff8.val[1]);
               p2 = vmlaq_f32(p2, right8.val[1], coeff8.val[1]);
            }

            p3 = vadd_f32(vget_low_f32(p1), vget_high_f32(p1));
            p4 = vadd_f32(vget_low_f32(p2), vget_high_f32(p2));
            vst1_f32(output, vpadd_f32(p3, p4));
#endif
            output                 += 2;
            out_frames++;
            resamp->time           += ratio;
         }
      }
   }

   data->output_frames = out_frames;
}

/* Assumes that taps >= 8, and that taps is a multiple of 8. */
static AUDIO_NEON_TARGET void resampler_sinc_process_neon(void *re_, struct resampler_data *data)
{
   rarch_sinc_resampler_t *resamp = (rarch_sinc_resampler_t*)re_;
   unsigned phases                = 1 << (resamp->phase_bits + resamp->subphase_bits);
   uint32_t ratio                 = phases / data->ratio;
   const float *input             = data->data_in;
   float *output                  = data->data_out;
   size_t frames                  = data->input_frames;
   size_t out_frames              = 0;
   unsigned taps                  = resamp->taps;

   while (frames)
   {
      SINC_PUSH_INPUT_SAMPLES(resamp, input, taps, phases, frames);

      {
         const float *buffer_l    = resamp->buffer_l + resamp->ptr;
         const float *buffer_r    = resamp->buffer_r + resamp->ptr;
         while (resamp->time < phases)
         {
            unsigned phase           = resamp->time >> resamp->subphase_bits;
            const float *phase_table = resamp->phase_table + phase * taps;
#ifdef HAVE_ARM_NEON_ASM_OPTIMIZATIONS
            process_sinc_neon_asm(output, buffer_l, buffer_r, phase_table, taps);
#else
            {
               /* C89: declarations at top of block */
               int i;
               float32x2_t p3, p4;
               float32x4_t p1 = vdupq_n_f32(0.0f);
               float32x4_t p2 = vdupq_n_f32(0.0f);

               for (i = 0; i < (int)taps; i += 8)
               {
                  float32x4x2_t coeff8  = vld2q_f32(&phase_table[i]);
                  float32x4x2_t left8   = vld2q_f32(&buffer_l[i]);
                  float32x4x2_t right8  = vld2q_f32(&buffer_r[i]);

                  p1 = vmlaq_f32(p1,  left8.val[0], coeff8.val[0]);
                  p2 = vmlaq_f32(p2, right8.val[0], coeff8.val[0]);
                  p1 = vmlaq_f32(p1,  left8.val[1], coeff8.val[1]);
                  p2 = vmlaq_f32(p2, right8.val[1], coeff8.val[1]);
               }

               p3 = vadd_f32(vget_low_f32(p1), vget_high_f32(p1));
               p4 = vadd_f32(vget_low_f32(p2), vget_high_f32(p2));
               vst1_f32(output, vpadd_f32(p3, p4));
            }
#endif
            output                 += 2;
            out_frames++;
            resamp->time           += ratio;
         }
      }
   }

   data->output_frames = out_frames;
}
#endif

#ifdef SINC_HAVE_AVX
#if defined(_MSC_VER) && !defined(__clang__)
/* Runtime dispatch guards these intrinsics. /arch:AVX would raise
 * the baseline for the entire Griffin translation unit. */
#pragma warning(push)
#pragma warning(disable: 4752)
#endif
SINC_TARGET_AVX
static void resampler_sinc_process_avx_kaiser(void *re_, struct resampler_data *data)
{
   rarch_sinc_resampler_t *resamp = (rarch_sinc_resampler_t*)re_;
   unsigned phases                = 1 << (resamp->phase_bits + resamp->subphase_bits);
   uint32_t ratio                 = phases / data->ratio;
   const float *input             = data->data_in;
   float *output                  = data->data_out;
   size_t frames                  = data->input_frames;
   size_t out_frames              = 0;
   unsigned taps                  = resamp->taps;
   unsigned taps2                 = taps * 2;

   while (frames)
   {
      SINC_PUSH_INPUT_SAMPLES(resamp, input, taps, phases, frames);

      {
         const float *buffer_l    = resamp->buffer_l + resamp->ptr;
         const float *buffer_r    = resamp->buffer_r + resamp->ptr;
         while (resamp->time < phases)
         {
            /* C89: all declarations at top of block */
            int i;
            __m256 res_l, res_r;
            unsigned phase     = resamp->time >> resamp->subphase_bits;
            float *phase_table = resamp->phase_table + phase * taps2;
            float *delta_table = phase_table + taps;
            __m256 delta       = _mm256_set1_ps((float)
                  (resamp->time & resamp->subphase_mask) * resamp->subphase_mod);
            __m256 sum_l       = _mm256_setzero_ps();
            __m256 sum_r       = _mm256_setzero_ps();

            for (i = 0; i < (int)taps; i += 8)
            {
               __m256 buf_l  = _mm256_loadu_ps(buffer_l + i);
               __m256 buf_r  = _mm256_loadu_ps(buffer_r + i);
               __m256 deltas = _mm256_load_ps(delta_table + i);
               __m256 sinc_v = _mm256_add_ps(_mm256_load_ps((const float*)phase_table + i),
                     _mm256_mul_ps(deltas, delta));

               sum_l         = _mm256_add_ps(sum_l, _mm256_mul_ps(buf_l, sinc_v));
               sum_r         = _mm256_add_ps(sum_r, _mm256_mul_ps(buf_r, sinc_v));
            }

            /* hadd on AVX is weird, and acts on low-lanes
             * and high-lanes separately. */
            res_l = _mm256_hadd_ps(sum_l, sum_l);
            res_r = _mm256_hadd_ps(sum_r, sum_r);
            res_l = _mm256_hadd_ps(res_l, res_l);
            res_r = _mm256_hadd_ps(res_r, res_r);
            res_l = _mm256_add_ps(_mm256_permute2f128_ps(res_l, res_l, 1), res_l);
            res_r = _mm256_add_ps(_mm256_permute2f128_ps(res_r, res_r, 1), res_r);

            /* This is optimized to mov %xmmN, [mem].
             * There doesn't seem to be any _mm256_store_ss intrinsic. */
            _mm_store_ss(output + 0, _mm256_extractf128_ps(res_l, 0));
            _mm_store_ss(output + 1, _mm256_extractf128_ps(res_r, 0));

            output += 2;
            out_frames++;
            resamp->time += ratio;
         }
      }
   }

   data->output_frames = out_frames;
   SINC_ZEROUPPER();
}

SINC_TARGET_AVX
static void resampler_sinc_process_avx(void *re_, struct resampler_data *data)
{
   rarch_sinc_resampler_t *resamp = (rarch_sinc_resampler_t*)re_;
   unsigned phases    = 1 << (resamp->phase_bits + resamp->subphase_bits);
   uint32_t ratio     = phases / data->ratio;
   const float *input = data->data_in;
   float *output      = data->data_out;
   size_t frames      = data->input_frames;
   size_t out_frames  = 0;
   unsigned taps      = resamp->taps;

   while (frames)
   {
      SINC_PUSH_INPUT_SAMPLES(resamp, input, taps, phases, frames);

      {
         const float *buffer_l    = resamp->buffer_l + resamp->ptr;
         const float *buffer_r    = resamp->buffer_r + resamp->ptr;
         while (resamp->time < phases)
         {
            /* C89: all declarations at top of block */
            int i;
            __m256 res_l, res_r;
            unsigned phase     = resamp->time >> resamp->subphase_bits;
            float *phase_table = resamp->phase_table + phase * taps;
            __m256 sum_l       = _mm256_setzero_ps();
            __m256 sum_r       = _mm256_setzero_ps();

            for (i = 0; i < (int)taps; i += 8)
            {
               __m256 buf_l  = _mm256_loadu_ps(buffer_l + i);
               __m256 buf_r  = _mm256_loadu_ps(buffer_r + i);
               __m256 sinc_v = _mm256_load_ps((const float*)phase_table + i);

               sum_l         = _mm256_add_ps(sum_l, _mm256_mul_ps(buf_l, sinc_v));
               sum_r         = _mm256_add_ps(sum_r, _mm256_mul_ps(buf_r, sinc_v));
            }

            /* hadd on AVX is weird, and acts on low-lanes
             * and high-lanes separately. */
            res_l = _mm256_hadd_ps(sum_l, sum_l);
            res_r = _mm256_hadd_ps(sum_r, sum_r);
            res_l = _mm256_hadd_ps(res_l, res_l);
            res_r = _mm256_hadd_ps(res_r, res_r);
            res_l = _mm256_add_ps(_mm256_permute2f128_ps(res_l, res_l, 1), res_l);
            res_r = _mm256_add_ps(_mm256_permute2f128_ps(res_r, res_r, 1), res_r);

            /* This is optimized to mov %xmmN, [mem].
             * There doesn't seem to be any _mm256_store_ss intrinsic. */
            _mm_store_ss(output + 0, _mm256_extractf128_ps(res_l, 0));
            _mm_store_ss(output + 1, _mm256_extractf128_ps(res_r, 0));

            output += 2;
            out_frames++;
            resamp->time += ratio;
         }
      }
   }

   data->output_frames = out_frames;
   SINC_ZEROUPPER();
}
#if defined(_MSC_VER) && !defined(__clang__)
#pragma warning(pop)
#endif
#endif

#ifdef SINC_HAVE_AVX512
/* Sixteen taps per step with a fused multiply-add. taps is a multiple
 * of 8, so a tail of 8 may be left over; a masked load covers it with
 * zeroes in the upper lanes instead of a second loop, and cannot fault
 * past the end because masked-off lanes are never read. */
#define SINC_AVX512_SUM(sum) \
   _mm256_add_ps(_mm512_castps512_ps256(sum), \
      _mm256_castpd_ps(_mm512_extractf64x4_pd(_mm512_castps_pd(sum), 1)))

/* Both channels' 8 partial sums down to [l, r] in one register, stored
 * as the output frame with a single 64-bit store. */
#define SINC_AVX512_STORE(out, res_l, res_r) \
   do { \
      __m128 l4_ = _mm_add_ps(_mm256_castps256_ps128(res_l), \
            _mm256_extractf128_ps(res_l, 1)); \
      __m128 r4_ = _mm_add_ps(_mm256_castps256_ps128(res_r), \
            _mm256_extractf128_ps(res_r, 1)); \
      __m128 lr_ = _mm_hadd_ps(l4_, r4_); \
      lr_        = _mm_hadd_ps(lr_, lr_); \
      _mm_storel_epi64((__m128i*)(out), _mm_castps_si128(lr_)); \
   } while (0)

SINC_TARGET_AVX512
static void resampler_sinc_process_avx512_kaiser(void *re_, struct resampler_data *data)
{
   rarch_sinc_resampler_t *resamp = (rarch_sinc_resampler_t*)re_;
   unsigned phases                = 1 << (resamp->phase_bits + resamp->subphase_bits);
   uint32_t ratio                 = phases / data->ratio;
   const float *input             = data->data_in;
   float *output                  = data->data_out;
   size_t frames                  = data->input_frames;
   size_t out_frames              = 0;
   unsigned taps                  = resamp->taps;
   unsigned taps2                 = taps * 2;
   unsigned full                  = taps & ~15u;
   __mmask16 tail                 = (taps & 8) ? 0x00FF : 0;

   while (frames)
   {
      SINC_PUSH_INPUT_SAMPLES(resamp, input, taps, phases, frames);

      {
         const float *buffer_l    = resamp->buffer_l + resamp->ptr;
         const float *buffer_r    = resamp->buffer_r + resamp->ptr;
         while (resamp->time < phases)
         {
            /* C89: all declarations at top of block */
            unsigned i;
            __m256 res_l, res_r;
            unsigned phase           = resamp->time >> resamp->subphase_bits;
            const float *phase_table = resamp->phase_table + phase * taps2;
            const float *delta_table = phase_table + taps;
            __m512 delta             = _mm512_set1_ps((float)
                  (resamp->time & resamp->subphase_mask) * resamp->subphase_mod);
            __m512 sum_l             = _mm512_setzero_ps();
            __m512 sum_r             = _mm512_setzero_ps();

            for (i = 0; i < full; i += 16)
            {
               __m512 sinc_v = _mm512_fmadd_ps(_mm512_loadu_ps(delta_table + i),
                     delta, _mm512_loadu_ps(phase_table + i));
               sum_l = _mm512_fmadd_ps(_mm512_loadu_ps(buffer_l + i), sinc_v, sum_l);
               sum_r = _mm512_fmadd_ps(_mm512_loadu_ps(buffer_r + i), sinc_v, sum_r);
            }
            if (tail)
            {
               __m512 sinc_v = _mm512_fmadd_ps(
                     _mm512_maskz_loadu_ps(tail, delta_table + i), delta,
                     _mm512_maskz_loadu_ps(tail, phase_table + i));
               sum_l = _mm512_fmadd_ps(
                     _mm512_maskz_loadu_ps(tail, buffer_l + i), sinc_v, sum_l);
               sum_r = _mm512_fmadd_ps(
                     _mm512_maskz_loadu_ps(tail, buffer_r + i), sinc_v, sum_r);
            }

            res_l     = SINC_AVX512_SUM(sum_l);
            res_r     = SINC_AVX512_SUM(sum_r);
            SINC_AVX512_STORE(output, res_l, res_r);

            output += 2;
            out_frames++;
            resamp->time += ratio;
         }
      }
   }

   data->output_frames = out_frames;
   SINC_ZEROUPPER();
}

SINC_TARGET_AVX512
static void resampler_sinc_process_avx512(void *re_, struct resampler_data *data)
{
   rarch_sinc_resampler_t *resamp = (rarch_sinc_resampler_t*)re_;
   unsigned phases                = 1 << (resamp->phase_bits + resamp->subphase_bits);
   uint32_t ratio                 = phases / data->ratio;
   const float *input             = data->data_in;
   float *output                  = data->data_out;
   size_t frames                  = data->input_frames;
   size_t out_frames              = 0;
   unsigned taps                  = resamp->taps;
   unsigned full                  = taps & ~15u;
   __mmask16 tail                 = (taps & 8) ? 0x00FF : 0;

   while (frames)
   {
      SINC_PUSH_INPUT_SAMPLES(resamp, input, taps, phases, frames);

      {
         const float *buffer_l    = resamp->buffer_l + resamp->ptr;
         const float *buffer_r    = resamp->buffer_r + resamp->ptr;
         while (resamp->time < phases)
         {
            /* C89: all declarations at top of block */
            unsigned i;
            __m256 res_l, res_r;
            unsigned phase           = resamp->time >> resamp->subphase_bits;
            const float *phase_table = resamp->phase_table + phase * taps;
            __m512 sum_l             = _mm512_setzero_ps();
            __m512 sum_r             = _mm512_setzero_ps();

            for (i = 0; i < full; i += 16)
            {
               __m512 sinc_v = _mm512_loadu_ps(phase_table + i);
               sum_l = _mm512_fmadd_ps(_mm512_loadu_ps(buffer_l + i), sinc_v, sum_l);
               sum_r = _mm512_fmadd_ps(_mm512_loadu_ps(buffer_r + i), sinc_v, sum_r);
            }
            if (tail)
            {
               __m512 sinc_v = _mm512_maskz_loadu_ps(tail, phase_table + i);
               sum_l = _mm512_fmadd_ps(
                     _mm512_maskz_loadu_ps(tail, buffer_l + i), sinc_v, sum_l);
               sum_r = _mm512_fmadd_ps(
                     _mm512_maskz_loadu_ps(tail, buffer_r + i), sinc_v, sum_r);
            }

            res_l     = SINC_AVX512_SUM(sum_l);
            res_r     = SINC_AVX512_SUM(sum_r);
            SINC_AVX512_STORE(output, res_l, res_r);

            output += 2;
            out_frames++;
            resamp->time += ratio;
         }
      }
   }

   data->output_frames = out_frames;
   SINC_ZEROUPPER();
}
#endif

#if defined(__SSE__)
static void resampler_sinc_process_sse_kaiser(void *re_, struct resampler_data *data)
{
   rarch_sinc_resampler_t *resamp = (rarch_sinc_resampler_t*)re_;
   unsigned phases                = 1 << (resamp->phase_bits + resamp->subphase_bits);
   uint32_t ratio                 = phases / data->ratio;
   const float *input             = data->data_in;
   float *output                  = data->data_out;
   size_t frames                  = data->input_frames;
   size_t out_frames              = 0;
   unsigned taps                  = resamp->taps;
   unsigned taps2                 = taps * 2;

   while (frames)
   {
      SINC_PUSH_INPUT_SAMPLES(resamp, input, taps, phases, frames);

      {
         const float *buffer_l    = resamp->buffer_l + resamp->ptr;
         const float *buffer_r    = resamp->buffer_r + resamp->ptr;
         while (resamp->time < phases)
         {
            /* C89: all declarations at top of block */
            int i;
            __m128 sum;
            unsigned phase     = resamp->time >> resamp->subphase_bits;
            float *phase_table = resamp->phase_table + phase * taps2;
            float *delta_table = phase_table + taps;
            __m128 delta       = _mm_set1_ps((float)
                  (resamp->time & resamp->subphase_mask) * resamp->subphase_mod);
            __m128 sum_l       = _mm_setzero_ps();
            __m128 sum_r       = _mm_setzero_ps();

            for (i = 0; i < (int)taps; i += 4)
            {
               __m128 buf_l  = _mm_loadu_ps(buffer_l + i);
               __m128 buf_r  = _mm_loadu_ps(buffer_r + i);
               __m128 deltas = _mm_load_ps(delta_table + i);
               __m128 sinc_v = _mm_add_ps(_mm_load_ps((const float*)phase_table + i),
                     _mm_mul_ps(deltas, delta));
               sum_l        = _mm_add_ps(sum_l, _mm_mul_ps(buf_l, sinc_v));
               sum_r        = _mm_add_ps(sum_r, _mm_mul_ps(buf_r, sinc_v));
            }

            /* Them annoying shuffles.
             * sum_l = { l3, l2, l1, l0 }
             * sum_r = { r3, r2, r1, r0 }
             */

            sum = _mm_add_ps(_mm_shuffle_ps(sum_l, sum_r,
                     _MM_SHUFFLE(1, 0, 1, 0)),
                  _mm_shuffle_ps(sum_l, sum_r, _MM_SHUFFLE(3, 2, 3, 2)));

            /* sum   = { r1, r0, l1, l0 } + { r3, r2, l3, l2 }
             * sum   = { R1, R0, L1, L0 }
             */

            sum = _mm_add_ps(_mm_shuffle_ps(sum, sum, _MM_SHUFFLE(3, 3, 1, 1)), sum);

            /* sum   = {R1, R1, L1, L1 } + { R1, R0, L1, L0 }
             * sum   = { X,  R,  X,  L }
             */

            /* Store L */
            _mm_store_ss(output + 0, sum);

            /* movehl { X, R, X, L } == { X, R, X, R } */
            _mm_store_ss(output + 1, _mm_movehl_ps(sum, sum));

            output += 2;
            out_frames++;
            resamp->time += ratio;
         }
      }
   }

   data->output_frames = out_frames;
}

static void resampler_sinc_process_sse(void *re_, struct resampler_data *data)
{
   rarch_sinc_resampler_t *resamp = (rarch_sinc_resampler_t*)re_;
   unsigned phases                = 1 << (resamp->phase_bits + resamp->subphase_bits);
   uint32_t ratio                 = phases / data->ratio;
   const float *input             = data->data_in;
   float *output                  = data->data_out;
   size_t frames                  = data->input_frames;
   size_t out_frames              = 0;
   unsigned taps                  = resamp->taps;

   while (frames)
   {
      SINC_PUSH_INPUT_SAMPLES(resamp, input, taps, phases, frames);

      {
         const float *buffer_l    = resamp->buffer_l + resamp->ptr;
         const float *buffer_r    = resamp->buffer_r + resamp->ptr;
         while (resamp->time < phases)
         {
            /* C89: all declarations at top of block */
            int i;
            __m128 sum;
            unsigned phase     = resamp->time >> resamp->subphase_bits;
            float *phase_table = resamp->phase_table + phase * taps;
            __m128 sum_l       = _mm_setzero_ps();
            __m128 sum_r       = _mm_setzero_ps();

            for (i = 0; i < (int)taps; i += 4)
            {
               __m128 buf_l  = _mm_loadu_ps(buffer_l + i);
               __m128 buf_r  = _mm_loadu_ps(buffer_r + i);
               __m128 sinc_v = _mm_load_ps((const float*)phase_table + i);
               sum_l        = _mm_add_ps(sum_l, _mm_mul_ps(buf_l, sinc_v));
               sum_r        = _mm_add_ps(sum_r, _mm_mul_ps(buf_r, sinc_v));
            }

            /* Them annoying shuffles.
             * sum_l = { l3, l2, l1, l0 }
             * sum_r = { r3, r2, r1, r0 }
             */

            sum = _mm_add_ps(_mm_shuffle_ps(sum_l, sum_r,
                     _MM_SHUFFLE(1, 0, 1, 0)),
                  _mm_shuffle_ps(sum_l, sum_r, _MM_SHUFFLE(3, 2, 3, 2)));

            /* sum   = { r1, r0, l1, l0 } + { r3, r2, l3, l2 }
             * sum   = { R1, R0, L1, L0 }
             */

            sum = _mm_add_ps(_mm_shuffle_ps(sum, sum, _MM_SHUFFLE(3, 3, 1, 1)), sum);

            /* sum   = {R1, R1, L1, L1 } + { R1, R0, L1, L0 }
             * sum   = { X,  R,  X,  L }
             */

            /* Store L */
            _mm_store_ss(output + 0, sum);

            /* movehl { X, R, X, L } == { X, R, X, R } */
            _mm_store_ss(output + 1, _mm_movehl_ps(sum, sum));

            output += 2;
            out_frames++;
            resamp->time += ratio;
         }
      }
   }

   data->output_frames = out_frames;
}
#endif

/* Largest tap count each tier reads directly; see below. */
#define SINC_IL_TAPS_SSE    16
#define SINC_IL_TAPS_AVX    128
#define SINC_IL_TAPS_AVX512 192

/* Up to a tap count (SINC_IL_TAPS_*), the x86 vector kernels read the
 * input where it lies.
 *
 * C and NEON keep the planar rings: every input frame is split into
 * buffer_l / buffer_r, each sample stored twice so a window is always
 * contiguous. The kernels below skip that. A window that falls inside
 * the batch is read straight out of data_in, interleaved as the core
 * gave it; only the windows that reach back past the start of the batch
 * read from a seam, the last 'taps' frames of history followed by the
 * first 'taps - 1' frames of the batch. That is 4 * taps - 2 floats, so
 * the seam lives in the 4 * taps floats the rings occupy for C and NEON,
 * and everything that copies, clears or restarts the rings carries on
 * unchanged. Per batch the seam costs two copies of under 'taps' frames,
 * against four scalar stores per input frame for the rings.
 *
 * The window is read oldest frame first, the reverse of the ring, so the
 * phase tables are reversed for these kernels at init, and arranged in
 * blocks so one unpack against itself yields the coefficients doubled
 * up for L/R pairs in exactly the order the frames are in (see
 * sinc_il_layout). */
#define SINC_IL_SEAM_BEGIN(seam, input, taps, n_in) \
   do { \
      size_t head_ = ((n_in) < (size_t)(taps) - 1) \
         ? (n_in) : (size_t)(taps) - 1; \
      memcpy((seam) + 2 * (taps), (input), head_ * 2 * sizeof(float)); \
   } while (0)

/* History for the next batch: the last 'taps' frames of history + batch. */
#define SINC_IL_SEAM_END(seam, input, taps, n_in) \
   do { \
      if ((n_in) >= (size_t)(taps)) \
         memcpy((seam), (input) + 2 * ((n_in) - (taps)), \
               2 * (size_t)(taps) * sizeof(float)); \
      else if (n_in) \
         memmove((seam), (seam) + 2 * (n_in), \
               2 * (size_t)(taps) * sizeof(float)); \
   } while (0)

/* The control flow of SINC_PUSH_INPUT_SAMPLES without the copying:
 * 'pushed' counts frames taken from the batch, and the newest window
 * ends at frame pushed - 1. KERNEL(w) renders one output frame from the
 * window starting at w. */
#define SINC_IL_RUN(resamp, data, KERNEL) \
   rarch_sinc_resampler_t *resamp = (rarch_sinc_resampler_t*)re_; \
   unsigned phases       = 1 << (resamp->phase_bits + resamp->subphase_bits); \
   uint32_t ratio        = phases / data->ratio; \
   const float *input    = data->data_in; \
   float *output         = data->data_out; \
   size_t n_in           = data->input_frames; \
   size_t frames         = n_in; \
   size_t out_frames     = 0; \
   size_t pushed         = 0; \
   unsigned taps         = resamp->taps; \
   float *seam           = resamp->buffer_l; \
   if (n_in) \
      SINC_IL_SEAM_BEGIN(seam, input, taps, n_in); \
   while (frames) \
   { \
      const float *w; \
      while (frames && resamp->time >= phases) \
      { \
         pushed++; \
         resamp->time -= phases; \
         frames--; \
      } \
      w = (pushed >= taps) ? input + 2 * (pushed - taps) \
                           : seam + 2 * pushed; \
      while (resamp->time < phases) \
      { \
         KERNEL(w); \
         output       += 2; \
         out_frames++; \
         resamp->time += ratio; \
      } \
   } \
   SINC_IL_SEAM_END(seam, input, taps, n_in); \
   data->output_frames = out_frames

#ifdef SINC_HAVE_AVX
#if defined(_MSC_VER) && !defined(__clang__)
#pragma warning(push)
#pragma warning(disable: 4752)
#endif
/* Eight taps a step: the table block is laid out so unpacklo/unpackhi
 * give frames 0-3 and 4-7 their doubled coefficients. */
#define SINC_IL_AVX_STEP(acc0, acc1, w, i, c) \
   do { \
      acc0 = _mm256_add_ps(acc0, _mm256_mul_ps( \
               _mm256_loadu_ps((w) + 2 * (i)), _mm256_unpacklo_ps(c, c))); \
      acc1 = _mm256_add_ps(acc1, _mm256_mul_ps( \
               _mm256_loadu_ps((w) + 2 * (i) + 8), _mm256_unpackhi_ps(c, c))); \
   } while (0)

/* [L R L R | L R L R] down to one stored frame. */
#define SINC_IL_AVX_STORE(out, acc) \
   do { \
      __m128 x_ = _mm_add_ps(_mm256_castps256_ps128(acc), \
            _mm256_extractf128_ps(acc, 1)); \
      x_        = _mm_add_ps(x_, _mm_movehl_ps(x_, x_)); \
      _mm_store_ss((out), x_); \
      _mm_store_ss((out) + 1, _mm_shuffle_ps(x_, x_, 1)); \
   } while (0)

#define SINC_IL_AVX_KAISER(w) \
   do { \
      unsigned i_; \
      unsigned phase_      = resamp->time >> resamp->subphase_bits; \
      const float *ph_     = resamp->phase_table + phase_ * taps * 2; \
      const float *dt_     = ph_ + taps; \
      __m256 d_            = _mm256_set1_ps((float) \
            (resamp->time & resamp->subphase_mask) * resamp->subphase_mod); \
      __m256 a0_           = _mm256_setzero_ps(); \
      __m256 a1_           = _mm256_setzero_ps(); \
      for (i_ = 0; i_ < taps; i_ += 8) \
      { \
         __m256 c_ = _mm256_add_ps(_mm256_load_ps(ph_ + i_), \
               _mm256_mul_ps(_mm256_load_ps(dt_ + i_), d_)); \
         SINC_IL_AVX_STEP(a0_, a1_, w, i_, c_); \
      } \
      a0_ = _mm256_add_ps(a0_, a1_); \
      SINC_IL_AVX_STORE(output, a0_); \
   } while (0)

#define SINC_IL_AVX_PLAIN(w) \
   do { \
      unsigned i_; \
      unsigned phase_      = resamp->time >> resamp->subphase_bits; \
      const float *ph_     = resamp->phase_table + phase_ * taps; \
      __m256 a0_           = _mm256_setzero_ps(); \
      __m256 a1_           = _mm256_setzero_ps(); \
      for (i_ = 0; i_ < taps; i_ += 8) \
      { \
         __m256 c_ = _mm256_load_ps(ph_ + i_); \
         SINC_IL_AVX_STEP(a0_, a1_, w, i_, c_); \
      } \
      a0_ = _mm256_add_ps(a0_, a1_); \
      SINC_IL_AVX_STORE(output, a0_); \
   } while (0)

SINC_TARGET_AVX
static void resampler_sinc_process_avx_il_kaiser(void *re_, struct resampler_data *data)
{
   SINC_IL_RUN(resamp, data, SINC_IL_AVX_KAISER);
   SINC_ZEROUPPER();
}

SINC_TARGET_AVX
static void resampler_sinc_process_avx_il(void *re_, struct resampler_data *data)
{
   SINC_IL_RUN(resamp, data, SINC_IL_AVX_PLAIN);
   SINC_ZEROUPPER();
}
#if defined(_MSC_VER) && !defined(__clang__)
#pragma warning(pop)
#endif
#endif

#ifdef SINC_HAVE_AVX512
/* Sixteen taps a step with fused multiply-add, through the same unpack
 * trick on 16-float table blocks. taps is a multiple of 8, so a block of
 * 8 may be left; that block is kept in plain order and doubled with one
 * permute, its loads masked to the 8 taps that exist. */
#define SINC_IL_512_STEP(acc0, acc1, w, i, c) \
   do { \
      acc0 = _mm512_fmadd_ps(_mm512_loadu_ps((w) + 2 * (i)), \
            _mm512_unpacklo_ps(c, c), acc0); \
      acc1 = _mm512_fmadd_ps(_mm512_loadu_ps((w) + 2 * (i) + 16), \
            _mm512_unpackhi_ps(c, c), acc1); \
   } while (0)

#define SINC_IL_512_STORE(out, acc) \
   do { \
      __m256 y_ = _mm256_add_ps(_mm512_castps512_ps256(acc), \
            _mm256_castpd_ps(_mm512_extractf64x4_pd( \
                  _mm512_castps_pd(acc), 1))); \
      __m128 x_ = _mm_add_ps(_mm256_castps256_ps128(y_), \
            _mm256_extractf128_ps(y_, 1)); \
      x_        = _mm_add_ps(x_, _mm_movehl_ps(x_, x_)); \
      _mm_store_ss((out), x_); \
      _mm_store_ss((out) + 1, _mm_shuffle_ps(x_, x_, 1)); \
   } while (0)

#define SINC_IL_512_KAISER(w) \
   do { \
      unsigned i_; \
      unsigned phase_      = resamp->time >> resamp->subphase_bits; \
      const float *ph_     = resamp->phase_table + phase_ * taps * 2; \
      const float *dt_     = ph_ + taps; \
      __m512 d_            = _mm512_set1_ps((float) \
            (resamp->time & resamp->subphase_mask) * resamp->subphase_mod); \
      __m512 a0_           = _mm512_setzero_ps(); \
      __m512 a1_           = _mm512_setzero_ps(); \
      for (i_ = 0; i_ < full; i_ += 16) \
      { \
         __m512 c_ = _mm512_fmadd_ps(_mm512_loadu_ps(dt_ + i_), d_, \
               _mm512_loadu_ps(ph_ + i_)); \
         SINC_IL_512_STEP(a0_, a1_, w, i_, c_); \
      } \
      if (full != taps) \
      { \
         __m512 c_ = _mm512_permutexvar_ps(dup8, _mm512_fmadd_ps( \
                  _mm512_maskz_loadu_ps(0x00FF, dt_ + i_), d_, \
                  _mm512_maskz_loadu_ps(0x00FF, ph_ + i_))); \
         a1_ = _mm512_fmadd_ps(_mm512_loadu_ps((w) + 2 * i_), c_, a1_); \
      } \
      a0_ = _mm512_add_ps(a0_, a1_); \
      SINC_IL_512_STORE(output, a0_); \
   } while (0)

#define SINC_IL_512_PLAIN(w) \
   do { \
      unsigned i_; \
      unsigned phase_      = resamp->time >> resamp->subphase_bits; \
      const float *ph_     = resamp->phase_table + phase_ * taps; \
      __m512 a0_           = _mm512_setzero_ps(); \
      __m512 a1_           = _mm512_setzero_ps(); \
      for (i_ = 0; i_ < full; i_ += 16) \
      { \
         __m512 c_ = _mm512_loadu_ps(ph_ + i_); \
         SINC_IL_512_STEP(a0_, a1_, w, i_, c_); \
      } \
      if (full != taps) \
      { \
         __m512 c_ = _mm512_permutexvar_ps(dup8, \
               _mm512_maskz_loadu_ps(0x00FF, ph_ + i_)); \
         a1_ = _mm512_fmadd_ps(_mm512_loadu_ps((w) + 2 * i_), c_, a1_); \
      } \
      a0_ = _mm512_add_ps(a0_, a1_); \
      SINC_IL_512_STORE(output, a0_); \
   } while (0)

/* Lane k of the tail takes coefficient k / 2. */
#define SINC_IL_512_DUP8 \
   _mm512_set_epi32(7, 7, 6, 6, 5, 5, 4, 4, 3, 3, 2, 2, 1, 1, 0, 0)

SINC_TARGET_AVX512
static void resampler_sinc_process_avx512_il_kaiser(void *re_, struct resampler_data *data)
{
   const __m512i dup8 = SINC_IL_512_DUP8;
   unsigned full      = ((rarch_sinc_resampler_t*)re_)->taps & ~15u;
   SINC_IL_RUN(resamp, data, SINC_IL_512_KAISER);
   SINC_ZEROUPPER();
}

SINC_TARGET_AVX512
static void resampler_sinc_process_avx512_il(void *re_, struct resampler_data *data)
{
   const __m512i dup8 = SINC_IL_512_DUP8;
   unsigned full      = ((rarch_sinc_resampler_t*)re_)->taps & ~15u;
   SINC_IL_RUN(resamp, data, SINC_IL_512_PLAIN);
   SINC_ZEROUPPER();
}
#endif

#if defined(__SSE__)
/* Four taps a step; the table needs no rearranging at this width, only
 * reversing. */
#define SINC_IL_SSE_STEP(acc0, acc1, w, i, c) \
   do { \
      acc0 = _mm_add_ps(acc0, _mm_mul_ps(_mm_loadu_ps((w) + 2 * (i)), \
               _mm_unpacklo_ps(c, c))); \
      acc1 = _mm_add_ps(acc1, _mm_mul_ps(_mm_loadu_ps((w) + 2 * (i) + 4), \
               _mm_unpackhi_ps(c, c))); \
   } while (0)

#define SINC_IL_SSE_STORE(out, acc) \
   do { \
      __m128 x_ = _mm_add_ps(acc, _mm_movehl_ps(acc, acc)); \
      _mm_store_ss((out), x_); \
      _mm_store_ss((out) + 1, _mm_shuffle_ps(x_, x_, 1)); \
   } while (0)

#define SINC_IL_SSE_KAISER(w) \
   do { \
      unsigned i_; \
      unsigned phase_      = resamp->time >> resamp->subphase_bits; \
      const float *ph_     = resamp->phase_table + phase_ * taps * 2; \
      const float *dt_     = ph_ + taps; \
      __m128 d_            = _mm_set1_ps((float) \
            (resamp->time & resamp->subphase_mask) * resamp->subphase_mod); \
      __m128 a0_           = _mm_setzero_ps(); \
      __m128 a1_           = _mm_setzero_ps(); \
      for (i_ = 0; i_ < taps; i_ += 4) \
      { \
         __m128 c_ = _mm_add_ps(_mm_load_ps(ph_ + i_), \
               _mm_mul_ps(_mm_load_ps(dt_ + i_), d_)); \
         SINC_IL_SSE_STEP(a0_, a1_, w, i_, c_); \
      } \
      a0_ = _mm_add_ps(a0_, a1_); \
      SINC_IL_SSE_STORE(output, a0_); \
   } while (0)

#define SINC_IL_SSE_PLAIN(w) \
   do { \
      unsigned i_; \
      unsigned phase_      = resamp->time >> resamp->subphase_bits; \
      const float *ph_     = resamp->phase_table + phase_ * taps; \
      __m128 a0_           = _mm_setzero_ps(); \
      __m128 a1_           = _mm_setzero_ps(); \
      for (i_ = 0; i_ < taps; i_ += 4) \
      { \
         __m128 c_ = _mm_load_ps(ph_ + i_); \
         SINC_IL_SSE_STEP(a0_, a1_, w, i_, c_); \
      } \
      a0_ = _mm_add_ps(a0_, a1_); \
      SINC_IL_SSE_STORE(output, a0_); \
   } while (0)

static void resampler_sinc_process_sse_il_kaiser(void *re_, struct resampler_data *data)
{
   SINC_IL_RUN(resamp, data, SINC_IL_SSE_KAISER);
}

static void resampler_sinc_process_sse_il(void *re_, struct resampler_data *data)
{
   SINC_IL_RUN(resamp, data, SINC_IL_SSE_PLAIN);
}
#endif

static void resampler_sinc_process_c_kaiser(void *re_, struct resampler_data *data)
{
   rarch_sinc_resampler_t *resamp = (rarch_sinc_resampler_t*)re_;
   unsigned phases                = 1 << (resamp->phase_bits + resamp->subphase_bits);
   uint32_t ratio                 = phases / data->ratio;
   const float *input             = data->data_in;
   float *output                  = data->data_out;
   size_t frames                  = data->input_frames;
   size_t out_frames              = 0;
   unsigned taps                  = resamp->taps;
   unsigned taps2                 = taps * 2;

   while (frames)
   {
      SINC_PUSH_INPUT_SAMPLES(resamp, input, taps, phases, frames);

      {
         const float *buffer_l = resamp->buffer_l + resamp->ptr;
         const float *buffer_r = resamp->buffer_r + resamp->ptr;
         while (resamp->time < phases)
         {
            /* C89: all declarations at top of block */
            int i;
            float sum_l        = 0.0f;
            float sum_r        = 0.0f;
            unsigned phase     = resamp->time >> resamp->subphase_bits;
            float *phase_table = resamp->phase_table + phase * taps2;
            float *delta_table = phase_table + taps;
            float delta        = (float)
               (resamp->time & resamp->subphase_mask) * resamp->subphase_mod;

            /* Manual 4x unroll for scalar path.
             * Taps is guaranteed to be a multiple of 4 
               (see SIMD alignment in init). */
            int taps_aligned   = (int)taps & ~3;
            for (i = 0; i < taps_aligned; i += 4)
            {
               float s0 = phase_table[i]     + delta_table[i]     * delta;
               float s1 = phase_table[i + 1] + delta_table[i + 1] * delta;
               float s2 = phase_table[i + 2] + delta_table[i + 2] * delta;
               float s3 = phase_table[i + 3] + delta_table[i + 3] * delta;

               sum_l += buffer_l[i]     * s0 + buffer_l[i + 1] * s1
                      + buffer_l[i + 2] * s2 + buffer_l[i + 3] * s3;
               sum_r += buffer_r[i]     * s0 + buffer_r[i + 1] * s1
                      + buffer_r[i + 2] * s2 + buffer_r[i + 3] * s3;
            }
            /* Handle any remaining taps (safety net). */
            for (; i < (int)taps; i++)
            {
               float sinc_val  = phase_table[i] + delta_table[i] * delta;
               sum_l          += buffer_l[i] * sinc_val;
               sum_r          += buffer_r[i] * sinc_val;
            }

            output[0]          = sum_l;
            output[1]          = sum_r;

            output            += 2;
            out_frames++;
            resamp->time      += ratio;
         }
      }
   }

   data->output_frames = out_frames;
}

static void resampler_sinc_process_c(void *re_, struct resampler_data *data)
{
   rarch_sinc_resampler_t *resamp = (rarch_sinc_resampler_t*)re_;
   unsigned phases                = 1 << (resamp->phase_bits + resamp->subphase_bits);
   uint32_t ratio                 = phases / data->ratio;
   const float *input             = data->data_in;
   float *output                  = data->data_out;
   size_t frames                  = data->input_frames;
   size_t out_frames              = 0;
   unsigned taps                  = resamp->taps;

   while (frames)
   {
      SINC_PUSH_INPUT_SAMPLES(resamp, input, taps, phases, frames);

      {
         const float *buffer_l    = resamp->buffer_l + resamp->ptr;
         const float *buffer_r    = resamp->buffer_r + resamp->ptr;
         while (resamp->time < phases)
         {
            /* C89: all declarations at top of block */
            int i;
            float sum_l        = 0.0f;
            float sum_r        = 0.0f;
            unsigned phase     = resamp->time >> resamp->subphase_bits;
            float *phase_table = resamp->phase_table + phase * taps;
            /* Manual 4x unroll for scalar path. */
            int taps_aligned   = (int)taps & ~3;
            for (i = 0; i < taps_aligned; i += 4)
            {
               float s0 = phase_table[i];
               float s1 = phase_table[i + 1];
               float s2 = phase_table[i + 2];
               float s3 = phase_table[i + 3];

               sum_l += buffer_l[i]     * s0 + buffer_l[i + 1] * s1
                      + buffer_l[i + 2] * s2 + buffer_l[i + 3] * s3;
               sum_r += buffer_r[i]     * s0 + buffer_r[i + 1] * s1
                      + buffer_r[i + 2] * s2 + buffer_r[i + 3] * s3;
            }
            /* Handle any remaining taps. */
            for (; i < (int)taps; i++)
            {
               float sinc_val     = phase_table[i];
               sum_l             += buffer_l[i] * sinc_val;
               sum_r             += buffer_r[i] * sinc_val;
            }

            output[0]             = sum_l;
            output[1]             = sum_r;

            output               += 2;
            out_frames++;
            resamp->time         += ratio;
         }
      }
   }

   data->output_frames = out_frames;
}

#if defined(SINC_MONO_SCALAR) || defined(SINC_MONO_SSE) || defined(SINC_MONO_NEON)
/* A full capture queue drops the remaining output. Keep only the final
 * history window and advance the same integer clock as the sample loop. */
static size_t sinc_mono_discard(rarch_sinc_resampler_t *re,
      const float **input, size_t *frames, unsigned phases, uint32_t step)
{
   size_t n = *frames;
   size_t taps = re->taps;
   uint32_t time = re->time;
   float *history = re->buffer_l;

   if (n >= taps)
      memcpy(history, *input + (n - taps), taps * sizeof(float));
   else if (n)
   {
      memmove(history, history + n, (taps - n) * sizeof(float));
      memcpy(history + (taps - n), *input, n * sizeof(float));
   }

   re->time = sinc_mono_discard_time(time, n, phases, step);
   *input = NULL;
   *frames = 0;
   return 0;
}
#endif

#ifdef SINC_MONO_SCALAR
/* Keep this with the scalar stereo kernels so both use the same local
 * compiler options. Rows and input are chronological. Walk both back
 * in four-tap groups to reproduce the newest-first stereo sum. */
static size_t sinc_mono_scalar(rarch_sinc_resampler_t *re,
      const float **input, size_t *frames, double ratio,
      int16_t *dst, size_t capacity, bool kaiser)
{
   const float *in = *input;
   unsigned phases = 1u << (re->phase_bits + re->subphase_bits);
   unsigned taps = re->taps;
   unsigned stride = kaiser ? taps * 2 : taps;
   uint32_t time = re->time, step;
   size_t n = *frames, out = 0;
   size_t used = 0;
   float *history = re->buffer_l;

   if (!sinc_resampler_ratio_valid(ratio, re->phase_bits, re->subphase_bits))
   {
      *input = NULL;
      *frames = 0;
      return 0;
   }
   step = phases / ratio;
   if (!dst)
      return sinc_mono_discard(re, input, frames, phases, step);
   memcpy(history + taps, in, (n < taps ? n : taps) * sizeof(float));
   while (n || time < phases)
   {
      while (n && time >= phases)
      {
         used++;
         n--;
         time -= phases;
      }
      while (time < phases)
      {
         {
            const float *w = used < taps ? history + used : in + (used - taps);
            const float *row = re->phase_table + (time >> re->subphase_bits) * stride;
            const float *dt = row + taps;
            float fraction = (time & re->subphase_mask) * re->subphase_mod;
            float sum = 0.0f;
            int i;
            int aligned = (int)taps & ~3;
            if (out == capacity)
               goto done;
            if (kaiser)
            {
               for (i = aligned - 4; i >= 0; i -= 4)
               {
                  float c0 = row[i]     + dt[i]     * fraction;
                  float c1 = row[i + 1] + dt[i + 1] * fraction;
                  float c2 = row[i + 2] + dt[i + 2] * fraction;
                  float c3 = row[i + 3] + dt[i + 3] * fraction;
                  sum += w[i + 3] * c3 + w[i + 2] * c2
                       + w[i + 1] * c1 + w[i]     * c0;
               }
            }
            else
               for (i = aligned - 4; i >= 0; i -= 4)
                  sum += w[i + 3] * row[i + 3] + w[i + 2] * row[i + 2]
                       + w[i + 1] * row[i + 1] + w[i]     * row[i];
            dst[out++] = (int16_t)audio_float_to_s16_sat(sum);
         }
         time += step;
      }
   }
done:
   if (used >= taps)
      memcpy(history, in + (used - taps), taps * sizeof(float));
   else if (used)
      memmove(history, history + used, taps * sizeof(float));
   re->time = time;
   *input = time < phases ? in + used : NULL;
   *frames = n;
   return out;
}
#endif

static void resampler_sinc_free(void *data)
{
   rarch_sinc_resampler_t *resamp = (rarch_sinc_resampler_t*)data;
   if (resamp)
   {
      memalign_free(resamp->main_buffer);
      free(resamp->dec);
      if (     resamp->tables
            && retro_atomic_fetch_sub_int(&resamp->tables->refs, 1) == 1)
         memalign_free(resamp->tables);
   }
   free(resamp);
}

static size_t sinc_state_elems(unsigned taps, unsigned dec_taps)
{
   return 8 * taps + 4 * dec_taps * SINC_DEC_STAGES
      + 2 * SINC_DEC_FADE_FRAMES + 2 * SINC_DEC_HALF;
}

/* Lays this instance's state out over main_buffer: the kernel's rings,
 * each stage's, the shadow's, then the blocks. */
static void sinc_bind_state(rarch_sinc_resampler_t *re)
{
   unsigned s;
   unsigned dec_taps = re->dec[0].taps;
   float *at         = re->main_buffer + 4 * re->taps;
   re->buffer_l      = re->main_buffer;
   re->buffer_r      = re->buffer_l + 2 * re->taps;
   for (s = 0; s < SINC_DEC_STAGES; s++)
   {
      re->dec[s].buffer_l = at;
      re->dec[s].buffer_r = at + 2 * dec_taps;
      at                 += 4 * dec_taps;
   }
   re->dec[SINC_DEC_STAGES]          = *re;
   re->dec[SINC_DEC_STAGES].dec      = NULL;
   re->dec[SINC_DEC_STAGES].buffer_l = at;
   re->dec[SINC_DEC_STAGES].buffer_r = at + 2 * re->taps;
   re->fade_block                    = at + 4 * re->taps;
   re->dec_block                     = re->fade_block
      + 2 * SINC_DEC_FADE_FRAMES;
}

/* Fixed-rate mono only needs the previous taps and a prefix of the
 * current input. No right channel, decimation stages or crossfade. */
static bool sinc_alloc_stream(rarch_sinc_resampler_t *re, unsigned dec_taps)
{
   size_t elems = re->mono_table ? 2 * re->taps
      : sinc_state_elems(re->taps, dec_taps);
   re->main_buffer = (float*)memalign_alloc(128, sizeof(float) * elems);
   re->dec = NULL;
   if (!re->main_buffer)
      return false;
   memset(re->main_buffer, 0, sizeof(float) * elems);
   if (re->mono_table)
   {
      re->buffer_l = re->main_buffer;
      return true;
   }
   re->dec = (rarch_sinc_resampler_t*)calloc(SINC_DEC_STAGES + 1, sizeof(*re->dec));
   return re->dec != NULL;
}

/* A fresh stream over another instance's tables. */
static void *resampler_sinc_sibling(void *data)
{
   unsigned s;
   rarch_sinc_resampler_t *src = (rarch_sinc_resampler_t*)data;
   rarch_sinc_resampler_t *re;
   if (!src || !(re = (rarch_sinc_resampler_t*)calloc(1, sizeof(*re))))
      return NULL;
   *re = *src;
   if (!sinc_alloc_stream(re, src->dec ? src->dec[0].taps : 0))
   {
      memalign_free(re->main_buffer);
      free(re);
      return NULL;
   }
   for (s = 0; re->dec && s < SINC_DEC_STAGES; s++)
   {
      re->dec[s]      = src->dec[s];
      re->dec[s].ptr  = 0;
      re->dec[s].time = 0;
   }
   re->ptr        = 0;
   re->time       = 0;
   re->dec_stages = 0;
   re->fade_left  = 0;
   if (re->dec)
      sinc_bind_state(re);
   retro_atomic_inc_int(&re->tables->refs);
   return re;
}

/* The rings, the ring pointer and the phase; the table stands. */
static void resampler_sinc_reset(void *data)
{
   rarch_sinc_resampler_t *resamp = (rarch_sinc_resampler_t*)data;
   if (!resamp)
      return;
   memset(resamp->buffer_l, 0, sizeof(float) * 2 * resamp->taps);
   if (resamp->buffer_r)
      memset(resamp->buffer_r, 0, sizeof(float) * 2 * resamp->taps);
   resamp->ptr        = 0;
   resamp->time       = 0;
   resamp->dec_stages = 0;
   resamp->fade_left  = 0;
}

/* The stream state: main_buffer whole (every ring, the shadow's, the
 * blocks), then the clocks and counters of the instance, each stage
 * and the shadow. The tables are configuration and stay. */
#define SINC_STATE_WORDS (6 + 2 * (SINC_DEC_STAGES + 1))

static size_t resampler_sinc_state(void *data, void *buf, size_t len,
      int write)
{
   rarch_sinc_resampler_t *re = (rarch_sinc_resampler_t*)data;
   uint32_t w[SINC_STATE_WORDS];
   size_t ring, size;
   unsigned s;
   if (!re)
      return 0;
   if (re->mono_table)
   {
      /* The second half is scratch rebuilt from each input span. */
      ring = sizeof(float) * re->taps;
      size = ring + sizeof(re->time);
      if (!buf)
         return size;
      if (len != size)
         return 0;
      if (write)
      {
         memcpy(re->buffer_l, buf, ring);
         memcpy(&re->time, (const unsigned char*)buf + ring, sizeof(re->time));
      }
      else
      {
         memcpy(buf, re->buffer_l, ring);
         memcpy((unsigned char*)buf + ring, &re->time, sizeof(re->time));
      }
      return size;
   }
   ring = sizeof(float) * sinc_state_elems(re->taps, re->dec[0].taps);
   size = ring + sizeof(w);
   if (!buf)
      return size;
   if (len != size)
      return 0;
   if (write)
   {
      memcpy(re->main_buffer, buf, ring);
      memcpy(w, (const unsigned char*)buf + ring, sizeof(w));
      re->ptr         = w[0];
      re->time        = w[1];
      re->dec_stages  = w[2];
      re->fade_left   = w[3];
      re->fade_stages = w[4];
      re->fade_len    = w[5];
      for (s = 0; s <= SINC_DEC_STAGES; s++)
      {
         re->dec[s].ptr  = w[6 + 2 * s];
         re->dec[s].time = w[7 + 2 * s];
      }
      return size;
   }
   w[0] = re->ptr;
   w[1] = re->time;
   w[2] = re->dec_stages;
   w[3] = re->fade_left;
   w[4] = re->fade_stages;
   w[5] = re->fade_len;
   for (s = 0; s <= SINC_DEC_STAGES; s++)
   {
      w[6 + 2 * s] = re->dec[s].ptr;
      w[7 + 2 * s] = re->dec[s].time;
   }
   memcpy(buf, re->main_buffer, ring);
   memcpy((unsigned char*)buf + ring, w, sizeof(w));
   return size;
}

/* Clean rings, and a clock that takes input before it emits: a joining
 * path then produces no output ahead of the frames it was given. */
static void sinc_dec_restart(rarch_sinc_resampler_t *stage)
{
   memset(stage->buffer_l, 0, sizeof(float) * 4 * stage->taps);
   stage->ptr  = 0;
   stage->time = 1u << (stage->phase_bits + stage->subphase_bits);
}

/* Runs stages [first, last) from in; returns where the output is. */
static const float *sinc_dec_chain(rarch_sinc_resampler_t *re,
      unsigned first, unsigned last, const float *in, size_t *frames)
{
   struct resampler_data chunk;
   float *out   = (in == re->dec_block) ? re->dec_block + SINC_DEC_HALF
                                        : re->dec_block;
   chunk.ratio  = 0.5;
   for (; first < last; first++)
   {
      chunk.data_in       = in;
      chunk.input_frames  = *frames;
      chunk.data_out      = out;
      chunk.output_frames = 0;
      re->dec[first].process(&re->dec[first], &chunk);
      *frames             = chunk.output_frames;
      in                  = out;
      out                 = (out == re->dec_block)
         ? re->dec_block + SINC_DEC_HALF : re->dec_block;
   }
   return in;
}

static size_t sinc_dec_kernel(rarch_sinc_resampler_t *kernel,
      const float *in, size_t frames, float *out, double ratio)
{
   struct resampler_data chunk;
   chunk.data_in       = in;
   chunk.input_frames  = frames;
   chunk.data_out      = out;
   chunk.output_frames = 0;
   chunk.ratio         = ratio;
   kernel->process(kernel, &chunk);
   return chunk.output_frames;
}

/* The kernel's rings move to the shadow, which carries on with the old
 * stages; the kernel and any stage joining start clean. */
static void sinc_dec_switch(rarch_sinc_resampler_t *re, unsigned stages,
      double ratio)
{
   unsigned s;
   double warm                    = re->taps * ratio * (double)(1u << stages);
   rarch_sinc_resampler_t *shadow = &re->dec[SINC_DEC_STAGES];
   memcpy(shadow->buffer_l, re->buffer_l, sizeof(float) * 4 * re->taps);
   shadow->ptr  = re->ptr;
   shadow->time = re->time;
   sinc_dec_restart(re);
   for (s = re->dec_stages; s < stages; s++)
   {
      sinc_dec_restart(&re->dec[s]);
      warm += re->dec[s].taps * ratio * (double)(1u << s);
   }
   if (warm > 8192.0)
      warm = 8192.0;
   /* The paths' delays differ, so a fade shorter than a few
    * milliseconds would splice rather than blend. */
   re->fade_len    = (warm < 256.0) ? 256 : (unsigned)warm + 1;
   re->fade_left   = (unsigned)warm + 1 + re->fade_len;
   re->fade_stages = re->dec_stages;
   re->dec_stages  = stages;
}

static void sinc_dec_blend(rarch_sinc_resampler_t *re, float *out,
      size_t frames, const float *old, size_t old_frames)
{
   size_t i;
   if (!old_frames)
      return;
   for (i = 0; i < frames && re->fade_left; i++, re->fade_left--)
   {
      size_t o = (i < old_frames) ? i : old_frames - 1;
      float w  = (re->fade_left > re->fade_len) ? 0.0f
         : 1.0f - (float)re->fade_left / (float)re->fade_len;
      out[2 * i]     = old[2 * o]     + (out[2 * i]     - old[2 * o])     * w;
      out[2 * i + 1] = old[2 * o + 1] + (out[2 * i + 1] - old[2 * o + 1]) * w;
   }
}

static void resampler_sinc_process_decimated(rarch_sinc_resampler_t *re,
      struct resampler_data *data)
{
   const float *input = data->data_in;
   float *output      = data->data_out;
   size_t frames      = data->input_frames;
   size_t produced    = 0;
   size_t step        = SINC_DEC_BLOCK;
   double ratio       = data->ratio;

   if (!re->fade_left)
   {
      unsigned stages = re->dec_stages;
      while (     stages < SINC_DEC_STAGES
            && ratio * (double)(1u << stages)
               < re->design_ratio
               * (stages ? SINC_DEC_ENGAGE : SINC_DEC_ENGAGE_FIRST))
         stages++;
      while (stages && ratio * (double)(1u << (stages - 1))
            >= re->design_ratio
            * ((stages == 1) ? SINC_DEC_RELEASE_LAST : SINC_DEC_RELEASE))
         stages--;
      if (stages != re->dec_stages)
         sinc_dec_switch(re, stages, ratio);
   }
   /* The old path's output must fit the fade block. */
   if (re->fade_left)
      while (step > 1 && step * ratio + 4.0 > SINC_DEC_FADE_FRAMES)
         step >>= 1;

   while (frames)
   {
      size_t n        = (frames < step) ? frames : step;
      size_t got;
      unsigned now_k  = re->dec_stages;
      float *out      = output + 2 * produced;
      input          += 2 * n;
      frames         -= n;
      if (!re->fade_left)
      {
         const float *p = sinc_dec_chain(re, 0, now_k, input - 2 * n, &n);
         got = sinc_dec_kernel(re, p, n, out, ratio * (double)(1u << now_k));
      }
      else
      {
         rarch_sinc_resampler_t *shadow = &re->dec[SINC_DEC_STAGES];
         unsigned old_k  = re->fade_stages;
         unsigned common = (now_k < old_k) ? now_k : old_k;
         const float *p  = sinc_dec_chain(re, 0, common, input - 2 * n, &n);
         size_t old;
         /* The path without stages of its own reads p before the other
          * path's stages reuse its block. */
         if (now_k == common)
         {
            got = sinc_dec_kernel(re, p, n, out,
                  ratio * (double)(1u << now_k));
            p   = sinc_dec_chain(re, common, old_k, p, &n);
            old = sinc_dec_kernel(shadow, p, n, re->fade_block,
                  ratio * (double)(1u << old_k));
         }
         else
         {
            old = sinc_dec_kernel(shadow, p, n, re->fade_block,
                  ratio * (double)(1u << old_k));
            p   = sinc_dec_chain(re, common, now_k, p, &n);
            got = sinc_dec_kernel(re, p, n, out,
                  ratio * (double)(1u << now_k));
         }
         sinc_dec_blend(re, out, got, re->fade_block, old);
      }
      produced += got;
   }
   data->output_frames = produced;
}

static void sinc_init_table_kaiser(rarch_sinc_resampler_t *resamp,
      double cutoff,
      float *phase_table, int phases, int taps, int calculate_delta)
{
   int i, j;
   /* Kaiser window function - need to normalize w(0) to 1.0f */
   double kaiser_beta = (double)resamp->kaiser_beta;
   double window_mod  = besseli0(kaiser_beta);
   int stride         = calculate_delta ? 2 : 1;
   double sidelobes   = taps / 2.0;

   for (i = 0; i < phases; i++)
   {
      for (j = 0; j < taps; j++)
      {
         double sinc_phase;
         double arg;
         float val;
         int               n = j * phases + i;
         double window_phase = (double)n / (phases * taps); /* [0, 1). */
         window_phase        = 2.0 * window_phase - 1.0;    /* [-1, 1) */
         sinc_phase          = sidelobes * window_phase;

         /* clamp argument to sqrt to avoid NaN from
          * floating-point precision loss at boundaries where
          * 1 - window_phase^2 can go slightly negative.
          * Also use double-precision sqrt() instead of sqrtf()
          * for better accuracy during table generation. */
         arg                 = 1.0 - window_phase * window_phase;
         if (arg < 0.0)
            arg = 0.0;

         val                 = (float)(cutoff * sinc(M_PI * sinc_phase * cutoff) *
              besseli0(kaiser_beta * sqrt(arg))
            / window_mod);
         phase_table[i * stride * taps + j] = val;
      }
   }

   if (calculate_delta)
   {
      int phase;
      int p;
      for (p = 0; p < phases - 1; p++)
      {
         for (j = 0; j < taps; j++)
         {
            float delta = phase_table[(p + 1) * stride * taps + j] -
               phase_table[p * stride * taps + j];
            phase_table[(p * stride + 1) * taps + j] = delta;
         }
      }

      phase = phases - 1;
      for (j = 0; j < taps; j++)
      {
         double sinc_phase;
         double arg;
         float val, delta;
         int n               = j * phases + (phase + 1);
         double window_phase = (double)n / (phases * taps); /* (0, 1]. */
         window_phase        = 2.0 * window_phase - 1.0;    /* (-1, 1] */
         sinc_phase          = sidelobes * window_phase;

         /* Same clamp + double-precision sqrt as above. */
         arg                 = 1.0 - window_phase * window_phase;
         if (arg < 0.0)
            arg = 0.0;

         val                 = (float)(cutoff * sinc(M_PI * sinc_phase * cutoff) *
              besseli0(kaiser_beta * sqrt(arg)) / window_mod);
         delta = (val - phase_table[phase * stride * taps + j]);
         phase_table[(phase * stride + 1) * taps + j] = delta;
      }
   }
}

static void sinc_init_table_lanczos(
      rarch_sinc_resampler_t *resamp, double cutoff,
      float *phase_table, int phases, int taps, int calculate_delta)
{
   int i, j;
   /* Lanczos window function - need to normalize w(0) to 1.0f */
   double window_mod = 1.0;
   int stride        = calculate_delta ? 2 : 1;
   double sidelobes  = taps / 2.0;

   for (i = 0; i < phases; i++)
   {
      for (j = 0; j < taps; j++)
      {
         double sinc_phase;
         float val;
         int               n = j * phases + i;
         double window_phase = (double)n / (phases * taps); /* [0, 1). */
         window_phase        = 2.0 * window_phase - 1.0; /* [-1, 1) */
         sinc_phase          = sidelobes * window_phase;
         val                 = (float)(cutoff * sinc(M_PI * sinc_phase * cutoff) *
            sinc(M_PI * window_phase) / window_mod);
         phase_table[i * stride * taps + j] = val;
      }
   }

   if (calculate_delta)
   {
      int p;
      int phase;

      for (p = 0; p < phases - 1; p++)
      {
         for (j = 0; j < taps; j++)
         {
            float delta = phase_table[(p + 1) * stride * taps + j] -
               phase_table[p * stride * taps + j];
            phase_table[(p * stride + 1) * taps + j] = delta;
         }
      }

      phase = phases - 1;
      for (j = 0; j < taps; j++)
      {
         double sinc_phase;
         float val, delta;
         int n               = j * phases + (phase + 1);
         double window_phase = (double)n / (phases * taps); /* (0, 1]. */
         window_phase        = 2.0 * window_phase - 1.0; /* (-1, 1] */
         sinc_phase          = sidelobes * window_phase;

         val                 = (float)(cutoff * sinc(M_PI * sinc_phase * cutoff) *
            sinc(M_PI * window_phase) / window_mod);
         delta = (val - phase_table[phase * stride * taps + j]);
         phase_table[(phase * stride + 1) * taps + j] = delta;
      }
   }
}

/* Widest kernel both compiled in and allowed by the mask; on x86, the
 * direct-read form of it up to that tier's crossover tap count. */
static sinc_process_t sinc_select_process(int kaiser,
      resampler_simd_mask_t mask, unsigned enable_avx, unsigned taps)
{
   sinc_process_t process = kaiser
      ? resampler_sinc_process_c_kaiser : resampler_sinc_process_c;
#if defined(__SSE__)
   if (mask & RESAMPLER_SIMD_SSE)
   {
      if (taps <= SINC_IL_TAPS_SSE)
         process = kaiser
            ? resampler_sinc_process_sse_il_kaiser
            : resampler_sinc_process_sse_il;
      else
         process = kaiser
            ? resampler_sinc_process_sse_kaiser : resampler_sinc_process_sse;
   }
#endif
#ifdef SINC_HAVE_AVX
   if ((mask & RESAMPLER_SIMD_AVX) && enable_avx)
   {
      if (taps <= SINC_IL_TAPS_AVX)
         process = kaiser
            ? resampler_sinc_process_avx_il_kaiser
            : resampler_sinc_process_avx_il;
      else
         process = kaiser
            ? resampler_sinc_process_avx_kaiser : resampler_sinc_process_avx;
   }
#endif
#ifdef SINC_HAVE_AVX512
   if ((mask & RESAMPLER_SIMD_AVX512) && enable_avx)
   {
      if (taps <= SINC_IL_TAPS_AVX512)
         process = kaiser
            ? resampler_sinc_process_avx512_il_kaiser
            : resampler_sinc_process_avx512_il;
      else
         process = kaiser
            ? resampler_sinc_process_avx512_kaiser
            : resampler_sinc_process_avx512;
   }
#endif
   (void)enable_avx;
   (void)taps;
#if (defined(AUDIO_HAVE_NEON) || defined(HAVE_NEON))
   if (mask & RESAMPLER_SIMD_NEON)
      process = kaiser
         ? resampler_sinc_process_neon_kaiser : resampler_sinc_process_neon;
#endif
   return process;
}

/* Table block width the kernel reads with, or 0 for the kernels that
 * keep the planar rings (C, NEON) and take the table as built. */
static unsigned sinc_il_width(sinc_process_t process)
{
#if defined(__SSE__)
   if (     process == resampler_sinc_process_sse_il
         || process == resampler_sinc_process_sse_il_kaiser)
      return 4;
#endif
#ifdef SINC_HAVE_AVX
   if (     process == resampler_sinc_process_avx_il
         || process == resampler_sinc_process_avx_il_kaiser)
      return 8;
#endif
#ifdef SINC_HAVE_AVX512
   if (     process == resampler_sinc_process_avx512_il
         || process == resampler_sinc_process_avx512_il_kaiser)
      return 16;
#endif
   (void)process;
   return 0;
}

/* Rearranges 'rows' rows of 'taps' coefficients for an interleaved kernel
 * of the given width: each row reversed, so the first coefficient meets
 * the oldest frame of the window, then each block of 'width' so that an
 * unpacklo/unpackhi of the block with itself gives the first and second
 * halves of its coefficients doubled up (c0 c0 c1 c1 ...) lane by lane.
 * Within a block, 128-bit lane k holds c[2k], c[2k+1], c[w/2+2k],
 * c[w/2+2k+1]. A trailing block of 8 at width 16 stays in plain order;
 * the AVX-512 kernels double it with a permute. Kaiser coefficient and
 * delta rows go through alike, so the per-element interpolation still
 * pairs them. Returns false only when the scratch row cannot be had. */
static bool sinc_il_layout(float *table, unsigned rows, unsigned taps,
      unsigned width)
{
   unsigned r, m, b, k;
   float *rev;
   if (!width)
      return true;
   /* Mono capture and four-wide stereo need only the reversal. */
   if (width == 4)
   {
      for (r = 0; r < rows; r++)
      {
         float *row = table + (size_t)r * taps;
         for (m = 0; m < taps / 2; m++)
         {
            float tmp = row[m];
            row[m] = row[taps - 1 - m];
            row[taps - 1 - m] = tmp;
         }
      }
      return true;
   }
   if (!(rev = (float*)malloc(taps * sizeof(float))))
      return false;
   for (r = 0; r < rows; r++)
   {
      float *row = table + (size_t)r * taps;
      for (m = 0; m < taps; m++)
         rev[m] = row[taps - 1 - m];
      memcpy(row, rev, taps * sizeof(float));
      for (b = 0; b + width <= taps; b += width)
      {
         unsigned half = width / 2;
         for (k = 0; k < width / 4; k++)
         {
            row[b + 4 * k + 0] = rev[b + 2 * k];
            row[b + 4 * k + 1] = rev[b + 2 * k + 1];
            row[b + 4 * k + 2] = rev[b + half + 2 * k];
            row[b + 4 * k + 3] = rev[b + half + 2 * k + 1];
         }
      }
   }
   free(rev);
   return true;
}

static bool sinc_can_capture_mono(const rarch_sinc_resampler_t *re)
{
#ifdef SINC_MONO_SCALAR
   if (re->process == resampler_sinc_process_c_kaiser
         || re->process == resampler_sinc_process_c)
      return true;
#endif
#ifdef SINC_MONO_SSE
#ifdef SINC_HAVE_AVX
   if (re->process == resampler_sinc_process_avx_il_kaiser
         || re->process == resampler_sinc_process_avx_kaiser)
      return true;
#endif
#ifdef SINC_HAVE_AVX512
   if (re->process == resampler_sinc_process_avx512_il_kaiser
         || re->process == resampler_sinc_process_avx512_kaiser)
      return true;
#endif
   return re->process == resampler_sinc_process_sse_kaiser
         || re->process == resampler_sinc_process_sse
         || (re->taps == 8 && re->process == resampler_sinc_process_sse_il)
         || (re->taps == 16 && (re->process == resampler_sinc_process_sse_il
               || re->process == resampler_sinc_process_sse_il_kaiser));
#elif defined(SINC_MONO_NEON)
   return re->process == resampler_sinc_process_neon
         || re->process == resampler_sinc_process_neon_kaiser;
#else
   (void)re;
   return false;
#endif
}

static void *sinc_init_internal(double bandwidth_mod,
      enum resampler_quality quality, resampler_simd_mask_t mask,
      int hq_oversampling, bool capture)
{
   double cutoff                  = 0.0;
   double dec_cutoff              = 0.0;
   float dec_beta                 = 0.0f;
   unsigned dec_taps              = 0;
   unsigned s;
   size_t phase_elems             = 0;
   unsigned enable_avx            = 0;
   unsigned sidelobes             = 0;
   enum sinc_window window_type   = SINC_WINDOW_NONE;
   rarch_sinc_resampler_t *re     = (rarch_sinc_resampler_t*)
      calloc(1, sizeof(*re));

   if (!re)
      return NULL;

   switch (quality)
   {
      case RESAMPLER_QUALITY_LOWEST:
         cutoff            = 0.98;
         sidelobes         = 2;
         re->phase_bits    = 12;
         re->subphase_bits = 10;
         window_type       = SINC_WINDOW_LANCZOS;
         break;
      case RESAMPLER_QUALITY_LOWER:
         cutoff            = 0.98;
         sidelobes         = 4;
         re->phase_bits    = 12;
         re->subphase_bits = 10;
         window_type       = SINC_WINDOW_LANCZOS;
         break;
      case RESAMPLER_QUALITY_HIGHER:
         cutoff            = 0.90;
         sidelobes         = 32;
         re->phase_bits    = 10;
         re->subphase_bits = 14;
         window_type       = SINC_WINDOW_KAISER;
         re->kaiser_beta   = 10.5;
         enable_avx        = 1;
         break;
      case RESAMPLER_QUALITY_HIGHEST:
         cutoff            = 0.962;
         sidelobes         = 128;
         re->phase_bits    = 10;
         re->subphase_bits = 14;
         window_type       = SINC_WINDOW_KAISER;
         re->kaiser_beta   = 14.5;
         enable_avx        = 1;
         break;
      case RESAMPLER_QUALITY_NORMAL:
      case RESAMPLER_QUALITY_DONTCARE:
         cutoff            = 0.825;
         sidelobes         = 8;
         re->phase_bits    = 8;
         re->subphase_bits = 16;
         window_type       = SINC_WINDOW_KAISER;
         re->kaiser_beta   = 5.5;
         break;
   }

   if (hq_oversampling && bandwidth_mod >= 2.0)
   {
      cutoff            = SINC_HQ_CUTOFF;
      sidelobes         = SINC_HQ_SIDELOBES;
      re->phase_bits    = SINC_HQ_PHASE_BITS;
      re->subphase_bits = SINC_HQ_SUBPHASE_BITS;
      window_type       = SINC_WINDOW_KAISER;
      re->kaiser_beta   = SINC_HQ_KAISER_BETA;
      enable_avx        = 1;
   }

   if (!sinc_resampler_ratio_valid(bandwidth_mod,
            re->phase_bits, re->subphase_bits))
      goto error;

   re->subphase_mask = (1 << re->subphase_bits) - 1;
   re->subphase_mod  = 1.0f / (1 << re->subphase_bits);
   re->taps          = sidelobes * 2;
   re->design_ratio  = (bandwidth_mod < 1.0) ? bandwidth_mod : 1.0;
   /* The Lanczos presets decimate through Normal's filter. */
   if (window_type == SINC_WINDOW_KAISER)
   {
      dec_cutoff = cutoff;
      dec_beta   = re->kaiser_beta;
      dec_taps   = 4 * sidelobes;
   }
   else
   {
      dec_cutoff = 0.825;
      dec_beta   = 5.5f;
      dec_taps   = 32;
   }
   dec_taps = ((unsigned)ceil(dec_taps / SINC_DEC_ENGAGE) + 7) & ~7;

   /* Downsampling, must lower cutoff, and extend number of
    * taps accordingly to keep same stopband attenuation. */
   if (bandwidth_mod < 1.0)
   {
      cutoff  *= bandwidth_mod;
      re->taps = (unsigned)ceil(re->taps / bandwidth_mod);
   }

   /* Be SIMD-friendly: round taps up to a multiple of 8 on every platform.
    * NEON and AVX builds always required this; SSE/scalar builds only
    * required a multiple of 4, which made LOWEST a different filter per
    * platform: 4 taps on x86, 8 on ARM (identical to LOWER there).  The
    * 4-tap variant carries 0.117 dB of per-phase DC gain ripple - audible
    * as slow amplitude wobble on sustained tones as rate control sweeps
    * the phase - while the 8-tap variant measures 0.003 dB.  A uniform
    * multiple of 8 gives every platform the same filter and retires the
    * one quality tier with audible gain ripple.  LOWEST thereby becomes
    * an alias of LOWER for upsampling, matching what ARM and AVX builds
    * have always shipped. */
   re->taps = (re->taps + 7) & ~7;

   phase_elems = ((1 << re->phase_bits) * re->taps);
   if (window_type == SINC_WINDOW_KAISER)
      phase_elems  = phase_elems * 2;

   re->process = sinc_select_process(window_type == SINC_WINDOW_KAISER,
         mask, enable_avx, re->taps);
   /* Width four reverses the rows without the stereo lane permutation.
    * Only dedicated capture states may use this layout for wide kernels. */
   re->mono_table = capture && sinc_can_capture_mono(re);
   if (!sinc_alloc_stream(re, dec_taps))
      goto error;
   re->tables = (sinc_tables_t*)memalign_alloc(128, sizeof(float)
         * (SINC_TABLES_OFFSET + phase_elems + (re->mono_table ? 0 : dec_taps)));
   if (!re->tables)
      goto error;
   retro_atomic_int_init(&re->tables->refs, 1);
   re->phase_table = (float*)re->tables + SINC_TABLES_OFFSET;

   switch (window_type)
   {
      case SINC_WINDOW_LANCZOS:
         sinc_init_table_lanczos(re, cutoff, re->phase_table,
               1 << re->phase_bits, re->taps, 0);
         break;
      case SINC_WINDOW_KAISER:
         sinc_init_table_kaiser(re, cutoff, re->phase_table,
               1 << re->phase_bits, re->taps, 1);
         break;
      case SINC_WINDOW_NONE:
         goto error;
   }

   if (!sinc_il_layout(re->phase_table,
            (window_type == SINC_WINDOW_KAISER ? 2u : 1u) << re->phase_bits,
            re->taps, re->mono_table ? 4 : sinc_il_width(re->process)))
      goto error;
   if (re->mono_table)
      return re;

   /* Each stage is the preset's table for a ratio of SINC_DEC_ENGAGE / 2,
    * at the single phase an exact halving visits. */
   for (s = 0; s < SINC_DEC_STAGES; s++)
   {
      rarch_sinc_resampler_t *stage = &re->dec[s];
      stage->phase_table   = re->phase_table + phase_elems;
      stage->taps          = dec_taps;
      stage->subphase_bits = 1;
      stage->subphase_mask = 1;
      stage->subphase_mod  = 0.5f;
      stage->kaiser_beta   = dec_beta;
      stage->process       = sinc_select_process(0, mask, enable_avx,
            dec_taps);
   }
   sinc_init_table_kaiser(&re->dec[0], 0.5 * SINC_DEC_ENGAGE * dec_cutoff,
         re->dec[0].phase_table, 1, dec_taps, 0);

   if (!sinc_il_layout(re->dec[0].phase_table, 1, dec_taps,
            sinc_il_width(re->dec[0].process)))
      goto error;
   sinc_bind_state(re);

   return re;

error:
   memalign_free(re->main_buffer);
   memalign_free(re->tables);
   free(re->dec);
   free(re);
   return NULL;
}

void *sinc_resampler_init_hq(double bandwidth_mod,
      enum resampler_quality quality, resampler_simd_mask_t mask,
      int hq_oversampling)
{
   return sinc_init_internal(bandwidth_mod, quality, mask, hq_oversampling, false);
}

void *sinc_resampler_init_capture(double ratio, enum resampler_quality quality,
      resampler_simd_mask_t mask)
{
   return sinc_init_internal(ratio, quality, mask, 0, true);
}

static void *resampler_sinc_new(const struct resampler_config *config,
      double bandwidth_mod, enum resampler_quality quality,
      resampler_simd_mask_t mask)
{
   (void)config;
   return sinc_resampler_init_hq(bandwidth_mod, quality, mask, 0);
}

/* Thin dispatcher: the vtable is shared across all live instances, so the
 * actual kernel is read from the instance itself.  One indirect call per
 * process() invocation (per chunk, not per sample) - no measurable cost. */
static void resampler_sinc_process(void *re_, struct resampler_data *data)
{
   rarch_sinc_resampler_t *re = (rarch_sinc_resampler_t*)re_;
   /* init refuses a nominal ratio the phase clock cannot advance on.
    * The ratio each call carries is a different number - rate control
    * and slow motion move it - and phases / data->ratio is taken from
    * it, so an unusable one leaves a zero step and a loop that emits
    * past data_out. */
   if (re->mono_table || !sinc_resampler_ratio_valid(data->ratio,
            re->phase_bits, re->subphase_bits))
   {
      data->output_frames = 0;
      return;
   }
   if (     !re->dec_stages && !re->fade_left
         && data->ratio >= re->design_ratio * SINC_DEC_ENGAGE_FIRST)
      re->process(re_, data);
   else
      resampler_sinc_process_decimated(re, data);
}

/* The output of the nominal kernels is the phase clock's: an input
 * frame is pushed while time is a phase or more, and a frame comes out
 * at each step of the integer ratio until it is again, so what the next
 * process() makes of each input frame follows from time alone. Walked
 * here as the kernels walk it, input frame by input frame, up to the
 * last one whose output still fits. The decimated path, which the
 * design ratio's fast-forward takes, is not this clock: 0 there. */
static size_t resampler_sinc_fit(void *re_, double ratio_d,
      size_t max_output, size_t max_input)
{
   rarch_sinc_resampler_t *re = (rarch_sinc_resampler_t*)re_;
   unsigned phases, step;
   uint32_t time;
   size_t   in, out = 0;

   if (!sinc_resampler_ratio_valid(ratio_d, re->phase_bits, re->subphase_bits))
      return 0;
   if (     re->dec_stages || re->fade_left
         || ratio_d < re->design_ratio * SINC_DEC_ENGAGE_FIRST)
      return 0;
   phases = 1 << (re->phase_bits + re->subphase_bits);
   step   = (unsigned)(phases / ratio_d);
   time   = re->time;
   for (in = 0; in < max_input; in++)
   {
      /* this frame pushed, and what comes out before the next one */
      size_t emit = 0;
      if (time < phases)
         break; /* the kernels never leave time here between calls */
      time -= phases;
      while (time < phases)
      {
         emit++;
         time += step;
      }
      if (out + emit > max_output)
         break;
      out += emit;
   }
   return in;
}

retro_resampler_t sinc_resampler = {
   resampler_sinc_new,
   resampler_sinc_process,
   resampler_sinc_free,
   RESAMPLER_API_VERSION,
   "sinc",
   "sinc",
   resampler_sinc_reset,
   RESAMPLER_CAP_QUALITY | RESAMPLER_CAP_HQ_OVERSAMPLE,
   resampler_sinc_sibling,
   resampler_sinc_fit,
   resampler_sinc_state
};

#if defined(__GNUC__) && defined(__OPTIMIZE__) && !defined(__clang__)
#if __GNUC__ == 4 && __GNUC_MINOR__ >= 6
/* GCC 4.x pops restore the target options too, which backends without
 * target pragmas (MIPS) answer with a warning; the optimize options are
 * restored all the same. Diagnostic push/pop exist from 4.6. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpragmas"
#pragma GCC pop_options
#pragma GCC diagnostic pop
#else
#pragma GCC pop_options
#endif
#endif

/* Preserve the stereo sum order on x86. ARMv7 GCC needs the stereo
 * math options to avoid scalarizing NEON adds and spilling to the stack. */
#if defined(__GNUC__) && !defined(__clang__)
#if defined(SINC_MONO_SSE)
#define SINC_MONO_POP_OPTIONS
#pragma GCC push_options
#pragma GCC optimize ("no-associative-math")
#elif defined(SINC_MONO_NEON) && defined(__arm__) && defined(__OPTIMIZE__)
#define SINC_MONO_POP_OPTIONS
#pragma GCC push_options
#pragma GCC optimize ("fast-math")
#endif
#endif

bool sinc_resampler_has_mono(const void *state)
{
   const rarch_sinc_resampler_t *re = (const rarch_sinc_resampler_t*)state;
   return re && re->mono_table;
}

#ifdef SINC_MONO_SSE
static INLINE int16_t sinc_mono_narrow(__m128 sum)
{
   /* Match audio_float_to_s16_sat without branching on the sign. */
   sum = _mm_and_ps(sum, _mm_cmpord_ss(sum, sum));
   sum = _mm_mul_ss(sum, _mm_set_ss(32768.0f));
   sum = _mm_add_ss(sum, _mm_or_ps(_mm_set_ss(0.5f),
            _mm_and_ps(sum, _mm_set_ss(-0.0f))));
   sum = _mm_max_ss(sum, _mm_set_ss(-32768.0f));
   sum = _mm_min_ss(sum, _mm_set_ss(32767.0f));
   return (int16_t)_mm_cvttss_si32(sum);
}

/* Capture windows and rows are chronological. For planar kernels
 * visit blocks newest first, reversing the lane numbering but keeping
 * each accumulation and its pairwise reduction in stereo order. */
#ifdef SINC_HAVE_AVX
SINC_TARGET_AVX
static INLINE int16_t sinc_mono_avx(const float *w, const float *row,
      unsigned taps, float fraction, bool planar)
{
   __m256 sum = _mm256_setzero_ps();
   __m256 d   = _mm256_set1_ps(fraction);
   unsigned i;
   __m128 x;
   for (i = 0; i < taps; i += 8)
   {
      unsigned pos = planar ? taps - i - 8 : i;
      __m256 c = _mm256_add_ps(_mm256_load_ps(row + pos),
            _mm256_mul_ps(_mm256_load_ps(row + taps + pos), d));
      sum = _mm256_add_ps(sum, _mm256_mul_ps(_mm256_loadu_ps(w + pos), c));
   }
   if (planar)
   {
      sum = _mm256_hadd_ps(sum, sum);
      sum = _mm256_hadd_ps(sum, sum);
      return sinc_mono_narrow(_mm_add_ss(_mm256_castps256_ps128(sum),
               _mm256_extractf128_ps(sum, 1)));
   }
   x = _mm_add_ps(_mm256_castps256_ps128(sum), _mm256_extractf128_ps(sum, 1));
   x = _mm_add_ps(x, _mm_movehl_ps(x, x));
   return sinc_mono_narrow(_mm_add_ss(x, _mm_shuffle_ps(x, x, 1)));
}
#endif

#ifdef SINC_HAVE_AVX512
SINC_TARGET_AVX512
static INLINE int16_t sinc_mono_avx512(const float *w, const float *row,
      unsigned taps, float fraction, bool planar)
{
   __m512 sum = _mm512_setzero_ps();
   __m512 d   = _mm512_set1_ps(fraction);
   unsigned i;
   __m256 y;
   __m128 x;
   for (i = 0; i + 16 <= taps; i += 16)
   {
      unsigned pos = planar ? taps - i - 16 : i;
      __m512 c = _mm512_fmadd_ps(_mm512_loadu_ps(row + taps + pos), d,
            _mm512_loadu_ps(row + pos));
      sum = _mm512_fmadd_ps(_mm512_loadu_ps(w + pos), c, sum);
   }
   /* The interleaved kernel adds its tail to accumulator 1. For
    * planar input the oldest eight samples fall in the upper lanes
    * because we traverse the blocks in reverse order. */
   if (i < taps)
   {
      unsigned pos = planar ? 0 : i;
      __m512 c = _mm512_fmadd_ps(_mm512_maskz_loadu_ps(255, row + taps + pos),
            d, _mm512_maskz_loadu_ps(255, row + pos));
      __m512 v = _mm512_maskz_loadu_ps(255, w + pos);
      sum = _mm512_mask3_fmadd_ps(_mm512_shuffle_f32x4(v, v, 0x44),
            _mm512_shuffle_f32x4(c, c, 0x44), sum, 0xff00);
   }
   y = _mm256_add_ps(_mm512_castps512_ps256(sum),
         _mm256_castpd_ps(_mm512_extractf64x4_pd(_mm512_castps_pd(sum), 1)));
   x = _mm_add_ps(_mm256_castps256_ps128(y), _mm256_extractf128_ps(y, 1));
   if (planar)
   {
      x = _mm_hadd_ps(x, x);
      return sinc_mono_narrow(_mm_hadd_ps(x, x));
   }
   x = _mm_add_ps(x, _mm_movehl_ps(x, x));
   return sinc_mono_narrow(_mm_add_ss(x, _mm_shuffle_ps(x, x, 1)));
}
#endif

/* The four-wide interleaved table is already in chronological order.
 * Accumulate one lane per tap, then add 0+2 and 1+3 in the same order
 * as the left channel of SINC_IL_SSE_STORE. */
#if defined(__GNUC__)
__attribute__((always_inline))
#endif
static INLINE int16_t sinc_mono_dot(const float *w, const float *row,
      unsigned taps, float fraction, bool interpolate, bool planar)
{
   __m128 sum = _mm_setzero_ps();
   __m128 d   = _mm_set1_ps(fraction);
   unsigned i;
   /* The interleaved non-interpolating kernels use 8 or 16 taps.
    * Keep their four-lane sum order without a loop backedge at -O2. */
   if (!planar && !interpolate)
   {
      sum = _mm_add_ps(sum, _mm_mul_ps(_mm_loadu_ps(w), _mm_load_ps(row)));
      sum = _mm_add_ps(sum, _mm_mul_ps(_mm_loadu_ps(w + 4), _mm_load_ps(row + 4)));
      if (taps == 16)
      {
         sum = _mm_add_ps(sum, _mm_mul_ps(_mm_loadu_ps(w + 8), _mm_load_ps(row + 8)));
         sum = _mm_add_ps(sum, _mm_mul_ps(_mm_loadu_ps(w + 12), _mm_load_ps(row + 12)));
      }
   }
   else
   {
      for (i = 0; i < taps; i += 4)
      {
         unsigned pos = planar ? taps - i - 4 : i;
         __m128 c = _mm_load_ps(row + pos);
         if (interpolate)
            c = _mm_add_ps(c, _mm_mul_ps(_mm_load_ps(row + taps + pos), d));
         sum = _mm_add_ps(sum, _mm_mul_ps(_mm_loadu_ps(w + pos), c));
      }
   }
   sum = _mm_add_ps(sum, _mm_movehl_ps(sum, sum));
   sum = _mm_add_ss(sum, _mm_shuffle_ps(sum, sum, 1));

   return sinc_mono_narrow(sum);
}
#endif

#ifdef SINC_MONO_NEON
/* The stereo ring is newest first. Reverse the block and pair order
 * on chronological windows. The final reduction is lane symmetric. */
static AUDIO_NEON_TARGET INLINE int16_t sinc_mono_neon_dot(
      const float *w, const float *row, unsigned taps,
      float fraction, bool interpolate)
{
   float32x4_t sum = vdupq_n_f32(0.0f);
   float32x4_t d   = vdupq_n_f32(fraction);
   float32x2_t pair;
   unsigned i;
   for (i = taps; i; i -= 8)
   {
      unsigned pos = i - 8;
#ifdef HAVE_ARM_NEON_ASM_OPTIMIZATIONS
      /* The ARMv7 assembly uses contiguous halves instead of vld2. */
      float32x4_t hi = vld1q_f32(row + pos + 4);
      float32x4_t lo = vld1q_f32(row + pos);
      if (interpolate)
      {
         hi = vmlaq_f32(hi, vld1q_f32(row + taps + pos + 4), d);
         lo = vmlaq_f32(lo, vld1q_f32(row + taps + pos), d);
      }
      sum = vmlaq_f32(sum, vld1q_f32(w + pos + 4), hi);
      sum = vmlaq_f32(sum, vld1q_f32(w + pos), lo);
#else
      float32x4x2_t c = vld2q_f32(row + pos);
      float32x4x2_t v = vld2q_f32(w + pos);
      if (interpolate)
      {
         float32x4x2_t delta = vld2q_f32(row + taps + pos);
         c.val[0] = vmlaq_f32(c.val[0], delta.val[0], d);
         c.val[1] = vmlaq_f32(c.val[1], delta.val[1], d);
      }
      sum = vmlaq_f32(sum, v.val[1], c.val[1]);
      sum = vmlaq_f32(sum, v.val[0], c.val[0]);
#endif
   }
   pair = vadd_f32(vget_low_f32(sum), vget_high_f32(sum));
   pair = vpadd_f32(pair, pair);
   /* As in float_to_s16_neon_four, bias before truncating. NEON
    * converts NaN to zero and the narrowing step saturates to s16. */
   {
      float32x2_t bias = vbsl_f32(vdup_n_u32(0x80000000u),
            pair, vdup_n_f32(0.5f));
      int32x2_t pcm = vcvt_s32_f32(vadd_f32(vmul_n_f32(pair, 32768.0f), bias));
      return vget_lane_s16(vqmovn_s32(vcombine_s32(pcm, pcm)), 0);
   }
}
#endif

#if defined(SINC_MONO_SSE) || defined(SINC_MONO_NEON)
typedef int16_t (*sinc_wide_dot_t)(const float*, const float*, unsigned, float, bool);

/* Specialize the whole span so target switches stay outside the tap loop. */
#ifdef SINC_MONO_NEON
#define SINC_MONO_TARGET AUDIO_NEON_TARGET
#elif defined(__GNUC__)
#define SINC_MONO_TARGET INLINE __attribute__((always_inline))
#else
#define SINC_MONO_TARGET INLINE
#endif
static SINC_MONO_TARGET size_t sinc_mono_run(rarch_sinc_resampler_t *re, const float **input,
      size_t *frames, double ratio, int16_t *dst, size_t capacity,
      sinc_wide_dot_t wide, bool planar)
{
   unsigned taps = re->taps;
   unsigned phases = 1u << (re->phase_bits + re->subphase_bits);
#ifdef SINC_MONO_NEON
   bool kaiser = re->process == resampler_sinc_process_neon_kaiser;
#else
   bool kaiser = re->process == resampler_sinc_process_sse_il_kaiser
         || re->process == resampler_sinc_process_sse_kaiser;
#endif
   uint32_t step, time = re->time;
   const float *in = *input;
   float *history = re->buffer_l;
   size_t n = *frames, used = 0, out = 0;
#ifdef SINC_MONO_NEON
   (void)wide;
   (void)planar;
#endif
   if (!sinc_resampler_ratio_valid(ratio, re->phase_bits, re->subphase_bits))
   {
      *input = NULL;
      *frames = 0;
      return 0;
   }
   step = phases / ratio;
   if (!dst)
      return sinc_mono_discard(re, input, frames, phases, step);
   memcpy(history + taps, in, (n < taps ? n : taps) * sizeof(float));
   for (;;)
   {
      const float *w;
      if (time >= phases)
      {
         if (used == n)
            break;
         used++;
         time -= phases;
         continue;
      }
      if (out == capacity)
         break;
      w = used >= taps ? in + (used - taps) : history + used;
      {
         unsigned phase = time >> re->subphase_bits;
         const float *row = re->phase_table + phase * taps;
         int16_t sample;
#ifdef SINC_MONO_NEON
         if (kaiser)
            sample = sinc_mono_neon_dot(w, row + phase * taps, taps,
                  (time & re->subphase_mask) * re->subphase_mod, true);
         else
            sample = sinc_mono_neon_dot(w, row, taps, 0, false);
#else
         if (wide)
            sample = wide(w, row + phase * taps, taps,
                  (time & re->subphase_mask) * re->subphase_mod, planar);
         else if (planar && !kaiser)
            sample = sinc_mono_dot(w, row, taps, 0, false, true);
         else if (planar)
            sample = sinc_mono_dot(w, row + phase * taps, taps,
                  (time & re->subphase_mask) * re->subphase_mod, true, true);
         else if (kaiser)
            sample = sinc_mono_dot(w, row + phase * taps, 16,
                  (time & re->subphase_mask) * re->subphase_mod, true, false);
         else if (taps == 8)
            sample = sinc_mono_dot(w, row, 8, 0, false, false);
         else
            sample = sinc_mono_dot(w, row, 16, 0, false, false);
#endif
         dst[out++] = sample;
      }
      time += step;
   }
   /* Only consumed input belongs to history. An output can still be
    * pending after consuming the final input, so keep its end cursor. */
   if (used >= taps)
      memcpy(history, in + (used - taps), taps * sizeof(float));
   else if (used)
      memmove(history, history + used, taps * sizeof(float));
   re->time = time;
   *frames = n - used;
   *input = time < phases ? in + used : NULL;
   return out;
}

#ifdef SINC_HAVE_AVX512
SINC_TARGET_AVX512
static size_t sinc_mono_run_avx512(rarch_sinc_resampler_t *re, const float **input,
      size_t *frames, double ratio, int16_t *dst, size_t capacity)
{
   if (re->process == resampler_sinc_process_avx512_kaiser)
      return sinc_mono_run(re, input, frames, ratio, dst, capacity, sinc_mono_avx512, true);
   return sinc_mono_run(re, input, frames, ratio, dst, capacity, sinc_mono_avx512, false);
}
#endif

#ifdef SINC_HAVE_AVX
SINC_TARGET_AVX
static size_t sinc_mono_run_avx(rarch_sinc_resampler_t *re, const float **input,
      size_t *frames, double ratio, int16_t *dst, size_t capacity)
{
   if (re->process == resampler_sinc_process_avx_kaiser)
      return sinc_mono_run(re, input, frames, ratio, dst, capacity, sinc_mono_avx, true);
   return sinc_mono_run(re, input, frames, ratio, dst, capacity, sinc_mono_avx, false);
}
#endif
#endif

size_t sinc_resampler_float_mono_s16(void *state, const float **input,
      size_t *frames, double ratio, int16_t *dst, size_t capacity)
{
#if defined(SINC_MONO_SCALAR) || defined(SINC_MONO_SSE)
   rarch_sinc_resampler_t *re = (rarch_sinc_resampler_t*)state;
#endif
#ifdef SINC_MONO_SCALAR
   if (re->process == resampler_sinc_process_c_kaiser)
      return sinc_mono_scalar(re, input, frames, ratio, dst, capacity, true);
   if (re->process == resampler_sinc_process_c)
      return sinc_mono_scalar(re, input, frames, ratio, dst, capacity, false);
#endif
#ifdef SINC_MONO_SSE
#ifdef SINC_HAVE_AVX512
   if (re->process == resampler_sinc_process_avx512_il_kaiser
         || re->process == resampler_sinc_process_avx512_kaiser)
      return sinc_mono_run_avx512(re, input, frames, ratio, dst, capacity);
#endif
#ifdef SINC_HAVE_AVX
   if (re->process == resampler_sinc_process_avx_il_kaiser
         || re->process == resampler_sinc_process_avx_kaiser)
      return sinc_mono_run_avx(re, input, frames, ratio, dst, capacity);
#endif
   if (re->process == resampler_sinc_process_sse_kaiser
         || re->process == resampler_sinc_process_sse)
      return sinc_mono_run(re, input, frames, ratio, dst, capacity, NULL, true);
   return sinc_mono_run(re, input, frames, ratio, dst, capacity, NULL, false);
#elif defined(SINC_MONO_NEON)
   return sinc_mono_run((rarch_sinc_resampler_t*)state, input, frames,
         ratio, dst, capacity, NULL, true);
#else
   (void)state; (void)ratio; (void)dst; (void)capacity;
   *input = NULL;
   *frames = 0;
   return 0;
#endif
}

#ifdef SINC_MONO_POP_OPTIONS
#pragma GCC pop_options
#undef SINC_MONO_POP_OPTIONS
#endif
