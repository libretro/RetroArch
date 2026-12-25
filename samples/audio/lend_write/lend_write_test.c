/* The driver lend pair end to end: with write_begin/write_end on the
 * driver, the pipeline - threaded, or inline on the core's thread -
 * produces the resampler's output and
 * the format conversion inside the driver's own buffer and publishes
 * it, and write() is never called; the published stream is compared
 * bit for bit against the same input through the same driver with the
 * pair removed, so the lend changes where the bytes are produced and
 * nothing about the bytes.  A driver that cuts the span short is fed
 * the same input and must fall back to write() with the stream intact,
 * and every begin must be balanced by an end. The same holds for a
 * wider device, whose frames the upmix produces in the lent span, and
 * for Headphone Virtual Surround, whose binaural render does. */

#include <float.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../audio/audio_driver.c"
#include "../binaural/binaural_reference.h"

#define FRAMES   800
#define CAPTURE  (FRAMES * 2 + 256)
static int16_t source_i[FRAMES * 2];
static float source_f[FRAMES * 2];
static bool core_float;
static bool native_s16;
static unsigned pause_prefix, resume_prefix;
static bool check_owned_float_bypass;
static bool check_deferred_gain;
static float game_gain = 1.0f;
/* a core that sends its own 5.1, each channel its own signal */
static int16_t source_51[FRAMES * 6];
static bool    core_surround;
/* room for a device of up to eight channels */
static uint8_t captured[CAPTURE * 8 * sizeof(float)];
static size_t  captured_bytes, device_bytes;
static bool    device_float;
static unsigned failures;
#ifdef HAVE_PYROWAVE
static bool pyrowave_test_active, pyrowave_test_complete;
static size_t pyrowave_test_limit;
static uint64_t pyrowave_test_played, pyrowave_test_epoch;
#endif

/* The scripted device: a flat capture area lent span by span. */
static size_t  lent_at, lent_len;   /* outstanding lend */
static bool    lending;
static unsigned begin_calls, end_calls, write_calls;
static size_t  span_cap;            /* 0: full spans; else cut to this */
static size_t commit_limit;
static bool keep_rejected_bytes;
static size_t write_limit;
/* 0: a flat area; else the device is a ring of this many bytes, whose
 * span stops where it wraps (the capture stays flat behind it) */
static size_t  ring_bytes;
/* ring_frames of the device's frames, plus ring_cut bytes: a ring set
 * per case in frames, whatever the device's format */
static size_t  ring_frames, ring_cut;
/* the layout the device opens with, and Headphone Virtual Surround */
static uint32_t dev_layout = AUDIO_LAYOUT_STEREO;
static bool     virtual_surround;

static uint32_t test_layout(void *data) { (void)data; return dev_layout; }

static void *test_init(const char *device, unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   (void)device;
   device_bytes = (size_t)latency * rate / 1000
         * audio_layout_channels(dev_layout)
         * (device_float ? sizeof(float) : sizeof(int16_t));
   if (ring_frames)
      ring_bytes = ring_frames * audio_layout_channels(dev_layout)
            * (device_float ? sizeof(float) : sizeof(int16_t)) + ring_cut;
   *new_rate = rate;
   return &device_bytes;
}

static ssize_t test_write(void *data, const void *buf, size_t len)
{
   (void)data;
   if (lending)
      abort();          /* write() inside an outstanding lend */
#ifdef HAVE_PYROWAVE
   if (pyrowave_test_active && pyrowave_test_limit && len > pyrowave_test_limit)
      len = pyrowave_test_limit;
#endif
   if (captured_bytes + len > sizeof(captured))
      abort();
   if (write_limit && len > write_limit)
      len = write_limit;
   memcpy(captured + captured_bytes, buf, len);
   captured_bytes += len;
   write_calls++;
   return len;
}

static size_t test_begin(void *data, size_t len, void **region)
{
   (void)data;
   *region = NULL;
   if (lending)
      abort();
   begin_calls++;
   if (captured_bytes >= sizeof(captured))
      return 0;
   if (len > sizeof(captured) - captured_bytes)
      len = sizeof(captured) - captured_bytes;
   if (span_cap && len > span_cap)
      len = span_cap;
   if (ring_bytes && len > ring_bytes - captured_bytes % ring_bytes)
      len = ring_bytes - captured_bytes % ring_bytes;
   if (!len)
      return 0;
   lending = true;
   lent_at = captured_bytes;
   lent_len = len;
   *region = captured + lent_at;
   return len;
}

static ssize_t test_end(void *data, size_t len)
{
   (void)data;
   if (!lending || len > lent_len)
      abort();
   if (core_float && !len && !keep_rejected_bytes)
   {
      puts("FAIL: abandoned a writable float-to-s16 span");
      failures++;
   }
   lending = false;
   end_calls++;
   if (commit_limit && len > commit_limit)
   {
      if (!keep_rejected_bytes)
         memset(captured + lent_at + commit_limit, 0xab, len - commit_limit);
      len = commit_limit;
   }
   captured_bytes = lent_at + len;
   return (ssize_t)len;
}

static size_t test_queue_avail(void *data) { (void)data; return 1440 * 6 * sizeof(float); }
static size_t test_avail(void *data) { (void)data; return device_bytes; }
static size_t test_wait(void *data, size_t len)
{ (void)data; (void)len; return device_bytes; }
static bool test_float(void *data) { (void)data; return device_float; }
static bool test_start(void *data, bool shutdown)
{ (void)data; (void)shutdown; return true; }
static void test_free(void *data) { (void)data; }

static bool threaded = true;

#ifdef __SSE2__
static void pause_history_case(void)
{
   static audio_driver_state_t st;
   bool saved = audio_pause_history_wide;
   unsigned pass, i;
   /* Cross the wrap with a short first span and a long second span. */
   convert_s16_to_float_init_simd();
   for (pass = 0; pass < 2; pass++)
   {
      unsigned start = AUDIO_PAUSE_HIST_FRAMES - 13;
      memset(&st, 0, sizeof(st));
      st.pause_hist_pos = start;
      audio_pause_history_wide = pass != 0;
      audio_driver_pause_track(&st, source_i, FRAMES, false);
      for (i = 0; i < FRAMES * 2; i++)
         if (st.pause_hist[(2 * start + i) % (2 * AUDIO_PAUSE_HIST_FRAMES)]
               != source_i[i] * (1.0f / 32768.0f))
            break;
      if (i != FRAMES * 2 || st.pause_hist_pos != FRAMES - 13
            || st.pause_hist_fill != FRAMES
            || st.last_out[0] != source_i[FRAMES * 2 - 2] / 32768.0f
            || st.last_out[1] != source_i[FRAMES * 2 - 1] / 32768.0f)
      {
         printf("FAIL: S16 pause history wrap, wide=%u\n", pass);
         failures++;
      }
   }
   audio_pause_history_wide = saved;
}
#endif

#ifdef AUDIO_PAUSE_CACHE_COSINE
static void pause_cosine_case(void)
{
   static audio_driver_state_t st;
   float ramp[2 * AUDIO_PAUSE_TAIL_FRAMES];
   const float join[2] = {0};
   unsigned n, i;
   audio_driver_init_pause_cosine();
   st.last_out[0] = 1.0f;
   st.last_out[1] = -1.0f;
   for (n = 0; n <= AUDIO_PAUSE_TAIL_FRAMES; n++)
   {
      audio_driver_pause_ramp(&st, ramp, join, 0, n);
      for (i = 0; i < n; i++)
      {
         float gain = 0.5f * (1.0f + cosf((float)M_PI * (float)(i + 1) / (float)n));
         if (ramp[2 * i] != gain || ramp[2 * i + 1] != -gain)
         {
            puts("FAIL: pause envelope changed with device room");
            failures++;
            return;
         }
      }
   }
}

#endif

static void muted_history_case(void)
{
   static audio_driver_state_t st;
   int16_t input[66], out[66];
   unsigned i;
   memset(input, 0x55, sizeof(input));
   memset(st.pause_hist, 0x55, sizeof(st.pause_hist));
   st.pause_hist_pos = AUDIO_PAUSE_HIST_FRAMES - 13;
   st.pause_mute_frames = 34;
   st.fade_in_frames = 35;
   st.last_out[0] = st.last_out[1] = 1.0f;
   audio_driver_pause_track_from(&st, input, out, 33, false);
   for (i = 0; i < 66; i++)
      if (out[i] || st.pause_hist[(2 * AUDIO_PAUSE_HIST_FRAMES - 26 + i)
               % (2 * AUDIO_PAUSE_HIST_FRAMES)] != 0.0f)
         break;
   if (i != 66 || st.pause_hist_pos != 20 || st.pause_hist_fill != 33
         || st.last_out[0] || st.last_out[1] || st.fade_in_frames != 2
         || st.pause_mute_frames != 1)
   {
      puts("FAIL: muted pause history across ring wrap");
      failures++;
   }
}

#ifdef AUDIO_RESUME_SSE2
static void resume_simd_case(void)
{
   static audio_driver_state_t st;
   int16_t samples[2 * AUDIO_PAUSE_TAIL_FRAMES + 2];
   int16_t expected[2 * AUDIO_PAUSE_TAIL_FRAMES + 2];
   float src[2 * AUDIO_PAUSE_TAIL_FRAMES + 2];
   float dst[2 * AUDIO_PAUSE_TAIL_FRAMES + 2];
   bool saved = audio_upmix_simd_enabled;
   unsigned n, i;
   if (!(cpu_features_get() & RETRO_SIMD_SSE2))
      return;
   for (n = 1; n <= AUDIO_PAUSE_TAIL_FRAMES; n++)
   {
      unsigned mute = n % 7;
      for (i = 0; i < ARRAY_SIZE(samples); i++)
         samples[i] = (int16_t)(i * 7919 + n * 117);
      for (i = 0; i < ARRAY_SIZE(src); i++)
         src[i] = samples[i] / 32768.0f;
      memcpy(expected, samples, sizeof(samples));
      st.fade_in_frames = n;
      st.pause_mute_frames = mute;
      audio_upmix_simd_enabled = false;
      audio_driver_pause_track(&st, expected + 1, n, false);
      st.fade_in_frames = n;
      st.pause_mute_frames = mute;
      audio_upmix_simd_enabled = true;
      audio_driver_pause_track(&st, samples + 1, n, false);
      st.fade_in_frames = n;
      st.pause_mute_frames = mute;
      audio_driver_pause_track_from(&st, src + 1, dst + 1, n, true);
      audio_upmix_simd_enabled = false;
      st.fade_in_frames = n;
      st.pause_mute_frames = mute;
      audio_driver_pause_track(&st, src + 1, n, true);
      if (memcmp(expected, samples, sizeof(samples))
            || memcmp(src + 1, dst + 1, n * 2 * sizeof(float)))
      {
         puts("FAIL: resume SIMD changed a sample or guard");
         failures++;
         break;
      }
   }
   audio_upmix_simd_enabled = saved;
}
#endif

static void resume_pcm_case(void)
{
   static audio_driver_state_t st;
   enum { RESUME_FRAMES = AUDIO_PAUSE_TAIL_FRAMES + 5, SPLIT = 131 };
   int16_t input[2 * RESUME_FRAMES], output[2 * RESUME_FRAMES];
   unsigned i;
   memset(&st, 0, sizeof(st));
   st.fade_in_frames = AUDIO_PAUSE_TAIL_FRAMES;
   st.pause_mute_frames = 7;
   for (i = 0; i < RESUME_FRAMES; i++)
   {
      input[2 * i]     = i % 2 ? -32768 : -1;
      input[2 * i + 1] = i % 2 ?  32767 :  1;
   }
   memcpy(output, input, sizeof(input));
   audio_driver_pause_track_from(&st, input, output, SPLIT, false);
   audio_driver_pause_track(&st, output + 2 * SPLIT, RESUME_FRAMES - SPLIT, false);
   for (i = 0; i < 2 * RESUME_FRAMES; i++)
   {
      unsigned frame = i / 2;
      float gain = frame >= AUDIO_PAUSE_TAIL_FRAMES ? 1.0f :
            0.5f * (1.0f - cosf((float)M_PI * (float)(frame + 1)
                  / (float)AUDIO_PAUSE_TAIL_FRAMES));
      int expected = frame < 7 ? 0 : audio_float_to_s16_sat(
            (float)input[i] * (1.0f / 32768) * gain);
      if (output[i] != expected)
         break;
   }
   if (i != 2 * RESUME_FRAMES || st.fade_in_frames || st.pause_mute_frames)
   {
      puts("FAIL: split PCM16 resume ramp with muted prefix");
      failures++;
   }
}

#ifdef __SSE2__
static void pause_search_case(void)
{
   static audio_driver_state_t st;
   float mono[AUDIO_PAUSE_SEARCH_SAMPLES];
   uint32_t seed = 1;
   unsigned pass, i;
   bool saved = audio_upmix_simd_enabled;
   if (!(cpu_features_get() & RETRO_SIMD_SSE2))
      return;
   for (pass = 0; pass < 128; pass++)
   {
      unsigned ref;
      st.pause_hist_pos = (pass * 97) % AUDIO_PAUSE_HIST_FRAMES;
      st.pause_hist_fill = AUDIO_PAUSE_TAIL_MIN_PERIOD
            + AUDIO_PAUSE_TAIL_CORR_FRAMES + pass * 9;
      for (i = 0; i < AUDIO_PAUSE_HIST_FRAMES * 2; i++)
      {
         seed = seed * 1664525u + 1013904223u;
         st.pause_hist[i] = (int16_t)(seed >> 16) / 32768.0f;
      }
      audio_upmix_simd_enabled = false;
      ref = audio_driver_pause_tail_period(&st, mono);
      audio_upmix_simd_enabled = true;
      if (audio_driver_pause_tail_period(&st, mono) != ref)
      {
         puts("FAIL: pause period changed under SIMD");
         failures++;
         break;
      }
   }
   audio_upmix_simd_enabled = saved;
}
#endif

static void pause_tail_case(bool use_float)
{
   static audio_driver_state_t st;
   uint8_t expected[AUDIO_PAUSE_TAIL_FRAMES * 2 * sizeof(float)];
   size_t bytes = AUDIO_PAUSE_TAIL_FRAMES * 2 * (use_float ? sizeof(float) : sizeof(int16_t));
   audio_driver_t driver = audio_null;
   float mono[AUDIO_PAUSE_SEARCH_SAMPLES];
   unsigned pass;
   unsigned i;
   memset(&st, 0, sizeof(st));
   st.out_channels = 2;
   st.pause_hist_pos = 17;
   st.pause_hist_fill = AUDIO_PAUSE_TAIL_MIN_PERIOD + AUDIO_PAUSE_TAIL_CORR_FRAMES;
   if (audio_driver_pause_tail_period(&st, mono) != 0)
   {
      puts("FAIL: silent pause history selected a period");
      failures++;
   }
   for (i = 0; i < st.pause_hist_fill; i++)
      st.pause_hist[2 * audio_driver_pause_hist_idx(&st, i + 1)] =
            (float)(i % AUDIO_PAUSE_TAIL_MIN_PERIOD);
   if (audio_driver_pause_tail_period(&st, mono) != AUDIO_PAUSE_TAIL_MIN_PERIOD)
   {
      puts("FAIL: minimum pause period across history wrap");
      failures++;
   }
   st.pause_hist_fill = AUDIO_PAUSE_SEARCH_SAMPLES;
   for (i = 0; i < st.pause_hist_fill; i++)
      st.pause_hist[2 * audio_driver_pause_hist_idx(&st, i + 1)] =
            (float)(1 + i % AUDIO_PAUSE_TAIL_MAX_PERIOD);
   if (audio_driver_pause_tail_period(&st, mono) != AUDIO_PAUSE_TAIL_MAX_PERIOD)
   {
      puts("FAIL: maximum pause period across history wrap");
      failures++;
   }
   st.pause_hist_pos = 0;
   for (i = 0; i < AUDIO_PAUSE_HIST_FRAMES; i++)
      st.pause_hist[2 * i] = (float)(i % 128) / 128.0f;
   st.pause_hist_fill = AUDIO_PAUSE_HIST_FRAMES;
   if (audio_driver_pause_tail_period(&st, mono) != 128)
   {
      puts("FAIL: pause fade did not select the shortest matching period");
      failures++;
   }
   if (use_float)
      AUDIO_FLAGS_SET(&st, AUDIO_FLAG_USE_FLOAT);
   for (pass = 0; pass < (use_float ? 3u : 4u); pass++)
   {
      unsigned expected_begins = pass == 2 && !use_float ? 2 : (pass != 0);
      unsigned expected_writes = !pass || (pass == 2 && use_float) || pass == 3;
      driver.write_begin = pass ? test_begin : NULL;
      driver.write_end = pass ? test_end : NULL;
      driver.lend_complete = pass == 1 || pass == 2;
      span_cap = pass == 2 ? bytes / 2 : 0;
      commit_limit = pass == 3 ? 3 : 0;
      st.last_out[0] = 0.5f;
      st.last_out[1] = -0.75f;
      captured_bytes = write_calls = begin_calls = end_calls = 0;
      audio_driver_pause_tail(&st, &driver, true);
      if (!pass)
         memcpy(expected, captured, bytes);
      if (captured_bytes != bytes || memcmp(expected, captured, bytes)
            || write_calls != expected_writes || begin_calls != expected_begins
            || begin_calls != end_calls)
      {
         puts("FAIL: stereo pause tail across full and short lends");
         failures++;
      }
   }
   commit_limit = span_cap = 0;
   AUDIO_FLAGS_SET(&st, AUDIO_FLAG_NONBLOCK);
   device_bytes = 0;
   st.last_out[0] = 0.5f;
   st.pause_mute_frames = 0;
   captured_bytes = write_calls = begin_calls = 0;
   audio_driver_pause_tail(&st, &driver, true);
   if (captured_bytes || write_calls || begin_calls || st.last_out[0] != 0.0f
         || st.pause_mute_frames != AUDIO_PAUSE_MUTE_FRAMES)
   {
      puts("FAIL: pause on a full nonblocking device");
      failures++;
   }
   device_bytes = bytes / AUDIO_PAUSE_TAIL_FRAMES;
   st.last_out[0] = 0.5f;
   st.last_out[1] = 0.75f;
   memset(captured, 0x7f, device_bytes + 1);
   audio_driver_pause_tail(&st, &driver, true);
   for (i = 0; i < device_bytes && !captured[i]; i++) {}
   if (captured_bytes != device_bytes || i != device_bytes
         || captured[device_bytes] != 0x7f)
   {
      puts("FAIL: single-frame pause tail ends at silence");
      failures++;
   }
}

static void resume_silence_case(void)
{
   static audio_driver_state_t st;
   audio_driver_t driver = audio_null;
   const size_t fb = 6 * sizeof(float);
   size_t i;
   st.current_audio = &driver;
   st.context_audio_data = &device_bytes;
   st.out_channels = 6;
   AUDIO_FLAGS_SET(&st, AUDIO_FLAG_USE_FLOAT);
   device_bytes = st.buffer_size = 1001 * fb;
   driver.write_begin = test_begin;
   driver.write_end = test_end;
   for (i = 0; i < 3; i++)
   {
      size_t j;
      memset(captured, 0x7f, device_bytes);
      captured_bytes = write_calls = begin_calls = end_calls = 0;
      span_cap = i == 1 ? fb - 1 : 0;
      commit_limit = i == 2 ? 0 : 15 * fb;
      audio_driver_resume_topup(&st, 736);
      for (j = 0; j < captured_bytes && !captured[j]; j++) {}
      if (captured_bytes != 500 * fb || j != captured_bytes
            || captured[captured_bytes] != 0x7f
            || !end_calls || begin_calls != end_calls || (!!write_calls != (i == 1))
            || (i == 2 && end_calls != 1))
      {
         puts("FAIL: six-channel resume silence");
         failures++;
      }
   }
   commit_limit = span_cap = 0;

   /* 52 ms total at 48 kHz, but only 30 ms writable before the pump
    * wakes. The first 44.1 kHz batch must fit after the silence. */
   driver.queue_write_avail = test_queue_avail;
   st.src_ratio_orig = 48000.0 / 44100.0;
   device_bytes = st.buffer_size = 2496 * fb;
   captured_bytes = 0;
   audio_driver_resume_topup(&st, 736);
   if (captured_bytes != (1440 - audio_driver_output_bound(st.src_ratio_orig, 736)) * fb)
   {
      puts("FAIL: resume silence must leave room for the first batch");
      failures++;
   }
   captured_bytes = 0;
   audio_driver_resume_topup(&st, 1500);
   if (captured_bytes)
   {
      puts("FAIL: no room for resume silence");
      failures++;
   }
}

static ssize_t short_second_end(void *data, size_t len)
{
   commit_limit = captured_bytes ? len / 2 + 1 : 0;
   return test_end(data, len);
}

static void bounded_render_case(bool headphones)
{
   enum { frames = 2 * AUDIO_UPMIX_SCRATCH_FRAMES + 3 };
   static audio_driver_state_t st;
   static float input[frames * 2], speakers[frames * 6], ears[frames * 2];
   static float arena[frames * 2];
   static int16_t pcm[frames * 2];
   static int16_t expected[frames * 6];
   audio_driver_t driver = audio_null;
   audio_upmix_t up;
   audio_binaural_t binaural;
   unsigned pass, channels = headphones ? 2 : 6;
   size_t bytes = frames * channels * sizeof(int16_t);
   memset(&st, 0, sizeof(st));
   st.out_channels = channels;
   st.out_layout = headphones ? AUDIO_LAYOUT_STEREO : AUDIO_LAYOUT_5POINT1;
   st.virtualize = headphones;
   st.upmix_frames = frames;
   st.output_samples_buf = arena;
   st.output_samples_int16 = pcm;
   if ((!headphones && !audio_driver_alloc_upmix(&st, frames, channels)) ||
       !audio_upmix_init(&up, AUDIO_LAYOUT_5POINT1, 48000) ||
       !audio_binaural_init(&binaural, AUDIO_LAYOUT_5POINT1, 48000))
      abort();
   for (pass = 0; pass < frames * 2; pass++)
      input[pass] = source_f[pass % (FRAMES * 2)];
   audio_upmix_process(&up, speakers, input, frames);
   if (headphones)
      audio_binaural_process(&binaural, ears, speakers, frames);
   convert_float_to_s16(expected, headphones ? ears : speakers, frames * channels);
   driver.lend_complete = false;
   for (pass = 0; pass < 3; pass++)
   {
      audio_upmix_init(&st.upmix, AUDIO_LAYOUT_5POINT1, 48000);
      audio_binaural_init(&st.binaural, AUDIO_LAYOUT_5POINT1, 48000);
      driver.write_begin = pass ? test_begin : NULL;
      driver.write_end = pass ? test_end : NULL;
      captured_bytes = begin_calls = end_calls = write_calls = 0;
      commit_limit = pass == 2 ? 17 : 0;
      memcpy(arena, input, sizeof(input));
      if (audio_driver_write_frames(&st, &driver, arena, frames, true, false) != (ssize_t)bytes ||
          captured_bytes != bytes || memcmp(captured, expected, bytes) ||
          st.upmix.lfe_state != up.lfe_state || begin_calls != end_calls ||
          (pass == 1 && (write_calls || end_calls != (headphones ? 1 : 3))))
      {
         printf("FAIL: bounded %u-channel render, pass %u\n", channels, pass);
         failures++;
      }
   }
   commit_limit = 0;
   for (pass = 0; headphones && pass < 2; pass++)
   {
      const uint8_t *storage = pass ? (const uint8_t*)arena : (const uint8_t*)pcm;
      const uint8_t *reference = pass ? (const uint8_t*)ears : (const uint8_t*)expected;
      size_t total = pass ? sizeof(ears) : bytes;
      ssize_t written;
      if (pass)
         AUDIO_FLAGS_SET(&st, AUDIO_FLAG_USE_FLOAT);
      audio_upmix_init(&st.upmix, AUDIO_LAYOUT_5POINT1, 48000);
      audio_binaural_init(&st.binaural, AUDIO_LAYOUT_5POINT1, 48000);
      st.pipe_threaded = true;
      captured_bytes = 0;
      commit_limit = 17;
      write_limit = 64;
      written = audio_driver_write_frames(&st, &driver, input, frames, true, false);
      audio_driver_retain_output(&st, input, frames, written);
      if (written != 81 || st.pipe_pending_bytes != total - 81 ||
          st.pipe_pending != storage + 81 || memcmp(captured, reference, 81) ||
          memcmp(st.pipe_pending, reference + 81, total - 81))
      {
         puts("FAIL: headphone tail in stereo arena");
         failures++;
      }
      commit_limit = write_limit = 0;
   }
   /* A complete large float lend needs at most a renderer checkpoint.
    * The second lend rejects a partial sample and revokes its bytes. */
   for (pass = 0; headphones && pass < 2; pass++)
   {
      size_t span = 768 * 2 * sizeof(float), i;
      audio_upmix_init(&st.upmix, AUDIO_LAYOUT_5POINT1, 48000);
      audio_binaural_init(&st.binaural, AUDIO_LAYOUT_5POINT1, 48000);
      if (pass)
         memcpy(arena, input, sizeof(input));
      else
         memset(arena, 0xa5, sizeof(arena));
      driver.write_end = short_second_end;
      driver.lend_tail_readable = keep_rejected_bytes = false;
      captured_bytes = 0;
      span_cap = span;
      if (audio_driver_write_frames(&st, &driver, pass ? arena : input,
               frames, true, false) != (ssize_t)sizeof(ears) ||
            captured_bytes != sizeof(ears) || memcmp(captured, ears, sizeof(ears)) ||
            st.upmix.lfe_state != up.lfe_state ||
            memcmp(&st.binaural, &binaural, sizeof(binaural)))
      {
         puts("FAIL: headphone retry changed output or filter history");
         failures++;
      }
      for (i = sizeof(binaural); !pass && i < span; i++)
         if (((uint8_t*)arena)[i] != 0xa5)
         {
            puts("FAIL: backed up a complete large headphone lend");
            failures++;
            break;
         }
      span_cap = commit_limit = 0;
   }
   free(st.upmix_buf);
}

static void borrowed_quad_commit_case(bool readable, bool floating)
{
   static audio_driver_state_t st;
   struct audio_record_source core = {0};
   audio_driver_t driver = audio_null;
   int16_t input[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
   int16_t front[] = { -1, -2, -3, -4, -5, -6 };
   int16_t expected[] = { -1, -2, 3, 4, -3, -4, 7, 8, -5, -6, 11, 12 };
   int16_t owned[12], packed[6];
   uint8_t untouched[2 * 4 * sizeof(float)] = {0};
   float expected_f[12];
   const uint8_t *reference = floating ? (const uint8_t*)expected_f : (const uint8_t*)expected;
   uint8_t *storage;
   size_t fb = 4 * (floating ? sizeof(float) : sizeof(int16_t));
   size_t accepted = fb + 1, total = 3 * fb, i;
   float wide[12];
   ssize_t written;
   for (i = 0; i < 12; i++)
      expected_f[i] = expected[i] / 32768.0f;
   storage = floating ? (uint8_t*)wide : (uint8_t*)owned;
   if (floating)
      AUDIO_FLAGS_SET(&st, AUDIO_FLAG_USE_FLOAT);
   st.out_layout = core.layout = AUDIO_LAYOUT_QUAD;
   st.out_channels = core.channels = 4;
   st.upmix_frames = core.frames = 3;
   st.upmix_buf = wide;
   st.upmix_i16 = owned;
   st.extra.channels = 2;
   st.extra.positions = AUDIO_LAYOUT_QUAD & ~AUDIO_LAYOUT_STEREO;
   st.extra.in_i = packed;
   st.extra.cap_out = st.extra.in_frames = 3;
   st.extra.pending = true;
   st.pipe_threaded = true;
   core.data = input;
   st.record_source = &core;
   audio_driver_extra_resample(&st, 1, 3, true);
   driver.write_begin = test_begin;
   driver.write_end = test_end;
   driver.lend_complete = false;
   driver.lend_tail_readable = keep_rejected_bytes = readable;
   memset(storage, 0, total);
   captured_bytes = 0;
   span_cap = 2 * fb;
   commit_limit = accepted;
   write_limit = 4;
   written = audio_driver_write_frames(&st, &driver, front, 3, false, false);
   audio_driver_retain_output(&st, front, 3, written);
   st.record_source = NULL;
   memset(input, 0, sizeof(input));
   if (memcmp(storage, untouched, readable ? accepted : fb))
   {
      puts("FAIL: copied the accepted quad prefix into scratch");
      failures++;
   }
   keep_rejected_bytes = false;
   if (!core.borrow_extras || written != (ssize_t)(accepted + 4) || memcmp(captured, reference, accepted + 4) ||
       st.pipe_pending != storage + accepted + 4 ||
       st.pipe_pending_bytes != total - accepted - 4 ||
       memcmp(st.pipe_pending, reference + accepted + 4, total - accepted - 4))
   {
      puts("FAIL: borrowed quad rears across partial commit");
      failures++;
   }
   span_cap = commit_limit = write_limit = 0;
   memset(&st, 0, sizeof(st));
}

static void surround_history_commit_case(bool floating, unsigned layout)
{
   static audio_driver_state_t st;
   audio_driver_t driver = audio_null;
   audio_upmix_t reference;
   int16_t front[14], pcm[56], expected_i[56];
   float wide[56], expected_f[56];
   uint8_t *storage = floating ? (uint8_t*)wide : (uint8_t*)pcm;
   const void *expected = floating ? (const void*)expected_f : (const void*)expected_i;
   size_t fb, i;
   memset(&st, 0, sizeof(st));
   st.out_layout = layout;
   st.out_channels = audio_layout_channels(layout);
   fb = st.out_channels * (floating ? sizeof(float) : sizeof(int16_t));
   st.upmix_frames = 7;
   st.upmix_buf = wide;
   st.upmix_i16 = pcm;
   if (!audio_upmix_init(&st.upmix, layout, 48000)) abort();
   reference = st.upmix;
   for (i = 0; i < 14; i++)
      front[i] = (int16_t)(1000 + 937 * i);
   if (floating)
   {
      AUDIO_FLAGS_SET(&st, AUDIO_FLAG_USE_FLOAT);
      audio_upmix_process_s16_to_float(&reference, expected_f, front, 7);
   }
   else
      audio_upmix_process_s16(&reference, expected_i, front, 7);
   driver.write_begin = test_begin;
   driver.write_end = short_second_end;
   driver.lend_complete = driver.lend_tail_readable = false;
   keep_rejected_bytes = false;
   captured_bytes = write_limit = 0;
   span_cap = 2 * fb;
   memset(storage, 0xa5, 7 * fb);
   if (audio_driver_write_frames(&st, &driver, front, 7, false, false) != (ssize_t)(7 * fb) ||
       captured_bytes != 7 * fb || memcmp(captured, expected, 7 * fb) ||
       st.upmix.lfe_state != reference.lfe_state ||
       st.upmix.lfe_state_q30 != reference.lfe_state_q30)
   {
      puts("FAIL: short surround commit changed output or bass history");
      failures++;
   }
   for (i = 0; i < 2 * fb; i++)
      if (storage[i] != 0xa5)
      {
         puts("FAIL: backed up a complete surround lend");
         failures++;
         break;
      }
   span_cap = commit_limit = 0;
}

static void muted_narrow_commit_case(void)
{
   const float input[8] = { 1, -1, 0.5f, -0.5f, 0.4f, -0.5f, -0.6f, 1.0f };
   audio_resume_mix_t block = { input, 2, NULL, 0 };
   int16_t expected[8] = {0}, scratch[8];
   audio_driver_t driver = audio_null;
   size_t pass;
   driver.write_begin = test_begin;
   driver.write_end = test_end;
   driver.lend_complete = false;
   driver.lend_tail_readable = false;
   /* The first two stereo frames stay silent. */
   convert_float_to_s16(expected + 4, input + 4, 4);
   for (pass = 0; pass < 4; pass++)
   {
      ssize_t n;
      captured_bytes = write_calls = 0;
      memset(captured, 0x55, sizeof(expected));
      memset(scratch, 0x55, sizeof(scratch));
      /* One frame per span, a span straddling the mute, then short
       * commits inside a silent sample and an audible sample. */
      span_cap = pass == 0 ? 4 : 12;
      commit_limit = pass < 2 ? 0 : pass == 2 ? 3 : 9;
      n = audio_driver_stage_write(&audio_driver_st, &driver, audio_stage_narrow_resume,
            &block, 4, 4, (uint8_t*)scratch, false);
      if (n != sizeof(expected) || captured_bytes != sizeof(expected)
            || memcmp(captured, expected, sizeof(expected)) || write_calls != (pass >= 2))
      {
         printf("FAIL: muted narrowing, pass %u\n", (unsigned)pass);
         failures++;
      }
   }
   span_cap = commit_limit = 0;
}

static void narrow_commit_case(void)
{
   const float input[8] = { -1.0f, 0.1f, 0.2f, -0.3f, 0.4f, 0.5f, 0.6f, 1.0f };
   int16_t expected[8], scratch[8] = {0}, untouched[8] = {0};
   audio_driver_t driver = audio_null;
   size_t pass;
   driver.write_begin = test_begin;
   driver.write_end = test_end;
   driver.lend_complete = false;
   convert_float_to_s16(expected, input, 8);
   for (pass = 0; pass < 3; pass++)
   {
      ssize_t n;
      captured_bytes = write_calls = 0;
      memset(scratch, 0, sizeof(scratch));
      commit_limit = pass ? 3 + pass : 0;
      n = audio_driver_stage_write(&audio_driver_st, &driver, audio_stage_narrow,
            input, 4, 4, (uint8_t*)scratch, false);
      if (n != sizeof(expected) || captured_bytes != sizeof(expected)
            || memcmp(captured, expected, sizeof(expected)) || write_calls != (pass != 0)
            || memcmp(scratch, untouched, pass ? commit_limit & ~(size_t)1 : sizeof(scratch)))
      {
         puts("FAIL: narrowing across full and partial commits");
         failures++;
      }
   }
   commit_limit = 0;
}

static void run_stream(bool dev_float, bool with_lend, unsigned in_rate,
      size_t cap, uint8_t *out, size_t *out_bytes)
{
   audio_driver_state_t *st = &audio_driver_st;
   settings_t *settings     = config_get_ptr();
   unsigned passes = 0;
   bool retried_input = false;
   bool check_scratch = check_deferred_gain;

   device_float = dev_float;
   span_cap     = cap;
   audio_null.write_begin = with_lend ? test_begin : NULL;
   audio_null.write_end   = with_lend ? test_end   : NULL;

   memset(settings, 0, sizeof(*settings));
   settings->bools.audio_enable             = true;
   settings->bools.audio_fastpath_s16       = native_s16;
   settings->bools.audio_sync               = true;
   settings->bools.audio_threaded_pipeline  = threaded;
   settings->uints.audio_output_sample_rate = 48000;
   settings->uints.audio_latency            = 64;
   settings->floats.slowmotion_ratio        = 1.0f;
   strcpy(settings->arrays.audio_resampler, "sinc");
   settings->uints.audio_resampler_quality  = RESAMPLER_QUALITY_NORMAL;
   settings->bools.audio_headphone_virtual_surround = virtual_surround;

   st->input       = in_rate;
   st->volume_gain = game_gain;
   audio_driver_set_core_float(core_float);
   video_state_get_ptr()->av_info.timing.fps         = 60.0;
   video_state_get_ptr()->av_info.timing.sample_rate = in_rate;
   if (!audio_driver_init_internal(settings, false))
      abort();
   audio_driver_publish_runloop();
   if (native_s16 && !audio_driver_mixer_use_s16(false))
      abort();
   st->pipe_priming = false;
   st->pause_mute_frames = pause_prefix;
   if (core_float && (pause_prefix == 17 || resume_prefix))
   {
      st->fade_in_frames = resume_prefix;
      st->pause_hist_pos = AUDIO_PAUSE_HIST_FRAMES - 9;
      if (pause_prefix)
         st->output_samples_buf[0] = 1234.0f;
      if (MAX(pause_prefix, resume_prefix) < FRAMES)
         st->output_samples_buf[2 * MAX(pause_prefix, resume_prefix)] = 1234.0f;
   }
   /* the stage under test is the one running */
   if (     st->out_channels != audio_layout_channels(dev_layout)
         || st->virtualize != virtual_surround)
   {
      printf("FAIL: the device opened %u channels, virtual surround %s\n",
            st->out_channels, st->virtualize ? "on" : "off");
      failures++;
   }

   if (check_owned_float_bypass)
   {
      st->fade_in_frames = AUDIO_PAUSE_TAIL_FRAMES;
      st->output_samples_buf[0] = 1234.0f;
   }
#ifdef AUDIO_DRIVER_HAVE_SCALE_CLAMP
   if (core_float && check_scratch)
      check_scratch = with_lend && audio_driver_scale_clamp;
#else
   if (core_float)
      check_scratch = false;
#endif
   if (check_scratch)
      st->input_data[0] = 1234.0f;
   if (with_lend && audio_null.lend_tail_readable && !cap)
      st->output_samples_buf[0] = 1234.0f;
   captured_bytes = 0;
   begin_calls = end_calls = write_calls = 0;
   memset(captured, 0, sizeof(captured));
   if (core_surround)
      audio_driver_sample_batch_multi_int16(source_51, FRAMES, 6,
            AUDIO_LAYOUT_5POINT1);
   else if (core_float)
      audio_driver_sample_batch_float_slot[0](source_f, FRAMES);
   else
      audio_driver_sample_batch(source_i, FRAMES);
   if (threaded != st->pipe_threaded)
   {
      printf("FAIL: the pipeline is %s, %s asked for\n",
            st->pipe_threaded ? "threaded" : "inline",
            threaded ? "threaded" : "inline");
      failures++;
   }
   /* Inline, the batch above was flushed as it came */
   while (st->pipe_threaded && (retro_spsc_read_avail(&st->pipe_ring) || st->pipe_pending_bytes))
   {
      if (++passes > FRAMES)
         abort();
      if (write_limit && st->pipe_pending_bytes)
      {
         uintptr_t offset = (uintptr_t)st->pipe_pending - (uintptr_t)st->input_data;
         if (offset < sizeof(source_f) && st->pipe_pending_bytes <= sizeof(source_f) - offset)
            retried_input = true;
      }
      audio_driver_pipeline_consume(st);
   }
   if (write_limit && !retried_input)
   {
      puts("FAIL: short write did not retain the owned float input");
      failures++;
   }
   if (check_scratch && st->input_data[0] != 1234.0f)
   {
      puts("FAIL: gain used intermediate float input at unity rate");
      failures++;
   }
   if (check_owned_float_bypass && (st->fade_in_frames
            || st->output_samples_buf[0] != 1234.0f))
   {
      puts("FAIL: gain and resume fade should finish in owned float input");
      failures++;
   }
   if (with_lend && audio_null.lend_tail_readable && !cap &&
         st->output_samples_buf[0] != 1234.0f)
   {
      puts("FAIL: staged the accepted float prefix");
      failures++;
   }
   if (lending)
   {
      printf("FAIL: a lend was left outstanding\n");
      failures++;
      lending = false;
   }
   if (core_float && (pause_prefix == 17 || resume_prefix))
   {
      size_t k;
      for (k = 0; k < FRAMES * 2; k++)
      {
         size_t pos = (2 * (AUDIO_PAUSE_HIST_FRAMES - 9) + k)
               % (2 * AUDIO_PAUSE_HIST_FRAMES);
         int16_t pcm;
         float expected = k < 2 * pause_prefix ? 0.0f : source_f[k];
         if (k / 2 < resume_prefix)
         {
            unsigned done = AUDIO_PAUSE_TAIL_FRAMES - resume_prefix + k / 2 + 1;
            expected *= 0.5f * (1.0f - cosf((float)M_PI * (float)done
                  / (float)AUDIO_PAUSE_TAIL_FRAMES));
         }
         memcpy(&pcm, captured + k * sizeof(pcm), sizeof(pcm));
         if (st->pause_hist[pos] != expected ||
             pcm != audio_float_to_s16_sat(expected))
            break;
      }
      if (captured_bytes != sizeof(source_i) || k != 2 * FRAMES ||
          st->pause_hist_fill != FRAMES ||
          (pause_prefix && st->output_samples_buf[0] != 1234.0f) ||
          (MAX(pause_prefix, resume_prefix) < FRAMES &&
           st->output_samples_buf[2 * MAX(pause_prefix, resume_prefix)] != 1234.0f) ||
          st->fade_in_frames ||
          st->pause_mute_frames != (pause_prefix > FRAMES ? pause_prefix - FRAMES : 0) ||
          st->last_out[0] != (pause_prefix >= FRAMES ? 0.0f : source_f[FRAMES * 2 - 2]))
      {
         puts("FAIL: float resume bypass scratch, history or PCM mismatch");
         failures++;
      }
   }
   if (begin_calls != end_calls)
   {
      printf("FAIL: %u begins against %u ends\n", begin_calls, end_calls);
      failures++;
   }
   memcpy(out, captured, captured_bytes);
   *out_bytes = captured_bytes;
   audio_driver_deinit();
}

static uint8_t ref[sizeof(captured)], got[sizeof(captured)];

static void compare_case(const char *what, bool dev_float, unsigned in_rate,
      size_t cap, bool expect_writes)
{
   size_t ref_bytes = 0, got_bytes = 0;
   run_stream(dev_float, false, in_rate, 0,  ref, &ref_bytes);
   run_stream(dev_float, true,  in_rate, cap, got, &got_bytes);
   if (     got_bytes != ref_bytes
         || memcmp(got, ref, ref_bytes)
         || (expect_writes ? 0 : write_calls))
   {
      printf("FAIL %s: bytes %u vs %u, %s, write() %u times\n",
            what, (unsigned)got_bytes, (unsigned)ref_bytes,
            memcmp(got, ref, ref_bytes) ? "streams differ" : "streams equal",
            write_calls);
      failures++;
   }
   else
      printf("%s: the lent stream is the written stream, write() %u times\n",
            what, write_calls);
}

/* Where available, fit() is exact: for a stream at any state, after any
 * run, the input it names produces no more than the frames asked for,
 * and one input frame more produces more - so a span is filled to
 * within one frame's output, and the copy left at a wrap is that or
 * nothing. Sinc at every quality, with and without HQ oversampling;
 * nearest and cc made at one ratio and run at others, which takes cc
 * from its downsampler to its upsampler mid-stream. Ratios above and
 * below one, caps from one frame up. */
static unsigned fit_bad, fit_checked, bound_checked;

static void fit_backend(const char *ident, unsigned q, bool hq,
      double made_at, const double *ratios, unsigned n_ratios)
{
   static float in[4096 * 2], out[8192 * 2];
   static const unsigned caps[] = { 1, 2, 7, 25, 100, 999, 1200 };
   unsigned r, k, c, warm;
   /* On builds where the float clock can round differently, nearest
    * declines the prediction and CC omits it. Exercise the driver's
    * conservative bound instead of requiring a maximal prefix. */
   bool bounded = false;
#if defined(__FAST_MATH__) || (defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD != 0)
   bounded = !strcmp(ident, "nearest") || !strcmp(ident, "cc");
#elif defined(_MIPS_ARCH_ALLEGREX)
   bounded = !strcmp(ident, "cc");
#endif
   for (k = 0; k < 4096 * 2; k++)
      in[k] = (float)((int)(k % 777) - 388) / 400.0f;
   for (r = 0; r < n_ratios; r++)
   {
      void *re = NULL;
      const retro_resampler_t *backend = NULL;
      struct resampler_data d;
      if (!retro_resampler_realloc_hq(&re, &backend, ident,
               (enum resampler_quality)q, made_at ? made_at : ratios[r], hq))
         continue;
      if (strcmp(backend->short_ident, ident))
      {
         printf("FAIL: asked for the %s resampler, got %s\n", ident,
               backend->short_ident);
         failures++;
         backend->free(re);
         return;
      }
      if (!backend->fit && !(bounded && !strcmp(ident, "cc")))
      {
         printf("FAIL: the %s resampler has no fit()\n", ident);
         failures++;
         backend->free(re);
         return;
      }
      memset(&d, 0, sizeof(d));
      d.ratio = ratios[r];
      for (c = 0; c < sizeof(caps) / sizeof(caps[0]); c++)
         for (warm = 0; warm < 4; warm++)
         {
            size_t fits, a, b;
            /* a run of odd length first: the state is wherever it lands;
             * none before the first fit, on the stream as made */
            d.data_in = in; d.data_out = out;
            d.input_frames = c || warm ? 131 + warm * 37 + c : 0;
            if (d.input_frames)
               backend->process(re, &d);
            fits = backend->fit ? backend->fit(re, d.ratio, caps[c], 800) : 0;
            if (bounded)
            {
               if (fits)
               {
                  printf("FAIL: unexpected %s fit prediction\n", ident);
                  failures++;
                  backend->free(re);
                  return;
               }
               fits = audio_driver_input_bound(d.ratio, caps[c]);
               if (fits > 800)
                  fits = 800;
               bound_checked++;
            }
            d.input_frames = fits;
            d.output_frames = 0;
            if (fits)
               backend->process(re, &d);
            a = d.output_frames;
            d.input_frames = 1;
            backend->process(re, &d);
            b = a + d.output_frames;
            fit_checked++;
            if (a > caps[c] || (!bounded && fits < 800 && b <= caps[c]))
            {
               if (fit_bad++ < 5)
                  printf("FAIL fit: %s quality %u ratio %.4f cap %u: fit %u made %u, one more %u\n",
                        ident, q, ratios[r], caps[c], (unsigned)fits,
                        (unsigned)a, (unsigned)b);
            }
         }
      backend->free(re);
   }
}

static void fit_case(void)
{
   static const double ratios[] = { 1.5, 48000.0 / 44100.0, 0.98, 2.0 / 3.0, 1.0 / 1.1 };
   static const double wide[]   = { 1.5, 48000.0 / 44100.0, 0.98, 2.0 / 3.0,
      1.0 / 1.1, 0.5, 0.3, 3.7 };
   unsigned q, hq, m;
   static const double made_at[] = { 0.5, 1.0 };
   for (hq = 0; hq < 2; hq++)
      for (q = RESAMPLER_QUALITY_LOWEST; q <= RESAMPLER_QUALITY_HIGHEST; q++)
         fit_backend("sinc", q, hq != 0, 0.0, ratios,
               sizeof(ratios) / sizeof(ratios[0]));
   for (m = 0; m < 2; m++)
   {
      fit_backend("nearest", RESAMPLER_QUALITY_NORMAL, false, made_at[m],
            wide, sizeof(wide) / sizeof(wide[0]));
      fit_backend("cc", RESAMPLER_QUALITY_NORMAL, false, made_at[m],
            wide, sizeof(wide) / sizeof(wide[0]));
   }
   if (fit_bad)
   {
      printf("FAIL: %u of %u span checks failed\n", fit_bad, fit_checked);
      failures++;
   }
   else
      printf("resampler fit: %u exact fits, %u conservative bounds\n",
            fit_checked - bound_checked, bound_checked);
}

#ifdef HAVE_PYROWAVE
#include "pyrowave_output_test.h"
#endif

#if (defined(AUDIO_MIX_HAVE_AVX2_TARGET) && defined(__SSE2__)) || defined(AUDIO_HAVE_NEON) || defined(HAVE_NEON)
static void check_widen_clamp(unsigned (*kernel)(float*, const int16_t*, unsigned, float))
{
   int16_t pcm[257];
   float ref[256], out[258];
   unsigned base, i;
   for (base = 0; base < 65536; base += 256)
   {
      for (i = 0; i < 256; i++)
         pcm[i + 1] = (int16_t)((int)(base + i) - 32768);
      convert_s16_to_float(ref, pcm + 1, 256, 1.75f);
      audio_driver_copy_clamp(ref, ref, 256);
      if (kernel(out + 1, pcm + 1, 256, 1.75f) != 256
            || memcmp(ref, out + 1, sizeof(ref)))
      {
         printf("FAIL: amplified S16 conversion at block %u\n", base);
         failures++;
         break;
      }
   }
   /* End the input at the allocation boundary so ASan detects overreads. */
   for (i = 0; i <= 128; i += 2)
   {
      static const float gains[] = { 1.75f, 4.01f, -8.5f, 32768.0f, FLT_MAX };
      unsigned j, g;
      const int16_t *src = pcm + 257 - i;
      for (j = 0; j < i; j++)
         pcm[257 - i + j] = (int16_t)(j * 13001u + i * 3079u);
      for (g = 0; g < sizeof(gains) / sizeof(gains[0]); g++)
      {
         convert_s16_to_float(ref, src, i, gains[g]);
         audio_driver_copy_clamp(ref, ref, i);
         out[0] = out[i + 1] = 9.0f;
         if (kernel(out + 1, src, i, gains[g]) != i
               || out[0] != 9.0f || out[i + 1] != 9.0f
               || memcmp(ref, out + 1, i * sizeof(float)))
         {
            printf("FAIL: amplified stereo span of %u samples\n", i);
            failures++;
            break;
         }
      }
   }
}
#endif

#if defined(AUDIO_MIX_HAVE_AVX2_TARGET) && defined(__SSE2__)
static void check_unity_clamp(unsigned (*kernel)(float*, const float*, unsigned))
{
   static const uint32_t bits[] = {
      0x7fc00001u, 0x7f800000u, 0xff800000u, 0x80000000u,
      0x3e800000u, 0xc0000000u, 0x40000000u, 0xffc00001u
   };
   float input[130], ref[130], out[130];
   unsigned i, n, in_place;
   for (i = 0; i < 130; i++)
      memcpy(input + i, bits + i % 8, sizeof(float));
   audio_driver_copy_clamp(ref, input, 130);
   for (in_place = 0; in_place < 2; in_place++)
      for (n = 0; n <= 128; n++)
      {
         const float *src = in_place ? out : input;
         memcpy(out, input, sizeof(out));
         out[0] = out[n + 1] = 9.0f;
         if (kernel(out + 1, src + 1, n) != n || out[0] != 9.0f
               || out[n + 1] != 9.0f || memcmp(out + 1, ref + 1, n * sizeof(float)))
         {
            printf("FAIL: unity clamp at %u samples (in place %u)\n", n, in_place);
            failures++;
            return;
         }
      }
}

#endif

#ifdef AUDIO_DRIVER_HAVE_SCALE_CLAMP
static void check_scale_clamp(unsigned (*kernel)(float*, const float*, unsigned, float))
{
   static const uint32_t special[] = { 0x7fc00001u, 0x7f800000u, 0xff800000u };
   float input[130], ref[130], out[130];
   unsigned i, n;
   for (i = 0; i < 130; i++)
      input[i] = ((int)i - 65) / 40.0f;
   memcpy(input + 1, special, sizeof(special));
   for (i = 0; i < 130; i++)
      ref[i] = input[i] * 1.5f;
   audio_driver_copy_clamp(ref, ref, 130);
   for (n = 0; n <= 128; n++)
   {
      unsigned done;
      memset(out, 0, sizeof(out));
      done = kernel(out + 1, input + 1, n, 1.5f);
      if (done > n || done < (n & ~1u) || out[done + 1] != 0.0f
            || memcmp(out + 1, ref + 1, done * sizeof(float)))
      {
         printf("FAIL: float gain kernel at %u samples\n", n);
         failures++;
         break;
      }
   }
}
#endif

int main(void)
{
   size_t i;
#if defined(AUDIO_HAVE_NEON) || defined(HAVE_NEON)
   convert_s16_to_float_init_simd();
   if (cpu_features_get() & RETRO_SIMD_NEON)
   {
      check_widen_clamp(audio_driver_widen_clamp_neon);
      check_scale_clamp(audio_driver_scale_clamp_neon);
   }
#endif
#if defined(AUDIO_MIX_HAVE_AVX2_TARGET) && defined(__SSE2__)
   convert_s16_to_float_init_simd();
   check_widen_clamp(audio_driver_widen_clamp_sse2);
   if (cpu_features_get() & RETRO_SIMD_AVX2)
      check_widen_clamp(audio_driver_widen_clamp_avx2);
#ifdef AUDIO_MIX_HAVE_AVX512_GAIN
   if (cpu_features_get() & RETRO_SIMD_AVX512)
      check_widen_clamp(audio_driver_widen_clamp_avx512f);
#endif
   if (cpu_features_get() & RETRO_SIMD_AVX)
      check_widen_clamp(audio_driver_widen_clamp_avx);
   if (cpu_features_get() & RETRO_SIMD_AVX2)
      check_unity_clamp(audio_driver_clamp_avx2);
#ifdef AUDIO_MIX_HAVE_AVX512_GAIN
   if (cpu_features_get() & RETRO_SIMD_AVX512)
      check_unity_clamp(audio_driver_clamp_avx512);
#endif
   check_scale_clamp(audio_driver_scale_clamp_sse2);
#ifndef AUDIO_DRIVER_HAVE_AVX_SCALE_CLAMP
   if (cpu_features_get() & RETRO_SIMD_AVX2)
      check_scale_clamp(audio_driver_scale_clamp_avx2);
#endif
#ifdef AUDIO_MIX_HAVE_AVX512_GAIN
   if (cpu_features_get() & RETRO_SIMD_AVX512)
      check_scale_clamp(audio_driver_scale_clamp_avx512);
#endif
#ifdef AUDIO_DRIVER_HAVE_AVX_SCALE_CLAMP
   if (cpu_features_get() & RETRO_SIMD_AVX)
      check_scale_clamp(audio_driver_scale_clamp_avx);
#endif
#endif
   audio_null.init          = test_init;
   audio_null.write         = test_write;
   audio_null.free          = test_free;
   audio_null.start         = test_start;
   audio_null.use_float     = test_float;
   audio_null.write_avail   = test_avail;
   audio_null.buffer_size   = test_avail;
   audio_null.wait_writable = test_wait;
   audio_null.layout        = test_layout;
   for (i = 0; i < FRAMES * 2; i++)
   {
      source_i[i] = (int16_t)((int)(i % 1000) - 500);
      source_f[i] = source_i[i] / 400.0f;
   }
   for (i = 0; i < FRAMES * 6; i++)
      source_51[i] = (int16_t)((int)((i * (7 + i % 6)) % 2000) - 1000);
#ifdef HAVE_PYROWAVE
   pyrowave_output_cases();
#endif

   fit_case();
   narrow_commit_case();
   muted_narrow_commit_case();
   surround_history_commit_case(false, AUDIO_LAYOUT_5POINT1);
   surround_history_commit_case(true, AUDIO_LAYOUT_5POINT1);
   surround_history_commit_case(false, AUDIO_LAYOUT_7POINT1);
   surround_history_commit_case(true, AUDIO_LAYOUT_7POINT1);
   borrowed_quad_commit_case(false, false);
   borrowed_quad_commit_case(true, false);
   borrowed_quad_commit_case(false, true);
   borrowed_quad_commit_case(true, true);
   bounded_render_case(false);
   bounded_render_case(true);
   resume_silence_case();
#ifdef __SSE2__
   pause_history_case();
   pause_search_case();
#endif
#ifdef AUDIO_PAUSE_CACHE_COSINE
   pause_cosine_case();
#endif
   muted_history_case();
#ifdef AUDIO_RESUME_SSE2
   resume_simd_case();
#endif
   resume_pcm_case();
   pause_tail_case(true);
   pause_tail_case(false);

   /* Real resampling into the lent span, float and int16 devices. */
   compare_case("float device, 32k -> 48k", true,  32000, 0, false);
   compare_case("s16 device, 32k -> 48k",   false, 32000, 0, false);
   /* Rate-matched: the identity write abandons the lend and goes raw. */
   compare_case("s16 device, unity",        false, 48000, 0, true);
   /* A driver that cuts every span short: the staged write covers it. */
   compare_case("short spans",              true,  32000, 64, true);

   /* The same, inline: the flush on the core's thread borrows the
    * driver's buffer too, after waiting for the room write() would
    * have waited for. */
   threaded = false;
   core_float = true;
   game_gain = 0.5f;
   check_owned_float_bypass = true;
   compare_case("owned float gain and fade to s16, short lend",
         false, 48000, 508, true);
   audio_null.lend_complete = false;
   compare_case("owned float gain and fade to float, staged write",
         true, 48000, 508, true);
   threaded = true;
   {
      size_t ref_bytes, got_bytes;
      run_stream(true, false, 48000, 0, ref, &ref_bytes);
      write_limit = 113;
      commit_limit = 37;
      run_stream(true, true, 48000, 508, got, &got_bytes);
      if (ref_bytes != sizeof(source_f) || got_bytes != ref_bytes
            || memcmp(ref, got, ref_bytes) || write_calls < 2)
      {
         puts("FAIL: threaded float retries changed the gain-scaled stream");
         failures++;
      }
      write_limit = commit_limit = 0;
   }
   threaded = false;
   check_owned_float_bypass = false;
   audio_null.lend_complete = true;
   game_gain = 1.5f;
   {
      uint32_t special[] = { 0x7fc00001u, 0x7f800000u, 0xff800000u };
      float saved[3], result[3];
      memcpy(saved, source_f, sizeof(saved));
      memcpy(source_f, special, sizeof(special));
      check_deferred_gain = true;
      compare_case("float gain across short lends", true, 48000, 508, true);
      check_deferred_gain = false;
      memcpy(result, got, sizeof(result));
      if (result[0] != 0.0f || result[1] != 1.0f || result[2] != -1.0f)
         failures++;
      audio_null.lend_complete = false;
      compare_case("staged float gain and clipping", true, 48000, 508, true);
      if (captured_bytes != sizeof(source_f) || memcmp(result, got, sizeof(result)))
         failures++;
      memcpy(source_f, saved, sizeof(saved));
      audio_null.lend_complete = true;
   }
   compare_case("float gain before resampling", true, 32000, 1012, true);
   game_gain = 0.5f;
   audio_null.lend_complete = false;
   core_float = false;
   check_deferred_gain = true;
   compare_case("S16 attenuation to float across short lends", true, 48000, 508, true);
   {
      float last;
      memcpy(&last, got + sizeof(source_f) - sizeof(last), sizeof(last));
      if (captured_bytes != sizeof(source_f)
            || last != source_i[FRAMES * 2 - 1] * (0.5f / 32768.0f))
         failures++;
   }
   check_deferred_gain = false;
   compare_case("S16 attenuation before resampling", true, 32000, 1012, true);
   native_s16 = true;
   audio_null.lend_complete = true;
   {
      static const unsigned rates[] = { 48000, 32000 };
      unsigned r;
      game_gain = 0.0f;
      for (r = 0; r < 2; r++)
      {
         size_t byte;
         compare_case(r ? "muted S16 after resampling" : "muted S16 bypass",
               false, rates[r], r ? 508 : 0, r != 0);
         for (byte = 0; byte < captured_bytes && !got[byte]; byte++) {}
         if (!captured_bytes || byte != captured_bytes
               || (!r && captured_bytes != sizeof(source_i)))
         {
            printf("FAIL: muted S16 at %u Hz, %u silent bytes of %u\n",
                  rates[r], (unsigned)byte, (unsigned)captured_bytes);
            failures++;
         }
      }
   }
   game_gain = 0.5f;
   {
      static const unsigned rates[] = { 48000, 32000 };
      static const unsigned prefixes[] = { 17, FRAMES * 2 };
      unsigned r, p;
      for (r = 0; r < 2; r++)
         for (p = 0; p < 2; p++)
         {
            size_t ref_bytes, got_bytes;
            pause_prefix = 0;
            run_stream(false, false, rates[r], 0, ref, &ref_bytes);
            pause_prefix = prefixes[p];
            memset(ref, 0, MIN(ref_bytes, pause_prefix * 2 * sizeof(int16_t)));
            run_stream(false, true, rates[r], p ? 508 : 0, got, &got_bytes);
            if (!ref_bytes || got_bytes != ref_bytes || memcmp(ref, got, ref_bytes))
            {
               printf("FAIL: native gain with %u muted frames at %u Hz\n",
                     pause_prefix, rates[r]);
               failures++;
            }
         }
      pause_prefix = 0;
   }
   compare_case("native s16, unity rate with gain", false, 48000, 0, false);
   if (!end_calls || captured_bytes != sizeof(source_i)
         || !memcmp(got, source_i, captured_bytes))
      failures++;
   compare_case("native s16, unity rate with gain and short lend", false, 48000, 508, true);
   if (!end_calls || !write_calls)
      failures++;
   {
      size_t last = sizeof(source_i) / sizeof(source_i[0]) - 2;
      int16_t left = source_i[last], right = source_i[last + 1];
      float pair[2];
      source_i[last] = INT16_MAX;
      source_i[last + 1] = INT16_MIN;
      game_gain = 2.0f;
      compare_case("native s16 amplified to float", true, 48000, 0, false);
      memcpy(pair, got + last * sizeof(float), sizeof(pair));
      if (captured_bytes != sizeof(source_i) * 2
            || pair[0] != 1.0f || pair[1] != -1.0f)
      {
         printf("FAIL: amplified S16 output reached %g, %g\n", pair[0], pair[1]);
         failures++;
      }
      game_gain = 8.5f;
      compare_case("high gain S16 across short float lends", true, 48000, 508, true);
      memcpy(pair, got + last * sizeof(float), sizeof(pair));
      if (captured_bytes != sizeof(source_f)
            || pair[0] != 1.0f || pair[1] != -1.0f)
         failures++;
      game_gain = 2.0f;
      native_s16 = false;
      check_deferred_gain = true;
      compare_case("S16 boost to float across short lends", true, 48000, 508, true);
      memcpy(pair, got + last * sizeof(float), sizeof(pair));
      if (captured_bytes != sizeof(source_f)
            || pair[0] != 1.0f || pair[1] != -1.0f)
         failures++;
      check_deferred_gain = false;
      native_s16 = true;
      source_i[last] = left;
      source_i[last + 1] = right;
   }
   game_gain = 1.0f;
   compare_case("native s16 to float, full lend", true, 32000, 0, false);
   if (!end_calls || !captured_bytes)
      failures++;
   compare_case("native s16 to float, short lend", true, 32000, 1012, true);
   if (!end_calls || !write_calls)
      failures++;
   compare_case("native s16 to float, unity", true, 48000, 0, false);
   compare_case("native s16, full lend", false, 32000, 0, false);
   if (!end_calls || !captured_bytes)
      failures++;
   compare_case("native s16, short lend", false, 32000, 1012, true);
   if (!end_calls || !write_calls)
      failures++;
   audio_null.lend_complete = false;
   compare_case("native s16, partial commits possible", false, 32000, 0, true);
   if (begin_calls || !write_calls)
      failures++;
   native_s16 = false;
   compare_case("inline, float device, 32k -> 48k", true,  32000, 0, false);
   compare_case("inline, s16 device, 32k -> 48k",   false, 32000, 0, false);
   compare_case("inline, s16 device, unity",        false, 48000, 0, true);
   core_float = true;
   pause_prefix = 17;
   commit_limit = 3;
   compare_case("borrowed float after mute, split silent sample", false, 48000, 508, true);
   resume_prefix = 93;
   commit_limit = 4 * resume_prefix - 1;
   compare_case("mute and fade, split last faded sample", false, 48000, 508, true);
   pause_prefix = 0;
   commit_limit = 4 * resume_prefix + 1;
   compare_case("fade, split first borrowed sample", false, 48000, 508, true);
   commit_limit = 0;
   compare_case("fade across multiple lends", false, 48000, 64, false);
   pause_prefix = FRAMES + 11;
   compare_case("full mute consumes fade without float staging", false, 48000, 64, false);
   pause_prefix = resume_prefix = 0;
   compare_case("inline, float input to short s16 spans", false, 48000, 508, false);
   if (captured_bytes != sizeof(source_i) || end_calls < 2)
   {
      puts("FAIL: expected the complete float input across multiple s16 spans");
      failures++;
   }
   compare_case("inline, resampled float input to short s16 spans",
         false, 32000, 1012, false);
   if (captured_bytes <= sizeof(source_i) || end_calls < 2)
   {
      puts("FAIL: expected upsampled output across multiple s16 spans");
      failures++;
   }
   core_float = false;
   compare_case("inline, short spans",              true,  32000, 64, true);

   core_float = true;
   commit_limit = 37; /* Cut inside a stereo frame and an int16 sample. */
   for (i = 0; i < 2; i++)
   {
      threaded = i != 0;
      compare_case(threaded ? "threaded stereo s16 short commit"
                            : "inline stereo s16 short commit",
            false, 32000, 508, true);
      if (!write_calls || !end_calls)
         failures++;
      compare_case(threaded ? "threaded stereo float short commit"
                            : "inline stereo float short commit",
            true, 32000, 508, true);
      if (!write_calls || !end_calls)
         failures++;
      audio_null.lend_tail_readable = keep_rejected_bytes = true;
      compare_case("float direct lend with rejected suffix", true, 32000, 0, true);
      if (!write_calls || !end_calls)
         failures++;
      compare_case("float short spans with rejected suffix", true, 32000, 508, true);
      if (!write_calls || !end_calls)
         failures++;
      commit_limit = 0;
      compare_case("float direct lend with readable tail", true, 32000, 0, false);
      compare_case("float readable tail across short spans", true, 32000, 508, false);
      audio_null.lend_tail_readable = keep_rejected_bytes = false;
      commit_limit = 37;
   }
   commit_limit = 0;
   core_float = false;

   /* A wider device: the upmix produces its frames in the driver's
    * buffer, and the core's stereo through the binaural render does on
    * headphones - threaded and inline, float and int16 devices. */
   for (i = 0; i < 2; i++)
   {
      char what[96];
      threaded = i == 0;
      dev_layout = AUDIO_LAYOUT_5POINT1;
      snprintf(what, sizeof(what), "%s5.1 device, float", threaded ? "" : "inline, ");
      compare_case(what, true,  32000, 0, false);
      snprintf(what, sizeof(what), "%s5.1 device, s16", threaded ? "" : "inline, ");
      compare_case(what, false, 32000, 0, false);
      snprintf(what, sizeof(what), "%s5.1 device, s16, unity", threaded ? "" : "inline, ");
      compare_case(what, false, 48000, 0, false);
      snprintf(what, sizeof(what), "%s5.1 device, short spans", threaded ? "" : "inline, ");
      compare_case(what, true,  32000, 64, true);
      core_float = true;
      commit_limit = 24;
      compare_case("5.1 float mix to s16, partially committed span",
            false, 32000, 480, true);
      if (!write_calls || !end_calls)
         failures++;
      commit_limit = 0;
      core_float = false;
      dev_layout = AUDIO_LAYOUT_STEREO;
      virtual_surround = true;
      snprintf(what, sizeof(what), "%sheadphone surround, float", threaded ? "" : "inline, ");
      compare_case(what, true,  32000, 0, false);
      snprintf(what, sizeof(what), "%sheadphone surround, s16", threaded ? "" : "inline, ");
      compare_case(what, false, 32000, 0, false);
      snprintf(what, sizeof(what), "%sheadphone surround, short spans", threaded ? "" : "inline, ");
      compare_case(what, false, 32000, 64, true);
      commit_limit = 16;
      compare_case("headphone surround, partially committed span", false, 32000, 512, true);
      if (!write_calls || !end_calls)
         failures++;
      commit_limit = 0;
      virtual_surround = false;
   }

   /* A device whose ring wraps inside the span: the stereo int16
    * device's narrowing, the upmix and the binaural render are made
    * span by span either side of the wrap, and a float stereo device's
    * resampler takes the input that fills the first span and carries on
    * in the next; write() is not called - and a ring that cuts a frame
    * at its end sends that frame through write() with the stream
    * intact. The flush is 800 frames resampled to 1200; the ring wraps
    * 1000 frames in. */
   {
      size_t r;
      for (r = 0; r < 2; r++)
         for (i = 0; i < 2; i++)
         {
            char what[96];
            bool whole  = r == 0;
            threaded    = i == 0;
            ring_frames = 1000;
            ring_cut    = whole ? 0 : 2;
            snprintf(what, sizeof(what), "%swrapping ring%s, s16 device",
                  threaded ? "" : "inline, ", whole ? "" : " cutting a frame");
            compare_case(what, false, 32000, 0, !whole);
            snprintf(what, sizeof(what), "%swrapping ring%s, float device",
                  threaded ? "" : "inline, ", whole ? "" : " cutting a frame");
            compare_case(what, true,  32000, 0, !whole);
            dev_layout = AUDIO_LAYOUT_5POINT1;
            snprintf(what, sizeof(what), "%swrapping ring%s, 5.1 float",
                  threaded ? "" : "inline, ", whole ? "" : " cutting a frame");
            compare_case(what, true,  32000, 0, !whole);
            snprintf(what, sizeof(what), "%swrapping ring%s, 5.1 s16",
                  threaded ? "" : "inline, ", whole ? "" : " cutting a frame");
            compare_case(what, false, 32000, 0, !whole);
            dev_layout = AUDIO_LAYOUT_STEREO;
            virtual_surround = true;
            snprintf(what, sizeof(what), "%swrapping ring%s, headphones float",
                  threaded ? "" : "inline, ", whole ? "" : " cutting a frame");
            compare_case(what, true,  32000, 0, !whole);
            snprintf(what, sizeof(what), "%swrapping ring%s, headphones s16",
                  threaded ? "" : "inline, ", whole ? "" : " cutting a frame");
            compare_case(what, false, 32000, 0, !whole);
            virtual_surround = false;
         }
      /* The core's own surround channels, merged over the upmix span by
       * span: each span takes its own frames of them */
      core_surround = true;
      ring_cut      = 0;
      for (i = 0; i < 2; i++)
      {
         char what[96];
         threaded   = i == 0;
         dev_layout = AUDIO_LAYOUT_5POINT1;
         snprintf(what, sizeof(what), "%swrapping ring, a 5.1 core, 5.1 float",
               threaded ? "" : "inline, ");
         compare_case(what, true,  32000, 0, false);
         snprintf(what, sizeof(what), "%swrapping ring, a 5.1 core, 5.1 s16",
               threaded ? "" : "inline, ");
         compare_case(what, false, 32000, 0, false);
         dev_layout = AUDIO_LAYOUT_STEREO;
         virtual_surround = true;
         snprintf(what, sizeof(what), "%swrapping ring, a 5.1 core, headphones",
               threaded ? "" : "inline, ");
         compare_case(what, true,  32000, 0, false);
         virtual_surround = false;
      }
      core_surround = false;
      /* A float stereo device at unity, the bypass's copy split likewise;
       * and a ring wrapping twice inside the flush, three spans */
      audio_null.lend_complete = true;
      for (i = 0; i < 2; i++)
      {
         char what[96];
         threaded    = i == 0;
         ring_frames = 1000;
         snprintf(what, sizeof(what), "%swrapping ring, float device, unity",
               threaded ? "" : "inline, ");
         compare_case(what, true, 48000, 0, false);
         ring_frames = 200;
         snprintf(what, sizeof(what), "%sint16 to float at unity across short spans",
               threaded ? "" : "inline, ");
         compare_case(what, true, 48000, 0, false);
         if (end_calls < 4 || captured_bytes != sizeof(source_f))
            failures++;
         ring_frames = 500;
         snprintf(what, sizeof(what), "%sring wrapping twice, float device",
               threaded ? "" : "inline, ");
         compare_case(what, true, 32000, 0, false);
      }
      ring_frames = 0;
      ring_bytes  = 0;
   }

   if (failures)
   {
      printf("%u failure(s)\n", failures);
      return 1;
   }
   printf("lend write: the driver's buffer takes the output directly, and the bytes do not change\n");
   return 0;
}
