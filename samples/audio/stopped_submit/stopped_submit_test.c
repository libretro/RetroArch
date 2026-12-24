/* Core audio against a stopped driver, on the direct (unthreaded)
 * pipeline with audio sync on - the blocking configuration.
 *
 * A driver that audio_driver_stop() has stopped drains nothing, so a
 * blocking write to it never returns; a core that emits audio from
 * retro_serialize() or retro_unload_game() after the driver was
 * stopped would hang the frontend there. The gates on the core entry
 * points drop that audio instead, and let it through again after
 * audio_driver_start(). Held here on the shipping functions from
 * audio/audio_driver.c, for the int16 batch, the float batch and the
 * per-sample entry, with a device that records every write and the
 * driver's running state at the time.
 *
 * Also that the underrun count leaves out the silence a device plays
 * while content loads, until it next takes frames, across a carried
 * driver and a reopened one. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../audio/audio_driver.c"

#define FRAMES 800
static int16_t  source_i[FRAMES * 2];
static float    source_f[FRAMES * 2];
static size_t   device_bytes;
static size_t   device_underruns, first_audio_underruns;
static bool     device_refuses, device_restarts;
static unsigned write_calls, writes_while_stopped;
static bool     device_running;
static unsigned failures;
static size_t recorded_frames, record_sample_index;
static bool record_bad;

static bool test_record(void *data, const struct record_audio_data *audio)
{
   const int16_t *samples = (const int16_t*)audio->data;
   size_t i;
   if (data != &recorded_frames || !samples || !audio->frames)
      record_bad = true;
   else
      for (i = 0; i < audio->frames * 2; i++, record_sample_index++)
         if (samples[i] != source_i[record_sample_index % (FRAMES * 2)])
            record_bad = true;
   recorded_frames += audio->frames;
   return true;
}

static const record_driver_t test_recorder = {
   NULL, NULL, NULL, test_record, NULL, "test", NULL, NULL
};

static void *test_init(const char *device, unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   (void)device;
   device_bytes   = (size_t)latency * rate / 1000 * 2 * sizeof(int16_t);
   device_running = true;
   *new_rate      = rate;
   return &device_bytes;
}

static ssize_t test_write(void *data, const void *buf, size_t len)
{
   (void)data; (void)buf;
   write_calls++;
   if (!device_running)
      writes_while_stopped++;
   return device_refuses ? 0 : (ssize_t)len;
}

static bool test_stop(void *data)
{
   (void)data;
   device_running = false;
   return true;
}

static bool test_start(void *data, bool shutdown)
{
   (void)data; (void)shutdown;
   device_running = true;
   return true;
}

static bool test_alive(void *data) { (void)data; return device_running; }
static size_t test_avail(void *data) { (void)data; return device_bytes; }
static size_t test_wait(void *data, size_t len)
{ (void)data; (void)len; return device_bytes; }
static bool test_float(void *data) { (void)data; return false; }
static size_t test_underruns(void *data)
{
   size_t count = device_underruns;
   (void)data;
   /* The stream starting over while the count is being read */
   if (device_restarts)
   {
      device_underruns          += 9;
      audio_driver_st.underruns_base = device_underruns;
   }
   return count;
}
static void test_free(void *data) { (void)data; }
static void test_nonblock(void *data, bool state) { (void)data; (void)state; }

static void submit_all(void)
{
   unsigned i;
   record_sample_index = 0;
   audio_driver_sample_batch(source_i, FRAMES);
   record_sample_index = 0;
   audio_driver_sample_batch_float(source_f, FRAMES);
   record_sample_index = 0;
   for (i = 0; i < AUDIO_SAMPLE_ACCUM_INT16S; i += 2)
      audio_driver_sample(source_i[i % (FRAMES * 2)],
            source_i[(i + 1) % (FRAMES * 2)]);
}

static void expect(const char *what, bool ok)
{
   if (ok)
      printf("   ok   %s\n", what);
   else
   {
      printf("   FAIL %s\n", what);
      failures++;
   }
}

/* stubs_retroarch.c's state_manager_frame_is_reversed() */
extern bool stub_frame_reversed;

#define MIX_FRAMES 1470
static int16_t c1000[900 * 2];
static int16_t c32000[900 * 2];
static int16_t mix_out[MIX_FRAMES * 2];
static size_t  mix_frames;

static bool mix_record(void *data, const struct record_audio_data *audio)
{
   size_t n = audio->frames;
   (void)data;
   if (mix_frames + n > MIX_FRAMES)
      n = mix_frames < MIX_FRAMES ? MIX_FRAMES - mix_frames : 0;
   memcpy(mix_out + mix_frames * 2, audio->data, n * 2 * sizeof(int16_t));
   mix_frames += audio->frames;
   return true;
}

static const record_driver_t mix_recorder = {
   NULL, NULL, NULL, mix_record, NULL, "mix", NULL, NULL
};

static int16_t sat(int v)
{
   return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

/* A session of three: console 1 (slot 0) sends the source, console 2
 * 1000s, console 3 32000s; each adds at its own cursor and the frame
 * end submits console 1's frame count once. */
static void test_session_mix(void)
{
   audio_driver_state_t *st     = &audio_driver_st;
   recording_state_t *record_st = recording_state_get_ptr();
   const record_driver_t *was   = record_st->driver;
   unsigned before              = write_calls;
   unsigned k;
   bool ok;
   size_t i;

   printf("session mix:\n");
   for (i = 0; i < 900 * 2; i++)
   {
      c1000[i]  = 1000;
      c32000[i] = 32000;
   }
   record_st->driver = &mix_recorder;
   mix_frames        = 0;
   audio_driver_session_begin(3);

   /* iteration 1: 800, 800, 900 frames */
   audio_driver_sample_batch(source_i, 800);
   audio_driver_sample_batch_slot[CORE_INSTANCE_CONSOLE_SLOT(1)](c1000, 800);
   audio_driver_sample_batch_slot[CORE_INSTANCE_CONSOLE_SLOT(2)](c32000, 900);
   expect("session mix: nothing reaches the device before the frame end",
         write_calls == before);
   audio_driver_frame_end();
   expect("session mix: one flush of console 1's 800 frames",
         mix_frames == 800 && write_calls > before);
   ok = true;
   for (i = 0; i < 800 * 2; i++)
      if (mix_out[i] != sat(sat(source_i[i] + 1000) + 32000))
         ok = false;
   expect("session mix: saturated sums", ok);
   expect("session mix: console 3's surplus carried",
         st->session_cursor[2] == 100);

   /* iteration 2: 800, 700, 700 frames */
   mix_frames = 0;
   audio_driver_sample_batch(source_i, 800);
   audio_driver_sample_batch_slot[CORE_INSTANCE_CONSOLE_SLOT(1)](c1000, 700);
   audio_driver_sample_batch_slot[CORE_INSTANCE_CONSOLE_SLOT(2)](c32000, 700);
   audio_driver_frame_end();
   ok = mix_frames == 800;
   for (i = 0; i < 800 * 2; i++)
   {
      int16_t want = (i < 100 * 2)
         ? sat(sat(32000 + source_i[i]) + 1000)
         : (i < 700 * 2)
         ? sat(sat(source_i[i] + 1000) + 32000)
         : sat(source_i[i] + 32000);
      if (mix_out[i] != want)
         ok = false;
   }
   expect("session mix: surplus first, a short console silent",
            ok && st->session_cursor[1] == 0 && st->session_cursor[2] == 0);

   /* iteration 3, rewound: the mix plays backwards, every console's */
   mix_frames          = 0;
   stub_frame_reversed = true;
   audio_driver_sample_batch(source_i, 800);
   audio_driver_sample_batch_slot[CORE_INSTANCE_CONSOLE_SLOT(1)](c1000, 800);
   audio_driver_sample_batch_slot[CORE_INSTANCE_CONSOLE_SLOT(2)](c1000, 800);
   audio_driver_frame_end();
   stub_frame_reversed = false;
   ok = mix_frames == 800;
   for (i = 0; i < 800; i++)
      if (     mix_out[i * 2]     != source_i[(799 - i) * 2]     + 2000
            || mix_out[i * 2 + 1] != source_i[(799 - i) * 2 + 1] + 2000)
         ok = false;
   expect("session mix: a reversed frame reverses the whole mix", ok);

   audio_driver_sample_batch_float_slot[CORE_INSTANCE_CONSOLE_SLOT(1)](
         source_f, 800);
   ok = !(st->session_left_out & 2u) && st->session_cursor[1] == 800;
   for (i = 0; i < 800 * 2; i++)
      if (st->session_mix[i] != source_f[i])
         ok = false;
   expect("session mix: a float console is mixed as an int16 one", ok);

   /* Consume two short prefixes without shifting the 800 float frames. */
   for (k = 1; k <= 2; k++)
   {
      mix_frames = 0;
      audio_driver_sample_batch(source_i, 100);
      audio_driver_frame_end();
      expect("session mix: short flush borrows the remaining float frames",
            st->session_mix == st->session_mix_storage + k * 200 &&
            st->session_mix_used == 800 - k * 100 &&
            !memcmp(st->session_mix, source_f + k * 200,
               st->session_mix_used * 2 * sizeof(float)));
   }
   video_state_get_ptr()->av_info.timing.sample_rate = 48000;
   audio_driver_session_resize();
   video_state_get_ptr()->av_info.timing.sample_rate = 44100;
   audio_driver_session_resize();
   expect("session mix: resize preserves the queued span",
         st->session_mix_capacity == 1600 &&
         st->session_mix == st->session_mix_storage + 400 &&
         !memcmp(st->session_mix, source_f + 400, 1200 * sizeof(float)));
   audio_driver_session_leave_out(1);
   audio_driver_sample_batch_slot[CORE_INSTANCE_CONSOLE_SLOT(1)](c1000, 801);
   ok = st->session_mix == st->session_mix_storage &&
         st->session_mix_used == 1401 &&
         !memcmp(st->session_mix, source_f + 400, 1200 * sizeof(float));
   for (i = 1200; i < 2802; i++)
      if (st->session_mix[i] != 0.0f)
         ok = false;
   expect("session mix: compact before padding a muted console", ok);

   expect("session mix: two frames of console 1's timing",
         st->session_mix_frames == MIX_FRAMES);
   audio_driver_session_end();
   expect("session mix: the end frees the mix",
         !st->session_mix && !st->session_mix_frames && !st->session_consoles);

   /* console 1 sends float: heard, with console 2 once it sends */
   audio_driver_session_begin(2);
   ok = true;
   for (k = 0; k < 2; k++)
   {
      before     = write_calls;
      mix_frames = 0;
      audio_driver_sample_batch_float_slot[CORE_INSTANCE_MAIN_SLOT](
            source_f, 800);
      if (k)
         audio_driver_sample_batch_slot[CORE_INSTANCE_CONSOLE_SLOT(1)](
               c1000, 800);
      audio_driver_frame_end();
      if (mix_frames != 800 || write_calls == before)
         ok = false;
      for (i = 0; i < 800 * 2; i++)
         if (mix_out[i] != source_i[i] + (k ? 1000 : 0))
            ok = false;
   }
   expect("session mix: a float console 1 is heard, each iteration, with"
         " console 2 once it sends",
         ok && !(st->session_left_out & 1u));
   audio_driver_session_leave_out(0);
   mix_frames = 0;
   audio_driver_sample_batch_slot[CORE_INSTANCE_CONSOLE_SLOT(1)](c1000, 100);
   audio_driver_frame_end();
   expect("session mix: surplus waits for the main console", mix_frames == 0);
   audio_driver_sample_batch(source_i, 800);
   audio_driver_frame_end();
   ok = mix_frames == 800;
   for (i = 0; i < 800 * 2; i++)
      if (mix_out[i] != (i < 100 * 2 ? 1000 : 0))
         ok = false;
   expect("session mix: a silent console preserves overlap and clears fresh frames", ok);
   audio_driver_session_end();
   record_st->driver = was;
}

static void test_load_underruns(void)
{
   audio_driver_state_t *st = &audio_driver_st;

   printf("underruns while loading:\n");
   device_underruns += 2;
   expect("a starved core is counted",
         audio_driver_get_underruns() == device_underruns - first_audio_underruns);

   st->free_samples_count = 5;
   expect("the driver is carried to the next content",
         audio_driver_session_carry(44100.0));
   device_underruns += 40;
   expect("silence before the first audio is not counted",
         audio_driver_get_underruns() == 0);
   device_refuses = true;
   audio_driver_sample_batch(source_i, FRAMES);
   device_refuses = false;
   device_underruns += 4;
   expect("a write the device refuses does not start the count",
         audio_driver_get_underruns() == 0 && st->free_samples_count == 5);
   audio_driver_sample_batch(source_i, FRAMES);
   expect("the count starts at zero with the first frames it takes",
         audio_driver_get_underruns() == 0);
   expect("and so do the buffer statistics", st->free_samples_count == 0);
   device_underruns += 3;
   expect("it counts from there", audio_driver_get_underruns() == 3);
   device_restarts = true;
   expect("a count read across a restart is nothing counted yet",
         audio_driver_get_underruns() == 0);
   device_restarts = false;
   expect("and counts from the restart", audio_driver_get_underruns() == 0);
   device_underruns += 2;
   expect("as before", audio_driver_get_underruns() == 2);
}

/* The device's count runs on across the reopen, as a kept device's does. */
static void test_reopen_underruns(settings_t *settings)
{
   printf("underruns across a reopened driver:\n");
   audio_driver_deinit();
   device_underruns += 7;
   if (!audio_driver_init_internal(settings, false))
      abort();
   audio_driver_publish_runloop();
   expect("silence before the first audio is not counted",
         audio_driver_get_underruns() == 0);
   device_refuses = true;
   audio_driver_sample_batch(source_i, FRAMES);
   device_refuses = false;
   device_underruns += 4;
   expect("a write the device refuses does not start the count",
         audio_driver_get_underruns() == 0);
   audio_driver_sample_batch(source_i, FRAMES);
   expect("the count starts at zero with the first frames it takes",
         audio_driver_get_underruns() == 0);
   device_underruns += 2;
   expect("it counts from there", audio_driver_get_underruns() == 2);
}

int main(void)
{
   audio_driver_state_t *st = &audio_driver_st;
   settings_t *settings     = config_get_ptr();
   unsigned before;
   size_t i, before_recorded;
   size_t expected_frames = FRAMES * 2 + AUDIO_SAMPLE_ACCUM_INT16S / 2;
   recording_state_t *record_st = recording_state_get_ptr();

   audio_null.init              = test_init;
   audio_null.write             = test_write;
   audio_null.stop              = test_stop;
   audio_null.start             = test_start;
   audio_null.alive             = test_alive;
   audio_null.set_nonblock_state = test_nonblock;
   audio_null.free              = test_free;
   audio_null.use_float         = test_float;
   audio_null.write_avail       = test_avail;
   audio_null.buffer_size       = test_avail;
   audio_null.wait_writable     = test_wait;
   audio_null.underruns         = test_underruns;
   for (i = 0; i < FRAMES * 2; i++)
   {
      source_i[i] = (int16_t)((int)(i % 1000) - 500);
      source_f[i] = source_i[i] * (1.0f / 32768.0f);
   }

   memset(settings, 0, sizeof(*settings));
   settings->bools.audio_enable             = true;
   settings->bools.audio_sync               = true;
   settings->bools.audio_threaded_pipeline  = false;
   settings->uints.audio_output_sample_rate = 48000;
   settings->uints.audio_latency            = 64;
   settings->floats.slowmotion_ratio        = 1.0f;
   strcpy(settings->arrays.audio_resampler, "sinc");
   settings->uints.audio_resampler_quality  = RESAMPLER_QUALITY_NORMAL;

   st->input       = 44100;
   st->volume_gain = 1.0f;
   audio_driver_set_core_float(false);
   video_state_get_ptr()->av_info.timing.fps         = 60.0;
   video_state_get_ptr()->av_info.timing.sample_rate = 44100;
   if (!audio_driver_init_internal(settings, false))
      abort();
   audio_driver_publish_runloop();
   record_st->data = &recorded_frames;
   record_st->driver = &test_recorder;
   record_st->channels = 2;
   record_st->layout = AUDIO_LAYOUT_STEREO;

   printf("core audio against a stopped driver:\n");

   /* Before any audio */
   device_underruns = first_audio_underruns = 30;
   submit_all();
   expect("a driver that came up running takes core audio", write_calls > 0);
   expect("recording receives complete PCM from all core callback styles",
         recorded_frames == expected_frames && !record_bad);

   expect("audio_driver_stop() stops the driver", audio_driver_stop()
         && !device_running);
   before = write_calls;
   before_recorded = recorded_frames;
   submit_all();
   expect("core audio while stopped reaches no write",
         write_calls == before && writes_while_stopped == 0);
   expect("recording keeps complete PCM while device output is stopped",
         recorded_frames == before_recorded + expected_frames && !record_bad);

   expect("audio_driver_start() starts it again", audio_driver_start(false)
         && device_running);
   before = write_calls;
   before_recorded = recorded_frames;
   submit_all();
   expect("core audio flows again after the start", write_calls > before
         && writes_while_stopped == 0);

   expect("recording keeps complete PCM after device output resumes",
         recorded_frames == before_recorded + expected_frames && !record_bad);

   test_load_underruns();
   test_session_mix();
   record_st->data = NULL;
   record_st->driver = NULL;
   test_reopen_underruns(settings);
   audio_driver_deinit();

   if (failures)
   {
      printf("core audio against a stopped driver: %u failure(s)\n", failures);
      return 1;
   }
   printf("core audio against a stopped driver: dropped while stopped, written again once started\n");
   return 0;
}
