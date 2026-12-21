/* The unity passthrough end to end: an int16 batch at a pinned ratio
 * of 1.0 reaches an s16 device with no conversion and no staging, on
 * the float path, the integer front pair and the threaded pipeline
 * alike.  The conversions are counted through linker wraps, so a pass
 * that slipped back in is a failure, not just a slowdown; the output is
 * compared to the source bit for bit, which also proves the resampler
 * never ran - its unity-ratio response is not an identity.  The staged
 * fallbacks (a float device, non-unity gain, the resume ramp, rate
 * control) are asserted to still take the conversions they need. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../audio/audio_driver.c"

#define FRAMES  800
/* Room for rate control's excursion above unity. */
#define CAPTURE (FRAMES + 64)
static int16_t source_i[FRAMES * 2];
static float   source_f[FRAMES * 2];
static int16_t captured_i[CAPTURE * 2];
static float   captured_f[CAPTURE * 2];
static size_t  captured_samples, device_bytes;
static bool    device_float;
static unsigned failures;

static size_t widened_samples, narrowed_samples;
static unsigned s16_to_float_calls, float_to_s16_calls;
void __real_convert_s16_to_float(float *out, const int16_t *in,
      size_t samples, float gain);
void __real_convert_float_to_s16(int16_t *out, const float *in,
      size_t samples);
void __wrap_convert_s16_to_float(float *out, const int16_t *in,
      size_t samples, float gain)
{
   /* The pause history mirror is independent of device conversion.
    * Its samples and wraparound are checked in pause_history_case. */
   uintptr_t offset = (uintptr_t)out - (uintptr_t)audio_driver_st.pause_hist;
   if (offset >= sizeof(audio_driver_st.pause_hist))
   {
      s16_to_float_calls++;
      widened_samples += samples;
   }
   __real_convert_s16_to_float(out, in, samples, gain);
}
/* Where each narrowing read from: the frontend's float buffer, or the
 * input where it lies */
static const float *f2s_last_in;
static bool         f2s_from_own;
void __wrap_convert_float_to_s16(int16_t *out, const float *in,
      size_t samples)
{
   const float *own = audio_driver_st.output_samples_buf;
   float_to_s16_calls++;
   narrowed_samples += samples;
   f2s_last_in = in;
   /* Narrowing may start past the pause-muted prefix. */
   if (own && (uintptr_t)in - (uintptr_t)own < audio_driver_st.output_samples_buf_length)
      f2s_from_own = true;
   __real_convert_float_to_s16(out, in, samples);
}

static void *test_init(const char *device, unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   (void)device;
   device_bytes = (size_t)latency * rate / 1000 * 2
         * (device_float ? sizeof(float) : sizeof(int16_t));
   *new_rate = rate;
   return &device_bytes;
}

static ssize_t test_write(void *data, const void *buf, size_t len)
{
   size_t sample = device_float ? sizeof(float) : sizeof(int16_t);
   (void)data;
   if (captured_samples + len / sample > CAPTURE * 2)
      abort();
   if (device_float)
      memcpy(captured_f + captured_samples, buf, len);
   else
      memcpy(captured_i + captured_samples, buf, len);
   captured_samples += len / sample;
   return len;
}

static size_t test_avail(void *data) { (void)data; return device_bytes; }
static size_t test_wait(void *data, size_t len)
{ (void)data; (void)len; return device_bytes; }
static bool test_float(void *data) { (void)data; return device_float; }
static bool test_start(void *data, bool shutdown)
{ (void)data; (void)shutdown; return true; }
static void test_free(void *data) { (void)data; }

static void counters_reset(void)
{
   captured_samples   = 0;
   widened_samples = narrowed_samples = 0;
   s16_to_float_calls = 0;
   float_to_s16_calls = 0;
   f2s_last_in        = NULL;
   f2s_from_own       = false;
   memset(captured_i, 0, sizeof(captured_i));
   memset(captured_f, 0, sizeof(captured_f));
}

static void setup(bool dev_float, bool threaded, bool rate_control,
      bool fastpath_s16, float volume)
{
   audio_driver_state_t *st = &audio_driver_st;
   settings_t *settings     = config_get_ptr();

   device_float = dev_float;
   memset(settings, 0, sizeof(*settings));
   settings->bools.audio_enable             = true;
   settings->bools.audio_sync               = true;
   settings->bools.audio_threaded_pipeline  = threaded;
   settings->bools.audio_rate_control       = rate_control;
   settings->bools.audio_fastpath_s16       = fastpath_s16;
   settings->uints.audio_output_sample_rate = 48000;
   settings->uints.audio_latency            = 64;
   settings->floats.slowmotion_ratio        = 1.0f;
   strcpy(settings->arrays.audio_resampler, "sinc");
   settings->uints.audio_resampler_quality  = RESAMPLER_QUALITY_NORMAL;

   st->input       = 48000;
   st->volume_gain = volume;
   audio_driver_set_core_float(false);
   video_state_get_ptr()->av_info.timing.fps         = 60.0;
   video_state_get_ptr()->av_info.timing.sample_rate = 48000;
   if (!audio_driver_init_internal(settings, false))
      abort();
   audio_driver_publish_runloop();
   st->pipe_priming       = false;
   st->rate_control_delta = rate_control ? 0.005f : 0.0f;
   counters_reset();
}

static void batch(bool threaded)
{
   audio_driver_state_t *st = &audio_driver_st;
   unsigned passes = 0;
   audio_driver_sample_batch(source_i, FRAMES);
   if (threaded)
      while (retro_spsc_read_avail(&st->pipe_ring))
      {
         if (++passes > FRAMES)
            abort();
         audio_driver_pipeline_consume(st);
      }
}

static unsigned mismatched_i(void)
{
   size_t i;
   unsigned m = 0;
   for (i = 0; i < FRAMES * 2; i++)
      if (captured_i[i] != source_i[i])
         m++;
   return m;
}

static void identity_case(bool threaded, bool fastpath_s16)
{
   audio_driver_state_t *st = &audio_driver_st;
   const char *what = fastpath_s16 ? "integer front pair"
         : (threaded ? "threaded pipeline" : "inline");
   setup(false, threaded, false, fastpath_s16, 1.0f);
   batch(threaded);
   if (     captured_samples != FRAMES * 2 || mismatched_i()
         || s16_to_float_calls || float_to_s16_calls
         || !st->resampler_bypassed)
   {
      printf("FAIL %s: frames=%u mismatches=%u s16->f=%u f->s16=%u bypassed=%d\n",
            what, (unsigned)(captured_samples / 2), mismatched_i(),
            s16_to_float_calls, float_to_s16_calls,
            (int)st->resampler_bypassed);
      failures++;
   }
   else
      printf("%s: the batch reached the device as it is\n", what);
   audio_driver_deinit();
}

static void float_device_case(void)
{
   size_t i;
   unsigned m = 0;
   setup(true, false, false, false, 1.0f);
   batch(false);
   for (i = 0; i < FRAMES * 2; i++)
      if (captured_f[i] != source_f[i])
         m++;
   if (     captured_samples != FRAMES * 2 || m
         || s16_to_float_calls != 1 || float_to_s16_calls)
   {
      printf("FAIL float device: frames=%u mismatches=%u s16->f=%u f->s16=%u\n",
            (unsigned)(captured_samples / 2), m,
            s16_to_float_calls, float_to_s16_calls);
      failures++;
   }
   else
      printf("float device: one conversion, straight to the output\n");
   audio_driver_deinit();
}

static void muted_float_device_case(bool core_float, bool fastpath, unsigned mute)
{
   size_t i;
   size_t skipped = MIN(mute, FRAMES);
   setup(true, false, false, fastpath, 1.0f);
   audio_driver_set_core_float(core_float);
   audio_driver_st.pause_mute_frames = mute;
   if (core_float)
      audio_driver_sample_batch_float(source_f, FRAMES);
   else
      batch(false);
   for (i = 0; i < FRAMES * 2; i++)
      if (captured_f[i] != (i < skipped * 2 ? 0.0f : source_f[i]))
         break;
   if (i != FRAMES * 2 || captured_samples != FRAMES * 2
         || widened_samples != (core_float ? 0 : (FRAMES - skipped) * 2)
         || audio_driver_st.pause_mute_frames != mute - skipped)
   {
      printf("FAIL muted float output: float input=%d fastpath=%d mute=%u widened=%u first mismatch=%u\n",
            core_float, fastpath, mute, (unsigned)widened_samples, (unsigned)i);
      failures++;
   }
   audio_driver_deinit();
   audio_driver_set_core_float(false);
}

/* The integer front pair with a master gain, which now carries the batch
 * into the output scratch in one pass instead of a copy and a gain over
 * it: every sample must still be the Q16 multiply of the source - round
 * half away from zero, saturated - with no conversion on the way, at an
 * attenuation and at a boost that saturates. */
static void integer_gain_case(float volume)
{
   audio_driver_state_t *st = &audio_driver_st;
   int32_t gain_q16 = (int32_t)(volume * 65536.0f + 0.5f);
   unsigned m = 0;
   size_t i;
   setup(false, false, false, true, volume);
   batch(false);
   for (i = 0; i < FRAMES * 2; i++)
   {
      int64_t p = (int64_t)source_i[i] * gain_q16;
      int64_t v = (p >= 0) ? ((p + 0x8000) >> 16) : -(((-p + 0x8000) >> 16));
      if (v > 32767) v = 32767; else if (v < -32768) v = -32768;
      if (captured_i[i] != (int16_t)v)
         m++;
   }
   if (     captured_samples != FRAMES * 2 || m
         || s16_to_float_calls || float_to_s16_calls
         || !st->resampler_bypassed)
   {
      printf("FAIL integer gain %.2f: frames=%u mismatches=%u s16->f=%u f->s16=%u bypassed=%d\n",
            volume, (unsigned)(captured_samples / 2), m,
            s16_to_float_calls, float_to_s16_calls,
            (int)st->resampler_bypassed);
      failures++;
   }
   else
      printf("integer gain %.2f: the Q16 multiply bit for bit\n",
            volume);
   audio_driver_deinit();
}

static void check_input_gain(void)
{
   float src[80], dst[80];
   size_t n, i;
   for (i = 0; i < 80; i++)
      src[i] = ((int)i - 40) / 16.0f;
   for (n = 60; n <= 72; n++)
   {
      dst[0] = dst[n + 1] = 9.0f;
      audio_driver_scale_input(dst + 1, src + 1, n, 1.75f);
      for (i = 1; i <= n; i++)
         if (dst[i] != src[i] * 1.75f)
            break;
      if (i <= n || dst[0] != 9.0f || dst[n + 1] != 9.0f)
      {
         printf("FAIL unclipped input gain at %u samples\n", (unsigned)n);
         failures++;
      }
   }
}

extern bool test_synth_on, test_synth_silent;
static float synth_at(size_t i) { return (float)((int)(i % 64) - 32) / 256.0f; }

/* An in-process MIDI synth summed into the game audio. On the integer
 * front pair the sum is written from the game audio into the writable
 * view in one pass; for a float core in the pass that brings its audio
 * in. Both must give what the copy and then the add gave, and a synth
 * that renders nothing must leave the batch on its passthrough. */
static void synth_case(bool fastpath_s16, bool core_float, bool silent, float gain)
{
   const char *what = silent
         ? (fastpath_s16 ? "silent synth, integer front pair"
                         : "silent synth, float path")
         : core_float ? "synth, float core" : fastpath_s16
         ? "synth, integer front pair" : "synth, PCM to float";
   bool float_mix = !silent && !fastpath_s16;
   size_t frames = gain == 1.0f ? FRAMES : FRAMES - 1;
   unsigned m = 0;
   size_t i;
   test_synth_on     = true;
   test_synth_silent = silent;
   setup(float_mix, false, false, fastpath_s16, gain);
   if (core_float)
   {
      audio_driver_set_core_float(true);
      audio_driver_sample_batch_float(source_f, frames);
   }
   else
      audio_driver_sample_batch(source_i, frames);
   for (i = 0; i < frames * 2; i++)
   {
      if (silent)
         m += captured_i[i] != source_i[i];
      else if (float_mix)
         m += captured_f[i] != (float)(source_f[i] * gain) + synth_at(i) * gain;
      else
      {
         int32_t v = (int32_t)source_i[i] + audio_float_to_s16_sat(synth_at(i));
         if (v > 32767) v = 32767; else if (v < -32768) v = -32768;
         m += fastpath_s16 && captured_i[i] != (int16_t)v;
      }
   }
   if (captured_samples != frames * 2 || m
         || (silent && (s16_to_float_calls || float_to_s16_calls)))
   {
      printf("FAIL %s: frames=%u mismatches=%u s16->f=%u f->s16=%u\n", what,
            (unsigned)(captured_samples / 2), m,
            s16_to_float_calls, float_to_s16_calls);
      failures++;
   }
   else
      printf("%s: %s\n", what, silent
            ? "the batch stays on its passthrough"
            : "the sum as the copy and the add left it");
   audio_driver_deinit();
   audio_driver_set_core_float(false);
   test_synth_on = test_synth_silent = false;
}

/* A lending int16 device: the span is the capture itself */
static size_t test_begin(void *data, size_t len, void **region)
{
   size_t room = (CAPTURE * 2 - captured_samples) * sizeof(int16_t);
   (void)data;
   if (len > room)
      len = room;
   *region = captured_i + captured_samples;
   return len;
}
static ssize_t test_end(void *data, size_t len)
{
   (void)data;
   captured_samples += len / sizeof(int16_t);
   return (ssize_t)len;
}

/* A float core at a pinned 1.0 on an int16 device: with nothing after
 * the bypass to change it - no mixer, no clamp, no ramp - the input is
 * narrowed where it lies, not copied into the frontend's float buffer
 * first. Inline, threaded, and into a driver's lent span; the output is
 * the source narrowed, bit for bit. A resume ramp writes to scratch
 * and must leave the input untouched. */
static void float_core_s16_case(bool threaded, bool lend, unsigned mute)
{
   audio_driver_state_t *st = &audio_driver_st;
   static audio_driver_state_t reference;
   static float original[FRAMES * 2], finished[FRAMES * 2];
   static int16_t expect[FRAMES * 2];
   bool fade = mute != 0;
   const char *what = fade ? "float core, s16 device, resume ramp"
         : lend ? "float core, s16 device, lent span"
         : threaded ? "float core, s16 device, threaded"
         : "float core, s16 device";
   unsigned m = 0, passes = 0;
   size_t i;

   if (lend)
   {
      audio_null.write_begin = test_begin;
      audio_null.write_end   = test_end;
   }
   setup(false, threaded, false, false, 1.0f);
   audio_driver_set_core_float(true);
   st->fade_in_frames = fade ? AUDIO_PAUSE_TAIL_FRAMES : 0;
   st->pause_mute_frames = mute;
   memcpy(original, source_f, sizeof(original));
   memcpy(finished, original, sizeof(finished));
   reference.fade_in_frames = st->fade_in_frames;
   reference.pause_mute_frames = st->pause_mute_frames;
   audio_driver_pause_track(&reference, finished, FRAMES, true);
   audio_driver_sample_batch_float(source_f, FRAMES);
   if (threaded)
      while (retro_spsc_read_avail(&st->pipe_ring))
      {
         if (++passes > FRAMES)
            abort();
         audio_driver_pipeline_consume(st);
      }
   __real_convert_float_to_s16(expect, finished, FRAMES * 2);
   for (i = 0; i < FRAMES * 2; i++)
      m += captured_i[i] != expect[i];

   if (     captured_samples != FRAMES * 2 || m || (!!float_to_s16_calls != (mute < FRAMES))
         || !st->resampler_bypassed
         || (!fade && f2s_from_own)
         || (!fade && !threaded && f2s_last_in != source_f)
         || narrowed_samples != (FRAMES - MIN(mute, FRAMES)) * 2
         || (fade && mute < FRAMES && !f2s_from_own)
         || memcmp(original, source_f, sizeof(original)))
   {
      printf("FAIL %s: frames=%u mismatches=%u f->s16=%u bypassed=%d "
            "from_own=%d from_source=%d\n", what,
            (unsigned)(captured_samples / 2), m, float_to_s16_calls,
            (int)st->resampler_bypassed, (int)f2s_from_own,
            (int)(f2s_last_in == source_f));
      failures++;
   }
   else
      printf("%s: %s\n", what, fade
            ? "ramped into scratch from the borrowed input"
            : "narrowed from the input where it lies");
   audio_driver_deinit();
   audio_driver_set_core_float(false);
   audio_null.write_begin = NULL;
   audio_null.write_end   = NULL;
}

static void staged_case(const char *what, bool rate_control, float volume,
      unsigned fade_frames, bool expect_bypassed)
{
   audio_driver_state_t *st = &audio_driver_st;
   setup(false, false, rate_control, false, volume);
   /* The whole ramp, so its head attenuates the first sample. */
   st->fade_in_frames = fade_frames ? AUDIO_PAUSE_TAIL_FRAMES : 0;
   batch(false);
   if (     !captured_samples
         || (!s16_to_float_calls && !float_to_s16_calls)
         || st->resampler_bypassed != expect_bypassed)
   {
      printf("FAIL %s: frames=%u s16->f=%u f->s16=%u bypassed=%d\n",
            what, (unsigned)(captured_samples / 2),
            s16_to_float_calls, float_to_s16_calls,
            (int)st->resampler_bypassed);
      failures++;
   }
   else if (fade_frames && captured_i[0] == source_i[0] && source_i[0])
   {
      printf("FAIL %s: the ramp left the first sample untouched\n", what);
      failures++;
   }
   else
   {
      /* The ramp spent, the identity write resumes. */
      if (fade_frames)
      {
         counters_reset();
         batch(false);
         if (mismatched_i() || s16_to_float_calls || float_to_s16_calls)
         {
            printf("FAIL %s: identity did not resume after the ramp\n", what);
            failures++;
         }
      }
      printf("%s: staged, with the conversions it needs\n", what);
   }
   audio_driver_deinit();
}

static void pcm_resume_case(void)
{
   static audio_driver_state_t reference;
   int16_t expected[FRAMES * 2], original[FRAMES * 2];
   setup(false, false, false, true, 1.0f);
   memcpy(original, source_i, sizeof(original));
   memcpy(expected, source_i, sizeof(expected));
   reference.fade_in_frames = audio_driver_st.fade_in_frames = 64;
   reference.pause_mute_frames = audio_driver_st.pause_mute_frames = 17;
   audio_driver_pause_track(&reference, expected, FRAMES, false);
   counters_reset();
   batch(false);
   if (captured_samples != FRAMES * 2 || memcmp(captured_i, expected, sizeof(expected))
         || memcmp(source_i, original, sizeof(original))
         || s16_to_float_calls || float_to_s16_calls || !audio_driver_st.resampler_bypassed)
   {
      puts("FAIL: unity PCM resume output or source changed unexpectedly");
      failures++;
   }
   audio_driver_deinit();
}

static void separate_pause_source_case(void)
{
   static audio_driver_state_t st;
   int16_t input[32], original[32], expected[32], actual[32];
   unsigned fade, mute, i;
   for (i = 0; i < 32; i++)
      original[i] = (int16_t)(i * 1703 - 24000);
   for (fade = 0; fade <= 20; fade += 5)
      for (mute = 0; mute <= 20; mute += 5)
      {
         memcpy(input, original, sizeof(input));
         memcpy(expected, input, sizeof(input));
         memset(actual, 0x55, sizeof(actual));
         st.fade_in_frames = fade;
         st.pause_mute_frames = mute;
         audio_driver_pause_track(&st, expected, 16, false);
         st.fade_in_frames = fade;
         st.pause_mute_frames = mute;
         audio_driver_pause_track_from(&st, input, actual, 16, false);
         if (memcmp(input, original, sizeof(input))
               || memcmp(actual, expected, sizeof(actual))
               || st.fade_in_frames != (fade > 16 ? fade - 16 : 0)
               || st.pause_mute_frames != (mute > 16 ? mute - 16 : 0))
         {
            printf("FAIL: separate PCM source fade=%u mute=%u\n", fade, mute);
            failures++;
         }
      }
}

static void overlapping_fade_case(void)
{
   static audio_driver_state_t st;
   int16_t input[32], expected[32];
   unsigned i;
   for (i = 0; i < 32; i++)
      input[i] = (i & 1) ? -24000 : 16000;
   memcpy(expected, input, sizeof(input));
   st.fade_in_frames = 16;
   audio_driver_pause_track(&st, expected, 16, false);
   memset(expected, 0, 10 * 2 * sizeof(int16_t));

   st.fade_in_frames = 16;
   st.pause_mute_frames = 10;
   audio_driver_pause_track(&st, input, 8, false);
   audio_driver_pause_track(&st, input + 16, 8, false);
   if (memcmp(input, expected, sizeof(input)) || st.fade_in_frames || st.pause_mute_frames)
   {
      puts("FAIL: resume ramp across fully and partly muted blocks");
      failures++;
   }
}

static void pause_history_case(bool is_float)
{
   static audio_driver_state_t st;
   enum { frames = AUDIO_PAUSE_HIST_FRAMES + 3 };
   static int16_t pcm[frames * 2];
   static float fp[frames * 2];
   unsigned i;
   memset(&st, 0, sizeof(st));
   st.pause_hist_pos = AUDIO_PAUSE_HIST_FRAMES - 5;
   for (i = 0; i < frames * 2; i++)
   {
      pcm[i] = (int16_t)((int)i - frames);
      fp[i] = pcm[i] / 32768.0f;
   }
   audio_driver_pause_track(&st, is_float ? (void*)fp : (void*)pcm, frames, is_float);
   for (i = 0; i < AUDIO_PAUSE_HIST_FRAMES; i++)
   {
      unsigned pos = (AUDIO_PAUSE_HIST_FRAMES - 5 + i) % AUDIO_PAUSE_HIST_FRAMES;
      if (memcmp(st.pause_hist + pos * 2, fp + (i + 3) * 2, 2 * sizeof(float)))
         break;
   }
   if (i != AUDIO_PAUSE_HIST_FRAMES || st.pause_hist_pos != AUDIO_PAUSE_HIST_FRAMES - 5
         || st.pause_hist_fill != AUDIO_PAUSE_HIST_FRAMES
         || memcmp(st.last_out, fp + (frames - 1) * 2, sizeof(st.last_out)))
   {
      printf("FAIL: wrapped %s pause history\n", is_float ? "float" : "int16");
      failures++;
   }
}

int main(void)
{
   size_t i;
   audio_null.init          = test_init;
   audio_null.write         = test_write;
   audio_null.free          = test_free;
   audio_null.start         = test_start;
   audio_null.use_float     = test_float;
   audio_null.write_avail   = test_avail;
   audio_null.buffer_size   = test_avail;
   audio_null.wait_writable = test_wait;
   for (i = 0; i < FRAMES * 2; i++)
   {
      source_i[i] = (int16_t)((int)(i % 1000) - 500);
      source_f[i] = (float)source_i[i] / 32768.0f;
   }
   identity_case(false, false);
   pause_history_case(false);
   pause_history_case(true);
   pcm_resume_case();
   separate_pause_source_case();
   overlapping_fade_case();
   identity_case(true,  false);
   identity_case(false, true);
   float_device_case();
   muted_float_device_case(false, false, 17);
   muted_float_device_case(false, true, 17);
   muted_float_device_case(true, false, 17);
   muted_float_device_case(false, false, FRAMES + 3);
   muted_float_device_case(false, true, FRAMES + 3);
   muted_float_device_case(true, false, FRAMES + 3);
   staged_case("gain",         false, 0.5f, 0, true);
   integer_gain_case(0.5f);
   integer_gain_case(3.98f);
   check_input_gain();
   synth_case(true,  false, false, 1.0f);
   synth_case(false, true,  false, 1.0f);
   synth_case(false, false, false, 1.0f);
   synth_case(false, true,  false, 0.73f);
   synth_case(false, false, false, 0.73f);
   synth_case(true,  false, true, 1.0f);
   synth_case(false, false, true, 1.0f);
   float_core_s16_case(false, false, 0);
   float_core_s16_case(true,  false, 0);
   float_core_s16_case(false, true,  0);
   float_core_s16_case(false, false, 17);
   float_core_s16_case(false, true,  17);
   float_core_s16_case(true,  false, 17);
   float_core_s16_case(false, false, FRAMES);
   float_core_s16_case(false, true,  FRAMES);
   staged_case("resume ramp",  false, 1.0f, 8, true);
   staged_case("rate control", true,  1.0f, 0, false);
   if (failures)
   {
      printf("%u failure(s)\n", failures);
      return 1;
   }
   printf("unity identity: the passthrough keeps one buffer end to end, and every fallback still converts\n");
   return 0;
}
