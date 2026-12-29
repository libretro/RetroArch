/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (reverb_early.c).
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
#include <stdint.h>

#include <retro_inline.h>
#include <libretro_dspfilter.h>

#include "dsp_flush.h"
#include "dsp_round.h"

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define EARLYREVERB_SSE2
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON)) && !defined(DONT_WANT_ARM_OPTIMIZATIONS)
#include <arm_neon.h>
#define EARLYREVERB_NEON
#endif

#define EARLYREVERB_COMBS      4
#define EARLYREVERB_ALLPASS    2
#define EARLYREVERB_TAPS       8
/* Frames worked on at a time. */
#define EARLYREVERB_RUN        64
/* int16 path: delay lines hold Q8 samples (1 LSB of s16 = 256), gains
 * are Q16 and recirculating coefficients Q30. Stored state saturates
 * far above full scale, so it can never wrap. */
#define EARLYREVERB_I16_LIMIT  ((int32_t)1 << 30)

struct earlyreverb_line
{
   float *buf;
   int32_t *buf_i;
   int32_t filter_store_i;
   unsigned len;
   unsigned pos;
   float filter_store;
};

struct earlyreverb_data
{
   struct earlyreverb_line comb[2][EARLYREVERB_COMBS];
   struct earlyreverb_line allpass[2][EARLYREVERB_ALLPASS];

   /* Every delay line, float and int16, is a view into this one block. */
   uint8_t *arena;
   float *predelay[2];
   float *early[2];
   int16_t *predelay_i[2];
   int16_t *early_i[2];

   /* int16 path coefficients. */
   int32_t early_gain_l_q16[EARLYREVERB_TAPS];
   int32_t early_gain_r_q16[EARLYREVERB_TAPS];
   int32_t early_cross_l_q16[EARLYREVERB_TAPS];
   int32_t early_cross_r_q16[EARLYREVERB_TAPS];
   int32_t comb_feedback_q30[2][EARLYREVERB_COMBS];
   int32_t damping_q30;
   int32_t undamped_q30;
   int32_t allpass_g_q30;
   int32_t dry_q16;
   int32_t wet_q16;
   int32_t early_mix_q16;
   int32_t late_mix_q16;
   int32_t width_q16;

   unsigned early_tap[EARLYREVERB_TAPS];
   unsigned predelay_len;
   unsigned predelay_pos;
   unsigned early_mask;
   unsigned early_pos;
   /* The longest run whose new frames do not reach the oldest a tap
    * still has to read. */
   unsigned run_max;

   float comb_feedback[2][EARLYREVERB_COMBS];
   float early_gain_l[EARLYREVERB_TAPS];
   float early_gain_r[EARLYREVERB_TAPS];
   float dry;
   float wet;
   float early_mix;
   float late_mix;
   float width;
   float damping;
   float diffusion;
};

/* How many of the frames left fit in one run: no line wraps within it,
 * nor does what a tap reads. */
static unsigned earlyreverb_run_len(const struct earlyreverb_data *rv,
      unsigned left)
{
   unsigned ch, i;
   unsigned size = rv->early_mask + 1;
   unsigned n    = (left < rv->run_max) ? left : rv->run_max;
   if (n > rv->predelay_len - rv->predelay_pos)
      n = rv->predelay_len - rv->predelay_pos;
   if (n > size - rv->early_pos)
      n = size - rv->early_pos;
   for (i = 0; i < EARLYREVERB_TAPS; i++)
   {
      unsigned p = (rv->early_pos - rv->early_tap[i]) & rv->early_mask;
      if (n > size - p)
         n = size - p;
   }
   for (ch = 0; ch < 2; ch++)
   {
      for (i = 0; i < EARLYREVERB_COMBS; i++)
         if (n > rv->comb[ch][i].len - rv->comb[ch][i].pos)
            n = rv->comb[ch][i].len - rv->comb[ch][i].pos;
      for (i = 0; i < EARLYREVERB_ALLPASS; i++)
         if (n > rv->allpass[ch][i].len - rv->allpass[ch][i].pos)
            n = rv->allpass[ch][i].len - rv->allpass[ch][i].pos;
   }
   return n;
}

static void earlyreverb_advance(struct earlyreverb_data *rv, unsigned n)
{
   unsigned ch, i;
   if ((rv->predelay_pos += n) == rv->predelay_len)
      rv->predelay_pos = 0;
   rv->early_pos = (rv->early_pos + n) & rv->early_mask;
   for (ch = 0; ch < 2; ch++)
   {
      for (i = 0; i < EARLYREVERB_COMBS; i++)
         if ((rv->comb[ch][i].pos += n) == rv->comb[ch][i].len)
            rv->comb[ch][i].pos = 0;
      for (i = 0; i < EARLYREVERB_ALLPASS; i++)
         if ((rv->allpass[ch][i].pos += n) == rv->allpass[ch][i].len)
            rv->allpass[ch][i].pos = 0;
   }
}

/* Runs feed through one channel's combs, leaving their sum in late. A
 * comb's lowpass waits on its own last frame, so this goes across the
 * combs, with SIMD four frames of each turned into four combs of a
 * frame and back. */
static void earlyreverb_combs(struct earlyreverb_line *comb,
      const float *gain, float damping, const float *feed, float *late,
      unsigned n)
{
   unsigned i, k;
   float undamped = 1.0f - damping;
   float store[EARLYREVERB_COMBS];
   float *line[EARLYREVERB_COMBS];

   for (k = 0; k < EARLYREVERB_COMBS; k++)
   {
      line[k]  = comb[k].buf + comb[k].pos;
      store[k] = comb[k].filter_store;
   }

   /* Added up from zero in the combs' order. */
   for (i = 0; i < n; i++)
      late[i] = 0.0f;
   for (k = 0; k < EARLYREVERB_COMBS; k++)
      for (i = 0; i < n; i++)
         late[i] += line[k][i];

   i = 0;
#if defined(EARLYREVERB_SSE2)
   {
      const __m128 vd   = _mm_set1_ps(damping);
      const __m128 vu   = _mm_set1_ps(undamped);
      const __m128 vg   = _mm_loadu_ps(gain);
      const __m128 vabs = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
      const __m128 vmin = _mm_set1_ps(DSP_FLUSH_MIN);
      __m128 s          = _mm_loadu_ps(store);
      for (; i + 4 <= n; i += 4)
      {
         unsigned f;
         __m128 v[4];
         for (k = 0; k < 4; k++)
            v[k] = _mm_loadu_ps(line[k] + i);
         _MM_TRANSPOSE4_PS(v[0], v[1], v[2], v[3]);
         for (f = 0; f < 4; f++)
         {
            /* Not less than, so that NaN stays. */
            s    = _mm_add_ps(_mm_mul_ps(v[f], vu), _mm_mul_ps(s, vd));
            s    = _mm_and_ps(s, _mm_cmpnlt_ps(_mm_and_ps(s, vabs), vmin));
            v[f] = _mm_add_ps(_mm_set1_ps(feed[i + f]), _mm_mul_ps(s, vg));
            v[f] = _mm_and_ps(v[f],
                  _mm_cmpnlt_ps(_mm_and_ps(v[f], vabs), vmin));
         }
         _MM_TRANSPOSE4_PS(v[0], v[1], v[2], v[3]);
         for (k = 0; k < 4; k++)
            _mm_storeu_ps(line[k] + i, v[k]);
      }
      _mm_storeu_ps(store, s);
   }
#elif defined(EARLYREVERB_NEON)
   {
      const float32x4_t vg   = vld1q_f32(gain);
      const float32x4_t vmin = vdupq_n_f32(DSP_FLUSH_MIN);
      float32x4_t s          = vld1q_f32(store);
      for (; i + 4 <= n; i += 4)
      {
         unsigned f;
         float32x4_t v[4];
         float32x4x2_t a = vtrnq_f32(vld1q_f32(line[0] + i), vld1q_f32(line[1] + i));
         float32x4x2_t b = vtrnq_f32(vld1q_f32(line[2] + i), vld1q_f32(line[3] + i));
         v[0] = vcombine_f32(vget_low_f32(a.val[0]),  vget_low_f32(b.val[0]));
         v[1] = vcombine_f32(vget_low_f32(a.val[1]),  vget_low_f32(b.val[1]));
         v[2] = vcombine_f32(vget_high_f32(a.val[0]), vget_high_f32(b.val[0]));
         v[3] = vcombine_f32(vget_high_f32(a.val[1]), vget_high_f32(b.val[1]));
         for (f = 0; f < 4; f++)
         {
            s    = vaddq_f32(vmulq_n_f32(v[f], undamped), vmulq_n_f32(s, damping));
            s    = vreinterpretq_f32_u32(vbicq_u32(vreinterpretq_u32_f32(s),
                     vcltq_f32(vabsq_f32(s), vmin)));
            v[f] = vaddq_f32(vdupq_n_f32(feed[i + f]), vmulq_f32(s, vg));
            v[f] = vreinterpretq_f32_u32(vbicq_u32(vreinterpretq_u32_f32(v[f]),
                     vcltq_f32(vabsq_f32(v[f]), vmin)));
         }
         a = vtrnq_f32(v[0], v[1]);
         b = vtrnq_f32(v[2], v[3]);
         vst1q_f32(line[0] + i, vcombine_f32(vget_low_f32(a.val[0]),  vget_low_f32(b.val[0])));
         vst1q_f32(line[1] + i, vcombine_f32(vget_low_f32(a.val[1]),  vget_low_f32(b.val[1])));
         vst1q_f32(line[2] + i, vcombine_f32(vget_high_f32(a.val[0]), vget_high_f32(b.val[0])));
         vst1q_f32(line[3] + i, vcombine_f32(vget_high_f32(a.val[1]), vget_high_f32(b.val[1])));
      }
      vst1q_f32(store, s);
   }
#endif
   for (; i < n; i++)
   {
      for (k = 0; k < EARLYREVERB_COMBS; k++)
      {
         store[k]   = dsp_flush(line[k][i] * undamped + store[k] * damping);
         line[k][i] = dsp_flush(feed[i] + store[k] * gain[k]);
      }
   }

   for (k = 0; k < EARLYREVERB_COMBS; k++)
      comb[k].filter_store = store[k];
}

static void earlyreverb_run(struct earlyreverb_data *rv,
      float *samples, unsigned n)
{
   unsigned i, t, ch;
   float early[2][EARLYREVERB_RUN];
   float late[2][EARLYREVERB_RUN];
   float feed[EARLYREVERB_RUN];
   float *pre[2];
   float g          = 0.45f + 0.30f * rv->diffusion;
   float early_mix  = rv->early_mix;
   float late_mix   = rv->late_mix;
   float width      = rv->width;
   float dry        = rv->dry;
   float wet        = rv->wet;

   for (ch = 0; ch < 2; ch++)
   {
      float *line = rv->predelay[ch] + rv->predelay_pos;
      pre[ch]     = rv->early[ch] + rv->early_pos;
      for (i = 0; i < n; i++)
      {
         pre[ch][i]   = line[i];
         line[i]      = samples[2 * i + ch];
         early[ch][i] = 0.0f;
      }
   }

   for (t = 0; t < EARLYREVERB_TAPS; t++)
   {
      unsigned p     = (rv->early_pos - rv->early_tap[t]) & rv->early_mask;
      const float *l = rv->early[0] + p;
      const float *r = rv->early[1] + p;
      float gl       = rv->early_gain_l[t];
      float gr       = rv->early_gain_r[t];
      for (i = 0; i < n; i++)
         early[0][i] += l[i] * gl + r[i] * gr * 0.30f;
      for (i = 0; i < n; i++)
         early[1][i] += r[i] * gr + l[i] * gl * 0.30f;
   }

   for (i = 0; i < n; i++)
      feed[i] = 0.5f * (pre[0][i] + pre[1][i])
         + 0.20f * (early[0][i] + early[1][i]);

   for (ch = 0; ch < 2; ch++)
   {
      float *sum = late[ch];
      earlyreverb_combs(rv->comb[ch], rv->comb_feedback[ch], rv->damping,
            feed, sum, n);
      for (i = 0; i < n; i++)
         sum[i] *= 0.25f;
      for (t = 0; t < EARLYREVERB_ALLPASS; t++)
      {
         float *line = rv->allpass[ch][t].buf + rv->allpass[ch][t].pos;
         for (i = 0; i < n; i++)
         {
            float held = line[i];
            line[i]    = dsp_flush(sum[i] + held * g);
            sum[i]     = held - sum[i];
         }
      }
   }

   for (i = 0; i < n; i++)
   {
      float wet_l        = early_mix * early[0][i] + late_mix * late[0][i];
      float wet_r        = early_mix * early[1][i] + late_mix * late[1][i];
      float mid          = 0.5f * (wet_l + wet_r);
      float side         = 0.5f * (wet_l - wet_r) * width;
      samples[2 * i]     = samples[2 * i]     * dry + (mid + side) * wet;
      samples[2 * i + 1] = samples[2 * i + 1] * dry + (mid - side) * wet;
   }
}

static void earlyreverb_process(void *data, struct dspfilter_output *output,
      const struct dspfilter_input *input)
{
   struct earlyreverb_data *rv = (struct earlyreverb_data*)data;
   float *samples              = input->samples;
   unsigned left               = input->frames;

   output->samples             = input->samples;
   output->frames              = input->frames;

   while (left)
   {
      unsigned n = earlyreverb_run_len(rv, left);
      earlyreverb_run(rv, samples, n);
      earlyreverb_advance(rv, n);
      samples += 2 * n;
      left    -= n;
   }
}

static INLINE int64_t earlyreverb_rsh(int64_t v, unsigned s)
{
   return dsp_round_shift(v, s);
}

static INLINE int32_t earlyreverb_sat(int64_t v)
{
   if (v > EARLYREVERB_I16_LIMIT)
      return EARLYREVERB_I16_LIMIT;
   if (v < -EARLYREVERB_I16_LIMIT)
      return -EARLYREVERB_I16_LIMIT;
   return (int32_t)v;
}

static void earlyreverb_run_i16(struct earlyreverb_data *rv,
      int16_t *samples, unsigned n)
{
   unsigned i, t, ch;
   int64_t acc[2][EARLYREVERB_RUN];
   int32_t early[2][EARLYREVERB_RUN];
   int32_t late[2][EARLYREVERB_RUN];
   int32_t feed[EARLYREVERB_RUN];
   int16_t *pre[2];
   int32_t g = rv->allpass_g_q30;

   for (ch = 0; ch < 2; ch++)
   {
      int16_t *line = rv->predelay_i[ch] + rv->predelay_pos;
      pre[ch]       = rv->early_i[ch] + rv->early_pos;
      for (i = 0; i < n; i++)
      {
         pre[ch][i] = line[i];
         line[i]    = samples[2 * i + ch];
         acc[ch][i] = 0;
      }
   }

   for (t = 0; t < EARLYREVERB_TAPS; t++)
   {
      unsigned p       = (rv->early_pos - rv->early_tap[t]) & rv->early_mask;
      const int16_t *l = rv->early_i[0] + p;
      const int16_t *r = rv->early_i[1] + p;
      int32_t gl       = rv->early_gain_l_q16[t];
      int32_t gr       = rv->early_gain_r_q16[t];
      int32_t cl       = rv->early_cross_l_q16[t];
      int32_t cr       = rv->early_cross_r_q16[t];
      /* The gains are fixed, and the two of a sum come to 0.76 at most:
       * it fits in 32 bits. */
      for (i = 0; i < n; i++)
         acc[0][i] += l[i] * gl + r[i] * cr;
      for (i = 0; i < n; i++)
         acc[1][i] += r[i] * gr + l[i] * cl;
   }

   for (i = 0; i < n; i++)
   {
      /* s16 x Q16 -> Q8. */
      early[0][i] = earlyreverb_sat(earlyreverb_rsh(acc[0][i], 8));
      early[1][i] = earlyreverb_sat(earlyreverb_rsh(acc[1][i], 8));

      /* 0.5 * (pre_l + pre_r) + 0.20 * (early_l + early_r), in Q8. */
      feed[i]     = earlyreverb_sat(((int64_t)pre[0][i] + pre[1][i]) * 128
            + earlyreverb_rsh(((int64_t)early[0][i] + early[1][i]) * 13107, 16));
   }

   for (ch = 0; ch < 2; ch++)
   {
      int32_t *line[EARLYREVERB_COMBS];
      int32_t store[EARLYREVERB_COMBS];
      int32_t *sum     = late[ch];
      int32_t damped   = rv->damping_q30;
      int32_t undamped = rv->undamped_q30;

      for (t = 0; t < EARLYREVERB_COMBS; t++)
      {
         line[t]  = rv->comb[ch][t].buf_i + rv->comb[ch][t].pos;
         store[t] = rv->comb[ch][t].filter_store_i;
      }
      /* Across the combs, as in earlyreverb_combs(). */
      for (i = 0; i < n; i++)
      {
         int64_t total = 0;
         for (t = 0; t < EARLYREVERB_COMBS; t++)
         {
            int32_t held = line[t][i];
            store[t]     = earlyreverb_sat(earlyreverb_rsh(
                     (int64_t)held * undamped + (int64_t)store[t] * damped, 30));
            line[t][i]   = earlyreverb_sat((int64_t)feed[i] + earlyreverb_rsh(
                     (int64_t)store[t] * rv->comb_feedback_q30[ch][t], 30));
            total       += held;
         }
         sum[i] = earlyreverb_sat(earlyreverb_rsh(total, 2));
      }
      for (t = 0; t < EARLYREVERB_COMBS; t++)
         rv->comb[ch][t].filter_store_i = store[t];

      for (t = 0; t < EARLYREVERB_ALLPASS; t++)
      {
         int32_t *at = rv->allpass[ch][t].buf_i + rv->allpass[ch][t].pos;
         for (i = 0; i < n; i++)
         {
            int32_t held = at[i];
            at[i]        = earlyreverb_sat((int64_t)sum[i]
                  + earlyreverb_rsh((int64_t)held * g, 30));
            sum[i]       = earlyreverb_sat((int64_t)held - sum[i]);
         }
      }
   }

   for (i = 0; i < n; i++)
   {
      int32_t wet[2], mid, side;
      for (ch = 0; ch < 2; ch++)
         wet[ch] = earlyreverb_sat(earlyreverb_rsh(
                  (int64_t)early[ch][i] * rv->early_mix_q16
                  + (int64_t)late[ch][i] * rv->late_mix_q16, 16));

      mid    = earlyreverb_sat(earlyreverb_rsh((int64_t)wet[0] + wet[1], 1));
      side   = earlyreverb_sat(earlyreverb_rsh(((int64_t)wet[0] - wet[1])
               * rv->width_q16, 17));
      wet[0] = earlyreverb_sat((int64_t)mid + side);
      wet[1] = earlyreverb_sat((int64_t)mid - side);

      /* dry (s16) and wet (Q8) mixed with Q16 gains, back to s16. */
      for (ch = 0; ch < 2; ch++)
      {
         int64_t v = earlyreverb_rsh(
               (int64_t)samples[2 * i + ch] * rv->dry_q16 * 256
               + (int64_t)wet[ch] * rv->wet_q16, 24);
         samples[2 * i + ch] = (int16_t)(v > 32767 ? 32767
               : (v < -32768 ? -32768 : v));
      }
   }
}

static void earlyreverb_process_i16(void *data,
      struct dspfilter_output_i16 *output,
      const struct dspfilter_input_i16 *input)
{
   struct earlyreverb_data *rv = (struct earlyreverb_data*)data;
   int16_t *samples            = input->samples;
   unsigned left               = input->frames;

   output->samples             = input->samples;
   output->frames              = input->frames;

   while (left)
   {
      unsigned n = earlyreverb_run_len(rv, left);
      earlyreverb_run_i16(rv, samples, n);
      earlyreverb_advance(rv, n);
      samples += 2 * n;
      left    -= n;
   }
}

static void earlyreverb_free(void *data)
{
   struct earlyreverb_data *rv = (struct earlyreverb_data*)data;
   if (!rv)
      return;
   free(rv->arena);
   free(rv);
}

/* Ordered so NaN, which compares false against everything, lands on lo
 * rather than passing through into the lengths and Q conversions. */
static float earlyreverb_clampf(float x, float lo, float hi)
{
   return (x >= lo) ? ((x <= hi) ? x : hi) : lo;
}

static int32_t earlyreverb_q(float v, unsigned bits)
{
   return (int32_t)floor((double)v * (double)((int32_t)1 << bits) + 0.5);
}

static void *earlyreverb_init(const struct dspfilter_info *info,
      const struct dspfilter_config *config, void *userdata)
{
   static const float early_ms[EARLYREVERB_TAPS] =
      { 5.3f, 8.7f, 13.1f, 17.9f, 24.7f, 31.3f, 41.1f, 53.7f };
   static const float early_gain[EARLYREVERB_TAPS] =
      { 0.62f, 0.49f, 0.39f, 0.31f, 0.25f, 0.20f, 0.16f, 0.12f };
   static const float comb_ms[EARLYREVERB_COMBS] =
      { 25.31f, 26.94f, 28.96f, 30.75f };
   static const float ap_ms[EARLYREVERB_ALLPASS] =
      { 12.61f, 10.00f };

   float predelay_ms, room_size, decay_sec, damping, diffusion;
   float early_mix, late_mix, width, drywet, sr;
   unsigned ch, i, early_len, early_size;
   size_t total, total_i32, total_i16;
   float *cur;
   int32_t *cur_i32;
   int16_t *cur_i16;
   struct earlyreverb_data *rv;

   if (!info || info->input_rate <= 1.0f)
      return NULL;

   config->get_float(userdata, "predelay_ms", &predelay_ms, 18.0f);
   config->get_float(userdata, "room_size", &room_size, 1.0f);
   config->get_float(userdata, "decay_sec", &decay_sec, 2.6f);
   config->get_float(userdata, "damping", &damping, 0.42f);
   config->get_float(userdata, "diffusion", &diffusion, 0.72f);
   config->get_float(userdata, "early_mix", &early_mix, 0.42f);
   config->get_float(userdata, "late_mix", &late_mix, 0.78f);
   config->get_float(userdata, "width", &width, 1.15f);
   config->get_float(userdata, "drywet", &drywet, 0.35f);

   predelay_ms = earlyreverb_clampf(predelay_ms, 0.0f, 250.0f);
   room_size   = earlyreverb_clampf(room_size, 0.45f, 2.25f);
   decay_sec   = earlyreverb_clampf(decay_sec, 0.20f, 20.0f);
   damping     = earlyreverb_clampf(damping, 0.0f, 0.98f);
   diffusion   = earlyreverb_clampf(diffusion, 0.0f, 1.0f);
   early_mix   = earlyreverb_clampf(early_mix, 0.0f, 1.5f);
   late_mix    = earlyreverb_clampf(late_mix, 0.0f, 1.5f);
   width       = earlyreverb_clampf(width, 0.0f, 2.0f);
   drywet      = earlyreverb_clampf(drywet, 0.0f, 1.0f);

   if (!(rv = (struct earlyreverb_data*)calloc(1, sizeof(*rv))))
      return NULL;

   rv->dry       = 1.0f - drywet;
   rv->wet       = drywet;
   rv->early_mix = early_mix;
   rv->late_mix  = late_mix;
   rv->width     = width;
   rv->damping   = damping;
   rv->diffusion = diffusion;

   sr               = info->input_rate;
   rv->predelay_len = (unsigned)(predelay_ms * 0.001f * sr + 0.5f);
   if (rv->predelay_len < 1)
      rv->predelay_len = 1;

   early_len = (unsigned)(0.090f * room_size * sr + 8.0f);
   if (early_len < 64)
      early_len = 64;
   /* The early-reflection ring is rounded up to a power of two so the
    * taps index it with a mask; every tap stays below early_len. */
   early_size = 64;
   while (early_size < early_len)
      early_size <<= 1;
   rv->early_mask = early_size - 1;
   rv->run_max    = EARLYREVERB_RUN;

   for (i = 0; i < EARLYREVERB_TAPS; i++)
   {
      unsigned tap = (unsigned)(early_ms[i] * 0.001f * room_size * sr + 0.5f);
      if (tap >= early_len)
         tap = early_len - 1;
      if (tap < 1)
         tap = 1;
      rv->early_tap[i] = tap;
      if (rv->run_max > early_size - tap)
         rv->run_max   = early_size - tap;

      /* Alternating energy distribution decorrelates the stereo ERs. */
      if ((i & 1) == 0)
      {
         rv->early_gain_l[i] = early_gain[i];
         rv->early_gain_r[i] = early_gain[i] * 0.72f;
      }
      else
      {
         rv->early_gain_l[i] = early_gain[i] * 0.72f;
         rv->early_gain_r[i] = early_gain[i];
      }
   }

   total = 2 * (size_t)rv->predelay_len + 2 * (size_t)early_size;
   for (ch = 0; ch < 2; ch++)
   {
      for (i = 0; i < EARLYREVERB_COMBS; i++)
      {
         float spread_ms = ch ? (0.73f + 0.17f * (float)i) : 0.0f;
         float delay_ms  = (comb_ms[i] + spread_ms) * room_size;
         unsigned len    = (unsigned)(delay_ms * 0.001f * sr + 0.5f);
         float delay_sec;

         if (len < 2)
            len = 2;
         rv->comb[ch][i].len = len;
         total              += len;

         delay_sec = (float)len / sr;
         rv->comb_feedback[ch][i] = earlyreverb_clampf(
               (float)pow(10.0, (-3.0f * delay_sec) / decay_sec),
               0.0f, 0.985f);
      }

      for (i = 0; i < EARLYREVERB_ALLPASS; i++)
      {
         float spread_ms = ch ? (0.31f + 0.11f * (float)i) : 0.0f;
         unsigned len    = (unsigned)((ap_ms[i] + spread_ms) * 0.001f *
               room_size * sr + 0.5f);
         if (len < 2)
            len = 2;
         rv->allpass[ch][i].len = len;
         total                 += len;
      }
   }

   /* Floats first, then the int32 comb/allpass lines, then the int16
    * pre-delay and early rings; each region is naturally aligned. */
   total_i16 = 2 * (size_t)rv->predelay_len + 2 * (size_t)early_size;
   total_i32 = total - total_i16;
   if (!(rv->arena = (uint8_t*)calloc(1, total * sizeof(float)
               + total_i32 * sizeof(int32_t) + total_i16 * sizeof(int16_t))))
   {
      free(rv);
      return NULL;
   }

   cur     = (float*)rv->arena;
   cur_i32 = (int32_t*)(rv->arena + total * sizeof(float));
   cur_i16 = (int16_t*)(rv->arena + total * sizeof(float)
         + total_i32 * sizeof(int32_t));
   for (ch = 0; ch < 2; ch++)
   {
      rv->predelay[ch] = cur;
      cur             += rv->predelay_len;
      rv->early[ch]    = cur;
      cur             += early_size;
      rv->predelay_i[ch] = cur_i16;
      cur_i16           += rv->predelay_len;
      rv->early_i[ch]    = cur_i16;
      cur_i16           += early_size;
      for (i = 0; i < EARLYREVERB_COMBS; i++)
      {
         rv->comb[ch][i].buf   = cur;
         cur                  += rv->comb[ch][i].len;
         rv->comb[ch][i].buf_i = cur_i32;
         cur_i32              += rv->comb[ch][i].len;
      }
      for (i = 0; i < EARLYREVERB_ALLPASS; i++)
      {
         rv->allpass[ch][i].buf   = cur;
         cur                     += rv->allpass[ch][i].len;
         rv->allpass[ch][i].buf_i = cur_i32;
         cur_i32                 += rv->allpass[ch][i].len;
      }
      for (i = 0; i < EARLYREVERB_COMBS; i++)
         rv->comb_feedback_q30[ch][i] = earlyreverb_q(
               rv->comb_feedback[ch][i], 30);
   }

   for (i = 0; i < EARLYREVERB_TAPS; i++)
   {
      rv->early_gain_l_q16[i]  = earlyreverb_q(rv->early_gain_l[i], 16);
      rv->early_gain_r_q16[i]  = earlyreverb_q(rv->early_gain_r[i], 16);
      rv->early_cross_l_q16[i] = earlyreverb_q(rv->early_gain_l[i] * 0.30f, 16);
      rv->early_cross_r_q16[i] = earlyreverb_q(rv->early_gain_r[i] * 0.30f, 16);
   }
   rv->damping_q30   = earlyreverb_q(rv->damping, 30);
   rv->undamped_q30  = earlyreverb_q(1.0f - rv->damping, 30);
   rv->allpass_g_q30 = earlyreverb_q(0.45f + 0.30f * rv->diffusion, 30);
   rv->dry_q16       = earlyreverb_q(rv->dry, 16);
   rv->wet_q16       = earlyreverb_q(rv->wet, 16);
   rv->early_mix_q16 = earlyreverb_q(rv->early_mix, 16);
   rv->late_mix_q16  = earlyreverb_q(rv->late_mix, 16);
   rv->width_q16     = earlyreverb_q(rv->width, 16);

   return rv;
}

static const struct dspfilter_implementation earlyreverb_plug = {
   earlyreverb_init,
   earlyreverb_process,
   earlyreverb_free,

   DSPFILTER_API_VERSION,
   "Early Reflection Reverb",
   "earlyreverb",

   earlyreverb_process_i16,
};

#ifdef HAVE_FILTERS_BUILTIN
#define dspfilter_get_implementation earlyreverb_dspfilter_get_implementation
#endif

const struct dspfilter_implementation *dspfilter_get_implementation(dspfilter_simd_mask_t mask)
{
   (void)mask;
   return &earlyreverb_plug;
}

#undef dspfilter_get_implementation
