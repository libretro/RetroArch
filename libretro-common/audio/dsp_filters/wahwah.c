/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (wahwah.c).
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

#define WAHWAH_LFO_SKIP_SAMPLES 30

/* The normalised biquad coefficients are tabulated over one LFO cycle (Q29)
 * and read with linear interpolation from a 64-bit phase accumulator. On
 * the int16 path the filter output state is Q10 (1 LSB of s16 = 1024) with
 * first-order error feedback, which keeps rounding noise from being
 * amplified by the low, resonant poles. */
#define WAHWAH_LUT_BITS  12
#define WAHWAH_LUT_SIZE  (1 << WAHWAH_LUT_BITS)
#define WAHWAH_I16_LIMIT ((int32_t)1 << 30)

struct wahwah_coef_i
{
   int32_t b0; /* b1 = 2 * b0, b2 = b0 */
   int32_t a1;
   int32_t a2;
};

struct wahwah_data
{
   /* int16 path: biquad state with carried rounding residue. */
   struct
   {
      int64_t err;
      int32_t xn1, xn2, yn1, yn2;
   } li, ri;
   /* LFO phase and step in 2^-64 turns, coefficient table and current
    * set. */
   uint64_t lfo_phase;
   uint64_t lfo_step;
   struct wahwah_coef_i *lut;

   struct wahwah_coef_i coef_i;
   unsigned skip;

   struct
   {
      float xn1, xn2, yn1, yn2;
   } l, r;
};

static void wahwah_free(void *data)
{
   struct wahwah_data *wah = (struct wahwah_data*)data;
   if (!wah)
      return;
   free(wah->lut);
   free(wah);
}

static INLINE int64_t wahwah_rsh(int64_t v, unsigned s)
{
   return dsp_round_shift(v, s);
}

/* The coefficients are refreshed on every WAHWAH_LFO_SKIP_SAMPLES-th
 * frame, from the phase that frame has moved on to. Returns how many of
 * the frames left they hold for, which are then behind them. */
static unsigned wahwah_run(struct wahwah_data *wah, unsigned left)
{
   unsigned n = WAHWAH_LFO_SKIP_SAMPLES - wah->skip;
   if (n > left)
      n = left;
   if (wah->skip == 0)
   {
      uint64_t phase = wah->lfo_phase + wah->lfo_step;
      unsigned idx   = (unsigned)(phase >> (64 - WAHWAH_LUT_BITS));
      int64_t  frac  = (int64_t)((phase >> (48 - WAHWAH_LUT_BITS)) & 0xFFFF);
      const struct wahwah_coef_i *c0 = &wah->lut[idx];
      const struct wahwah_coef_i *c1 = &wah->lut[idx + 1];
      wah->coef_i.b0 = c0->b0 + (int32_t)wahwah_rsh((int64_t)(c1->b0 - c0->b0) * frac, 16);
      wah->coef_i.a1 = c0->a1 + (int32_t)wahwah_rsh((int64_t)(c1->a1 - c0->a1) * frac, 16);
      wah->coef_i.a2 = c0->a2 + (int32_t)wahwah_rsh((int64_t)(c1->a2 - c0->a2) * frac, 16);
   }
   wah->lfo_phase += wah->lfo_step * n;
   if ((wah->skip += n) == WAHWAH_LFO_SKIP_SAMPLES)
      wah->skip    = 0;
   return n;
}

static void wahwah_process(void *data, struct dspfilter_output *output,
      const struct dspfilter_input *input)
{
   struct wahwah_data *wah = (struct wahwah_data*)data;
   float *out              = input->samples;
   unsigned left           = input->frames;
   float lx1 = wah->l.xn1, lx2 = wah->l.xn2;
   float ly1 = wah->l.yn1, ly2 = wah->l.yn2;
   float rx1 = wah->r.xn1, rx2 = wah->r.xn2;
   float ry1 = wah->r.yn1, ry2 = wah->r.yn2;

   output->samples         = input->samples;
   output->frames          = input->frames;

   while (left)
   {
      unsigned n = wahwah_run(wah, left);
      float b0   = (float)wah->coef_i.b0 * (1.0f / 536870912.0f);
      float a1   = (float)wah->coef_i.a1 * (1.0f / 536870912.0f);
      float a2   = (float)wah->coef_i.a2 * (1.0f / 536870912.0f);
      left      -= n;
      for (; n; n--, out += 2)
      {
         float l = b0 * (out[0] + 2.0f * lx1 + lx2) - a2 * ly2 - a1 * ly1;
         float r = b0 * (out[1] + 2.0f * rx1 + rx2) - a2 * ry2 - a1 * ry1;
         lx2     = lx1;
         lx1     = out[0];
         ly2     = ly1;
         ly1     = l;
         rx2     = rx1;
         rx1     = out[1];
         ry2     = ry1;
         ry1     = r;
         out[0]  = l;
         out[1]  = r;
      }
   }

   dsp_flush_pair(&ly1, &ly2);
   dsp_flush_pair(&ry1, &ry2);
   wah->l.xn1 = lx1;
   wah->l.xn2 = lx2;
   wah->l.yn1 = ly1;
   wah->l.yn2 = ly2;
   wah->r.xn1 = rx1;
   wah->r.xn2 = rx2;
   wah->r.yn1 = ry1;
   wah->r.yn2 = ry2;
}

/* One channel of the Q10 biquad. The low 29 bits dropped from the
 * accumulator are carried into the next sample. */
static INLINE int32_t wahwah_biquad_i(const struct wahwah_coef_i *c,
      int32_t x, int32_t *xn1, int32_t *xn2, int32_t *yn1, int32_t *yn2,
      int64_t *err)
{
   int64_t acc, y;
   acc  = (int64_t)c->b0 * ((int64_t)x + 2 * (int64_t)*xn1 + *xn2) * 1024
        - (int64_t)c->a1 * *yn1 - (int64_t)c->a2 * *yn2 + *err;
   /* Floor division by 2^29, defined for negative values too. */
   y    = (acc >= 0) ? (acc >> 29) : -(((-acc) + (((int64_t)1 << 29) - 1)) >> 29);
   *err = acc - y * ((int64_t)1 << 29);
   if (y > WAHWAH_I16_LIMIT)
      y = WAHWAH_I16_LIMIT;
   else if (y < -WAHWAH_I16_LIMIT)
      y = -WAHWAH_I16_LIMIT;
   *xn2 = *xn1;
   *xn1 = x;
   *yn2 = *yn1;
   *yn1 = (int32_t)y;
   return (int32_t)y;
}

static void wahwah_process_i16(void *data, struct dspfilter_output_i16 *output,
      const struct dspfilter_input_i16 *input)
{
   unsigned i;
   struct wahwah_data *wah = (struct wahwah_data*)data;
   int16_t *out            = input->samples;
   unsigned left           = input->frames;

   output->samples         = input->samples;
   output->frames          = input->frames;

   while (left)
   {
      unsigned n = wahwah_run(wah, left);
      left      -= n;
      for (i = 0; i < n; i++, out += 2)
      {
         int64_t yl, yr;

         yl = wahwah_rsh(wahwah_biquad_i(&wah->coef_i, out[0], &wah->li.xn1,
                  &wah->li.xn2, &wah->li.yn1, &wah->li.yn2, &wah->li.err), 10);
         yr = wahwah_rsh(wahwah_biquad_i(&wah->coef_i, out[1], &wah->ri.xn1,
                  &wah->ri.xn2, &wah->ri.yn1, &wah->ri.yn2, &wah->ri.err), 10);
         out[0] = (int16_t)(yl > 32767 ? 32767 : (yl < -32768 ? -32768 : yl));
         out[1] = (int16_t)(yr > 32767 ? 32767 : (yr < -32768 ? -32768 : yr));
      }
   }
}

/* A fraction of a turn in [0, 1) as 2^-64 turns, built 32 bits at a
 * time so no precision is lost to the double's exponent range. */
static uint64_t wahwah_turns_q64(double t)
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

/* Ordered so NaN, which compares false against everything, lands on lo. */
static float wahwah_clampf(float x, float lo, float hi)
{
   return (x >= lo) ? ((x <= hi) ? x : hi) : lo;
}

static void *wahwah_init(const struct dspfilter_info *info,
      const struct dspfilter_config *config, void *userdata)
{
   float freq, startphase, depth, freqofs, res, lfoskip, phase;
   struct wahwah_data *wah = (struct wahwah_data*)calloc(1, sizeof(*wah));
   if (!wah)
      return NULL;
   /* 0 is what the rate is when the audio device never opened. */
   if (!info || info->input_rate < 1)
   {
      free(wah);
      return NULL;
   }

   config->get_float(userdata, "lfo_freq", &freq, 1.5f);
   config->get_float(userdata, "lfo_start_phase", &startphase, 0.0f);
   config->get_float(userdata, "freq_offset", &freqofs, 0.3f);
   config->get_float(userdata, "depth", &depth, 0.7f);
   config->get_float(userdata, "resonance", &res, 2.5f);

   /* res divides the biquad alpha; depth and freqofs drive an exp() that
    * reaches infinity long before the float range does. */
   freq       = wahwah_clampf(freq, 0.0f, 100.0f);
   startphase = wahwah_clampf(startphase, 0.0f, 360.0f);
   freqofs    = wahwah_clampf(freqofs, 0.0f, 1.0f);
   depth      = wahwah_clampf(depth, 0.0f, 1.0f);
   res        = wahwah_clampf(res, 0.1f, 100.0f);

   lfoskip = freq * 2.0f * M_PI / info->input_rate;
   phase   = startphase * M_PI / 180.0f;

   if (!(wah->lut = (struct wahwah_coef_i*)malloc(
               (WAHWAH_LUT_SIZE + 1) * sizeof(*wah->lut))))
   {
      free(wah);
      return NULL;
   }
   {
      unsigned k;
      double turns, t0;
      /* The angle is held in 2^-64 turns: it neither drifts nor gets
       * coarser however long this runs. */
      turns          = lfoskip / (2.0 * M_PI);
      turns         -= floor(turns);
      wah->lfo_step  = wahwah_turns_q64(turns);
      t0             = phase / (2.0 * M_PI);
      t0            -= floor(t0);
      wah->lfo_phase = wahwah_turns_q64(t0);
      for (k = 0; k <= WAHWAH_LUT_SIZE; k++)
      {
         double omega, sn, cs, alpha, a0;
         double frequency = (1.0 + cos(2.0 * M_PI * k / WAHWAH_LUT_SIZE)) / 2.0;
         frequency        = frequency * depth * (1.0 - freqofs)
                          + freqofs;
         frequency        = exp((frequency - 1.0) * 6.0);
         omega            = M_PI * frequency;
         sn               = sin(omega);
         cs               = cos(omega);
         alpha            = sn / (2.0 * res);
         a0               = 1.0 + alpha;
         wah->lut[k].b0   = (int32_t)floor((1.0 - cs) / 2.0 / a0 * 536870912.0 + 0.5);
         wah->lut[k].a1   = (int32_t)floor(-2.0 * cs / a0 * 536870912.0 + 0.5);
         wah->lut[k].a2   = (int32_t)floor((1.0 - alpha) / a0 * 536870912.0 + 0.5);
      }
   }

   return wah;
}

static const struct dspfilter_implementation wahwah_plug = {
   wahwah_init,
   wahwah_process,
   wahwah_free,

   DSPFILTER_API_VERSION,
   "Wah-Wah",
   "wahwah",

   wahwah_process_i16,
};

#ifdef HAVE_FILTERS_BUILTIN
#define dspfilter_get_implementation wahwah_dspfilter_get_implementation
#endif

const struct dspfilter_implementation *
dspfilter_get_implementation(dspfilter_simd_mask_t mask)
{
   (void)mask;
   return &wahwah_plug;
}

#undef dspfilter_get_implementation
