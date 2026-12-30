/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (vibrato.c).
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

#include <retro_miscellaneous.h>
#include <retro_math.h>
#include <libretro_dspfilter.h>

#include "dsp_lfo.h"
#include "dsp_round.h"

#define VIBRATO_BASE_DELAY_SEC 0.002f /* 2 ms */
#define VIBRATO_FREQUENCY_DEFAULT_HZ 2.0f
#define VIBRATO_FREQUENCY_MIN_HZ 0.1f
#define VIBRATO_FREQUENCY_MAX_HZ 14.0f
#define VIBRATO_DEPTH_DEFAULT_PERCENT 50.0f
#define VIBRATO_ADD_DELAY 3

/* Ordered so NaN, which compares false against everything, lands on lo. */
static float vibrato_clampf(float x, float lo, float hi)
{
   return (x >= lo) ? ((x <= hi) ? x : hi) : lo;
}

static float hermite_interp(float x, float *y)
{
   float c0 = y[1];
   float c1 = (1.0f / 2.0f) * (y[2] - y[0]);
   float c2 = (y[0] - (5.0f / 2.0f) * y[1]) + (2.0f * y[2] - (1.0f / 2.0f) * y[3]);
   float c3 = (1.0f / 2.0f) * (y[3] - y[0]) + (3.0f / 2.0f) * (y[1] - y[2]);
   return ((c3 * x + c2) * x + c1) * x + c0;
}

/* Fixed-point 4-point Hermite, x in Q16 [0,1).  The float coefficients carry
 * halves, so 2*c0..2*c3 are exact integers in the int16 sample domain; run
 * Horner in Q16 (per-step round-half-away-from-zero), then halve the result
 * and saturate to s16. */
static int32_t hermite_interp_i16(int32_t x, const int16_t *y)
{
   int64_t c0 = 2 * (int64_t)y[1];
   int64_t c1 = (int64_t)y[2] - y[0];
   int64_t c2 = 2 * (int64_t)y[0] - 5 * (int64_t)y[1]
              + 4 * (int64_t)y[2] - (int64_t)y[3];
   int64_t c3 = ((int64_t)y[3] - y[0]) + 3 * ((int64_t)y[1] - y[2]);
   int64_t acc = c3 * 65536;    /* Q16, holds 2*intermediate */
   int64_t p;
   int32_t r;

   p   = acc * x;
   acc = (dsp_round_shift(p, 16)) + c2 * 65536;
   p   = acc * x;
   acc = (dsp_round_shift(p, 16)) + c1 * 65536;
   p   = acc * x;
   acc = (dsp_round_shift(p, 16)) + c0 * 65536;
   /* acc is Q16 of 2*result; result = acc / (2 * 65536) = acc / 131072. */
   r   = (int32_t)dsp_round_shift(acc, 17);
   if      (r >  32767) r =  32767;
   else if (r < -32768) r = -32768;
   return r;
}

/* Both channels are read at the same place, which the LFO moves. */
struct vibrato
{
   /* Per channel: the delay line and its int16 mirror. */
   float *buffer[2];
   int16_t *buffer_i[2];
   /* Q16 per-phase delay LUT, for the deterministic int16 path. */
   int32_t *delay_lut;
   /* All of these are views into this one block. */
   uint8_t *arena;
   struct dsp_lfo lfo;
   double lfo_radians;   /* a sample's worth */
   float swing;          /* half the most the LFO adds to the delay */
   int phase;
   int maxphase;
   int writeindex;
   int size;
};

static void vibrato_free(void *data)
{
   struct vibrato *vib = (struct vibrato*)data;
   if (!vib)
      return;
   free(vib->arena);
   free(vib);
}

/* Region spacing inside the arena, in bytes. */
#define VIBRATO_ARENA_NEXT(cur, bytes) \
   ((((cur) + (bytes) + 63) / 64) * 64)

/* Lays the buffers out inside base, or with base NULL only measures them.
 * *lines is where the delay lines end and the LUT starts. */
static size_t vibrato_carve(struct vibrato *vib, uint8_t *base,
      size_t *lines)
{
   unsigned c;
   size_t cur  = 0;
   size_t line = (size_t)vib->size + VIBRATO_ADD_DELAY;
   for (c = 0; c < 2; c++)
   {
      vib->buffer[c]   = base ? (float*)(base + cur) : NULL;
      cur              = VIBRATO_ARENA_NEXT(cur, line * sizeof(float));
      vib->buffer_i[c] = base ? (int16_t*)(base + cur) : NULL;
      cur              = VIBRATO_ARENA_NEXT(cur, line * sizeof(int16_t));
   }
   *lines         = cur;
   vib->delay_lut = base ? (int32_t*)(base + cur) : NULL;
   return VIBRATO_ARENA_NEXT(cur, (size_t)vib->maxphase * sizeof(int32_t));
}

static void vibrato_process(void *data,
      struct dspfilter_output *output,
      const struct dspfilter_input *input)
{
   unsigned i;
   struct vibrato *vib = (struct vibrato*)data;
   float *out          = input->samples;
   float *left         = vib->buffer[0];
   float *right        = vib->buffer[1];
   int size            = vib->size;
   int at              = vib->writeindex;

   output->samples     = input->samples;
   output->frames      = input->frames;

   dsp_lfo_seek(&vib->lfo, vib->lfo_radians * vib->phase);

   for (i = 0; i < input->frames; i++, out += 2)
   {
      int ipart;
      float in_l      = out[0];
      float in_r      = out[1];
      float lfo       = (float)dsp_lfo_next(&vib->lfo) + 1.0f;
      float readindex = at - 1 - (lfo * vib->swing + VIBRATO_ADD_DELAY);
      if (++vib->phase == vib->maxphase)
      {
         vib->phase   = 0;
         dsp_lfo_seek(&vib->lfo, 0.0);
      }
      while (readindex < 0)
         readindex   += size;
      while (readindex >= size)
         readindex   -= size;
      ipart           = (int)readindex;
      readindex      -= ipart;            /* the fraction left */
      out[0]          = hermite_interp(readindex, left  + ipart);
      out[1]          = hermite_interp(readindex, right + ipart);
      left[at]        = in_l;
      right[at]       = in_r;
      if (at < VIBRATO_ADD_DELAY)
      {
         left[size + at]  = in_l;
         right[size + at] = in_r;
      }
      if (++at == size)
         at           = 0;
   }

   vib->writeindex    = at;
}

/* Deterministic int16 path: same modulated fractional delay and 4-point
 * Hermite interpolation as vibrato_process(), driven by the precomputed Q16
 * delay LUT and an int16 delay line. */
static void vibrato_process_i16(void *data,
      struct dspfilter_output_i16 *output,
      const struct dspfilter_input_i16 *input)
{
   unsigned i;
   struct vibrato *vib = (struct vibrato*)data;
   int16_t *out        = input->samples;
   int16_t *left       = vib->buffer_i[0];
   int16_t *right      = vib->buffer_i[1];
   int size            = vib->size;
   int at              = vib->writeindex;
   int64_t size_q16    = (int64_t)size << 16;

   output->samples     = input->samples;
   output->frames      = input->frames;

   for (i = 0; i < input->frames; i++, out += 2)
   {
      int ipart;
      int32_t x_q16;
      int16_t in_l          = out[0];
      int16_t in_r          = out[1];
      int64_t readindex_q16 = (int64_t)(at - 1) * 65536
         - vib->delay_lut[vib->phase];
      if (++vib->phase == vib->maxphase)
         vib->phase         = 0;
      while (readindex_q16 < 0)
         readindex_q16     += size_q16;
      while (readindex_q16 >= size_q16)
         readindex_q16     -= size_q16;
      ipart                 = (int)(readindex_q16 >> 16);
      x_q16                 = (int32_t)(readindex_q16 & 0xFFFF);
      out[0]                = (int16_t)hermite_interp_i16(x_q16, left  + ipart);
      out[1]                = (int16_t)hermite_interp_i16(x_q16, right + ipart);
      left[at]              = in_l;
      right[at]             = in_r;
      if (at < VIBRATO_ADD_DELAY)
      {
         left[size + at]    = in_l;
         right[size + at]   = in_r;
      }
      if (++at == size)
         at                 = 0;
   }

   vib->writeindex          = at;
}

static void *vibrato_init(const struct dspfilter_info *info,
      const struct dspfilter_config *config, void *userdata)
{
   int samplerate, maxdelay, p;
   float freq, depth;
   size_t len, lines;
   struct vibrato *vib;

   if (!info || info->input_rate < 1)
      return NULL;
   if (!(vib = (struct vibrato*)calloc(1, sizeof(*vib))))
      return NULL;

   config->get_float(userdata, "freq", &freq,5.0f);
   config->get_float(userdata, "depth", &depth, 0.5f);
   /* Both come from the preset. freq sets the LFO period and so the LUT
    * length; depth scales the delay, which the line is sized for at 1.0. */
   freq  = vibrato_clampf(freq, VIBRATO_FREQUENCY_MIN_HZ,
         VIBRATO_FREQUENCY_MAX_HZ);
   depth = vibrato_clampf(depth, 0.0f, 1.0f);
   samplerate    = info->input_rate;
   vib->size     = VIBRATO_BASE_DELAY_SEC * samplerate * 2;
   /* The Hermite tap reads buffer[ipart .. ipart + 3]. */
   if (vib->size < 8)
      vib->size  = 8;
   vib->maxphase = samplerate / freq;
   if (vib->maxphase < 1)
      vib->maxphase = 1;
   maxdelay      = VIBRATO_BASE_DELAY_SEC * samplerate;
   vib->swing    = depth * maxdelay;
   vib->lfo_radians = (double)(freq / samplerate) * 2.0 * M_PI;
   dsp_lfo_step(&vib->lfo, vib->lfo_radians);

   len           = vibrato_carve(vib, NULL, &lines);
   if (!(vib->arena = (uint8_t*)malloc(len)))
   {
      free(vib);
      return NULL;
   }
   vibrato_carve(vib, vib->arena, &lines);
   /* Only the delay lines need to start silent; the LUT is filled in full,
    * from the same sine as the float path, so that the int16 path needs no
    * FPU at run time. */
   memset(vib->arena, 0, lines);
   for (p = 0; p < vib->maxphase; p++)
   {
      double lfo        = sin(vib->lfo_radians * p);
      double delay      = (lfo + 1.0) * depth * maxdelay + VIBRATO_ADD_DELAY;
      vib->delay_lut[p] = (int32_t)floor(delay * 65536.0 + 0.5);
   }
   return vib;
}

static const struct dspfilter_implementation vibrato_plug = {
   vibrato_init,
   vibrato_process,
   vibrato_free,

   DSPFILTER_API_VERSION,
   "Vibrato",
   "vibrato",

   vibrato_process_i16,
};

#ifdef HAVE_FILTERS_BUILTIN
#define dspfilter_get_implementation vibrato_dspfilter_get_implementation
#endif

const struct dspfilter_implementation *dspfilter_get_implementation(dspfilter_simd_mask_t mask)
{
   (void)mask;
   return &vibrato_plug;
}

#undef dspfilter_get_implementation
