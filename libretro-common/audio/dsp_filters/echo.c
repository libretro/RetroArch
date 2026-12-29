/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (echo.c).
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

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

#include <retro_inline.h>
#include <retro_miscellaneous.h>
#include <libretro_dspfilter.h>

#include "dsp_flush.h"
#include "dsp_round.h"

/* Frames worked on at a time. */
#define ECHO_RUN 64

struct echo_channel
{
   float *buffer;
   /* int64 Q16 mirror of the delay line (headroom + fractional precision so
    * the feedback loop neither clips nor quantizes), and a Q16 feedback gain,
    * for the deterministic int16 path. */
   int64_t *buffer_i;
   int32_t feedback_q;
   unsigned ptr;
   unsigned frames;
   float feedback;
};

struct echo_data
{
   /* The channel descriptors and every channel's float delay line and
    * int64 mirror are carved out of this one block; channels points at
    * its start. */
   uint8_t *arena;
   struct echo_channel *channels;
   unsigned num_channels;
   float amp;
   int32_t amp_q;   /* Q16 mirror of amp */
};

/* Region spacing inside the arena, in bytes: each delay line starts on
 * a 64-byte boundary so no two channels share a cache line. */
#define ECHO_ARENA_ALIGN 64
#define ECHO_ARENA_NEXT(cur, bytes) \
   ((((cur) + (bytes) + ECHO_ARENA_ALIGN - 1) / ECHO_ARENA_ALIGN) \
    * ECHO_ARENA_ALIGN)

static void echo_free(void *data)
{
   struct echo_data *echo = (struct echo_data*)data;
   if (!echo)
      return;
   free(echo->arena);
   free(echo);
}

/* How many of the frames left fit in one run: no line wraps within it,
 * so what a run reads from a line was all written before it. */
static unsigned echo_run_len(const struct echo_data *echo, unsigned left)
{
   unsigned c;
   unsigned n = (left < ECHO_RUN) ? left : ECHO_RUN;
   for (c = 0; c < echo->num_channels; c++)
      if (n > echo->channels[c].frames - echo->channels[c].ptr)
         n = echo->channels[c].frames - echo->channels[c].ptr;
   return n;
}

static void echo_advance(struct echo_data *echo, unsigned n)
{
   unsigned c;
   for (c = 0; c < echo->num_channels; c++)
      if ((echo->channels[c].ptr += n) == echo->channels[c].frames)
         echo->channels[c].ptr = 0;
}

static void echo_process(void *data, struct dspfilter_output *output,
      const struct dspfilter_input *input)
{
   struct echo_data *echo = (struct echo_data*)data;
   float *out             = input->samples;
   unsigned left          = input->frames;

   output->samples        = input->samples;
   output->frames         = input->frames;

   while (left)
   {
      unsigned i, c;
      float sum[ECHO_RUN * 2];
      unsigned n   = echo_run_len(echo, left);
      unsigned len = n * 2;
      float amp    = echo->amp;

      for (i = 0; i < len; i++)
         sum[i] = 0.0f;
      for (c = 0; c < echo->num_channels; c++)
      {
         const float *line = echo->channels[c].buffer
            + echo->channels[c].ptr * 2;
         for (i = 0; i < len; i++)
            sum[i] += line[i];
      }
      for (i = 0; i < len; i++)
         sum[i] *= amp;

      for (c = 0; c < echo->num_channels; c++)
      {
         float feedback = echo->channels[c].feedback;
         float *line    = echo->channels[c].buffer
            + echo->channels[c].ptr * 2;
         for (i = 0; i < len; i++)
            line[i] = dsp_flush(out[i] + feedback * sum[i]);
      }
      for (i = 0; i < len; i++)
         out[i] += sum[i];

      echo_advance(echo, n);
      out  += len;
      left -= n;
   }
}

/* Deterministic int16 path: same multi-tap feedback echo as echo_process(),
 * with the delay lines and accumulation in Q16 fixed point (int64), the amp
 * and per-tap feedback gains as Q16, and round-half-away-from-zero on every
 * narrowing shift.  Only the final dry+echo sum is saturated to s16. */
/* amp sits inside the feedback path, so amp * feedback is the loop gain
 * and a preset can set it at or above 1. Hold the Q16 delay line to a
 * magnitude whose product with amp stays inside int64; 2^36 is 2^20 times
 * full scale, which a decaying setting never reaches. */
#define ECHO_Q16_MAX ((int64_t)1 << 36)

static INLINE int64_t echo_sat_q16(int64_t v)
{
   if (v >  ECHO_Q16_MAX)
      return  ECHO_Q16_MAX;
   if (v < -ECHO_Q16_MAX)
      return -ECHO_Q16_MAX;
   return v;
}

static void echo_process_i16(void *data,
      struct dspfilter_output_i16 *output,
      const struct dspfilter_input_i16 *input)
{
   struct echo_data *echo = (struct echo_data*)data;
   int16_t *out           = input->samples;
   unsigned left          = input->frames;

   output->samples        = input->samples;
   output->frames         = input->frames;

   while (left)
   {
      unsigned i, c;
      int64_t sum[ECHO_RUN * 2];   /* Q16 */
      unsigned n   = echo_run_len(echo, left);
      unsigned len = n * 2;
      int32_t amp  = echo->amp_q;

      memset(sum, 0, len * sizeof(*sum));
      for (c = 0; c < echo->num_channels; c++)
      {
         const int64_t *line = echo->channels[c].buffer_i
            + echo->channels[c].ptr * 2;
         for (i = 0; i < len; i++)
            sum[i] += line[i];
      }
      /* Q16 * Q16 -> Q16. */
      for (i = 0; i < len; i++)
         sum[i] = dsp_round_shift(sum[i] * amp, 16);

      for (c = 0; c < echo->num_channels; c++)
      {
         int32_t feedback = echo->channels[c].feedback_q;
         int64_t *line    = echo->channels[c].buffer_i
            + echo->channels[c].ptr * 2;
         for (i = 0; i < len; i++)
            line[i] = echo_sat_q16((int64_t)out[i] * 65536
                  + dsp_round_shift(sum[i] * feedback, 16));
      }
      for (i = 0; i < len; i++)
      {
         int32_t v = (int32_t)dsp_round_shift(
               (int64_t)out[i] * 65536 + sum[i], 16);
         if      (v >  32767) v =  32767;
         else if (v < -32768) v = -32768;
         out[i]    = (int16_t)v;
      }

      echo_advance(echo, n);
      out  += len;
      left -= n;
   }
}

/* Ordered so NaN, which compares false against everything, lands on lo. */
static float echo_clampf(float x, float lo, float hi)
{
   return (x >= lo) ? ((x <= hi) ? x : hi) : lo;
}

static void *echo_init(const struct dspfilter_info *info,
      const struct dspfilter_config *config, void *userdata)
{
   unsigned i, channels;
   size_t arena_len;
   float *delay                          = NULL;
   float *feedback                       = NULL;
   unsigned num_delay                    = 0;
   unsigned num_feedback                 = 0;

   static const float default_delay[]    = { 200.0f };
   static const float default_feedback[] = { 0.5f };
   struct echo_data *echo                = (struct echo_data*)
      calloc(1, sizeof(*echo));

   if (!echo)
      return NULL;
   /* 0 is what the rate is when the audio device never opened. */
   if (!info || info->input_rate < 1)
   {
      free(echo);
      return NULL;
   }

   config->get_float_array(userdata, "delay", &delay,
         &num_delay, default_delay, 1);
   config->get_float_array(userdata, "feedback", &feedback,
         &num_feedback, default_feedback, 1);
   config->get_float(userdata, "amp", &echo->amp, 0.2f);
   echo->amp   = echo_clampf(echo->amp, -16.0f, 16.0f);
   echo->amp_q = (int32_t)floor((double)echo->amp * 65536.0 + 0.5);

   channels            = num_feedback = num_delay = MIN(num_delay, num_feedback);

   /* Both arrays come from the preset: the delays size the lines, and a
    * feedback at or past unity never decays. */
   for (i = 0; i < channels; i++)
   {
      delay[i]    = echo_clampf(delay[i], 1.0f, 2000.0f);
      feedback[i] = echo_clampf(feedback[i], -1.0f, 1.0f);
   }

   /* Measure: the channel descriptors, then per channel a stereo float
    * delay line and its stereo int64 mirror. */
   arena_len           = ECHO_ARENA_NEXT(0, channels * sizeof(struct echo_channel));
   for (i = 0; i < channels; i++)
   {
      unsigned frames  = (unsigned)(delay[i] * info->input_rate / 1000.0f + 0.5f);
      if (!frames)
         goto error;
      arena_len        = ECHO_ARENA_NEXT(arena_len, frames * 2 * sizeof(float));
      arena_len        = ECHO_ARENA_NEXT(arena_len, frames * 2 * sizeof(int64_t));
   }

   if (!(echo->arena = (uint8_t*)calloc(1, arena_len)))
      goto error;

   echo->channels      = (struct echo_channel*)echo->arena;
   echo->num_channels  = channels;
   arena_len           = ECHO_ARENA_NEXT(0, channels * sizeof(struct echo_channel));

   for (i = 0; i < channels; i++)
   {
      unsigned frames  = (unsigned)(delay[i] * info->input_rate / 1000.0f + 0.5f);

      echo->channels[i].buffer     = (float*)(echo->arena + arena_len);
      arena_len        = ECHO_ARENA_NEXT(arena_len, frames * 2 * sizeof(float));
      echo->channels[i].buffer_i   = (int64_t*)(echo->arena + arena_len);
      arena_len        = ECHO_ARENA_NEXT(arena_len, frames * 2 * sizeof(int64_t));

      echo->channels[i].frames     = frames;
      echo->channels[i].feedback   = feedback[i];
      echo->channels[i].feedback_q =
            (int32_t)floor((double)feedback[i] * 65536.0 + 0.5);
   }

   config->free(delay);
   config->free(feedback);
   return echo;

error:
   config->free(delay);
   config->free(feedback);
   echo_free(echo);
   return NULL;
}

static const struct dspfilter_implementation echo_plug = {
   echo_init,
   echo_process,
   echo_free,

   DSPFILTER_API_VERSION,
   "Multi-Echo",
   "echo",

   echo_process_i16,
};

#ifdef HAVE_FILTERS_BUILTIN
#define dspfilter_get_implementation echo_dspfilter_get_implementation
#endif

const struct dspfilter_implementation *dspfilter_get_implementation(dspfilter_simd_mask_t mask)
{
   (void)mask;
   return &echo_plug;
}

#undef dspfilter_get_implementation
