/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (tremolo.c).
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

#include "dsp_round.h"

#define TREMOLO_FREQUENCY_MIN_HZ 0.1f
#define TREMOLO_FREQUENCY_MAX_HZ 20.0f

/* Ordered so NaN, which compares false against everything, lands on lo. */
static float tremolo_clampf(float x, float lo, float hi)
{
   return (x >= lo) ? ((x <= hi) ? x : hi) : lo;
}

/* Both channels are under the same envelope. */
struct tremolo
{
   float *wavetable;
   /* Q16 fixed-point mirror of wavetable, for the int16 path. Both are
    * views into one block. */
   int32_t *wavetable_i;
   uint8_t *arena;
   unsigned index;
   unsigned maxindex;
};

static void tremolo_free(void *data)
{
   struct tremolo *tre = (struct tremolo*)data;
   if (!tre)
      return;
   free(tre->arena);
   free(tre);
}

static void tremolo_fill(struct tremolo *tre, float depth, int samplerate,
      float freq)
{
   double env;
   unsigned i;
   const double offset = 1. - depth / 2.;
   for (i = 0; i < tre->maxindex; i++)
   {
      env                = freq * i / samplerate;
      env                = sin((M_PI*2) * fmod(env + 0.25, 1.0));
      tre->wavetable[i]  = env * (1 - fabs(offset)) + offset;
      tre->wavetable_i[i] =
            (int32_t)floor((double)tre->wavetable[i] * 65536.0 + 0.5);
   }
}

static void tremolo_process(void *data, struct dspfilter_output *output,
      const struct dspfilter_input *input)
{
   struct tremolo *tre = (struct tremolo*)data;
   float *out          = input->samples;
   unsigned left       = input->frames;

   output->samples     = input->samples;
   output->frames      = input->frames;

   while (left)
   {
      unsigned i;
      const float *env = tre->wavetable + tre->index;
      unsigned n       = tre->maxindex - tre->index;
      if (n > left)
         n             = left;
      for (i = 0; i < n; i++)
      {
         out[2 * i]     *= env[i];
         out[2 * i + 1] *= env[i];
      }
      if ((tre->index += n) == tre->maxindex)
         tre->index    = 0;
      out             += n * 2;
      left            -= n;
   }
}

/* Deterministic int16 path: multiply by the same per-sample envelope as the
 * float path, using the Q16 wavetable (int64 product, round-half-away-from-
 * zero, saturate). */
static INLINE int16_t tremolo_scale_i16(int16_t in, int32_t env)
{
   int32_t r = (int32_t)dsp_round_shift((int64_t)in * env, 16);
   if      (r >  32767) r =  32767;
   else if (r < -32768) r = -32768;
   return (int16_t)r;
}

static void tremolo_process_i16(void *data,
      struct dspfilter_output_i16 *output,
      const struct dspfilter_input_i16 *input)
{
   struct tremolo *tre = (struct tremolo*)data;
   int16_t *out        = input->samples;
   unsigned left       = input->frames;

   output->samples     = input->samples;
   output->frames      = input->frames;

   while (left)
   {
      unsigned i;
      const int32_t *env = tre->wavetable_i + tre->index;
      unsigned n         = tre->maxindex - tre->index;
      if (n > left)
         n               = left;
      for (i = 0; i < n; i++)
      {
         out[2 * i]      = tremolo_scale_i16(out[2 * i], env[i]);
         out[2 * i + 1]  = tremolo_scale_i16(out[2 * i + 1], env[i]);
      }
      if ((tre->index += n) == tre->maxindex)
         tre->index      = 0;
      out               += n * 2;
      left              -= n;
   }
}

static void *tremolo_init(const struct dspfilter_info *info,
      const struct dspfilter_config *config, void *userdata)
{
   float freq, depth;
   struct tremolo *tre;

   if (!info || info->input_rate < 1)
      return NULL;
   if (!(tre = (struct tremolo*)calloc(1, sizeof(*tre))))
      return NULL;

   config->get_float(userdata, "freq", &freq,4.0f);
   config->get_float(userdata, "depth", &depth, 0.9f);
   /* Both come from the preset. freq sets the wavetable length, which the
    * index is taken modulo of; depth has to keep the envelope inside Q16. */
   freq  = tremolo_clampf(freq, TREMOLO_FREQUENCY_MIN_HZ,
         TREMOLO_FREQUENCY_MAX_HZ);
   depth = tremolo_clampf(depth, 0.0f, 1.0f);
   if ((tre->maxindex = info->input_rate / freq) < 1)
      tre->maxindex = 1;
   /* Every entry is written by init, so the block is not zeroed first. */
   if (!(tre->arena = (uint8_t*)malloc((size_t)tre->maxindex
               * (sizeof(float) + sizeof(int32_t)))))
   {
      free(tre);
      return NULL;
   }
   tre->wavetable   = (float*)tre->arena;
   tre->wavetable_i = (int32_t*)(tre->wavetable + tre->maxindex);
   tremolo_fill(tre, depth, info->input_rate, freq);
   return tre;
}

static const struct dspfilter_implementation tremolo_plug = {
   tremolo_init,
   tremolo_process,
   tremolo_free,

   DSPFILTER_API_VERSION,
   "Tremolo",
   "tremolo",

   tremolo_process_i16,
};

#ifdef HAVE_FILTERS_BUILTIN
#define dspfilter_get_implementation tremolo_dspfilter_get_implementation
#endif

const struct dspfilter_implementation *dspfilter_get_implementation(dspfilter_simd_mask_t mask)
{
   (void)mask;
   return &tremolo_plug;
}

#undef dspfilter_get_implementation
