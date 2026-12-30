/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (phaser.c).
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
#include <string.h>

#include <retro_inline.h>
#include <retro_miscellaneous.h>
#include <retro_math.h>
#include <libretro_dspfilter.h>

#include "dsp_flush.h"
#include "dsp_round.h"

#define PHASER_LFO_SHAPE 4.0
#define PHASER_LFO_SKIP_SAMPLES 20

/* The LFO gain curve is tabulated over one LFO cycle and read with linear
 * interpolation from a 64-bit phase accumulator. On the int16 path the
 * allpass chain runs in Q4 (1 LSB of s16 = 16) with Q30 gains. At the
 * LFO trough the stage gain reaches 1 and each stage briefly integrates,
 * so the state is given 2048 times full scale before it saturates. */
#define PHASER_LUT_BITS  12
#define PHASER_LUT_SIZE  (1 << PHASER_LUT_BITS)
#define PHASER_I16_LIMIT ((int32_t)1 << 30)

struct phaser_data
{
   /* LFO phase and step in 2^-64 turns. */
   uint64_t lfo_phase;
   uint64_t lfo_step;

   /* Gain curve. */
   int32_t lut_q30[PHASER_LUT_SIZE + 1];
   /* int16 path: allpass state and coefficients. */
   int32_t old_i[2][24];
   int32_t fbout_i[2];
   int32_t gain_q30;
   int32_t fb_q30;
   int32_t drywet_q16;
   unsigned skip;

   float fb;
   float depth;
   float drywet;
   float old[24][2];
   float fbout[2];

   int stages;
};

static void phaser_free(void *data)
{
   free(data);
}

static INLINE int64_t phaser_rsh(int64_t v, unsigned s)
{
   return dsp_round_shift(v, s);
}

/* The stage gain is refreshed on every PHASER_LFO_SKIP_SAMPLES-th frame,
 * from the phase that frame has moved on to. Returns how many of the
 * frames left it holds for, which are then behind it. */
static unsigned phaser_run(struct phaser_data *ph, unsigned left)
{
   unsigned n = PHASER_LFO_SKIP_SAMPLES - ph->skip;
   if (n > left)
      n = left;
   if (ph->skip == 0)
   {
      uint64_t phase = ph->lfo_phase + ph->lfo_step;
      unsigned idx   = (unsigned)(phase >> (64 - PHASER_LUT_BITS));
      int64_t  frac  = (int64_t)((phase >> (48 - PHASER_LUT_BITS)) & 0xFFFF);
      ph->gain_q30   = ph->lut_q30[idx] + (int32_t)phaser_rsh(
            (int64_t)(ph->lut_q30[idx + 1] - ph->lut_q30[idx]) * frac, 16);
   }
   ph->lfo_phase += ph->lfo_step * n;
   if ((ph->skip += n) == PHASER_LFO_SKIP_SAMPLES)
      ph->skip    = 0;
   return n;
}

static void phaser_process(void *data, struct dspfilter_output *output,
      const struct dspfilter_input *input)
{
   int s;
   unsigned c;
   struct phaser_data *ph = (struct phaser_data*)data;
   float *out             = input->samples;
   unsigned left          = input->frames;
   float feedback         = ph->fb * 0.01f;
   float wet              = ph->drywet;
   float dry              = 1.0f - ph->drywet;
   float back_l           = ph->fbout[0];
   float back_r           = ph->fbout[1];

   output->samples        = input->samples;
   output->frames         = input->frames;

   while (left)
   {
      unsigned n = phaser_run(ph, left);
      float gain = (float)ph->gain_q30 * (1.0f / 1073741824.0f);
      left      -= n;
      for (; n; n--, out += 2)
      {
         float l = out[0] + back_l * feedback;
         float r = out[1] + back_r * feedback;
         for (s = 0; s < ph->stages; s++)
         {
            float held_l  = ph->old[s][0];
            float held_r  = ph->old[s][1];
            float next_l  = gain * held_l + l;
            float next_r  = gain * held_r + r;
            ph->old[s][0] = next_l;
            ph->old[s][1] = next_r;
            l             = held_l - gain * next_l;
            r             = held_r - gain * next_r;
         }
         back_l = l;
         back_r = r;
         out[0] = l * wet + out[0] * dry;
         out[1] = r * wet + out[1] * dry;
      }
   }

   ph->fbout[0] = dsp_flush(back_l);
   ph->fbout[1] = dsp_flush(back_r);
   for (s = 0; s < ph->stages; s++)
      for (c = 0; c < 2; c++)
         ph->old[s][c] = dsp_flush(ph->old[s][c]);
}

static INLINE int32_t phaser_sat(int64_t v)
{
   if (v > PHASER_I16_LIMIT)
      return PHASER_I16_LIMIT;
   if (v < -PHASER_I16_LIMIT)
      return -PHASER_I16_LIMIT;
   return (int32_t)v;
}

/* A fraction of a turn in [0, 1) as 2^-64 turns, built 32 bits at a
 * time so no precision is lost to the double's exponent range. */
static uint64_t phaser_turns_q64(double t)
{
   double hi = floor(t * 4294967296.0);
   double lo = floor((t * 4294967296.0 - hi) * 4294967296.0 + 0.5);
   if (lo >= 4294967296.0)
   {
      hi += 1.0;
      lo  = 0.0;
   }
   return ((uint64_t)(uint32_t)hi << 32) + (uint64_t)lo;
}

static void phaser_process_i16(void *data, struct dspfilter_output_i16 *output,
      const struct dspfilter_input_i16 *input)
{
   unsigned i, c;
   int s;
   struct phaser_data *ph = (struct phaser_data*)data;
   int16_t *out           = input->samples;
   unsigned left          = input->frames;

   output->samples        = input->samples;
   output->frames         = input->frames;

   while (left)
   {
      unsigned n = phaser_run(ph, left);
      left      -= n;
      for (i = 0; i < n; i++, out += 2)
      {
         int32_t in[2], m[2];

         in[0] = (int32_t)out[0] * 16;
         in[1] = (int32_t)out[1] * 16;
         for (c = 0; c < 2; c++)
            m[c] = phaser_sat((int64_t)in[c]
                  + phaser_rsh((int64_t)ph->fbout_i[c] * ph->fb_q30, 30));

         for (s = 0; s < ph->stages; s++)
         {
            for (c = 0; c < 2; c++)
            {
               int32_t tmp      = ph->old_i[c][s];
               ph->old_i[c][s]  = phaser_sat(phaser_rsh(
                        (int64_t)ph->gain_q30 * tmp, 30) + m[c]);
               m[c]             = phaser_sat((int64_t)tmp - phaser_rsh(
                        (int64_t)ph->gain_q30 * ph->old_i[c][s], 30));
            }
         }

         for (c = 0; c < 2; c++)
         {
            int64_t v;
            ph->fbout_i[c] = m[c];
            v = phaser_rsh((int64_t)m[c] * ph->drywet_q16
                  + (int64_t)in[c] * (65536 - ph->drywet_q16), 20);
            out[c] = (int16_t)(v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
         }
      }
   }
}

/* Ordered so NaN, which compares false against everything, lands on lo. */
static float phaser_clampf(float x, float lo, float hi)
{
   return (x >= lo) ? ((x <= hi) ? x : hi) : lo;
}

static void *phaser_init(const struct dspfilter_info *info,
      const struct dspfilter_config *config, void *userdata)
{
   float lfo_freq, lfo_start_phase, lfoskip, phase;
   struct phaser_data *ph = (struct phaser_data*)calloc(1, sizeof(*ph));
   if (!ph)
      return NULL;
   /* 0 is what the rate is when the audio device never opened. */
   if (!info || info->input_rate < 1)
   {
      free(ph);
      return NULL;
   }

   config->get_float(userdata, "lfo_freq", &lfo_freq, 0.4f);
   config->get_float(userdata, "lfo_start_phase", &lfo_start_phase, 0.0f);
   config->get_float(userdata, "feedback", &ph->fb, 0.0f);
   config->get_float(userdata, "depth", &ph->depth, 0.4f);
   config->get_float(userdata, "dry_wet", &ph->drywet, 0.5f);
   config->get_int(userdata, "stages", &ph->stages, 2);

   if (ph->stages < 1)
      ph->stages = 1;
   else if (ph->stages > 24)
      ph->stages = 24;

   /* feedback is a percentage; depth and dry_wet are fractions. All three
    * are quantized to Q30 or Q16 below. */
   lfo_freq        = phaser_clampf(lfo_freq, 0.0f, 100.0f);
   lfo_start_phase = phaser_clampf(lfo_start_phase, 0.0f, 360.0f);
   ph->fb          = phaser_clampf(ph->fb, -100.0f, 100.0f);
   ph->depth       = phaser_clampf(ph->depth, 0.0f, 1.0f);
   ph->drywet      = phaser_clampf(ph->drywet, 0.0f, 1.0f);

   lfoskip = lfo_freq * 2.0 * M_PI / info->input_rate;
   phase   = lfo_start_phase * M_PI / 180.0;

   {
      unsigned k;
      double turns, t0;
      /* The angle is held in 2^-64 turns: it neither drifts nor gets
       * coarser however long this runs. */
      turns         = lfoskip / (2.0 * M_PI);
      turns        -= floor(turns);
      ph->lfo_step  = phaser_turns_q64(turns);
      t0            = phase / (2.0 * M_PI);
      t0           -= floor(t0);
      ph->lfo_phase = phaser_turns_q64(t0);
      for (k = 0; k <= PHASER_LUT_SIZE; k++)
      {
         double g = 0.5 * (1.0 + cos(2.0 * M_PI * k / PHASER_LUT_SIZE));
         g = (exp(g * PHASER_LFO_SHAPE) - 1.0) / (exp(PHASER_LFO_SHAPE) - 1);
         g = 1.0 - g * ph->depth;
         ph->lut_q30[k] = (int32_t)floor(g * 1073741824.0 + 0.5);
      }
      ph->fb_q30     = (int32_t)floor(ph->fb * 0.01 * 1073741824.0 + 0.5);
      ph->drywet_q16 = (int32_t)floor(ph->drywet * 65536.0 + 0.5);
   }

   return ph;
}

static const struct dspfilter_implementation phaser_plug = {
   phaser_init,
   phaser_process,
   phaser_free,

   DSPFILTER_API_VERSION,
   "Phaser",
   "phaser",

   phaser_process_i16,
};

#ifdef HAVE_FILTERS_BUILTIN
#define dspfilter_get_implementation phaser_dspfilter_get_implementation
#endif

const struct dspfilter_implementation *dspfilter_get_implementation(dspfilter_simd_mask_t mask)
{
   (void)mask;
   return &phaser_plug;
}

#undef dspfilter_get_implementation
