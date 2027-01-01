/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (overdrive.c).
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

/* int16 path: the shaper is a table of the float curve over
 * [-16, 16) in Q20 input units, 128 points per unit, read with linear
 * interpolation; signals run in Q28 (1.0 = full scale). */
#define OVERDRIVE_LUT_SHIFT 13
#define OVERDRIVE_LUT_SIZE  4096
#define OVERDRIVE_LUT_SPAN  (16 << 20)

/* Float path: the shaper over the clamped drive, 128 points per unit with
 * one of them on silence, which stays exactly silent. From the nearest
 * point the rest of the way is a series: a tanh's derivatives are all
 * polynomials in its own value. */
#define OVERDRIVE_CLIP       12.0f
#define OVERDRIVE_POINTS     128
#define OVERDRIVE_CURVE_MID  (12 * OVERDRIVE_POINTS)
#define OVERDRIVE_RUN        48

struct overdrive_data
{
   /* Asymmetry is a bias into the tanh, with the bias's own output
    * subtracted and the small-signal gain restored, so the curve stays
    * monotonic at any drive. Kept in double so silence maps to exactly
    * zero. */
   double bias;
   double bias_out;
   double bias_norm;

   /* Float path: the tanh at each point, and what is made of it. */
   float curve[2 * OVERDRIVE_CURVE_MID + 1][2];

   /* int16 path: shaper table, coefficients and state. */
   int32_t lut[OVERDRIVE_LUT_SIZE + 1];
   int32_t drive_q20;
   int32_t bias_q20;
   int32_t dc_r_q30;
   int32_t tone_alpha_q30;
   int32_t level_q24;
   int32_t mix_q16;
   int32_t prev_in_i[2];
   int32_t prev_hp_i[2];
   int32_t tone_lp_i[2];

   float drive;
   float tone_alpha;
   float mix;
   float level;
   float dc_r;
   float prev_in[2];
   float prev_hp[2];
   float tone_lp[2];
};

static void overdrive_run(struct overdrive_data *od,
      float *samples, unsigned n)
{
   unsigned i;
   float shaped[OVERDRIVE_RUN * 2];
   float off[OVERDRIVE_RUN * 2];
   float t[OVERDRIVE_RUN * 2];
   int32_t at[OVERDRIVE_RUN * 2];
   unsigned len     = n * 2;
   float drive      = od->drive;
   float norm       = (float)od->bias_norm;
   float dc_r       = od->dc_r;
   float alpha      = od->tone_alpha;
   float level      = od->level;
   float mix        = od->mix;
   float in_l       = od->prev_in[0], in_r = od->prev_in[1];
   float hp_l       = od->prev_hp[0], hp_r = od->prev_hp[1];
   float lp_l       = od->tone_lp[0], lp_r = od->tone_lp[1];

   for (i = 0; i < len; i++)
   {
      /* Ordered so NaN lands on a limit: this makes an index. */
      float driven = samples[i] * drive;
      driven       = (driven > -OVERDRIVE_CLIP) ? driven : -OVERDRIVE_CLIP;
      driven       = (driven <  OVERDRIVE_CLIP) ? driven :  OVERDRIVE_CLIP;
      at[i]        = (int32_t)(driven * OVERDRIVE_POINTS
            + (OVERDRIVE_CURVE_MID + 0.5f));
      off[i]       = driven - (float)(at[i] - OVERDRIVE_CURVE_MID)
         * (1.0f / OVERDRIVE_POINTS);
   }
   for (i = 0; i < len; i++)
   {
      t[i]         = od->curve[at[i]][0];
      shaped[i]    = od->curve[at[i]][1];
   }
   for (i = 0; i < len; i++)
   {
      float d      = off[i];
      float slope  = (1.0f - t[i] * t[i]) * norm;
      shaped[i]   += slope * d * (1.0f + d
            * ((t[i] * t[i] - 1.0f / 3.0f) * d - t[i]));
   }

   for (i = 0; i < len; i += 2)
   {
      float l, r;
      /* DC blocker for the offset the asymmetric curve introduces. */
      hp_l         = shaped[i]     - in_l + dc_r * hp_l;
      hp_r         = shaped[i + 1] - in_r + dc_r * hp_r;
      in_l         = shaped[i];
      in_r         = shaped[i + 1];

      /* One-pole low-pass tone stage with a small direct component. */
      lp_l        += alpha * (hp_l - lp_l);
      lp_r        += alpha * (hp_r - lp_r);
      l            = (0.30f * hp_l + 0.70f * lp_l) * level;
      r            = (0.30f * hp_r + 0.70f * lp_r) * level;

      samples[i]     += (l - samples[i])     * mix;
      samples[i + 1] += (r - samples[i + 1]) * mix;
   }

   od->prev_in[0] = in_l;
   od->prev_in[1] = in_r;
   od->prev_hp[0] = dsp_flush(hp_l);
   od->prev_hp[1] = dsp_flush(hp_r);
   od->tone_lp[0] = dsp_flush(lp_l);
   od->tone_lp[1] = dsp_flush(lp_r);
}

static void overdrive_process(void *data, struct dspfilter_output *output,
      const struct dspfilter_input *input)
{
   float *samples  = input->samples;
   unsigned left   = input->frames;

   output->samples = input->samples;
   output->frames  = input->frames;

   while (left)
   {
      unsigned n   = (left < OVERDRIVE_RUN) ? left : OVERDRIVE_RUN;
      overdrive_run((struct overdrive_data*)data, samples, n);
      samples     += n * 2;
      left        -= n;
   }
}

/* Round-half-away-from-zero arithmetic shift (see dsp_round.h). */
static INLINE int64_t overdrive_rsh(int64_t v, unsigned s)
{
   return dsp_round_shift(v, s);
}

static INLINE int32_t overdrive_shape_i(const struct overdrive_data *od,
      int32_t v_q20)
{
   uint32_t pos  = (uint32_t)(v_q20 + OVERDRIVE_LUT_SPAN);
   uint32_t idx  = pos >> OVERDRIVE_LUT_SHIFT;
   int32_t  frac = (int32_t)(pos & ((1u << OVERDRIVE_LUT_SHIFT) - 1u));
   int32_t  a    = od->lut[idx];
   return a + (int32_t)overdrive_rsh(
         (int64_t)(od->lut[idx + 1] - a) * frac, OVERDRIVE_LUT_SHIFT);
}

static void overdrive_process_i16(void *data,
      struct dspfilter_output_i16 *output,
      const struct dspfilter_input_i16 *input)
{
   unsigned i, ch;
   struct overdrive_data *od = (struct overdrive_data*)data;
   int16_t *samples          = input->samples;
   const int32_t clip        = 12 << 20;

   output->samples           = input->samples;
   output->frames            = input->frames;

   for (i = 0; i < input->frames; i++, samples += 2)
   {
      for (ch = 0; ch < 2; ch++)
      {
         int32_t u, shaped, hp;
         int64_t wet, dry, out;
         int32_t x = samples[ch];

         u = (int32_t)overdrive_rsh((int64_t)x * od->drive_q20, 15);
         if (u < -clip)
            u = -clip;
         else if (u > clip)
            u = clip;
         shaped = overdrive_shape_i(od, u + od->bias_q20);

         hp                 = shaped - od->prev_in_i[ch] + (int32_t)
            overdrive_rsh((int64_t)od->dc_r_q30 * od->prev_hp_i[ch], 30);
         od->prev_in_i[ch]  = shaped;
         od->prev_hp_i[ch]  = hp;

         od->tone_lp_i[ch] += (int32_t)overdrive_rsh(
               (int64_t)od->tone_alpha_q30 * (hp - od->tone_lp_i[ch]), 30);

         /* 0.30 * hp + 0.70 * tone, both Q30 constants. */
         wet = overdrive_rsh((int64_t)322122547 * hp
               + (int64_t)751619277 * od->tone_lp_i[ch], 30);
         wet = overdrive_rsh(wet * od->level_q24, 24);

         dry = (int64_t)x * 8192;
         out = dry + overdrive_rsh((wet - dry) * od->mix_q16, 16);
         out = overdrive_rsh(out, 13);
         if      (out >  32767)
            out =  32767;
         else if (out < -32768)
            out = -32768;
         samples[ch] = (int16_t)out;
      }
   }
}

static void overdrive_free(void *data)
{
   free(data);
}

/* Ordered so NaN, which compares false against everything, lands on lo
 * rather than passing through into the Q20/Q30 conversions below. */
static float overdrive_clampf(float x, float lo, float hi)
{
   return (x >= lo) ? ((x <= hi) ? x : hi) : lo;
}

static float overdrive_db_to_gain(float db)
{
   return (float)pow(10.0, db * 0.05f);
}

static void *overdrive_init(const struct dspfilter_info *info,
      const struct dspfilter_config *config, void *userdata)
{
   float drive_db, tone_hz, mix, level_db, asymmetry, sr, omega;
   double t;
   unsigned i;
   struct overdrive_data *od;

   if (!info || info->input_rate <= 1.0f)
      return NULL;

   if (!(od = (struct overdrive_data*)calloc(1, sizeof(*od))))
      return NULL;

   config->get_float(userdata, "drive_db", &drive_db, 18.0f);
   config->get_float(userdata, "tone_hz", &tone_hz, 6500.0f);
   config->get_float(userdata, "drywet", &mix, 1.0f);
   config->get_float(userdata, "level_db", &level_db, -4.0f);
   config->get_float(userdata, "asymmetry", &asymmetry, 0.12f);

   sr             = info->input_rate;
   tone_hz        = overdrive_clampf(tone_hz, 200.0f, sr * 0.45f);
   omega          = 2.0f * 3.14159265358979323846f * tone_hz / sr;

   od->drive      = overdrive_db_to_gain(overdrive_clampf(drive_db, 0.0f, 42.0f));
   od->tone_alpha = 1.0f - (float)exp(-omega);
   od->mix        = overdrive_clampf(mix, 0.0f, 1.0f);
   od->level      = overdrive_db_to_gain(overdrive_clampf(level_db, -30.0f, 12.0f));
   od->dc_r       = 0.995f;

   /* tanh(x + b) - tanh(b), scaled by 1 / (1 - tanh(b)^2), expands to
    * x - tanh(b) x^2 + ..., so tanh(b) = -0.15 * asymmetry keeps the
    * even-harmonic balance of the asymmetry control. */
   t              = -0.15 * overdrive_clampf(asymmetry, 0.0f, 1.0f);
   od->bias       = 0.5 * log((1.0 + t) / (1.0 - t));
   od->bias_out   = tanh(od->bias);
   od->bias_norm  = 1.0 / (1.0 - od->bias_out * od->bias_out);

   od->drive_q20      = (int32_t)floor((double)od->drive * 1048576.0 + 0.5);
   od->bias_q20       = (int32_t)floor(od->bias * 1048576.0 + 0.5);
   od->dc_r_q30       = (int32_t)floor((double)od->dc_r * 1073741824.0 + 0.5);
   od->tone_alpha_q30 = (int32_t)floor((double)od->tone_alpha * 1073741824.0 + 0.5);
   od->level_q24      = (int32_t)floor((double)od->level * 16777216.0 + 0.5);
   od->mix_q16        = (int32_t)floor((double)od->mix * 65536.0 + 0.5);
   for (i = 0; i <= 2 * OVERDRIVE_CURVE_MID; i++)
   {
      t               = tanh(((double)i - OVERDRIVE_CURVE_MID)
            / OVERDRIVE_POINTS + od->bias);
      od->curve[i][0] = (float)t;
      od->curve[i][1] = (float)((t - od->bias_out) * od->bias_norm);
   }
   for (i = 0; i <= OVERDRIVE_LUT_SIZE; i++)
      od->lut[i] = (int32_t)floor((tanh(-16.0 + (double)i / 128.0)
            - od->bias_out) * od->bias_norm * 268435456.0 + 0.5);

   return od;
}

static const struct dspfilter_implementation overdrive_plug = {
   overdrive_init,
   overdrive_process,
   overdrive_free,

   DSPFILTER_API_VERSION,
   "Distortion / Overdrive",
   "overdrive",

   overdrive_process_i16,
};

#ifdef HAVE_FILTERS_BUILTIN
#define dspfilter_get_implementation overdrive_dspfilter_get_implementation
#endif

const struct dspfilter_implementation *dspfilter_get_implementation(dspfilter_simd_mask_t mask)
{
   (void)mask;
   return &overdrive_plug;
}

#undef dspfilter_get_implementation
