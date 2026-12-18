/* Exercise real init, batch submission and consumption without a device clock. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../audio/audio_driver.c"

#define FRAMES 800
static float source_f[FRAMES * 2];
static int16_t source_i[FRAMES * 2];
static float captured[FRAMES * 2];
static size_t captured_samples, device_bytes;
static unsigned failures;
extern bool pipeline_consumer_running;

static void *test_init(const char *device, unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   (void)device;
   device_bytes = (size_t)latency * rate / 1000 * 2 * sizeof(float);
   *new_rate = rate;
   return &device_bytes;
}

static ssize_t test_write(void *data, const void *buf, size_t len)
{
   (void)data;
   if (captured_samples + len / sizeof(float) > FRAMES * 2)
      abort();
   memcpy(captured + captured_samples, buf, len);
   captured_samples += len / sizeof(float);
   return len;
}

static size_t test_avail(void *data) { (void)data; return device_bytes; }
static size_t test_wait(void *data, size_t len)
{ (void)data; (void)len; return device_bytes; }
static bool test_float(void *data) { (void)data; return true; }
static bool test_start(void *data, bool shutdown)
{ (void)data; (void)shutdown; return true; }
static void test_free(void *data) { (void)data; }
static uint32_t scripted_layout = AUDIO_LAYOUT_STEREO;
static uint32_t test_layout(void *data) { (void)data; return scripted_layout; }

static void run_case(bool floating, bool threaded, unsigned latency)
{
   audio_driver_state_t *st = &audio_driver_st;
   settings_t *settings = config_get_ptr();
   size_t i, mismatches = 0;
   unsigned passes = 0;
   bool format_ok;

   memset(settings, 0, sizeof(*settings));
   settings->bools.audio_enable = true;
   settings->bools.audio_sync = true;
   settings->bools.audio_threaded_pipeline = threaded;
   settings->uints.audio_output_sample_rate = 48000;
   settings->uints.audio_latency = latency;
   settings->floats.slowmotion_ratio = 1.0f;
   strcpy(settings->arrays.audio_resampler, "sinc");
   settings->uints.audio_resampler_quality = RESAMPLER_QUALITY_NORMAL;

   st->input = 48000;
   st->volume_gain = 1.0f;
   audio_driver_set_core_float(floating);
   video_state_get_ptr()->av_info.timing.fps = 60.0;
   video_state_get_ptr()->av_info.timing.sample_rate = 48000;
   if (!audio_driver_init_internal(settings, false))
      abort();

   format_ok = !threaded || (st->pipe_float == floating &&
         st->pipe_frame_bytes == 2 * (floating ? sizeof(float) : sizeof(int16_t)));
   /* Priming affects scheduling, not this one-batch sample identity test. */
   st->pipe_priming = false;
   captured_samples = 0;
   memset(captured, 0, sizeof(captured));
   if (floating)
      audio_driver_sample_batch_float(source_f, FRAMES);
   else
      audio_driver_sample_batch(source_i, FRAMES);
   if (threaded)
      while (retro_spsc_read_avail(&st->pipe_ring))
      {
         if (++passes > FRAMES)
            abort();
         audio_driver_pipeline_consume(st);
      }
   for (i = 0; i < FRAMES * 2; i++)
      if (captured[i] != source_f[i])
         mismatches++;
   printf("%s %s %u ms: format=%s frames=%u mismatched_samples=%u passes=%u\n",
         floating ? "float" : "int16", threaded ? "threaded" : "inline",
         latency, format_ok ? "OK" : "BAD", (unsigned)(captured_samples / 2),
         (unsigned)mismatches, passes);
   if (!format_ok || captured_samples != FRAMES * 2 || mismatches)
      failures++;
   audio_driver_deinit();
}

/* The stride against the width, when the float negotiation lands after
 * the pipe came up wide.
 *
 * audio_driver_set_core_float() takes the format when the ring is
 * still empty, which it must - the negotiation can arrive after init.
 * But it recomputed the stride for a stereo frame while the ring had
 * been built for the canonical wide one, so the two disagreed: a
 * stride of 8 bytes against a frame 11 slots across. Every count on
 * the pipe is in frames and only the edge speaks bytes, so what that
 * disagreement produces is a ring read at a fraction of the frames it
 * holds.
 *
 * The order here is the one that reaches it: multi negotiated first,
 * the pipe built wide, float negotiated after, on an empty ring. */
static void wide_then_float_case(void)
{
   audio_driver_state_t *st = &audio_driver_st;
   settings_t *settings     = config_get_ptr();
   size_t want;

   memset(settings, 0, sizeof(*settings));
   settings->bools.audio_enable            = true;
   settings->bools.audio_sync              = true;
   settings->bools.audio_threaded_pipeline = true;
   settings->uints.audio_output_sample_rate = 48000;
   settings->uints.audio_latency           = 64;
   settings->floats.slowmotion_ratio       = 1.0f;
   strcpy(settings->arrays.audio_resampler, "sinc");
   settings->uints.audio_resampler_quality = RESAMPLER_QUALITY_NORMAL;

   st->input       = 48000;
   st->volume_gain = 1.0f;
   video_state_get_ptr()->av_info.timing.fps         = 60.0;
   video_state_get_ptr()->av_info.timing.sample_rate = 48000;

   /* A core that took the multi-channel entry and int16 output, in
    * front of a 5.1 device: the ring carries the wide frame. */
   audio_null.layout = test_layout;
   scripted_layout   = AUDIO_LAYOUT_5POINT1;
   audio_driver_set_core_multi(true);
   audio_driver_set_core_float(false);
   if (!audio_driver_init_internal(settings, false))
      abort();

   if (st->pipe_channels != AUDIO_PIPE_CANON_CHANNELS)
   {
      printf("wide+float: the pipe did not come up wide (%u channels)\n",
            st->pipe_channels);
      failures++;
      audio_driver_set_core_multi(false);
      audio_driver_deinit();
      audio_null.layout = NULL;
      return;
   }

   /* And the float entry lands afterwards, on an empty ring, with the
    * wrapper's consumer running: decided at once, and installed by the
    * consumer before its next pass, the producer writing nothing until
    * it has. A populated ring keeps its native format there too. */
   {
      audio_driver_t wrapper = *st->current_audio;
      const audio_driver_t *saved = st->current_audio;
      float frame[AUDIO_PIPE_CANON_CHANNELS];
      size_t head;
      wrapper.ident = "audio-thread";
      st->current_audio = &wrapper;
      pipeline_consumer_running = true;
      audio_driver_set_core_float(true);
      head = retro_atomic_load_relaxed_size(&st->pipe_ring.head);
      memset(source_f, 0, sizeof(source_f));
      audio_driver_sample_batch_float(source_f, 1);
      if (     !audio_driver_format_pending(st) || st->pipe_float
            || retro_atomic_load_relaxed_size(&st->pipe_ring.head) != head)
      {
         printf("wide+float: the format changed, or the producer wrote,"
               " before the consumer's pass\n");
         failures++;
      }
      audio_driver_pipeline_pause_apply(st, true);
      if (audio_driver_format_pending(st) || !st->pipe_float)
      {
         printf("wide+float: the consumer's pass did not install the format\n");
         failures++;
      }
      memset(frame, 0, sizeof(frame));
      if (retro_spsc_write(&st->pipe_ring, frame, st->pipe_frame_bytes)
            != st->pipe_frame_bytes) abort();
      audio_driver_set_core_float(false);
      audio_driver_pipeline_pause_apply(st, true);
      if (!st->pipe_float)
      {
         printf("wide+float: the handed-over change reinterpreted queued samples\n");
         failures++;
      }
      retro_spsc_skip(&st->pipe_ring, st->pipe_frame_bytes);
      audio_driver_set_core_float(true);
      audio_driver_pipeline_pause_apply(st, true);
      pipeline_consumer_running = false;
      st->current_audio = saved;
   }

   want = (size_t)st->pipe_channels * sizeof(float);
   if (st->pipe_frame_bytes != want)
   {
      printf("wide+float: stride is %u bytes for a %u-slot frame,"
             " should be %u\n",
            (unsigned)st->pipe_frame_bytes, st->pipe_channels,
            (unsigned)want);
      failures++;
   }
   else
      printf("wide+float: stride %u bytes for a %u-slot frame\n",
            (unsigned)st->pipe_frame_bytes, st->pipe_channels);

   /* Queued native samples cannot be reinterpreted by negotiation. */
   {
      float frame[AUDIO_PIPE_CANON_CHANNELS];
      size_t bytes = st->pipe_frame_bytes;
      memset(frame, 0, sizeof(frame));
      if (retro_spsc_write(&st->pipe_ring, frame, bytes) != bytes) abort();
      audio_driver_set_core_float(false);
      if (!st->pipe_float || st->pipe_frame_bytes != bytes) failures++;
      retro_spsc_skip(&st->pipe_ring, bytes);
      audio_driver_set_core_float(false);
      if (st->pipe_float || st->pipe_frame_bytes != AUDIO_PIPE_CANON_CHANNELS * sizeof(int16_t)) failures++;
   }
   audio_driver_set_core_multi(false);
   audio_driver_set_core_float(false);
   audio_driver_deinit();
   audio_null.layout = NULL;
}

/* Rate control against a driver that reports a size but not a fill.
 *
 * write_avail() is optional: a driver that cannot measure its fill
 * leaves it NULL rather than reporting a constant. buffer_size() is
 * separate, and a driver may well have one and not the other - audioio
 * does, on the platforms whose audio_prinfo carries no seek. The gate
 * checked only buffer_size, so such a driver took the rate control
 * flag anyway - and that flag is the only thing standing between
 * audio_driver_compute_rate_adjust() and a null write_avail(), so the
 * first batch past the DRC threshold called it. */
static void control_gate_case(void)
{
   audio_driver_state_t *st = &audio_driver_st;
   settings_t *settings     = config_get_ptr();
   size_t (*saved_avail)(void*) = audio_null.write_avail;
   unsigned pass;

   /* pass 0: no write_avail, the flag must stay clear.
    * pass 1: both present, it must still be set - a gate that refuses
    * everything would pass the first half on its own. */
   for (pass = 0; pass < 2; pass++)
   {
      audio_null.write_avail = pass ? saved_avail : NULL;

      memset(settings, 0, sizeof(*settings));
      settings->bools.audio_enable             = true;
      settings->bools.audio_sync               = true;
      settings->bools.audio_rate_control       = true;
      settings->uints.audio_output_sample_rate = 48000;
      settings->uints.audio_latency            = 64;
      settings->floats.slowmotion_ratio        = 1.0f;
      strcpy(settings->arrays.audio_resampler, "sinc");
      settings->uints.audio_resampler_quality  = RESAMPLER_QUALITY_NORMAL;

      st->input       = 48000;
      st->volume_gain = 1.0f;
      audio_driver_set_core_float(true);
      video_state_get_ptr()->av_info.timing.fps         = 60.0;
      video_state_get_ptr()->av_info.timing.sample_rate = 48000;
      if (!audio_driver_init_internal(settings, false))
         abort();

      if (!!(AUDIO_FLAGS_GET(st) & AUDIO_FLAG_CONTROL) != !!pass)
      {
         printf("control gate: write_avail %s, rate control %s\n",
               pass ? "present" : "absent",
               (AUDIO_FLAGS_GET(st) & AUDIO_FLAG_CONTROL) ? "on" : "off");
         failures++;
      }

      /* Past the DRC threshold, which is where the null call was. */
      captured_samples = 0;
      audio_driver_sample_batch_float(source_f, FRAMES);
      audio_driver_deinit();
   }

   audio_null.write_avail = saved_avail;
   printf("control gate: a driver without write_avail does not take rate control\n");
}

/* The integer front pair exists only behind the Resample to Fixed
 * Integer hint, which reinits audio; nothing else reads it, so with the
 * hint off no integer tables are built. A batch goes through either
 * way. */
static size_t counted_bytes;
static ssize_t count_write(void *data, const void *buf, size_t len)
{
   (void)data; (void)buf;
   counted_bytes += len;
   return len;
}

static void fastpath_gate_case(void)
{
   audio_driver_state_t *st = &audio_driver_st;
   settings_t *settings     = config_get_ptr();
   ssize_t (*saved_write)(void*, const void*, size_t) = audio_null.write;
   unsigned pass;
   audio_null.write = count_write;
   for (pass = 0; pass < 2; pass++)
   {
      memset(settings, 0, sizeof(*settings));
      settings->bools.audio_enable             = true;
      settings->bools.audio_sync               = true;
      settings->bools.audio_fastpath_s16       = pass != 0;
      settings->uints.audio_output_sample_rate = 48000;
      settings->uints.audio_latency            = 64;
      settings->floats.slowmotion_ratio        = 1.0f;
      strcpy(settings->arrays.audio_resampler, "sinc");
      settings->uints.audio_resampler_quality  = RESAMPLER_QUALITY_HIGHEST;

      st->input       = 48000;
      st->volume_gain = 1.0f;
      audio_driver_set_core_float(false);
      video_state_get_ptr()->av_info.timing.fps         = 60.0;
      video_state_get_ptr()->av_info.timing.sample_rate = 48000;
      if (!audio_driver_init_internal(settings, false))
         abort();
      if ((st->resampler_data_int16 != NULL) != (pass != 0)
            || (st->input_data_int16 != NULL) != (pass != 0))
      {
         printf("fastpath gate: hint %s, integer front pair %s\n",
               pass ? "on" : "off",
               st->resampler_data_int16 ? "built" : "absent");
         failures++;
      }
      counted_bytes = 0;
      audio_driver_publish_runloop();
      audio_driver_sample_batch(source_i, FRAMES);
      if (!counted_bytes)
      {
         printf("fastpath gate: hint %s, nothing reached the device\n",
               pass ? "on" : "off");
         failures++;
      }
      audio_driver_deinit();
   }
   audio_null.write = saved_write;
   printf("fastpath gate: the integer front pair follows the hint\n");
}

/* Rate control's fill on the threaded pipeline is the frame's, taken
 * before its first publish: a later publish in the same frame must not
 * count the earlier ones as pipe fill, and the frame end re-arms it. */
static size_t quarter_avail(void *data) { (void)data; return device_bytes / 4; }

static void first_publish_case(void)
{
   audio_driver_state_t *st = &audio_driver_st;
   settings_t *settings     = config_get_ptr();
   size_t (*saved_avail)(void*) = audio_null.write_avail;
   int first, second, next;

   audio_null.write_avail = quarter_avail;
   memset(settings, 0, sizeof(*settings));
   settings->bools.audio_enable             = true;
   settings->bools.audio_sync               = true;
   settings->bools.audio_rate_control       = true;
   settings->bools.audio_threaded_pipeline  = true;
   settings->uints.audio_output_sample_rate = 48000;
   settings->uints.audio_latency            = 64;
   settings->floats.slowmotion_ratio        = 1.0f;
   strcpy(settings->arrays.audio_resampler, "sinc");
   settings->uints.audio_resampler_quality  = RESAMPLER_QUALITY_NORMAL;

   st->input       = 48000;
   st->volume_gain = 1.0f;
   audio_driver_set_core_float(false);
   video_state_get_ptr()->av_info.timing.fps         = 60.0;
   video_state_get_ptr()->av_info.timing.sample_rate = 48000;
   if (!audio_driver_init_internal(settings, false))
      abort();
   if (     !st->pipe_threaded
         || !(AUDIO_FLAGS_GET(st) & AUDIO_FLAG_CONTROL))
   {
      printf("first publish: no threaded pipeline under rate control\n");
      failures++;
      audio_driver_deinit();
      audio_null.write_avail = saved_avail;
      return;
   }
   st->pipe_priming = false;

   audio_driver_publish_runloop();
   audio_driver_sample_batch(source_i, FRAMES / 2);
   first  = retro_atomic_load_acquire_int(&st->pipe_ctrl_avail);
   audio_driver_sample_batch(source_i + FRAMES, FRAMES / 2);
   second = retro_atomic_load_acquire_int(&st->pipe_ctrl_avail);
   audio_driver_frame_end();
   audio_driver_sample_batch(source_i, FRAMES / 2);
   next   = retro_atomic_load_acquire_int(&st->pipe_ctrl_avail);

   printf("first publish: fill %d, after a second publish %d,"
         " next frame %d of %u\n",
         first, second, next, (unsigned)st->buffer_size);
   if (first <= 0 || first >= (int)st->buffer_size)
   {
      printf("first publish: the fill is clamped, the case proves nothing\n");
      failures++;
   }
   else if (second != first)
   {
      printf("first publish: a later publish in the frame moved the fill\n");
      failures++;
   }
   else if (next >= first)
   {
      printf("first publish: the frame end did not re-arm the sample\n");
      failures++;
   }
   audio_driver_deinit();
   audio_null.write_avail = saved_avail;
}

/* A single-sample core on an int16 stereo threaded pipeline writes into
 * a span of the ring lent for the frame, published in place at the
 * frame end. 0: a whole frame. 1: the ring goes float mid-frame, and
 * the samples arrive through the accumulator, converted. 2: a ring with
 * room for half the frame: the lend is that half, overflows, and the
 * rest goes through the accumulator. */
static void sample_lend_case(unsigned mode)
{
   audio_driver_state_t *st = &audio_driver_st;
   settings_t *settings     = config_get_ptr();
   size_t i, prefill = 0, mismatches = 0;
   unsigned passes = 0;
   bool lent_in_ring = false, hidden = true;
   size_t lend_cap = 0;

   memset(settings, 0, sizeof(*settings));
   settings->bools.audio_enable             = true;
   settings->bools.audio_threaded_pipeline  = true;
   settings->uints.audio_output_sample_rate = 48000;
   settings->uints.audio_latency            = 64;
   settings->floats.slowmotion_ratio        = 1.0f;
   strcpy(settings->arrays.audio_resampler, "sinc");
   settings->uints.audio_resampler_quality  = RESAMPLER_QUALITY_NORMAL;

   st->input       = 48000;
   st->volume_gain = 1.0f;
   audio_driver_set_core_float(false);
   video_state_get_ptr()->av_info.timing.fps         = 60.0;
   video_state_get_ptr()->av_info.timing.sample_rate = 48000;
   if (!audio_driver_init_internal(settings, false))
      abort();
   st->pipe_priming = false;
   captured_samples = 0;
   memset(captured, 0, sizeof(captured));
   audio_driver_publish_runloop();

   if (mode == 2)
   {
      static const uint8_t zero[4096];
      size_t room = (FRAMES / 2) * 2 * sizeof(int16_t);
      prefill     = retro_spsc_write_avail(&st->pipe_ring) - room;
      for (i = 0; i < prefill; )
      {
         size_t n = prefill - i > sizeof(zero) ? sizeof(zero) : prefill - i;
         i += retro_spsc_write(&st->pipe_ring, zero, n);
      }
   }

   for (i = 0; i < FRAMES; i++)
   {
      audio_driver_sample(source_i[2 * i], source_i[2 * i + 1]);
      if (!i)
      {
         lend_cap     = st->sample_lent ? st->sample_out_cap : 0;
         lent_in_ring = st->sample_lent
            && (const uint8_t*)st->sample_out >= st->pipe_ring.buffer
            && (const uint8_t*)st->sample_out
               < st->pipe_ring.buffer + st->pipe_ring.capacity;
         if (retro_spsc_read_avail(&st->pipe_ring) != prefill)
            hidden = false;
      }
      /* Switch callbacks while stereo samples are still pending. */
      if (mode >= 3 && i == FRAMES / 2 - 1)
      {
         static const int16_t silent[6] = {0};
         static const float silent_f[6] = {0};
         if (mode >= 4)
            audio_driver_sample_unlend(st, true);
         if (mode <= 4)
            audio_driver_sample_batch_multi_int16(silent, 1, 6, AUDIO_LAYOUT_5POINT1);
         else if (mode == 5)
            audio_driver_sample_batch_multi_float(silent_f, 1, 6, AUDIO_LAYOUT_5POINT1);
         else if (mode == 6)
            audio_driver_sample_batch(silent, 1);
         else
            audio_driver_sample_batch_float(silent_f, 1);
         i++;
      }
      if (mode == 1 && i == FRAMES / 4)
         audio_driver_set_core_float(true);
      if (mode == 2 && i == FRAMES / 2)
         retro_spsc_skip(&st->pipe_ring, prefill);
   }
   audio_driver_frame_end();

   while (retro_spsc_read_avail(&st->pipe_ring))
   {
      if (++passes > FRAMES)
         abort();
      audio_driver_pipeline_consume(st);
   }
   /* source_f is not this case's: an earlier one overwrites it. */
   for (i = 0; i < FRAMES * 2; i++)
   {
      float expected = mode >= 3 && i / 2 == FRAMES / 2
         ? 0.0f : (float)source_i[i] / 32768.0f;
      if (captured[i] != expected)
         mismatches++;
   }

   printf("sample lend %u: lent %u samples in the ring %s, hidden %s,"
         " ring %s, frames=%u mismatched_samples=%u\n",
         mode, (unsigned)lend_cap, lent_in_ring ? "yes" : "no",
         hidden ? "yes" : "no", st->pipe_float ? "float" : "int16",
         (unsigned)(captured_samples / 2), (unsigned)mismatches);
   if (     !lent_in_ring || !hidden || st->sample_lent
         || lend_cap != (mode == 2 ? FRAMES : AUDIO_SAMPLE_ACCUM_INT16S)
         || (mode == 1) != st->pipe_float
         || captured_samples != FRAMES * 2 || mismatches)
      failures++;
   audio_driver_set_core_float(false);
   audio_driver_deinit();
}

/* The ring's width for a multi-channel core follows the device: stereo
 * where the core's channels are folded anyway, the canonical wide frame
 * for a wider device or the virtual 5.1. On the stereo ring a 5.1 batch
 * arrives as stereo frames. */
static void ring_width_case(unsigned mode)
{
   static const char *what[] = { "stereo device", "5.1 device", "virtual 5.1" };
   audio_driver_state_t *st  = &audio_driver_st;
   settings_t *settings      = config_get_ptr();
   uint32_t (*saved_layout)(void*) = audio_null.layout;
   unsigned want = mode ? AUDIO_PIPE_CANON_CHANNELS : 2;
   int16_t five[64 * 6];
   size_t i, held;

   audio_null.layout = test_layout;
   scripted_layout   = mode == 1 ? AUDIO_LAYOUT_5POINT1 : AUDIO_LAYOUT_STEREO;
   memset(settings, 0, sizeof(*settings));
   settings->bools.audio_enable             = true;
   settings->bools.audio_threaded_pipeline  = true;
   settings->bools.audio_headphone_virtual_surround = mode == 2;
   settings->uints.audio_output_sample_rate = 48000;
   settings->uints.audio_latency            = 64;
   settings->floats.slowmotion_ratio        = 1.0f;
   strcpy(settings->arrays.audio_resampler, "sinc");
   settings->uints.audio_resampler_quality  = RESAMPLER_QUALITY_NORMAL;

   st->input       = 48000;
   st->volume_gain = 1.0f;
   audio_driver_set_core_float(false);
   audio_driver_set_core_multi(true);
   video_state_get_ptr()->av_info.timing.fps         = 60.0;
   video_state_get_ptr()->av_info.timing.sample_rate = 48000;
   if (!audio_driver_init_internal(settings, false))
      abort();
   st->pipe_priming = false;
   audio_driver_publish_runloop();

   for (i = 0; i < sizeof(five) / sizeof(five[0]); i++)
      five[i] = (int16_t)(i * 37);
   audio_driver_sample_batch_multi_int16(five, 64, 6, AUDIO_LAYOUT_5POINT1);
   held = retro_spsc_read_avail(&st->pipe_ring);

   printf("ring width, %s: %u channels, frame %u bytes, 64 frames held as %u bytes\n",
         what[mode], st->pipe_channels, (unsigned)st->pipe_frame_bytes,
         (unsigned)held);
   if (     st->pipe_channels != want
         || st->pipe_frame_bytes != want * sizeof(int16_t)
         || held != 64 * st->pipe_frame_bytes)
      failures++;
   audio_driver_deinit();
   audio_driver_set_core_multi(false);
   audio_null.layout = saved_layout;
}

int main(void)
{
   static const unsigned latencies[] = {0, 8, 16, 32, 64, 66, 67, 68, 80};
   unsigned i, format, threaded;
   audio_null.init = test_init;
   audio_null.write = test_write;
   audio_null.free = test_free;
   audio_null.start = test_start;
   audio_null.use_float = test_float;
   audio_null.write_avail = test_avail;
   audio_null.buffer_size = test_avail;
   audio_null.wait_writable = test_wait;
   for (i = 0; i < FRAMES * 2; i++)
   {
      source_i[i] = (int16_t)((int)(i % 1000) - 500);
      source_f[i] = (float)source_i[i] / 32768.0f;
   }
   for (format = 0; format < 2; format++)
      for (threaded = 0; threaded < 2; threaded++)
         for (i = 0; i < sizeof(latencies) / sizeof(latencies[0]); i++)
            run_case(format != 0, threaded != 0, latencies[i]);
   wide_then_float_case();
   control_gate_case();
   fastpath_gate_case();
   first_publish_case();
   for (i = 0; i < 8; i++)
      sample_lend_case(i);
   for (i = 0; i < 3; i++)
      ring_width_case(i);
   printf("36 cases plus the wide-then-float, control-gate, fastpath-gate,"
         " first-publish, sample-lend and ring-width ones, %u failures\n",
         failures);
   return failures ? 1 : 0;
}
