/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (reverb.c).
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

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <stdint.h>
#include <retro_inline.h>
#include <libretro_dspfilter.h>

#include "dsp_flush.h"
#include "dsp_round.h"

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define REVERB_SSE2
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON)) && !defined(DONT_WANT_ARM_OPTIMIZATIONS)
#include <arm_neon.h>
#define REVERB_NEON
#endif

#define numcombs 8
#define numallpasses 4

/* Frames worked on at a time. */
#define REVERB_RUN 64

/* One delay line, both channels interleaved, and its Q16 mirror for the
 * deterministic int16 path (int64, for headroom and precision on the
 * small, resonant signal). */
struct reverb_line
{
   float *buffer;
   int64_t *buffer_i;
   unsigned bufsize;
   unsigned bufidx;
};

/* A loop gain of exactly 1 - reachable from a preset - never decays, so
 * the Q16 state is held to a magnitude whose products and comb sums stay
 * inside int64. 2^36 is 2^20 times full scale; a setting that decays
 * never reaches it. */
#define REVERB_Q16_MAX ((int64_t)1 << 36)

static INLINE int64_t rsat_q16(int64_t v)
{
   if (v >  REVERB_Q16_MAX)
      return  REVERB_Q16_MAX;
   if (v < -REVERB_Q16_MAX)
      return -REVERB_Q16_MAX;
   return v;
}

/* A Q32 product rounded to Q16, half away from zero. */
static INLINE int64_t rround_q16(int64_t p)
{
   return dsp_round_shift(p, 16);
}

/* Q16 multiply with round-half-away-from-zero, for the int16 path. */
static INLINE int64_t rmul_q16(int64_t x, int32_t g)
{
   return rround_q16(x * (int64_t)g);
}

static const float muted = 0;
static const float fixedgain = 0.015f;
static const float allpassgain = 0.5f;
static const float scalewet = 3;
static const float scaledry = 2;
static const float scaledamp = 0.4f;
static const float scaleroom = 0.28f;
static const float offsetroom = 0.7f;
static const float initialroom = 0.5f;
static const float initialdamp = 0.5f;
static const float initialwet = 1.0f / 3.0f;
static const float initialdry = 0;
static const float initialwidth = 1;
static const float initialmode = 0;
static const float freezemode = 0.5f;

/* Both channels have the same lines and the same coefficients. */
struct reverb_data
{
   struct reverb_line comb[numcombs];
   struct reverb_line allpass[numallpasses];

   /* The combs' lowpass state, left and right by turns. */
   float store[numcombs * 2];
   int64_t store_i[numcombs * 2];

   /* All the lines live in this one block. */
   uint8_t *arena;

   int32_t gain_q, wet1_q, dry_q;
   int32_t feedback_q, damp1_q, damp2_q, allpass_q;

   float gain;
   float roomsize, roomsize1;
   float damp, damp1;
   float wet, wet1;
   float dry;
   float width;
   float mode;
};

/* How many of the frames left fit in one run: no line wraps within it,
 * so what a run reads from a line was all written before it. */
static unsigned reverb_run_len(const struct reverb_data *rev, unsigned left)
{
   unsigned i;
   unsigned n = (left < REVERB_RUN) ? left : REVERB_RUN;
   for (i = 0; i < numcombs; i++)
      if (n > rev->comb[i].bufsize - rev->comb[i].bufidx)
         n = rev->comb[i].bufsize - rev->comb[i].bufidx;
   for (i = 0; i < numallpasses; i++)
      if (n > rev->allpass[i].bufsize - rev->allpass[i].bufidx)
         n = rev->allpass[i].bufsize - rev->allpass[i].bufidx;
   return n;
}

static void reverb_advance(struct reverb_data *rev, unsigned n)
{
   unsigned i;
   for (i = 0; i < numcombs; i++)
      if ((rev->comb[i].bufidx += n) == rev->comb[i].bufsize)
         rev->comb[i].bufidx = 0;
   for (i = 0; i < numallpasses; i++)
      if ((rev->allpass[i].bufidx += n) == rev->allpass[i].bufsize)
         rev->allpass[i].bufidx = 0;
}

/* Feeds n frames through the lowpass and back into the combs. A comb
 * waits for its own last frame here, so this goes across the combs, two
 * of them to a vector, and not along each. */
static void reverb_combs(float *const *line, float *store,
      const float *out, unsigned n, float gain, float damp2, float damp1,
      float feedback)
{
   unsigned i, k;
#if defined(REVERB_SSE2)
   const __m128 vg   = _mm_set1_ps(gain);
   const __m128 vd2  = _mm_set1_ps(damp2);
   const __m128 vd1  = _mm_set1_ps(damp1);
   const __m128 vf   = _mm_set1_ps(feedback);
   const __m128 vabs = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
   const __m128 vmin = _mm_set1_ps(DSP_FLUSH_MIN);
   __m128 s[numcombs / 2];
   for (k = 0; k < numcombs / 2; k++)
      s[k] = _mm_loadu_ps(store + k * 4);
   for (i = 0; i < n * 2; i += 2)
   {
      __m128 in = _mm_loadl_pi(_mm_setzero_ps(), (const __m64*)(out + i));
      in        = _mm_mul_ps(_mm_movelh_ps(in, in), vg);
      for (k = 0; k < numcombs / 2; k++)
      {
         float *a = line[k * 2] + i;
         float *b = line[k * 2 + 1] + i;
         __m128 v = _mm_loadh_pi(_mm_loadl_pi(_mm_setzero_ps(),
                  (const __m64*)a), (const __m64*)b);
         v        = _mm_add_ps(_mm_mul_ps(v, vd2), _mm_mul_ps(s[k], vd1));
         /* Not less than, so that NaN stays. */
         v        = _mm_and_ps(v, _mm_cmpnlt_ps(_mm_and_ps(v, vabs), vmin));
         s[k]     = v;
         v        = _mm_add_ps(in, _mm_mul_ps(v, vf));
         v        = _mm_and_ps(v, _mm_cmpnlt_ps(_mm_and_ps(v, vabs), vmin));
         _mm_storel_pi((__m64*)a, v);
         _mm_storeh_pi((__m64*)b, v);
      }
   }
   for (k = 0; k < numcombs / 2; k++)
      _mm_storeu_ps(store + k * 4, s[k]);
#elif defined(REVERB_NEON)
   const float32x4_t vmin = vdupq_n_f32(DSP_FLUSH_MIN);
   float32x4_t s[numcombs / 2];
   for (k = 0; k < numcombs / 2; k++)
      s[k] = vld1q_f32(store + k * 4);
   for (i = 0; i < n * 2; i += 2)
   {
      float32x2_t pair = vmul_n_f32(vld1_f32(out + i), gain);
      float32x4_t in   = vcombine_f32(pair, pair);
      for (k = 0; k < numcombs / 2; k++)
      {
         float *a      = line[k * 2] + i;
         float *b      = line[k * 2 + 1] + i;
         float32x4_t v = vcombine_f32(vld1_f32(a), vld1_f32(b));
         v             = vaddq_f32(vmulq_n_f32(v, damp2),
               vmulq_n_f32(s[k], damp1));
         v             = vreinterpretq_f32_u32(vbicq_u32(
                  vreinterpretq_u32_f32(v), vcltq_f32(vabsq_f32(v), vmin)));
         s[k]          = v;
         v             = vaddq_f32(in, vmulq_n_f32(v, feedback));
         v             = vreinterpretq_f32_u32(vbicq_u32(
                  vreinterpretq_u32_f32(v), vcltq_f32(vabsq_f32(v), vmin)));
         vst1_f32(a, vget_low_f32(v));
         vst1_f32(b, vget_high_f32(v));
      }
   }
   for (k = 0; k < numcombs / 2; k++)
      vst1q_f32(store + k * 4, s[k]);
#else
   for (i = 0; i < n * 2; i += 2)
   {
      float in_l = out[i]     * gain;
      float in_r = out[i + 1] * gain;
      for (k = 0; k < numcombs; k++)
      {
         float *at = line[k] + i;
         float l   = dsp_flush(at[0] * damp2 + store[2 * k]     * damp1);
         float r   = dsp_flush(at[1] * damp2 + store[2 * k + 1] * damp1);
         store[2 * k]     = l;
         store[2 * k + 1] = r;
         at[0]     = dsp_flush(in_l + l * feedback);
         at[1]     = dsp_flush(in_r + r * feedback);
      }
   }
#endif
}

static void reverb_run(struct reverb_data *rev, float *out, unsigned n)
{
   unsigned i, k;
   float *line[numcombs];
   float wet[REVERB_RUN * 2];
   unsigned len     = n * 2;
   float gain       = rev->gain;
   float dry        = rev->dry;
   float wet1       = rev->wet1;

   for (i = 0; i < len; i++)
      wet[i] = 0.0f;
   for (k = 0; k < numcombs; k++)
   {
      line[k] = rev->comb[k].buffer + rev->comb[k].bufidx * 2;
      for (i = 0; i < len; i++)
         wet[i] += line[k][i];
   }

   reverb_combs(line, rev->store, out, n, gain, 1.0f - rev->damp1,
         rev->damp1, rev->roomsize1);

   for (k = 0; k < numallpasses; k++)
   {
      float *at = rev->allpass[k].buffer + rev->allpass[k].bufidx * 2;
      for (i = 0; i < len; i++)
      {
         float held = at[i];
         at[i]      = dsp_flush(wet[i] + held * allpassgain);
         wet[i]     = held - wet[i];
      }
   }

   for (i = 0; i < len; i++)
      out[i] = out[i] * dry + wet[i] * wet1;
}

/* Deterministic int16 counterpart of reverb_run(): the input is scaled
 * by gain into Q16, run through the comb and allpass networks in Q16 int64,
 * then mixed dry+wet and rounded/saturated to s16. */
static void reverb_run_i16(struct reverb_data *rev, int16_t *out, unsigned n)
{
   unsigned i, k;
   int64_t *line[numcombs];
   int64_t wet[REVERB_RUN * 2];
   unsigned len       = n * 2;
   int32_t damp1_q    = rev->damp1_q;
   int32_t damp2_q    = rev->damp2_q;
   int32_t feedback_q = rev->feedback_q;

   for (k = 0; k < numcombs; k++)
      line[k]   = rev->comb[k].buffer_i + rev->comb[k].bufidx * 2;
   /* Across the combs, as in reverb_combs(). */
   for (i = 0; i < len; i++)
   {
      int64_t in     = (int64_t)out[i] * rev->gain_q;
      int64_t sum    = 0;
      int64_t *store = rev->store_i + (i & 1);
      for (k = 0; k < numcombs; k++)
      {
         int64_t held = line[k][i];
         int64_t low  = rsat_q16(rmul_q16(held, damp2_q)
               + rmul_q16(store[2 * k], damp1_q));
         store[2 * k] = low;
         line[k][i]   = rsat_q16(in + rmul_q16(low, feedback_q));
         sum         += held;
      }
      wet[i]    = sum;
   }

   for (k = 0; k < numallpasses; k++)
   {
      int64_t *at = rev->allpass[k].buffer_i + rev->allpass[k].bufidx * 2;
      for (i = 0; i < len; i++)
      {
         int64_t held = at[i];
         at[i]        = rsat_q16(wet[i] + rmul_q16(held, rev->allpass_q));
         wet[i]       = held - wet[i];
      }
   }

   for (i = 0; i < len; i++)
   {
      int32_t v = (int32_t)rround_q16((int64_t)out[i] * rev->dry_q
            + rmul_q16(wet[i], rev->wet1_q));   /* Q16 */
      if      (v >  32767) v =  32767;
      else if (v < -32768) v = -32768;
      out[i]    = (int16_t)v;
   }
}

/* Quantize the finalized float coefficients to Q16 for the int16 path.
 * Called once after all setters have run. */
static void revmodel_quantize(struct reverb_data *rev)
{
   rev->gain_q     = (int32_t)floor((double)rev->gain * 65536.0 + 0.5);
   rev->wet1_q     = (int32_t)floor((double)rev->wet1 * 65536.0 + 0.5);
   rev->dry_q      = (int32_t)floor((double)rev->dry  * 65536.0 + 0.5);
   rev->feedback_q = (int32_t)floor((double)rev->roomsize1 * 65536.0 + 0.5);
   rev->damp1_q    = (int32_t)floor((double)rev->damp1 * 65536.0 + 0.5);
   rev->damp2_q    = (int32_t)floor((double)(1.0f - rev->damp1) * 65536.0 + 0.5);
   rev->allpass_q  = (int32_t)floor((double)allpassgain * 65536.0 + 0.5);
}

static void revmodel_update(struct reverb_data *rev)
{
   rev->wet1 = rev->wet * (rev->width / 2.0f + 0.5f);

   if (rev->mode >= freezemode)
   {
      rev->roomsize1 = 1.0f;
      rev->damp1 = 0.0f;
      rev->gain = muted;
   }
   else
   {
      rev->roomsize1 = rev->roomsize;
      rev->damp1 = rev->damp;
      rev->gain = fixedgain;
   }
}

static void revmodel_setroomsize(struct reverb_data *rev, float value)
{
   rev->roomsize = value * scaleroom + offsetroom;
   revmodel_update(rev);
}

static void revmodel_setdamp(struct reverb_data *rev, float value)
{
   rev->damp = value * scaledamp;
   revmodel_update(rev);
}

static void revmodel_setwet(struct reverb_data *rev, float value)
{
   rev->wet = value * scalewet;
   revmodel_update(rev);
}

static void revmodel_setdry(struct reverb_data *rev, float value)
{
   rev->dry = value * scaledry;
   revmodel_update(rev);
}

static void revmodel_setwidth(struct reverb_data *rev, float value)
{
   rev->width = value;
   revmodel_update(rev);
}

static void revmodel_setmode(struct reverb_data *rev, float value)
{
   rev->mode = value;
   revmodel_update(rev);
}

/* Region spacing inside the delay-line arena, in bytes. Every delay line
 * starts on a 64-byte boundary, so no two share a cache line. */
#define REVERB_ARENA_ALIGN 64
#define REVERB_ARENA_NEXT(cur, bytes) \
   ((((cur) + (bytes) + REVERB_ARENA_ALIGN - 1) / REVERB_ARENA_ALIGN) \
    * REVERB_ARENA_ALIGN)

/* Lays out every line (stereo float and its int64 Q16 mirror) inside
 * base, or with base NULL only records the sizes. Returns the bytes
 * taken. */
static size_t revmodel_carve(struct reverb_data *rev, int srate, uint8_t *base)
{
   unsigned c;
   static const int lengths[numcombs + numallpasses] = {
      1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617,
      225, 341, 441, 556 };
   size_t cur = 0;
   double r   = srate * (1 / 44100.0);

   for (c = 0; c < numcombs + numallpasses; c++)
   {
      struct reverb_line *line = (c < numcombs)
         ? &rev->comb[c] : &rev->allpass[c - numcombs];
      unsigned bufsize         = (unsigned)(r * lengths[c]);
      if (bufsize < 1)         /* a low rate rounds the line away */
         bufsize               = 1;
      line->bufsize            = bufsize;
      line->buffer             = base ? (float*)(base + cur) : NULL;
      cur                      = REVERB_ARENA_NEXT(cur, (size_t)bufsize * 2 * sizeof(float));
      line->buffer_i           = base ? (int64_t*)(base + cur) : NULL;
      cur                      = REVERB_ARENA_NEXT(cur, (size_t)bufsize * 2 * sizeof(int64_t));
   }

   return cur;
}

static void revmodel_init(struct reverb_data *rev)
{
   revmodel_setwet(rev, initialwet);
   revmodel_setroomsize(rev, initialroom);
   revmodel_setdry(rev, initialdry);
   revmodel_setdamp(rev, initialdamp);
   revmodel_setwidth(rev, initialwidth);
   revmodel_setmode(rev, initialmode);
}

static void reverb_free(void *data)
{
   struct reverb_data *rev = (struct reverb_data*)data;
   if (!rev)
      return;
   free(rev->arena);
   free(rev);
}

static void reverb_process(void *data, struct dspfilter_output *output,
      const struct dspfilter_input *input)
{
   struct reverb_data *rev = (struct reverb_data*)data;
   float *out              = input->samples;
   unsigned left           = input->frames;

   output->samples         = input->samples;
   output->frames          = input->frames;

   while (left)
   {
      unsigned n = reverb_run_len(rev, left);
      reverb_run(rev, out, n);
      reverb_advance(rev, n);
      out  += n * 2;
      left -= n;
   }
}

static void reverb_process_i16(void *data, struct dspfilter_output_i16 *output,
      const struct dspfilter_input_i16 *input)
{
   struct reverb_data *rev = (struct reverb_data*)data;
   int16_t *out            = input->samples;
   unsigned left           = input->frames;

   output->samples         = input->samples;
   output->frames          = input->frames;

   while (left)
   {
      unsigned n = reverb_run_len(rev, left);
      reverb_run_i16(rev, out, n);
      reverb_advance(rev, n);
      out  += n * 2;
      left -= n;
   }
}

/* Ordered so NaN, which compares false against everything, lands on lo. */
static float reverb_clampf(float x, float lo, float hi)
{
   return (x >= lo) ? ((x <= hi) ? x : hi) : lo;
}

static void *reverb_init(const struct dspfilter_info *info,
      const struct dspfilter_config *config, void *userdata)
{
   float drytime, wettime, damping, roomwidth, roomsize;
   size_t arena_len;
   struct reverb_data *rev = (struct reverb_data*)
      calloc(1, sizeof(*rev));
   if (!rev)
      return NULL;
   /* 0 is what the rate is when the audio device never opened. */
   if (!info || info->input_rate < 1)
   {
      free(rev);
      return NULL;
   }

   /* Measure the lines, then carve them out of one zeroed block. */
   arena_len  = revmodel_carve(rev, info->input_rate, NULL);
   rev->arena = (uint8_t*)calloc(1, arena_len);
   if (!rev->arena)
   {
      free(rev);
      return NULL;
   }
   revmodel_carve(rev, info->input_rate, rev->arena);

   config->get_float(userdata, "drytime", &drytime, 0.43f);
   config->get_float(userdata, "wettime", &wettime, 0.4f);
   config->get_float(userdata, "damping", &damping, 0.8f);
   config->get_float(userdata, "roomwidth", &roomwidth, 0.56f);
   config->get_float(userdata, "roomsize", &roomsize, 0.56f);

   /* All five are normalized controls the setters scale; the comb and
    * allpass coefficients they produce are quantized to Q16. */
   drytime   = reverb_clampf(drytime,   0.0f, 1.0f);
   wettime   = reverb_clampf(wettime,   0.0f, 1.0f);
   damping   = reverb_clampf(damping,   0.0f, 1.0f);
   roomwidth = reverb_clampf(roomwidth, 0.0f, 1.0f);
   roomsize  = reverb_clampf(roomsize,  0.0f, 1.0f);

   revmodel_init(rev);

   revmodel_setdamp(rev, damping);
   revmodel_setdry(rev, drytime);
   revmodel_setwet(rev, wettime);
   revmodel_setwidth(rev, roomwidth);
   revmodel_setroomsize(rev, roomsize);

   revmodel_quantize(rev);

   return rev;
}

static const struct dspfilter_implementation reverb_plug = {
   reverb_init,
   reverb_process,
   reverb_free,

   DSPFILTER_API_VERSION,
   "Reverb",
   "reverb",

   reverb_process_i16,
};

#ifdef HAVE_FILTERS_BUILTIN
#define dspfilter_get_implementation reverb_dspfilter_get_implementation
#endif

const struct dspfilter_implementation *dspfilter_get_implementation(dspfilter_simd_mask_t mask)
{
   (void)mask;
   return &reverb_plug;
}

#undef dspfilter_get_implementation
