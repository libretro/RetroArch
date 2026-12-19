/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2014-2017 - Ali Bouhlel
 *  Copyright (C) 2010-2026 - The RetroArch team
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

/* Deterministic integer (int16) Convoluted Cosine resampler.
 *
 * Fixed-point mirror of the CC_resampler C reference (cc_resampler.c).  The
 * cosine-convolution kernel and the phase accumulator are evaluated in Q24;
 * the kernel uses the same degree-5 polynomial approximation as the reference
 * at CC_RESAMPLER_PRECISION > 0.  int16 samples are multiplied by the Q24
 * kernel and accumulated in int64, then round-half-away-from-zero shifted back
 * to int16 with saturation.  No FPU is used per sample, and the output is
 * bit-identical across compilers and architectures. */

#include <stdint.h>
#include <stdlib.h>

#include <retro_inline.h>

#include <audio/cc_resampler_int16.h>

#ifndef CC_RESAMPLER_PRECISION
#define CC_RESAMPLER_PRECISION 1
#endif

#define CC_I16_FRAC_BITS 24
#define CC_I16_ONE       ((int64_t)1 << CC_I16_FRAC_BITS)
#define CC_I16_HALF      ((int64_t)1 << (CC_I16_FRAC_BITS - 1))

typedef struct cc_resampler_int16
{
   void (*process)(void *re, struct resampler_data_int16 *data);
   /* Downsample: Q24 weighted-sum accumulators.
    * Upsample:   raw int16 input samples (promoted). */
   int64_t buf_l[4];
   int64_t buf_r[4];
   int64_t distance; /* Q24 phase */
   size_t mono_remaining; /* Output budget across spans of one capture batch. */
} cc_resampler_int16_t;

/* struct resampler_data_int16 carries no output capacity, so the
 * upsampler stops at what the ratio asks for. A ratio no pair of
 * sample rates can name resamples nothing - it would also reach the
 * casts below, where it is undefined. */
#define CC_I16_RATIO_MAX 65536.0

#define CC_I16_RATIO_USABLE(r) ((r) > 0.0 && (r) <= CC_I16_RATIO_MAX)

static INLINE size_t cc_i16_out_max(const struct resampler_data_int16 *data)
{
   if (!CC_I16_RATIO_USABLE(data->ratio))
      return 0;
   return (size_t)((double)data->input_frames * data->ratio) + 2;
}

/* round-half-away-from-zero of (a * b) >> CC_I16_FRAC_BITS */
static INLINE int64_t cc_i16_mulq(int64_t a, int64_t b)
{
   int64_t p = a * b;
   if (p >= 0)
      return  ( p + CC_I16_HALF) >> CC_I16_FRAC_BITS;
   return    -((-p + CC_I16_HALF) >> CC_I16_FRAC_BITS);
}

/* Q24 counterpart of cc_int(): P(x*b) clamped to [-0.5, 0.5].
 * P(u) = u - 0.75*u^3 + 0.25*u^5 = u*(1 - 0.25*u^2*(3 - u^2)).
 *
 * P is odd and reaches 0.5 at u = 1 with a minimum there, so past it
 * the clamp decides. In Q24 every |u| from 1 + 2048 ulp up to 10.6
 * comes out exactly +-0.5 (checked value by value), and from there the
 * products below overflow int64, so those go straight to +-0.5 too:
 * the value P is clamped to, without the overflow. The resamplers pass
 * |u| below 4 except for a while after a large ratio jump (slow motion
 * on and off). The kernels' outer taps fall here, and skip the
 * polynomial. */
#define CC_I16_CLAMPED (CC_I16_ONE + 2048)

static INLINE int64_t cc_i16_int(int64_t x, int64_t b)
{
   int64_t u = cc_i16_mulq(x, b);
   if (u >=  CC_I16_CLAMPED)
      return  CC_I16_HALF;
   if (u <= -CC_I16_CLAMPED)
      return -CC_I16_HALF;
#if (CC_RESAMPLER_PRECISION > 0)
   {
      int64_t u2 = cc_i16_mulq(u, u);
      /* The clamp bounds u2 below 3, so both products are
       * nonnegative. Preserve both roundings before scaling u. */
      int64_t t  = (u2 * (3 * CC_I16_ONE - u2) + CC_I16_HALF)
            >> CC_I16_FRAC_BITS;
      t          = (t + 2) >> 2;
      u          = cc_i16_mulq(u, CC_I16_ONE - t);       /* u * (1 - ...) */
   }
#endif
   if      (u >  CC_I16_HALF) u =  CC_I16_HALF;
   else if (u < -CC_I16_HALF) u = -CC_I16_HALF;
   return u;
}

/* cc_kernel(x, b) = cc_int(x + 0.5, b) - cc_int(x - 0.5, b) */
static INLINE int64_t cc_i16_kernel(int64_t x, int64_t b)
{
   return cc_i16_int(x + CC_I16_HALF, b) - cc_i16_int(x - CC_I16_HALF, b);
}

static INLINE int16_t cc_i16_sat(int64_t acc)
{
   int64_t v = (acc >= 0) ?  (( acc + CC_I16_HALF) >> CC_I16_FRAC_BITS)
                          : -((-acc + CC_I16_HALF) >> CC_I16_FRAC_BITS);
   if      (v >  32767) v =  32767;
   else if (v < -32768) v = -32768;
   return (int16_t)v;
}

static void cc_i16_downsample(void *re_, struct resampler_data_int16 *data)
{
   cc_resampler_int16_t *re = (cc_resampler_int16_t*)re_;
   const int16_t *inp       = data->data_in;
   const int16_t *inp_max   = inp + data->input_frames * 2;
   int16_t       *outp      = data->data_out;
   int16_t       *outp0     = outp;
   int64_t        ratio, b;

   if (!cc_i16_out_max(data))
   {
      data->output_frames = 0;
      return;
   }
   ratio = (int64_t)((1.0 / data->ratio) * (double)CC_I16_ONE + 0.5);
   b     = (int64_t)(data->ratio * (double)CC_I16_ONE + 0.5);

   while (inp != inp_max)
   {
      int64_t sl = inp[0];
      int64_t sr = inp[1];
      int64_t k0 = cc_i16_kernel(re->distance,               b);
      int64_t k1 = cc_i16_kernel(re->distance -     ratio,   b);
      int64_t k2 = cc_i16_kernel(re->distance - 2 * ratio,   b);

      re->buf_l[0] += sl * k0; re->buf_r[0] += sr * k0;
      re->buf_l[1] += sl * k1; re->buf_r[1] += sr * k1;
      re->buf_l[2] += sl * k2; re->buf_r[2] += sr * k2;

      re->distance += CC_I16_ONE;
      inp          += 2;

      if (re->distance > ratio + CC_I16_HALF)
      {
         outp[0]      = cc_i16_sat(re->buf_l[0]);
         outp[1]      = cc_i16_sat(re->buf_r[0]);

         re->buf_l[0] = re->buf_l[1]; re->buf_l[1] = re->buf_l[2]; re->buf_l[2] = 0;
         re->buf_r[0] = re->buf_r[1]; re->buf_r[1] = re->buf_r[2]; re->buf_r[2] = 0;

         re->distance -= ratio;
         outp         += 2;
      }
   }

   data->output_frames = (size_t)((outp - outp0) >> 1);
}

static void cc_i16_upsample(void *re_, struct resampler_data_int16 *data)
{
   cc_resampler_int16_t *re = (cc_resampler_int16_t*)re_;
   const int16_t *inp       = data->data_in;
   const int16_t *inp_max   = inp + data->input_frames * 2;
   int16_t       *outp      = data->data_out;
   int16_t       *outp0     = outp;
   int16_t       *outp_max;
   int64_t        ratio, b;
   double         bf;
   size_t         out_max   = cc_i16_out_max(data);

   if (!out_max)
   {
      data->output_frames = 0;
      return;
   }
   outp_max = outp + out_max * 2;
   ratio    = (int64_t)((1.0 / data->ratio) * (double)CC_I16_ONE + 0.5);
   /* b = min(data->ratio, 1.0) */
   bf       = (data->ratio < 1.0) ? data->ratio : 1.0;
   b        = (int64_t)(bf * (double)CC_I16_ONE + 0.5);

   while (inp != inp_max)
   {
      re->buf_l[0] = re->buf_l[1]; re->buf_l[1] = re->buf_l[2];
      re->buf_l[2] = re->buf_l[3]; re->buf_l[3] = inp[0];
      re->buf_r[0] = re->buf_r[1]; re->buf_r[1] = re->buf_r[2];
      re->buf_r[2] = re->buf_r[3]; re->buf_r[3] = inp[1];

      while (re->distance < CC_I16_ONE && outp != outp_max)
      {
         /* Tap i's kernel is cc_i16_int(x + 0.5) - cc_i16_int(x - 0.5)
          * at x = distance + 1 - i, so neighbouring taps share an end:
          * five evaluations make the four kernels, not eight. */
         int64_t d  = re->distance;
         int64_t e0 = cc_i16_int(d +     CC_I16_ONE + CC_I16_HALF, b);
         int64_t e1 = cc_i16_int(d +                  CC_I16_HALF, b);
         int64_t e2 = cc_i16_int(d -                  CC_I16_HALF, b);
         int64_t e3 = cc_i16_int(d -     CC_I16_ONE - CC_I16_HALF, b);
         int64_t e4 = cc_i16_int(d - 2 * CC_I16_ONE - CC_I16_HALF, b);
         int64_t k0 = e0 - e1, k1 = e1 - e2, k2 = e2 - e3, k3 = e3 - e4;
         int64_t ol  = re->buf_l[0] * k0 + re->buf_l[1] * k1
                     + re->buf_l[2] * k2 + re->buf_l[3] * k3;
         int64_t orr = re->buf_r[0] * k0 + re->buf_r[1] * k1
                     + re->buf_r[2] * k2 + re->buf_r[3] * k3;

         outp[0]       = cc_i16_sat(ol);
         outp[1]       = cc_i16_sat(orr);
         re->distance += ratio;
         outp         += 2;
      }

      re->distance -= CC_I16_ONE;
      inp          += 2;
   }

   data->output_frames = (size_t)((outp - outp0) >> 1);
}

void *cc_resampler_int16_init(double bandwidth_mod)
{
   cc_resampler_int16_t *re;
   if (!CC_I16_RATIO_USABLE(bandwidth_mod))
      return NULL;
   if (!(re = (cc_resampler_int16_t*)calloc(1, sizeof(*re))))
      return NULL;

   /* Variations of data->ratio around 0.75 are safer than around 1.0 for
    * both up/downsampler (matches the float driver's selection). */
   if (bandwidth_mod < 0.75)
   {
      re->process  = cc_i16_downsample;
      re->distance = 0;
   }
   else
   {
      re->process  = cc_i16_upsample;
      re->distance = 2 * CC_I16_ONE;
   }

   return re;
}

void cc_resampler_int16_process(void *re_, struct resampler_data_int16 *data)
{
   cc_resampler_int16_t *re = (cc_resampler_int16_t*)re_;
   if (!re)
      return;
   /* As the float driver: the direction is chosen from the nominal
    * ratio, the runtime one is multiplied by slow motion, and the
    * downsampler cannot emit more frames than it is given. */
   if (re->process == cc_i16_downsample && data->ratio > 1.0)
   {
      re->process = cc_i16_upsample;
      cc_resampler_int16_reset(re);
   }
   re->process(re_, data);
}

size_t cc_resampler_int16_mono(void *state, const int16_t **input,
      size_t *frames, double rate, int16_t *dst, size_t capacity)
{
   cc_resampler_int16_t *re = (cc_resampler_int16_t*)state;
   const int16_t *in = *input;
   const int16_t *end = in + *frames;
   int64_t *buf = re->buf_l;
   int64_t d = re->distance;
   int64_t step, b;
   size_t out = 0;

   if (!CC_I16_RATIO_USABLE(rate) || rate < 1.0 / UINT32_MAX)
   {
      *input = NULL;
      *frames = 0;
      return 0;
   }
   step = (int64_t)((1.0 / rate) * (double)CC_I16_ONE + 0.5);
   b = (int64_t)((rate < 1.0 ? rate : 1.0) * (double)CC_I16_ONE + 0.5);
   if (re->process == cc_i16_downsample)
   {
      while (in != end)
      {
         int64_t sample;
         if (dst && out == capacity)
            break;
         sample = *in++;
         buf[0] += sample * cc_i16_kernel(d, b);
         buf[1] += sample * cc_i16_kernel(d - step, b);
         buf[2] += sample * cc_i16_kernel(d - 2 * step, b);
         d += CC_I16_ONE;
         if (d > step + CC_I16_HALF)
         {
            if (dst)
               dst[out++] = cc_i16_sat(buf[0]);
            buf[0] = buf[1];
            buf[1] = buf[2];
            buf[2] = 0;
            d -= step;
         }
      }
   }
   else
   {
      size_t left = re->mono_remaining;
      if (!left)
         left = (size_t)((double)*frames * rate) + 2;
      while (in != end)
      {
         /* Leave the current sample in the borrowed input until all
          * of its output fits, including across a ring wrap. */
         while (d < CC_I16_ONE && left)
         {
            if (dst)
            {
               int64_t e0, e1, e2, e3;
               if (out == capacity)
                  goto paused;
               /* At fixed rates >= 0.75 the two outer endpoints
                * are always clamped to +/-0.5 for 0 <= d < 1. */
               e0 = d >= 0 ? CC_I16_HALF
                     : cc_i16_int(d + CC_I16_ONE + CC_I16_HALF, b);
               e1 = cc_i16_int(d + CC_I16_HALF, b);
               e2 = cc_i16_int(d - CC_I16_HALF, b);
               e3 = cc_i16_int(d - CC_I16_ONE - CC_I16_HALF, b);
               dst[out++] = cc_i16_sat(buf[0] * (e0 - e1)
                     + buf[1] * (e1 - e2) + buf[2] * (e2 - e3)
                     + *in * (e3 + CC_I16_HALF));
            }
            d += step;
            left--;
         }
         buf[0] = buf[1];
         buf[1] = buf[2];
         buf[2] = *in++;
         d -= CC_I16_ONE;
      }
      left = 0;
paused:
      re->mono_remaining = left;
   }
   re->distance = d;
   *frames = end - in;
   *input = in == end ? NULL : in;
   return out;
}

void cc_resampler_int16_reset(void *re_)
{
   cc_resampler_int16_t *re = (cc_resampler_int16_t*)re_;
   unsigned i;
   if (!re) return;
   for (i = 0; i < 4; i++)
      re->buf_l[i] = re->buf_r[i] = 0;
   re->mono_remaining = 0;
   re->distance = re->process == cc_i16_upsample ? 2 * CC_I16_ONE : 0;
}

void cc_resampler_int16_free(void *re_)
{
   cc_resampler_int16_t *re = (cc_resampler_int16_t*)re_;
   if (re)
      free(re);
}
