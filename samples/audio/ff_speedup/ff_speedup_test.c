/* Fast-forward audio speedup: who measures the speed, and from what.
 *
 * audio_driver_fastforward_ratio_mult() tracks the wall-clock interval
 * between flushes against the interval a 1.0x core would produce, and
 * the resampler ratio is scaled by the result so fast-forward audio
 * pitches up with the speed instead of dropping out. The contract:
 *
 *  - The measurement is of the core's cadence. On the inline pipeline
 *    the flush runs on the core's thread, so the flush interval is
 *    that. On the threaded pipeline the flush runs on the audio
 *    thread, whose interval is the device draining the previous chunk
 *    - i.e. the previous multiplier played back, which measuring only
 *    confirms. There the producer counts source and measures at frame end,
 *    the consumer takes the figure from pipe_ff_mult_q16; nothing the
 *    consumer does can move it. Splitting a frame into publishes must not
 *    change the estimate, and source dropped by a full ring still counts.
 *  - The first sample of a fast-forward seeds the average at the
 *    configured ratio, and releasing fast-forward arms that seed again.
 *    The first inline flush plays at 1.0. The idle time between two fast-forwards is not a
 *    flush interval and must not enter the average: read as one, it
 *    pins the multiplier at AUDIO_MAX_RATIO and the audio plays back
 *    sixteen times too slow.
 *
 * Includes audio/audio_driver.c so the shipping functions run, with
 * the clock replaced by a counter the test advances. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <rthreads/rthreads.h>
#include <retro_timers.h>
#include <features/features_cpu.h>

static retro_time_t fake_now;
/* Real time for a case that runs threads; set before they start. */
static bool real_clock;
static retro_time_t fake_time_usec(void)
{
   return real_clock ? cpu_features_get_time_usec() : fake_now;
}
#define cpu_features_get_time_usec fake_time_usec

#include "../../../audio/audio_driver.c"

/* windows.h, reached through the driver, defines near as nothing. */
#ifdef near
#undef near
#endif

static int failures;

#define CHECK(cond, what) do { \
   if (!(cond)) { printf("FAIL: %s\n", what); failures++; } \
   else printf("   ok: %s\n", what); } while (0)

#define RATE   48000.0
#define FRAMES 800                 /* one 60 Hz frame of core audio */
#define ONE_X  ((retro_time_t)(FRAMES * 1000000.0 / RATE))

static bool near(double got, double want)
{
   return fabs(got - want) <= want * 0.05;
}

static void fresh(void)
{
   memset(&audio_driver_st, 0, sizeof(audio_driver_st));
   audio_driver_st.input = RATE;
   fake_now              = 1000000;
}

/* Whether the fast-forward measurement is reset, or asked to be: only
 * the thread that measures clears it, at its next measurement (see
 * audio_driver_ff_mult_invalidate()). */
static bool ff_measure_cleared(const audio_driver_state_t *st)
{
   return !st->last_flush_time
      || retro_atomic_load_acquire_int(&st->ff_reset_req);
}

/* --- the measurement at the core's cadence ------------------------- */

static void test_inline_measures_speed(void)
{
   int i;
   double m;

   fresh();
   m = audio_driver_fastforward_ratio_mult(&audio_driver_st, FRAMES);
   CHECK(m == 1.0, "first sample of a fast-forward is unity");

   for (i = 0; i < 64; i++)
   {
      fake_now += ONE_X / 4;
      m = audio_driver_fastforward_ratio_mult(&audio_driver_st, FRAMES);
   }
   CHECK(near(m, 0.25), "64 flushes at 4x settle to a 0.25 multiplier");

   for (i = 0; i < 64; i++)
   {
      fake_now += ONE_X * 2;
      m = audio_driver_fastforward_ratio_mult(&audio_driver_st, FRAMES);
   }
   CHECK(near(m, 2.0), "and follow a core slower than realtime to 2.0");
}

/* N64 cores publish 185-551 frame batches at a steady cadence. A per-batch
 * figure swings with the batch size, and pitch-preserving playback run at
 * those figures falls short of real time. */
static void test_inline_uneven_batches(void)
{
   static const size_t sizes[2] = { 185, 551 };
   const retro_time_t step      = (retro_time_t)(
         (sizes[0] + sizes[1]) / 2 * 1000000.0 / RATE) / 4;
   int i;
   bool steady                  = true;

   fresh();
   audio_driver_fastforward_ratio_mult(&audio_driver_st, sizes[0]);
   for (i = 1; i < 256; i++)
   {
      double m;
      fake_now += step;
      m         = audio_driver_fastforward_ratio_mult(&audio_driver_st, sizes[i & 1]);
      if (i >= 128 && !near(m, 0.25))
         steady = false;
   }
   CHECK(steady, "uneven batches at 4x hold a 0.25 multiplier, not one per batch size");
}

/* The averages keep their fractions: a truncated one reads the core as
 * faster than it is, and playback falls short by as much. */
static void test_inline_average_is_unbiased(void)
{
   static const size_t sizes[] = { 32, 64, 368, 800 };
   unsigned i;

   for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
   {
      char   what[80];
      int    j;
      double sum = 0.0;
      double at  = 1000000.0;

      fresh();
      for (j = 0; j < 4096; j++)
      {
         double m = audio_driver_fastforward_ratio_mult(&audio_driver_st, sizes[i]);
         if (j >= 1024)
            sum  += m;
         at      += sizes[i] * 1000000.0 / RATE / 10.0;
         fake_now = (retro_time_t)at;
      }
      snprintf(what, sizeof(what), "%u-frame batches at 10x average 0.1 (%.5f)",
            (unsigned)sizes[i], sum / 3072.0);
      CHECK(fabs(sum / 3072.0 - 0.1) < 0.0002, what);
   }
}

static void test_speaker_description(void)
{
   static const char expected[] = "5 channels (upmixed from 3 channels)";
   char buf[sizeof(expected) + 1];
   size_t cap;

   fresh();
   audio_driver_st.out_channels = 5;
   audio_driver_st.out_layout   = AUDIO_LAYOUT_QUAD | AUDIO_SPEAKER_FRONT_CENTER;
   audio_driver_st.core_layout  = AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER;
   for (cap = 0; cap <= sizeof(expected); cap++)
   {
      size_t used;
      memset(buf, '!', sizeof(buf));
      used = audio_driver_get_layout_desc(buf, cap);
      CHECK(used == (cap ? cap - 1 : 0) && buf[cap] == '!'
            && (!cap || (!buf[used] && !memcmp(buf, expected, used))),
            "speaker description keeps distinct layout counts and fits the panel");
   }
}

/* The overlay's figures for buffers too large for 32-bit sums. */
static void test_buffer_statistics_width(void)
{
   static const size_t sizes[] = { 12288, 196608, 1572864 };
   unsigned i;

   for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
   {
      char what[80];
      int  j;
      audio_statistics_t stats;

      fresh();
      memset(&stats, 0, sizeof(stats));
      AUDIO_FLAGS_SET(&audio_driver_st, AUDIO_FLAG_CONTROL);
      audio_driver_st.buffer_size        = sizes[i];
      audio_driver_st.free_samples_count = AUDIO_BUFFER_FREE_SAMPLES_COUNT;
      for (j = 0; j < AUDIO_BUFFER_FREE_SAMPLES_COUNT; j++)
         audio_driver_st.free_samples_buf[j] =
            (unsigned)(sizes[i] / 8 * ((j & 1) ? 7 : 1));
      audio_compute_buffer_statistics(&stats);
      snprintf(what, sizeof(what), "a %u-byte buffer reads 50%% +- 37.5%% (%.1f, %.1f)",
            (unsigned)sizes[i], stats.average_buffer_saturation,
            stats.std_deviation_percentage);
      CHECK(fabs(stats.average_buffer_saturation - 50.0) < 0.5
            && fabs(stats.std_deviation_percentage - 37.5) < 0.5, what);
   }
}

/* The first flush of a hold starts at the configured ratio, not at 1.0:
 * the limiter has the core there within a frame, and the average would
 * otherwise spend the whole of a short hold catching up while the
 * non-blocking device overfills. */
static void test_inline_seeds_at_ratio(void)
{
   double m;

   fresh();
   config_get_ptr()->floats.fastforward_ratio = 3.0f;
   audio_driver_publish_runloop();
   m = audio_driver_fastforward_ratio_mult(&audio_driver_st, FRAMES);
   CHECK(near(m, 1.0 / 3.0), "the first flush of a hold starts at the configured ratio");
   fake_now += ONE_X / 3;
   m = audio_driver_fastforward_ratio_mult(&audio_driver_st, FRAMES);
   CHECK(near(m, 1.0 / 3.0), "and a core at that speed holds it from the first interval");
   fresh();
   audio_driver_publish_runloop();
   m = audio_driver_ff_mult(&audio_driver_st, FRAMES);
   CHECK(m == 1.0, "the first inline flush of a hold spans a 1.0x frame and plays as one");
   fake_now += ONE_X / 3;
   m = audio_driver_ff_mult(&audio_driver_st, FRAMES);
   CHECK(near(m, 1.0 / 3.0), "and the next plays at the seeded ratio");
   config_get_ptr()->floats.fastforward_ratio = 0.0f;
   fresh();
   audio_driver_publish_runloop();
   m = audio_driver_fastforward_ratio_mult(&audio_driver_st, FRAMES);
   CHECK(near(m, 1.0), "an uncapped ratio still starts at 1.0");
}

/* The threaded producer's first frame end publishes the configured
 * ratio: the consumer applies it to what the ring already holds, and
 * 1.0 there would drop the transport out of its tempo mid-engage. */
static void test_threaded_seed_publishes_ratio(void)
{
   int16_t block[FRAMES * 2];
   settings_t *settings = config_get_ptr();

   fresh();
   memset(block, 0, sizeof(block));
   settings->bools.audio_fastforward_speedup = true;
   settings->floats.fastforward_ratio        = 3.0f;
   audio_driver_publish_runloop();
   audio_driver_st.pipe_threaded    = true;
   audio_driver_st.pipe_frame_bytes = 2 * sizeof(int16_t);
   audio_driver_st.pipe_pass_frames = FRAMES;
   AUDIO_FLAGS_SET(&audio_driver_st, AUDIO_FLAG_PIPELINE_THREADED);
   if (!retro_spsc_init(&audio_driver_st.pipe_ring, 4096))
   {
      CHECK(false, "ring allocated");
      return;
   }
   retro_eventcount_init(&audio_driver_st.pipe_space);
   retro_eventcount_init(&audio_driver_st.pipe_data);
   retro_atomic_store_release_int(&audio_driver_st.pipe_ff_mult_q16, 65536);

   audio_driver_submit(&audio_driver_st, 1.0f, block, FRAMES * 2, false, false, true, true);
   audio_driver_frame_end();
   CHECK(near((double)retro_atomic_load_acquire_int(
               &audio_driver_st.pipe_ff_mult_q16) / 65536.0, 1.0 / 3.0),
         "the threaded first frame end publishes the configured ratio");

   settings->bools.audio_fastforward_speedup = false;
   settings->floats.fastforward_ratio        = 0.0f;
   audio_driver_publish_runloop();
   retro_spsc_free(&audio_driver_st.pipe_ring);
   retro_eventcount_free(&audio_driver_st.pipe_space);
   retro_eventcount_free(&audio_driver_st.pipe_data);
}


/* --- the pause tail and the resume ramp ---------------------------- */

/* A capturing float device for the fade fixtures: pause_fade() writes
 * the tail straight to the device, so the capture is the tail. */
#define PAUSE_CAP_MAX 4096
static float  pause_cap[PAUSE_CAP_MAX * 2];
static size_t pause_cap_frames;
static size_t pause_dev_room = PAUSE_CAP_MAX;

static uintptr_t pause_writer; /* the thread the capture came from */

static ssize_t pause_dev_write(void *data, const void *buf, size_t len)
{
   size_t frames = len / (2 * sizeof(float));
   (void)data;
   pause_writer = sthread_get_current_thread_id();
   if (frames > PAUSE_CAP_MAX - pause_cap_frames)
      frames = PAUSE_CAP_MAX - pause_cap_frames;
   memcpy(pause_cap + pause_cap_frames * 2, buf,
         frames * 2 * sizeof(float));
   pause_cap_frames += frames;
   return (ssize_t)len;
}
static size_t pause_dev_write_avail(void *data)
{
   (void)data;
   return pause_dev_room * 2 * sizeof(float);
}
static audio_driver_t pause_cap_driver;

#define PAUSE_SINE_HZ     200.0
#define PAUSE_SINE_AMP    0.5f
#define PAUSE_SINE_PERIOD 240 /* 48000 / 200 */

static void pause_up(void)
{
   unsigned i;
   fresh();
   memset(&pause_cap_driver, 0, sizeof(pause_cap_driver));
   pause_cap_driver.write       = pause_dev_write;
   pause_cap_driver.write_avail = pause_dev_write_avail;
   pause_cap_driver.ident       = "pause-cap";
   audio_driver_st.current_audio      = &pause_cap_driver;
   audio_driver_st.context_audio_data = (void*)&pause_cap_driver;
   AUDIO_FLAGS_SET(&audio_driver_st, AUDIO_FLAG_ACTIVE | AUDIO_FLAG_USE_FLOAT);
   pause_cap_frames = 0;
   pause_dev_room   = PAUSE_CAP_MAX;
   /* A device that has been playing a 200 Hz tone: the history a real
    * session accumulates through audio_driver_pause_track(). */
   for (i = 0; i < AUDIO_PAUSE_HIST_FRAMES; i++)
   {
      float v = PAUSE_SINE_AMP * (float)sin(2.0 * M_PI * PAUSE_SINE_HZ
            * (double)i / RATE);
      /* The last half period sits 0.3 above the cycles before it, the
       * way real content moves: the period the search picks continues
       * the older cycle, and only the join correction can carry the
       * level the stream actually stopped at. */
      if (i >= AUDIO_PAUSE_HIST_FRAMES - PAUSE_SINE_PERIOD / 2)
         v += 0.3f;
      audio_driver_st.pause_hist[(i * 2) + 0] = v;
      audio_driver_st.pause_hist[(i * 2) + 1] = v;
   }
   audio_driver_st.pause_hist_pos  = 0; /* next slot: i==HIST-1 is newest */
   audio_driver_st.pause_hist_fill = AUDIO_PAUSE_HIST_FRAMES;
   audio_driver_st.last_out[0] =
         audio_driver_st.pause_hist[(AUDIO_PAUSE_HIST_FRAMES - 1) * 2];
   audio_driver_st.last_out[1] = audio_driver_st.last_out[0];
}

static double pause_rms(const float *buf, size_t frames)
{
   double acc = 0.0;
   size_t i;
   for (i = 0; i < frames * 2; i++)
      acc += (double)buf[i] * (double)buf[i];
   return frames ? sqrt(acc / (double)(frames * 2)) : 0.0;
}

static void test_pause_tail_continues_the_waveform(void)
{
   unsigned crossings = 0;
   size_t i;
   double head, mid, tail_rms, hz;

   pause_up();
   audio_driver_pause_fade(true);

   CHECK(pause_cap_frames > 0 && pause_cap_frames <= AUDIO_PAUSE_TAIL_FRAMES,
         "the pause writes one tail, at most the tail length");

   CHECK(fabs((double)pause_cap[0] - (double)audio_driver_st.pause_hist[
            (AUDIO_PAUSE_HIST_FRAMES - 1) * 2]) < 0.3 * PAUSE_SINE_AMP,
         "the tail opens where the stream stopped, not at a level of its own");
   head = pause_rms(pause_cap, 32);
   mid  = pause_rms(pause_cap + (pause_cap_frames / 2) * 2, 32);
   tail_rms = pause_rms(pause_cap + (pause_cap_frames - 32) * 2, 32);
   CHECK(head > mid && mid > tail_rms,
         "the envelope only decays");
   CHECK(tail_rms < 0.05 * head,
         "and reaches silence by the end");
   for (i = 1; i < pause_cap_frames; i++)
      if ((pause_cap[(i - 1) * 2] <= 0.0f) != (pause_cap[i * 2] <= 0.0f))
         crossings++;
   hz = (double)crossings * 0.5 * RATE / (double)pause_cap_frames;
   CHECK(hz > PAUSE_SINE_HZ * 0.7 && hz < PAUSE_SINE_HZ * 1.3,
         "the tail keeps the waveform's own pitch, as concealment should");
   CHECK(audio_driver_st.pause_mute_frames == AUDIO_PAUSE_MUTE_FRAMES,
         "the pipeline's leftovers behind the tail are marked for dropping");
   CHECK(audio_driver_core_silenced(),
         "the core's audio is gated between the tail and the resume");
   CHECK(audio_driver_st.last_out[0] == 0.0f,
         "the stream ends at silence for the next tail to continue from");
}

static void test_pause_tail_fits_the_room_left(void)
{
   pause_up();
   AUDIO_FLAGS_SET(&audio_driver_st, AUDIO_FLAG_NONBLOCK);
   pause_dev_room = 64;
   audio_driver_pause_fade(true);
   CHECK(pause_cap_frames > 0 && pause_cap_frames <= 64,
         "a full non-blocking device gets a tail cut to the room left");
   CHECK(fabs((double)pause_cap[(pause_cap_frames - 1) * 2]) < 0.05,
         "which still reaches silence");
}

static int16_t pause_cap_s16[PAUSE_CAP_MAX * 2];
static ssize_t pause_dev_write_s16(void *data, const void *buf, size_t len)
{
   size_t frames = len / (2 * sizeof(int16_t));
   (void)data;
   if (frames > PAUSE_CAP_MAX - pause_cap_frames)
      frames = PAUSE_CAP_MAX - pause_cap_frames;
   memcpy(pause_cap_s16 + pause_cap_frames * 2, buf,
         frames * 2 * sizeof(int16_t));
   pause_cap_frames += frames;
   return (ssize_t)len;
}

/* An unfinished write is retried after the tail and is still in the
 * output buffers then, so the tail keeps out of them; and an int16
 * device gets the float device's tail, narrowed. */
static void test_pause_tail_keeps_to_its_own_scratch(void)
{
   static float   ref[AUDIO_PAUSE_TAIL_FRAMES * 2];
   static float   own_f[AUDIO_PAUSE_TAIL_FRAMES * 4];
   static int16_t own_i[AUDIO_PAUSE_TAIL_FRAMES * 4];
   const uint8_t *out_f = (const uint8_t*)own_f;
   const uint8_t *out_i = (const uint8_t*)own_i;
   size_t i, frames;
   unsigned s16, touched, off;

   for (s16 = 0; s16 < 2; s16++)
   {
      pause_up();
      if (s16)
      {
         pause_cap_driver.write = pause_dev_write_s16;
         AUDIO_FLAGS_CLEAR(&audio_driver_st, AUDIO_FLAG_USE_FLOAT);
      }
      memset(own_f, 0x5a, sizeof(own_f));
      memset(own_i, 0x5a, sizeof(own_i));
      audio_driver_st.output_samples_buf          = own_f;
      audio_driver_st.output_samples_buf_length   = sizeof(own_f);
      audio_driver_st.output_samples_int16        = own_i;
      audio_driver_st.output_samples_int16_length = sizeof(own_i);
      audio_driver_pause_fade(true);

      touched = 0;
      for (i = 0; i < sizeof(own_f); i++)
         touched += out_f[i] != 0x5a;
      for (i = 0; i < sizeof(own_i); i++)
         touched += out_i[i] != 0x5a;
      CHECK(!touched, "the tail leaves the output buffers alone");
      CHECK(pause_cap_frames == AUDIO_PAUSE_TAIL_FRAMES, "a whole tail is written");
      if (!s16)
         memcpy(ref, pause_cap, sizeof(ref));
      audio_driver_st.output_samples_buf          = NULL;
      audio_driver_st.output_samples_buf_length   = 0;
      audio_driver_st.output_samples_int16        = NULL;
      audio_driver_st.output_samples_int16_length = 0;
   }
   frames = pause_cap_frames < AUDIO_PAUSE_TAIL_FRAMES
         ? pause_cap_frames : AUDIO_PAUSE_TAIL_FRAMES;
   off    = 0;
   for (i = 0; i < frames * 2; i++)
      off += fabs((double)ref[i] * 32768.0 - (double)pause_cap_s16[i]) > 1.5;
   CHECK(!off, "an int16 device gets the same tail");
}

/* A core delivering from a thread of its own, without the threaded
 * pipeline: the pause is that thread's to carry out, at its next
 * submit, silenced as it is - the main thread writes nothing. */
static uintptr_t core_thread_id;
static void core_thread_owns(void *data)
{
   (void)data;
   core_thread_id = sthread_get_current_thread_id();
   retro_atomic_store_release_size(&audio_driver_st.inline_owner,
         (size_t)core_thread_id);
}

static void core_thread_submits(void *data)
{
   float buf[64 * 2];
   (void)data;
   memset(buf, 0, sizeof(buf));
   core_thread_id = sthread_get_current_thread_id();
   audio_driver_sample_batch_float(buf, 64);
}

static void test_pause_tail_on_the_core_thread(void)
{
   sthread_t *t;
   pause_up();
   if ((t = sthread_create(core_thread_owns, NULL)))
      sthread_join(t);
   audio_driver_pause_fade(true);
   CHECK(pause_cap_frames == 0,
         "the main thread writes no tail for a core that submits elsewhere");
   CHECK(audio_driver_core_silenced(),
         "the core's audio is gated at once all the same");
   if ((t = sthread_create(core_thread_submits, NULL)))
      sthread_join(t);
   CHECK(pause_cap_frames > 0 && pause_writer == core_thread_id,
         "the core's thread writes the tail at its next submit");
   CHECK(audio_driver_st.pause_mute_frames == AUDIO_PAUSE_MUTE_FRAMES,
         "with the leftovers behind it marked for dropping");
}

static void test_resume_ramp_waits_for_core_audio(void)
{
   float buf[AUDIO_PAUSE_TAIL_FRAMES * 2];
   size_t i;
   unsigned muted;

   pause_up();
   audio_driver_pause_fade(true);
   pause_cap_frames = 0;

   /* What the resampler still held comes out behind the tail: dropped. */
   for (i = 0; i < AUDIO_PAUSE_TAIL_FRAMES * 2; i++) buf[i] = 1.0f;
   audio_driver_pause_track(&audio_driver_st, buf, AUDIO_PAUSE_MUTE_FRAMES / 2, true);
   CHECK(buf[0] == 0.0f && buf[AUDIO_PAUSE_MUTE_FRAMES - 2] == 0.0f,
         "leftover frames after the tail are muted");
   muted = audio_driver_st.pause_mute_frames;
   CHECK(muted == AUDIO_PAUSE_MUTE_FRAMES / 2,
         "half the mute is spent on half the frames");

   audio_driver_pause_fade(false);
   CHECK(!audio_driver_core_silenced(), "a resume ungates the core's audio");
   CHECK(audio_driver_st.fade_in_pending && audio_driver_st.resume_topup_pending,
         "and owes a ramp and a top-up to the first core audio");
   CHECK(audio_driver_st.pause_mute_frames == 0,
         "but nothing of the old pipeline is dropped from it");

   /* The menu's silence in between must not spend the ramp. */
   for (i = 0; i < 64 * 2; i++) buf[i] = 0.0f;
   audio_driver_pause_track(&audio_driver_st, buf, 64, true);
   CHECK(audio_driver_st.fade_in_pending && !audio_driver_st.fade_in_frames,
         "the menu's own silence does not spend the resume ramp");

   /* The core's first audio does. */
   audio_driver_arm_resume(&audio_driver_st);
   CHECK(!audio_driver_st.fade_in_pending
         && audio_driver_st.fade_in_frames == AUDIO_PAUSE_TAIL_FRAMES,
         "the core's first audio arms the ramp");
   for (i = 0; i < AUDIO_PAUSE_TAIL_FRAMES * 2; i++) buf[i] = 1.0f;
   audio_driver_pause_track(&audio_driver_st, buf, AUDIO_PAUSE_TAIL_FRAMES, true);
   CHECK(buf[0] < 0.05f, "the ramp opens from silence");
   CHECK(buf[(AUDIO_PAUSE_TAIL_FRAMES / 2) * 2] > 0.3f
         && buf[(AUDIO_PAUSE_TAIL_FRAMES / 2) * 2] < 0.7f,
         "stands halfway at its middle");
   CHECK(buf[(AUDIO_PAUSE_TAIL_FRAMES - 1) * 2] > 0.99f,
         "and hands the stream over at full level");
   CHECK(audio_driver_st.fade_in_frames == 0, "spent in full");

   /* A resume that never had a pause ramps nothing: the audio never
    * stopped, and a ramp would be a dip in the middle of it. */
   audio_driver_pause_fade(false);
   CHECK(!audio_driver_st.fade_in_pending,
         "a resume without its pause owes no ramp");
}

static void test_jump_bracket_leaves_a_down_stream_down(void)
{
   bool ramped;
   pause_up();
   ramped = audio_driver_jump_fade_begin();
   CHECK(ramped, "the first bracket takes the stream down itself");
   CHECK(!audio_driver_jump_fade_begin(),
         "a bracket inside a pause leaves the stream to what took it down");
   audio_driver_jump_fade_end(false);
   CHECK(audio_driver_core_silenced(),
         "and its end does not bring the stream back up");
   audio_driver_jump_fade_end(ramped);
   CHECK(!audio_driver_core_silenced() && audio_driver_st.fade_in_pending,
         "the owning bracket's end does, on the core's next audio");
}

/* --- release and re-entry ------------------------------------------ */

static void test_reentry_ignores_idle_gap(void)
{
   int i;
   double m, peak = 0.0;

   fresh();
   audio_driver_fastforward_ratio_mult(&audio_driver_st, FRAMES);
   for (i = 0; i < 64; i++)
   {
      fake_now += ONE_X / 4;
      audio_driver_fastforward_ratio_mult(&audio_driver_st, FRAMES);
   }

   /* Fast-forward released; a minute at 1.0x; pressed again. */
   audio_driver_ff_mult_reset(&audio_driver_st);
   fake_now += 60 * 1000000;

   m = audio_driver_fastforward_ratio_mult(&audio_driver_st, FRAMES);
   CHECK(m == 1.0, "re-entry after a minute idle starts at unity, not the gap");

   for (i = 0; i < 64; i++)
   {
      fake_now += ONE_X / 4;
      m = audio_driver_fastforward_ratio_mult(&audio_driver_st, FRAMES);
      if (m > peak)
         peak = m;
   }
   CHECK(peak <= 1.0, "the multiplier never rises above unity on the way to 4x");
   CHECK(near(m, 0.25), "and settles to 0.25 again");
}

/* --- the threaded handoff ------------------------------------------ */

static void test_threaded_consumer_takes_producer_figure(void)
{
   int i;
   double m;
   retro_time_t before;

   fresh();
   audio_driver_st.pipe_threaded = true;
   retro_atomic_store_release_int(&audio_driver_st.pipe_ff_mult_q16,
         (int)(0.25 * 65536.0));

   /* The consumer flushes at the device's cadence: the previous chunk
    * at 0.25 played back is a quarter of the 1.0x interval, which is
    * what the old consumer-side measurement would have read as 4x -
    * and then, as the ratio it set drains, whatever it set last. */
   before = audio_driver_st.last_flush_time;
   for (i = 0; i < 64; i++)
   {
      fake_now += ONE_X * 4;
      m = audio_driver_ff_mult(&audio_driver_st, FRAMES);
   }
   CHECK(m == 0.25, "consumer reads 0.25 whatever its own cadence");
   CHECK(audio_driver_st.last_flush_time == before,
         "and its flushes do not enter the measurement");

   /* Inline: the same call measures. */
   audio_driver_st.pipe_threaded = false;
   m = audio_driver_ff_mult(&audio_driver_st, FRAMES);
   CHECK(m == 1.0 && audio_driver_st.last_flush_time == fake_now,
         "inline: the same call measures at the flush");
}

/* --- the producer end to end ---------------------------------------- */

static void test_producer_publishes_at_its_cadence(void)
{
   int i;
   int16_t block[FRAMES * 2];
   settings_t *settings = config_get_ptr();
   double got;

   fresh();
   memset(block, 0, sizeof(block));
   settings->bools.audio_fastforward_speedup = true;
   audio_driver_publish_runloop();
   audio_driver_st.pipe_threaded    = true;
   audio_driver_st.pipe_frame_bytes = 2 * sizeof(int16_t);
   audio_driver_st.pipe_pass_frames = FRAMES;
   AUDIO_FLAGS_SET(&audio_driver_st, AUDIO_FLAG_PIPELINE_THREADED);
   if (!retro_spsc_init(&audio_driver_st.pipe_ring, 4096))
   {
      CHECK(false, "ring allocated");
      return;
   }
   retro_eventcount_init(&audio_driver_st.pipe_space);
   retro_eventcount_init(&audio_driver_st.pipe_data);
   retro_atomic_store_release_int(&audio_driver_st.pipe_ff_mult_q16, 65536);

   /* A 1.0x publish first, so the re-entry seed is armed. */
   audio_driver_submit(&audio_driver_st, 1.0f, block, FRAMES * 2, false, false, false, true);

   /* Then fast-forward at 4x, with nobody draining the ring: every
    * block past the first is dropped, and still counts. */
   for (i = 0; i < 128; i++)
   {
      fake_now += ONE_X / 4;
      audio_driver_submit(&audio_driver_st, 1.0f, block, FRAMES * 2, false, false, true, true);
      audio_driver_frame_end();
   }
   got = (double)retro_atomic_load_acquire_int(
         &audio_driver_st.pipe_ff_mult_q16) / 65536.0;
   CHECK(near(got, 0.25), "producer at 4x into a full ring publishes 0.25");

   /* Released: a 1.0x publish re-arms the seed. */
   audio_driver_submit(&audio_driver_st, 1.0f, block, FRAMES * 2, false, false, false, true);
   CHECK(ff_measure_cleared(&audio_driver_st),
         "a publish outside fast-forward re-arms the seed");

   retro_spsc_free(&audio_driver_st.pipe_ring);
   retro_eventcount_free(&audio_driver_st.pipe_space);
   retro_eventcount_free(&audio_driver_st.pipe_data);
}

static void test_fragmented_frame_cadence(void)
{
   static const unsigned batches[] = { 1, 2, 64, 262, 312 };
   int16_t block[FRAMES * 4];
   int reference = 0;
   unsigned b, frame;
   memset(block, 0, sizeof(block));
   for (b = 0; b < sizeof(batches) / sizeof(batches[0]); b++)
   {
      fresh();
      runloop_state_get_ptr()->flags |= RUNLOOP_FLAG_FASTMOTION;
      config_get_ptr()->bools.audio_fastforward_speedup = true;
      audio_driver_publish_runloop();
      audio_driver_st.pipe_threaded = true;
      audio_driver_st.pipe_channels = 2;
      audio_driver_st.pipe_frame_bytes = 2 * sizeof(int16_t);
      audio_driver_st.pipe_pass_frames = FRAMES;
      AUDIO_FLAGS_SET(&audio_driver_st, AUDIO_FLAG_PIPELINE_THREADED);
      if (!retro_spsc_init(&audio_driver_st.pipe_ring, 4096)) abort();
      if (!retro_eventcount_init(&audio_driver_st.pipe_space)
            || !retro_eventcount_init(&audio_driver_st.pipe_data)) abort();
      retro_atomic_store_release_int(&audio_driver_st.pipe_ff_mult_q16, 65536);
      for (frame = 0; frame < 128; frame++)
      {
         unsigned part;
         size_t used = 0;
         fake_now += ONE_X / 4;
         for (part = 0; part < batches[b]; part++)
         {
            size_t n = part + 1 == batches[b] ? FRAMES - used : FRAMES / batches[b];
            audio_driver_submit(&audio_driver_st, 1.0f, block + used * 2,
                  n * 2, false, false, true, true);
            used += n;
         }
         audio_driver_frame_end();
      }
      {
         int got = retro_atomic_load_acquire_int(&audio_driver_st.pipe_ff_mult_q16);
         if (!b) reference = got;
         CHECK(got == reference && near(got / 65536.0, 0.25),
               "4x frame estimate is invariant under fragmented/dropped publishes");
      }
      for (frame = 0; frame < 128; frame++)
      {
         fake_now += ONE_X / 4;
         if (frame & 1)
            audio_driver_submit(&audio_driver_st, 1.0f, block, FRAMES * 4,
                  false, false, true, true);
         audio_driver_frame_end();
      }
      CHECK(near(retro_atomic_load_acquire_int(&audio_driver_st.pipe_ff_mult_q16)
               / 65536.0, 0.25), "sparse audio frames retain the measured 4x cadence");
      runloop_state_get_ptr()->flags |= RUNLOOP_FLAG_PAUSED;
      fake_now += 60000000;
      audio_driver_frame_end();
      runloop_state_get_ptr()->flags &= ~RUNLOOP_FLAG_PAUSED;
      audio_driver_publish_runloop();
      audio_driver_submit(&audio_driver_st, 1.0f, block, FRAMES * 2, false, false, true, true);
      audio_driver_frame_end();
      CHECK(retro_atomic_load_acquire_int(&audio_driver_st.pipe_ff_mult_q16) == 65536,
            "paused fast-forward resumes from unity");
      runloop_state_get_ptr()->flags &= ~RUNLOOP_FLAG_FASTMOTION;
      fake_now += 10000000;
      audio_driver_frame_end(); /* silent frames re-arm the seed */
      audio_driver_submit(&audio_driver_st, 1.0f, block, FRAMES * 2, false, false, true, true);
      audio_driver_frame_end();
      CHECK(retro_atomic_load_acquire_int(&audio_driver_st.pipe_ff_mult_q16) == 65536,
            "source resumes from unity after an empty frame outside fast-forward");
      retro_spsc_free(&audio_driver_st.pipe_ring);
      retro_eventcount_free(&audio_driver_st.pipe_space);
      retro_eventcount_free(&audio_driver_st.pipe_data);
   }
}

/* --- the producer at a full ring in fast-forward -------------------- */

static void test_producer_holds_at_a_full_ring(void)
{
   int16_t block[FRAMES * 2];
   static int16_t stage_out[FRAMES * 8];
   audio_driver_state_t *st = &audio_driver_st;
   settings_t *settings     = config_get_ptr();
   size_t cap, fill, tail;
   double trim, m;
   int i;

   fresh();
   memset(block, 0, sizeof(block));
   settings->bools.audio_fastforward_speedup = true;
   settings->bools.audio_sync                = true;
   settings->floats.fastforward_ratio        = 3.0f;
   runloop_state_get_ptr()->flags           |= RUNLOOP_FLAG_FASTMOTION;
   audio_driver_publish_runloop();
   st->pipe_threaded    = true;
   st->pipe_channels    = 2;
   st->pipe_frame_bytes = 2 * sizeof(int16_t);
   st->pipe_pass_frames = FRAMES;
   AUDIO_FLAGS_SET(st, AUDIO_FLAG_PIPELINE_THREADED | AUDIO_FLAG_STARTED);
   if (!retro_spsc_init(&st->pipe_ring, 4096)) abort();
   if (!retro_eventcount_init(&st->pipe_space)
         || !retro_eventcount_init(&st->pipe_data)) abort();
   audio_pipeline_layout_init(&st->pipe_layouts, AUDIO_LAYOUT_STEREO);
   retro_atomic_store_release_int(&st->pipe_ff_mult_q16, 65536);
   /* Nobody drains the ring here: a found stall ends the wait at once. */
   retro_atomic_store_release_int(&st->pipe_stalled, 1);

   /* The first frame of a hold publishes the seed before its frame end. */
   audio_driver_submit(st, 1.0f, block, FRAMES * 2, false, false, true, true);
   CHECK(retro_atomic_load_acquire_int(&st->pipe_ff_mult_q16) == (int)(65536.0 / 3.0),
         "the first fast-forward publish seeds the multiplier at the ratio");

   /* Waiting needs audio sync, a following transport and a limiter. */
   CHECK(audio_driver_pipe_ff_waits(st), "a limited hold with audio sync waits at a full ring");
   settings->floats.fastforward_ratio = 0.0f;
   audio_driver_publish_runloop();
   CHECK(!audio_driver_pipe_ff_waits(st), "an unlimited hold drops instead");
   settings->floats.fastforward_ratio = 16.0f;
   audio_driver_publish_runloop();
   CHECK(audio_driver_pipe_ff_waits(st), "a limit the audio can play at waits");
   settings->floats.fastforward_ratio = 50.0f;
   audio_driver_publish_runloop();
   CHECK(!audio_driver_pipe_ff_waits(st), "a limit past the audio's fastest tempo drops instead");
   settings->floats.fastforward_ratio = 3.0f;
   settings->bools.audio_sync         = false;
   audio_driver_publish_runloop();
   CHECK(!audio_driver_pipe_ff_waits(st), "and so does one without audio sync");
   settings->bools.audio_sync         = true;
   audio_driver_publish_runloop();

   /* The published figure carries the ring-fill trim, so the consumer's
    * pull and the ratio its pass is sized at are one number. */
   audio_driver_frame_end();
   cap  = st->pipe_ring.capacity;
   fill = retro_spsc_read_avail(&st->pipe_ring);
   trim = 1.0 + 0.5 * ((double)fill - cap * 0.5) / cap;
   if (trim > 1.08) trim = 1.08;
   m    = retro_atomic_load_acquire_int(&st->pipe_ff_mult_q16) / 65536.0;
   CHECK(fill > cap / 2 && fabs(m * trim * 3.0 - 1.0) < 0.005,
         "a filling ring trims the published multiplier down");
   CHECK(audio_driver_ff_mult(st, FRAMES) == m, "and the consumer takes it untouched");
   fake_now += ONE_X / 3;
   audio_driver_submit(st, 1.0f, block, FRAMES * 2, false, false, true, true);
   retro_spsc_skip(&st->pipe_ring, retro_spsc_read_avail(&st->pipe_ring));
   audio_driver_frame_end();
   m    = retro_atomic_load_acquire_int(&st->pipe_ff_mult_q16) / 65536.0;
   CHECK(fabs(m * 0.92 * 3.0 - 1.0) < 0.005, "an empty ring trims it up, within the bound");
   settings->bools.audio_sync = false;
   audio_driver_publish_runloop();
   for (i = 0; i < 2; i++)
   {
      fake_now += ONE_X / 3;
      audio_driver_submit(st, 1.0f, block, FRAMES * 2, false, false, true, true);
   }
   audio_driver_frame_end();
   m    = retro_atomic_load_acquire_int(&st->pipe_ff_mult_q16) / 65536.0;
   CHECK(retro_spsc_write_avail(&st->pipe_ring) < FRAMES * st->pipe_frame_bytes
         && fabs(m * 3.0 - 1.0) < 0.005, "without audio sync a full ring is not trimmed for");
   settings->bools.audio_sync = true;
   audio_driver_publish_runloop();

   /* The runloop's engage lands on what the ring holds; the release, and
    * any request made directly, stay behind it. */
   st->pipe_transport = audio_pipeline_stretch_new(48000, 2, false, 3,
         &st->pipe_ring, &st->pipe_layouts, stage_out, FRAMES * 4);
   if (!st->pipe_transport) abort();
   st->pipe_transport_mode = AUDIO_TRANSPORT_RUNNING;
   retro_spsc_skip(&st->pipe_ring, retro_spsc_read_avail(&st->pipe_ring));
   retro_spsc_write(&st->pipe_ring, block, FRAMES * st->pipe_frame_bytes);
   CHECK(audio_driver_pipeline_transport_request(3 * 65536, true, false, 0)
         && st->pipe_layouts.events[0].position
         == retro_atomic_load_relaxed_size(&st->pipe_ring.head),
         "a direct request lands behind the ring's source");
   audio_pipeline_layout_init(&st->pipe_layouts, AUDIO_LAYOUT_STEREO);
   tail = retro_atomic_load_relaxed_size(&st->pipe_ring.tail);
   CHECK(audio_driver_pipeline_transport_publish(3 * 65536, true, false, 0, true),
         "the engage tempo is published");
   CHECK(st->pipe_layouts.events[0].position == tail,
         "and lands at the consumer's position, ahead of the ring's source");
   CHECK(audio_driver_pipeline_transport_request(65536, false, false, 0),
         "the release is requested");
   CHECK(st->pipe_layouts.events[1].position
         == retro_atomic_load_relaxed_size(&st->pipe_ring.head),
         "and lands behind the source the hold produced");
   audio_pipeline_stretch_free(st->pipe_transport);
   st->pipe_transport = NULL;
   st->pipe_transport_mode = AUDIO_TRANSPORT_NONE;

   settings->floats.fastforward_ratio = 0.0f;
   runloop_state_get_ptr()->flags &= ~RUNLOOP_FLAG_FASTMOTION;
   audio_driver_publish_runloop();
   retro_spsc_free(&st->pipe_ring);
   retro_eventcount_free(&st->pipe_space);
   retro_eventcount_free(&st->pipe_data);
}

/* A core measured slow, then running at 3x into a ring nobody drains:
 * the estimate has to follow it there. Unlimited, the producer never
 * waits and the figure is untrimmed; limited, it is trimmed for a full
 * ring. */
static void test_full_ring_follows_the_core(void)
{
   static const float ratios[2] = { 0.0f, 3.0f };
   int16_t block[FRAMES * 2];
   audio_driver_state_t *st = &audio_driver_st;
   settings_t *settings     = config_get_ptr();
   unsigned r;
   int i;

   memset(block, 0, sizeof(block));
   for (r = 0; r < 2; r++)
   {
      double m;
      fresh();
      settings->bools.audio_fastforward_speedup = true;
      settings->bools.audio_sync                = true;
      settings->floats.fastforward_ratio        = ratios[r];
      runloop_state_get_ptr()->flags           |= RUNLOOP_FLAG_FASTMOTION;
      audio_driver_publish_runloop();
      st->pipe_threaded    = true;
      st->pipe_channels    = 2;
      st->pipe_frame_bytes = 2 * sizeof(int16_t);
      st->pipe_pass_frames = FRAMES;
      AUDIO_FLAGS_SET(st, AUDIO_FLAG_PIPELINE_THREADED | AUDIO_FLAG_STARTED);
      if (!retro_spsc_init(&st->pipe_ring, 4096)) abort();
      if (!retro_eventcount_init(&st->pipe_space)
            || !retro_eventcount_init(&st->pipe_data)) abort();
      audio_pipeline_layout_init(&st->pipe_layouts, AUDIO_LAYOUT_STEREO);
      retro_atomic_store_release_int(&st->pipe_ff_mult_q16, 65536);
      retro_atomic_store_release_int(&st->pipe_stalled, 1);

      for (i = 0; i < 64; i++)
      {
         retro_spsc_skip(&st->pipe_ring, retro_spsc_read_avail(&st->pipe_ring));
         fake_now += ONE_X * 2 / 3;
         audio_driver_submit(st, 1.0f, block, FRAMES * 2, false, false, true, true);
         audio_driver_frame_end();
      }
      for (i = 0; i < 256; i++)
      {
         fake_now += ONE_X / 3;
         audio_driver_submit(st, 1.0f, block, FRAMES * 2, false, false, true, true);
         audio_driver_frame_end();
      }
      m = retro_atomic_load_acquire_int(&st->pipe_ff_mult_q16) / 65536.0;
      if (r)
         CHECK(near(m, 1.0 / 3.0 / (1.0 + AUDIO_PIPE_FF_TRIM_MAX)),
               "a limited hold follows a faster core through a full ring, trimmed");
      else
         CHECK(near(m, 1.0 / 3.0),
               "an unlimited hold follows a faster core through a full ring, untrimmed");
      CHECK(audio_driver_ff_mult(st, FRAMES) * 65536.0
            == (double)retro_atomic_load_acquire_int(&st->pipe_ff_mult_q16) ,
            "the consumer takes the published figure as it is");

      settings->floats.fastforward_ratio = 0.0f;
      runloop_state_get_ptr()->flags &= ~RUNLOOP_FLAG_FASTMOTION;
      audio_driver_publish_runloop();
      retro_spsc_free(&st->pipe_ring);
      retro_eventcount_free(&st->pipe_space);
      retro_eventcount_free(&st->pipe_data);
   }
}

/* The whole loop: the runloop's limiter, the producer's wait for room,
 * and a device draining the ring at the published multiplier. With
 * Speedup the core reaches its limit, up to the audio's fastest tempo
 * and past it: a limit past it is not held to it. */
static double closed_loop_speed(float ratio)
{
   static int16_t block[FRAMES * 2];
   audio_driver_state_t *st = &audio_driver_st;
   settings_t *settings     = config_get_ptr();
   const size_t fb          = 2 * sizeof(int16_t);
   double drained = 0.0, t_last, t_drain, t_warm = 0.0;
   int i;

   fresh();
   settings->bools.audio_fastforward_speedup = true;
   settings->bools.audio_sync                = true;
   settings->floats.fastforward_ratio        = ratio;
   runloop_state_get_ptr()->flags           |= RUNLOOP_FLAG_FASTMOTION;
   audio_driver_publish_runloop();
   st->pipe_threaded    = true;
   st->pipe_channels    = 2;
   st->pipe_frame_bytes = fb;
   st->pipe_pass_frames = FRAMES;
   AUDIO_FLAGS_SET(st, AUDIO_FLAG_PIPELINE_THREADED | AUDIO_FLAG_STARTED);
   /* the ring the pipeline makes with audio sync: three core frames */
   if (!retro_spsc_init(&st->pipe_ring, FRAMES * 3 * fb)) abort();
   if (!retro_eventcount_init(&st->pipe_space)
         || !retro_eventcount_init(&st->pipe_data)) abort();
   audio_pipeline_layout_init(&st->pipe_layouts, AUDIO_LAYOUT_STEREO);
   retro_atomic_store_release_int(&st->pipe_ff_mult_q16, 65536);
   /* the wait for room is the loop's; submit itself never parks */
   retro_atomic_store_release_int(&st->pipe_stalled, 1);
   t_last  = (double)fake_now;
   t_drain = t_last;

   for (i = 0; i < 2000; i++)
   {
      double m, rate_in, frames, need;
      double deadline = t_last + ONE_X / ratio;
      if ((double)fake_now < deadline)
         fake_now = (retro_time_t)deadline;
      t_last    = (double)fake_now;
      fake_now += 50;
      m        = retro_atomic_load_acquire_int(&st->pipe_ff_mult_q16) / 65536.0;
      rate_in  = RATE / m;
      frames   = ((double)fake_now - t_drain) * rate_in / 1000000.0 + drained;
      if (frames > (double)(retro_spsc_read_avail(&st->pipe_ring) / fb))
         frames = (double)(retro_spsc_read_avail(&st->pipe_ring) / fb);
      retro_spsc_skip(&st->pipe_ring, (size_t)frames * fb);
      drained  = frames - (double)(size_t)frames;
      t_drain  = (double)fake_now;
      need     = (double)FRAMES
         - (double)(retro_spsc_write_avail(&st->pipe_ring) / fb);
      if (need > 0.0 && audio_driver_pipe_ff_waits(st))
      {
         double wait = need * 1000000.0 / rate_in;
         fake_now   += (retro_time_t)wait;
         retro_spsc_skip(&st->pipe_ring, (size_t)need * fb);
         t_drain     = (double)fake_now;
      }
      audio_driver_submit(st, 1.0f, block, FRAMES * 2, false, false, true, true);
      audio_driver_frame_end();
      if (i == 500)
         t_warm = (double)fake_now;
   }

   settings->floats.fastforward_ratio = 0.0f;
   runloop_state_get_ptr()->flags    &= ~RUNLOOP_FLAG_FASTMOTION;
   audio_driver_publish_runloop();
   retro_spsc_free(&st->pipe_ring);
   retro_eventcount_free(&st->pipe_space);
   retro_eventcount_free(&st->pipe_data);
   return 1500.0 * ONE_X / ((double)fake_now - t_warm);
}

static void test_limit_reached_past_the_audio_tempo(void)
{
   static const float ratios[] = { 4.0f, 16.0f, 20.0f, 50.0f };
   unsigned r;
   for (r = 0; r < sizeof(ratios) / sizeof(ratios[0]); r++)
   {
      char what[96];
      double x = closed_loop_speed(ratios[r]);
      snprintf(what, sizeof(what),
            "a %.0fx limit with Speedup runs at %.2fx", ratios[r], x);
      CHECK(near(x, ratios[r]), what);
   }
}

static unsigned silent_callbacks;
static void silent_callback(void) { silent_callbacks++; }

static void test_inline_silent_boundaries(void)
{
   audio_driver_state_t *st = &audio_driver_st;
   unsigned callback, mode;
   for (callback = 0; callback < 2; callback++)
      for (mode = 0; mode < 3; mode++)
      {
         retro_time_t previous;
         fresh();
         silent_callbacks = 0;
         if (callback) st->callback.callback = silent_callback;
         runloop_state_get_ptr()->flags = RUNLOOP_FLAG_FASTMOTION;
         audio_driver_fastforward_ratio_mult(st, FRAMES);
         previous = st->last_flush_time;
         if (mode == 0) runloop_state_get_ptr()->flags = 0;
         if (mode == 1) runloop_state_get_ptr()->flags |= RUNLOOP_FLAG_PAUSED;
         fake_now += 60000000;
         audio_driver_frame_end();
         if (callback)
         {
            /* The frame boundary owns callback cadence now (see
             * audio_driver_ff_callback_frame_end()): opted out, the
             * published word never carries fastmotion, so the boundary
             * resets whatever the seed left in every mode. */
            CHECK(st->last_flush_time == 0,
                  "main frame resets opted-out callback cadence");
            audio_driver_callback();
            CHECK(silent_callbacks == (mode == 1 ? 0u : 1u), "paused callback does not run the core");
         }
         /* Fast-forward is never published while a callback core owns
          * audio (see audio_driver_publish_runloop()), so a callback
          * core's cadence resets in every mode - active fast-forward
          * included - and reentry always starts at unity. */
         CHECK((mode == 2 && !callback)
                  ? st->last_flush_time == previous && !ff_measure_cleared(st)
                  : ff_measure_cleared(st),
               "silent boundaries reset released/paused cadence and preserve active batching");
         if (mode != 2 || callback)
            CHECK(audio_driver_fastforward_ratio_mult(st, FRAMES) == 1.0,
                  "inline silent-gap reentry starts at unity");
      }
   fresh();
   st->callback.callback = silent_callback;
   audio_driver_fastforward_ratio_mult(st, FRAMES);
   retro_atomic_store_release_int(&st->runloop_snapshot, AUDIO_SNAP_FASTMOTION
         | AUDIO_SNAP_MENU_ALIVE | AUDIO_SNAP_MENU_PAUSES);
   audio_driver_callback();
   CHECK(st->last_flush_time != 0, "menu without pause permission preserves cadence");
   retro_atomic_store_release_int(&st->runloop_snapshot, AUDIO_SNAP_FASTMOTION
         | AUDIO_SNAP_MENU_ALIVE | AUDIO_SNAP_MENU_PAUSES | AUDIO_SNAP_ALLOW_PAUSE);
   audio_driver_callback();
   CHECK(ff_measure_cleared(st), "menu-paused callback discards idle cadence");
   fresh();
   runloop_state_get_ptr()->flags = 0;
}

/* --- the opt-in: fast-forward affecting callback audio ------------- */

static void test_callback_optin(void)
{
   int i, m;
   settings_t *settings = config_get_ptr();

   /* Off (the default): publish withholds the fastmotion bit for a
    * callback core, the frame boundary keeps no cadence, and the
    * audio-thread flush reads unity. */
   fresh();
   settings->bools.audio_fastforward_callback = false;
   audio_driver_st.callback.callback = silent_callback;
   retro_atomic_store_release_int(&audio_driver_st.pipe_ff_mult_q16, 65536);
   runloop_state_get_ptr()->flags = RUNLOOP_FLAG_FASTMOTION;
   for (i = 0; i < 8; i++)
   {
      fake_now += ONE_X / 2;
      audio_driver_frame_end();
   }
   CHECK(!(retro_atomic_load_acquire_int(&audio_driver_st.runloop_snapshot)
            & AUDIO_SNAP_FASTMOTION),
         "callback opt-out leaves fastmotion unpublished");
   CHECK(!audio_driver_st.last_flush_time
         && retro_atomic_load_acquire_int(
            &audio_driver_st.pipe_ff_mult_q16) == 65536,
         "callback opt-out keeps fast-forward audio at unity");

   /* On: the bit publishes, the frame boundary is measured, and the
    * multiplier follows the achieved video speed - never the flush's
    * own device-drain cadence. Frames land at twice real time, so the
    * EMA settles near a half. */
   fresh();
   settings->bools.audio_fastforward_callback = true;
   audio_driver_st.callback.callback = silent_callback;
   retro_atomic_store_release_int(&audio_driver_st.pipe_ff_mult_q16, 65536);
   runloop_state_get_ptr()->flags = RUNLOOP_FLAG_FASTMOTION;
   for (i = 0; i < 60; i++)
   {
      fake_now += ONE_X / 2;
      audio_driver_frame_end();
   }
   CHECK(retro_atomic_load_acquire_int(&audio_driver_st.runloop_snapshot)
            & AUDIO_SNAP_FASTMOTION,
         "callback opt-in publishes fastmotion");
   m = retro_atomic_load_acquire_int(&audio_driver_st.pipe_ff_mult_q16);
   CHECK(m > 65536 / 4 && m < (65536 * 3) / 4,
         "callback opt-in multiplier follows the frame cadence");
   runloop_state_get_ptr()->flags = 0;
   audio_driver_frame_end();
   CHECK(!audio_driver_st.last_flush_time
         && retro_atomic_load_acquire_int(
            &audio_driver_st.pipe_ff_mult_q16) == 65536,
         "callback opt-in release returns to unity");
   settings->bools.audio_fastforward_callback = false;
   fresh();
   runloop_state_get_ptr()->flags = 0;
}

static bool lifecycle_stop_ok;
static bool lifecycle_stop(void *data) { (void)data; return lifecycle_stop_ok; }
static bool lifecycle_alive(void *data) { (void)data; return true; }
static bool lifecycle_start(void *data, bool shutdown)
{ (void)data; (void)shutdown; return true; }

static void test_stop_excludes_idle_gap(void)
{
   audio_driver_state_t *st = &audio_driver_st;
   audio_driver_t driver;
   unsigned threaded, success;
   memset(&driver, 0, sizeof(driver));
   driver.stop = lifecycle_stop;
   driver.start = lifecycle_start;
   driver.alive = lifecycle_alive;
   driver.ident = "cadence-lifecycle";
   for (threaded = 0; threaded < 2; threaded++)
      for (success = 0; success < 2; success++)
      {
         retro_time_t previous;
         fresh();
         st->pipe_threaded = threaded;
         st->current_audio = &driver;
         st->context_audio_data = &driver;
         AUDIO_FLAGS_SET(st, AUDIO_FLAG_ACTIVE | AUDIO_FLAG_STARTED);
         audio_driver_fastforward_ratio_mult(st, FRAMES);
         previous = st->last_flush_time;
         st->pipe_ff_frames = FRAMES;
         retro_atomic_store_release_int(&st->pipe_ff_mult_q16, 16384);
         lifecycle_stop_ok = success;
         CHECK(audio_driver_stop() == (bool)success, "stop reports the device result");
         if (!success)
         {
            CHECK(st->last_flush_time == previous && st->pipe_ff_frames == FRAMES
                  && retro_atomic_load_acquire_int(&st->pipe_ff_mult_q16) == 16384,
                  "failed stop preserves the running cadence");
            continue;
         }
         CHECK(ff_measure_cleared(st) && !st->pipe_ff_frames,
               "successful stop discards the old source cadence");
         CHECK(retro_atomic_load_acquire_int(&st->pipe_ff_mult_q16) == 65536,
               "restart cannot consume an old speed multiplier");
         fake_now += 60000000;
         CHECK(audio_driver_start(false), "restart succeeds");
         CHECK(audio_driver_fastforward_ratio_mult(st, FRAMES) == 1.0,
               "first resumed source excludes the stopped interval");
      }
   fresh();
}

/* --- a pause or a stall inside a fast-forward hold ------------------ */

static ssize_t hold_dev_write(void *data, const void *buf, size_t len)
{ (void)data; (void)buf; return (ssize_t)len; }
static size_t hold_dev_wait(void *data, size_t len) { (void)data; return len; }

/* One 2x frame. The consumer pulls at the core's speed while the
 * stretch runs, and at the device's 1x without it. */
static void hold_frame(const int16_t *block)
{
   audio_driver_state_t *st = &audio_driver_st;
   size_t pull = (st->pipe_transport_mode == AUDIO_TRANSPORT_RUNNING
         ? FRAMES : FRAMES / 2) * st->pipe_frame_bytes;
   if (pull > retro_spsc_read_avail(&st->pipe_ring))
      pull = retro_spsc_read_avail(&st->pipe_ring);
   retro_spsc_skip(&st->pipe_ring, pull);
   audio_pipeline_layout_limit_transport(&st->pipe_layouts,
         retro_atomic_load_relaxed_size(&st->pipe_ring.tail), 0,
         st->pipe_ring.capacity);
   fake_now += ONE_X / 2;
   audio_driver_submit(st, 1.0f, block, FRAMES * 2, false, false, true, true);
   audio_driver_frame_end();
}

/* A gap inside a fast-forward hold. A pause is not measured at all:
 * the estimate holds the hold's speed through it. A stall is back on
 * within a few frames, with or without Speedup, not once fast-forward
 * is released. */
static void test_threaded_hold_survives_a_gap(bool pause, bool speedup)
{
   static int16_t stage_out[FRAMES * 8];
   int16_t block[FRAMES * 2];
   audio_driver_state_t *st = &audio_driver_st;
   settings_t *settings     = config_get_ptr();
   audio_driver_t dev;
   char what[96];
   int i, held, last_off = -1, drift = -1;
   double speed;

   memset(block, 0, sizeof(block));
   memset(&dev, 0, sizeof(dev));
   dev.write         = hold_dev_write;
   dev.wait_writable = hold_dev_wait;
   dev.ident         = "hold";
   fresh();
   st->current_audio      = &dev;
   st->context_audio_data = &dev;
   settings->bools.audio_fastforward_speedup = speedup;
   settings->bools.audio_sync                = true;
   settings->floats.fastforward_ratio        = 2.0f;
   runloop_state_get_ptr()->flags            = RUNLOOP_FLAG_FASTMOTION;
   audio_driver_publish_runloop();
   st->pipe_threaded    = true;
   st->pipe_channels    = 2;
   st->pipe_frame_bytes = 2 * sizeof(int16_t);
   st->pipe_pass_frames = FRAMES;
   AUDIO_FLAGS_SET(st, AUDIO_FLAG_PIPELINE_THREADED | AUDIO_FLAG_STARTED
         | AUDIO_FLAG_ACTIVE);
   if (!retro_spsc_init(&st->pipe_ring, FRAMES * 3 * st->pipe_frame_bytes))
      abort();
   if (!retro_eventcount_init(&st->pipe_space)
         || !retro_eventcount_init(&st->pipe_data)) abort();
   audio_pipeline_layout_init(&st->pipe_layouts, AUDIO_LAYOUT_STEREO);
   retro_atomic_store_release_int(&st->pipe_ff_mult_q16, 65536);
   retro_atomic_store_release_int(&st->pipe_stalled, 1);
   st->pipe_transport = audio_pipeline_stretch_new(48000, 2, false, 3,
         &st->pipe_ring, &st->pipe_layouts, stage_out, FRAMES * 4);
   if (!st->pipe_transport) abort();
   st->pipe_transport_mode   = AUDIO_TRANSPORT_RUNNING;
   st->pipe_transport_follow = AUDIO_TRANSPORT_FOLLOW | AUDIO_TRANSPORT_UPDATE;

   for (i = 0; i < 64; i++)
      hold_frame(block);
   CHECK(st->pipe_transport_mode == AUDIO_TRANSPORT_RUNNING
         && (st->pipe_layouts.published_control & AUDIO_PIPELINE_STRETCH),
         "threaded: the stretch follows a 2x hold");
   held  = retro_atomic_load_acquire_int(&st->pipe_ff_mult_q16);
   speed = (double)st->avg_flush_delta / st->avg_expected_delta;

   /* A pause shorter than a gap: measured, it would read as a slower
    * hold without ever leaving the stretch's range. */
   if (pause)
   {
      audio_driver_pause_fade(true);
      retro_spsc_skip(&st->pipe_ring, retro_spsc_read_avail(&st->pipe_ring));
      fake_now += ONE_X * 15 / 2;
      audio_driver_pause_fade(false);
   }
   else
      fake_now += 3 * 1000000;

   for (i = 0; i < 64; i++)
   {
      hold_frame(block);
      if (     st->pipe_transport_mode != AUDIO_TRANSPORT_RUNNING
            || !(st->pipe_layouts.published_control & AUDIO_PIPELINE_STRETCH))
         last_off = i;
      if (!near((double)st->avg_flush_delta / st->avg_expected_delta, speed))
         drift = i;
   }
   if (pause)
   {
      snprintf(what, sizeof(what), "threaded: the stretch stays on through a "
            "pause (off until %d)", last_off);
      CHECK(last_off < 0, what);
      snprintf(what, sizeof(what), "threaded: the pause is not measured "
            "(off the hold's speed until %d)", drift);
      CHECK(drift < 0, what);
   }
   else
   {
      snprintf(what, sizeof(what), "threaded: the stretch is back on after a "
            "stall%s within 12 frames (off until %d)",
            speedup ? " with Speedup" : "", last_off);
      CHECK(last_off < 12, what);
   }
   CHECK(near(retro_atomic_load_acquire_int(&st->pipe_ff_mult_q16), held),
         "and measures the hold as before it");

   if (st->pipe_transport)
      audio_pipeline_stretch_free(st->pipe_transport);
   if (st->pipe_transport_suspended)
      audio_pipeline_stretch_free(st->pipe_transport_suspended);
   st->pipe_transport           = NULL;
   st->pipe_transport_suspended = NULL;
   st->pipe_transport_mode      = AUDIO_TRANSPORT_NONE;
   retro_spsc_free(&st->pipe_ring);
   retro_eventcount_free(&st->pipe_space);
   retro_eventcount_free(&st->pipe_data);
   settings->bools.audio_sync                = false;
   settings->bools.audio_fastforward_speedup = false;
   settings->floats.fastforward_ratio        = 0.0f;
   runloop_state_get_ptr()->flags            = 0;
   audio_driver_publish_runloop();
   fresh();
}

/* --- the threaded pipeline with a core on a thread of its own ------- */

/* The producer submits from the core's thread while the main thread
 * ends frames, holds and releases fast-forward and pauses: the frame
 * count is added on one and taken on the other, and the measurement is
 * the main thread's alone. Judged by ThreadSanitizer. */
static retro_atomic_int_t hold_core_done;
static void hold_core_thread(void *data)
{
   static int16_t block[FRAMES * 2];
   audio_driver_state_t *st = &audio_driver_st;
   int i;
   (void)data;
   for (i = 0; i < 400; i++)
   {
      size_t avail = retro_spsc_write_avail(&st->pipe_ring);
      if (avail >= FRAMES * st->pipe_frame_bytes)
         audio_driver_submit(st, 1.0f, block, FRAMES * 2, false, false,
               (retro_atomic_load_acquire_int(&st->runloop_snapshot)
                & AUDIO_SNAP_FASTMOTION) != 0, true);
      retro_sleep(1);
   }
   retro_atomic_store_release_int(&hold_core_done, 1);
}

static void test_threaded_core_thread(void)
{
   static int16_t stage_out[FRAMES * 8];
   audio_driver_state_t *st = &audio_driver_st;
   settings_t *settings     = config_get_ptr();
   audio_driver_t dev;
   sthread_t *th;
   unsigned step = 0;

   memset(&dev, 0, sizeof(dev));
   dev.write         = hold_dev_write;
   dev.wait_writable = hold_dev_wait;
   dev.ident         = "hold";
   fresh();
   st->current_audio      = &dev;
   st->context_audio_data = &dev;
   settings->bools.audio_fastforward_speedup = true;
   settings->floats.fastforward_ratio        = 2.0f;
   runloop_state_get_ptr()->flags            = RUNLOOP_FLAG_FASTMOTION;
   audio_driver_publish_runloop();
   st->pipe_threaded    = true;
   st->pipe_channels    = 2;
   st->pipe_frame_bytes = 2 * sizeof(int16_t);
   st->pipe_pass_frames = FRAMES;
   AUDIO_FLAGS_SET(st, AUDIO_FLAG_PIPELINE_THREADED | AUDIO_FLAG_STARTED
         | AUDIO_FLAG_ACTIVE);
   if (!retro_spsc_init(&st->pipe_ring, FRAMES * 3 * st->pipe_frame_bytes))
      abort();
   if (!retro_eventcount_init(&st->pipe_space)
         || !retro_eventcount_init(&st->pipe_data)) abort();
   audio_pipeline_layout_init(&st->pipe_layouts, AUDIO_LAYOUT_STEREO);
   retro_atomic_store_release_int(&st->pipe_ff_mult_q16, 65536);
   (void)stage_out;
   real_clock = true;
   retro_atomic_int_init(&hold_core_done, 0);
   th = sthread_create(hold_core_thread, NULL);
   CHECK(th != NULL, "core thread: started");
   while (th && !retro_atomic_load_acquire_int(&hold_core_done))
   {
      switch (step++ % 5)
      {
         case 0: case 2:
            runloop_state_get_ptr()->flags = RUNLOOP_FLAG_FASTMOTION;
            break;
         case 1:
            runloop_state_get_ptr()->flags = 0;
            break;
         case 3:
            audio_driver_pause_fade(true);
            runloop_state_get_ptr()->flags = RUNLOOP_FLAG_FASTMOTION
               | RUNLOOP_FLAG_PAUSED;
            break;
         case 4:
            runloop_state_get_ptr()->flags = RUNLOOP_FLAG_FASTMOTION;
            audio_driver_pause_fade(false);
            break;
      }
      /* The consumer's share: take the ring down. */
      retro_spsc_skip(&st->pipe_ring, retro_spsc_read_avail(&st->pipe_ring));
      audio_driver_frame_end();
      retro_sleep(1);
   }
   if (th)
      sthread_join(th);
   real_clock = false;
   CHECK(step > 5, "core thread: the main thread ended frames beside it");
   retro_spsc_free(&st->pipe_ring);
   retro_eventcount_free(&st->pipe_space);
   retro_eventcount_free(&st->pipe_data);
   settings->bools.audio_fastforward_speedup = false;
   settings->floats.fastforward_ratio        = 0.0f;
   runloop_state_get_ptr()->flags            = 0;
   audio_driver_publish_runloop();
   fresh();
}

/* Any driver: a server that restarts, or the only device unplugged. */
static void test_reconnect(const char *driver)
{
   settings_t *settings = config_get_ptr();
   fresh();
   settings->bools.audio_enable = true;
   strlcpy(settings->arrays.audio_driver, driver, sizeof(settings->arrays.audio_driver));
   audio_driver_st.context_audio_data = &audio_driver_st;
   AUDIO_FLAGS_SET(&audio_driver_st, AUDIO_FLAG_ACTIVE);
   retro_atomic_store_release_int(&audio_driver_st.reinit_request, 1);
   CHECK(audio_driver_take_reinit_request(), "daemon loss requests an immediate reopen");
   audio_driver_st.context_audio_data = NULL;
   AUDIO_FLAGS_CLEAR(&audio_driver_st, AUDIO_FLAG_ACTIVE);
   fake_now += 999999;
   CHECK(!audio_driver_take_reinit_request(), "failed open waits before retrying");
   fake_now++;
   CHECK(audio_driver_take_reinit_request(), "offline daemon gets a second open attempt");
   {
      unsigned i, tries = 0;
      for (i = 0; i < 60; i++)
      {
         fake_now += 1000000;
         if (audio_driver_take_reinit_request())
            tries++;
      }
      CHECK(tries >= 11 && tries <= 14, "a long absence is tried for every five seconds");
   }
   audio_driver_st.context_audio_data = &audio_driver_st;
   AUDIO_FLAGS_SET(&audio_driver_st, AUDIO_FLAG_ACTIVE);
   CHECK(!audio_driver_take_reinit_request(), "successful reopen ends recovery");
   fake_now += 2000000;
   CHECK(!audio_driver_take_reinit_request(), "recovered playback stays open");
   fresh();
}

static bool fake_is_lost;
static unsigned lost_asked;
static bool fake_lost(void *data) { (void)data; lost_asked++; return fake_is_lost; }

/* A driver with no notification of its own is asked, and one whose
 * device is lost again as soon as it opens is not rebuilt every frame. */
static void test_lost_poll(void)
{
   settings_t *settings        = config_get_ptr();
   const audio_driver_t *saved = audio_driver_st.current_audio;
   audio_driver_t driver;
   unsigned i, tries = 0;
   fresh();
   memset(&driver, 0, sizeof(driver));
   driver.lost                        = fake_lost;
   settings->bools.audio_enable       = true;
   audio_driver_st.current_audio      = &driver;
   audio_driver_st.context_audio_data = &driver;
   AUDIO_FLAGS_SET(&audio_driver_st, AUDIO_FLAG_ACTIVE);
   for (i = 0; i < 120; i++, fake_now += 16667)
      if (audio_driver_take_reinit_request())
         tries++;
   CHECK(!tries, "a working device is left alone");
   fake_is_lost = true;
   for (i = 0; i < 600; i++, fake_now += 16667)
      if (audio_driver_take_reinit_request())
         tries++;
   CHECK(tries >= 3 && tries <= 5, "a device that stays lost is tried for at growing intervals");
   fake_is_lost = false;
   for (tries = i = 0; i < 600; i++, fake_now += 16667)
      if (audio_driver_take_reinit_request())
         tries++;
   CHECK(tries <= 1 && !audio_driver_st.reinit_tries, "once it lasts, it is left alone");
   /* Frames held up by the dead device itself do not put the question off. */
   fake_now    += 1000000;
   lost_asked   = 0;
   for (i = 0; i < 4; i++, fake_now += 300000)
      audio_driver_take_reinit_request();
   CHECK(lost_asked == 4, "slow frames ask as often as the clock says");
   for (lost_asked = i = 0; i < 1000; i++, fake_now += 1000)
      audio_driver_take_reinit_request();
   CHECK(lost_asked >= 3 && lost_asked <= 5, "fast ones no more often");
   audio_driver_st.current_audio = saved;
   fresh();
}

int main(void)
{
   printf("fast-forward audio speedup:\n");
   test_reconnect("pipewire");
   test_reconnect("jack");
   test_reconnect("wasapi");
   test_lost_poll();
   test_inline_measures_speed();
   test_inline_uneven_batches();
   test_inline_average_is_unbiased();
   test_speaker_description();
   test_buffer_statistics_width();
   test_inline_seeds_at_ratio();
   test_threaded_seed_publishes_ratio();
   test_pause_tail_continues_the_waveform();
   test_pause_tail_fits_the_room_left();
   test_pause_tail_keeps_to_its_own_scratch();
   test_pause_tail_on_the_core_thread();
   test_resume_ramp_waits_for_core_audio();
   test_jump_bracket_leaves_a_down_stream_down();
   test_reentry_ignores_idle_gap();
   test_threaded_consumer_takes_producer_figure();
   test_producer_publishes_at_its_cadence();
   test_fragmented_frame_cadence();
   test_producer_holds_at_a_full_ring();
   test_full_ring_follows_the_core();
   test_limit_reached_past_the_audio_tempo();
   test_stop_excludes_idle_gap();
   test_inline_silent_boundaries();
   test_callback_optin();
   test_threaded_hold_survives_a_gap(true, false);
   test_threaded_hold_survives_a_gap(false, false);
   test_threaded_hold_survives_a_gap(false, true);
   test_threaded_core_thread();

   if (failures)
   {
      printf("FAILED: %d\n", failures);
      return 1;
   }
   printf("ok: the speedup follows the core's cadence on both pipelines, "
         "never the device's, and re-entry starts from unity\n");
   return 0;
}
