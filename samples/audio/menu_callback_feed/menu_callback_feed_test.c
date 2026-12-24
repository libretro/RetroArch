/* The menu's silence feed at Menu Frame Rate 'Display Rate' behind a
 * core that uses an audio callback.
 *
 * Such a core runs behind the threaded wrapper, which ignores
 * set_nonblock_state(): the device stays blocking for the audio
 * thread. The menu feeds silence by the clock, so a write that waits
 * on the device comes back as time owed on the next feed, the next
 * write waits as long, and the menu stays held to the device at
 * whatever rate the first wait set. The feed therefore writes only
 * what the device takes now and keeps half its buffer, as the
 * blocking path does.
 *
 * The device here is a ring that counts a write larger than its free
 * space as one that would have blocked. Held on the shipping
 * audio_driver_menu_sample() from audio/audio_driver.c: a full device
 * takes nothing and is not waited on, a drained one is topped up to
 * its half, a steady run of menu frames neither blocks nor starves it,
 * and the recording keeps every frame of the time that passed.
 *
 * The same holds with no wrapper and pitch-preserving speed changes on:
 * there the device honours the menu's non-blocking request, and only
 * fast-forward outside the menu may wait for its room. A device opened
 * again under the menu blocks until asked, so the flag has to say so for
 * the menu to ask. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../audio/audio_driver.c"

#define OUT_RATE   48000
#define LATENCY_MS 64

static size_t   dev_capacity;
static size_t   dev_fill;
static unsigned dev_writes, dev_would_block;
static bool     dev_honours_nonblock, dev_nonblock;
static unsigned failures;
static size_t   recorded_frames;
static unsigned recorded_chunks;
static size_t   last_recorded_chunk;

static bool test_record(void *data, const struct record_audio_data *audio)
{
   const int16_t *samples = (const int16_t*)audio->data;
   size_t i, count = audio->frames * recording_state_get_ptr()->channels;
   (void)data;
   for (i = 0; i < count; i++)
      if (samples[i] != 0)
      {
         failures++;
         return false;
      }
   recorded_frames += audio->frames;
   recorded_chunks++;
   last_recorded_chunk = audio->frames;
   return true;
}

static const record_driver_t test_recorder = {
   NULL, NULL, NULL, test_record, NULL, "test", NULL, NULL
};

static void *test_init(const char *device, unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   (void)device;
   dev_capacity = (size_t)latency * rate / 1000 * 2 * sizeof(int16_t);
   dev_fill     = 0;
   dev_nonblock = false;
   *new_rate    = rate;
   return &dev_capacity;
}

static ssize_t test_write(void *data, const void *buf, size_t len)
{
   (void)data; (void)buf;
   dev_writes++;
   if (len > dev_capacity - dev_fill)
   {
      if (dev_honours_nonblock && dev_nonblock)
      {
         size_t room = dev_capacity - dev_fill;
         room       -= room % (2 * sizeof(int16_t));
         dev_fill   += room;
         return (ssize_t)room;
      }
      /* A blocking device would wait here for room */
      dev_would_block++;
      dev_fill = dev_capacity;
      return (ssize_t)len;
   }
   dev_fill += len;
   return (ssize_t)len;
}

static size_t test_avail(void *data)  { (void)data; return dev_capacity - dev_fill; }
static size_t test_size(void *data)   { (void)data; return dev_capacity; }
static size_t test_wait(void *data, size_t len)
{ (void)data; (void)len; return dev_capacity - dev_fill; }
static bool   test_stop(void *data)   { (void)data; return true; }
static bool   test_start(void *data, bool s) { (void)data; (void)s; return true; }
static bool   test_alive(void *data)  { (void)data; return true; }
static bool   test_float(void *data)  { (void)data; return false; }
static void   test_free(void *data)   { (void)data; }
/* Without dev_honours_nonblock, the wrapper's: blocking state is the audio
 * thread's, not the menu's */
static void   test_nonblock(void *data, bool state) { (void)data; dev_nonblock = state; }

static void test_core_callback(void) { }

static size_t ms_bytes(unsigned ms)
{
   return (size_t)ms * OUT_RATE / 1000 * 2 * sizeof(int16_t);
}

static void drain(size_t bytes)
{
   dev_fill = (bytes > dev_fill) ? 0 : dev_fill - bytes;
}

/* One menu frame, @us after the last feed */
static void menu_frame(retro_time_t us)
{
   /* The iteration's reading, as the runloop hands it over */
   static retro_time_t now = 10000000;
   now                           += us;
   audio_driver_st.menu_feed_last = now - us;
   audio_driver_menu_sample(now);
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

/* What a 10 ms menu frame feeds a drained device with @flags left in
 * the runloop */
static size_t fed_with(settings_t *settings, uint32_t flags)
{
   audio_driver_state_t *st = &audio_driver_st;
   size_t fed;

   st->callback.callback            = NULL;
   st->input                        = 44100;
   if (!audio_driver_init_internal(settings, false))
      abort();
   runloop_state_get_ptr()->flags  |= flags;
   dev_fill                         = 0;
   menu_frame(10000);
   fed                              = dev_fill;
   runloop_state_get_ptr()->flags  &= ~flags;
   audio_driver_deinit();
   return fed;
}

/* The menu's silence goes out at the content's rate: the core's own
 * runloop flags are not a speed. */
static void test_inline_rate(settings_t *settings)
{
   size_t plain;

   settings->floats.slowmotion_ratio = 3.0f;
   printf("menu silence and the runloop flags a core leaves set:\n");
   plain = fed_with(settings, 0);
   expect("a menu frame feeds the device", plain > 0);
   expect("an explicitly set core feeds the same",
         fed_with(settings, RUNLOOP_FLAG_HAS_SET_CORE) == plain);
   settings->floats.slowmotion_ratio = 1.0f;
}

/* The inline path with pitch-preserving speed changes on */
static void test_inline_stretch(settings_t *settings)
{
   audio_driver_state_t *st = &audio_driver_st;

   dev_honours_nonblock                = true;
   dev_writes                          = dev_would_block = 0;
   st->callback.callback               = NULL;
   settings->bools.audio_time_stretch  = true;
   settings->bools.menu_pause_libretro = true;
   if (!audio_driver_init_internal(settings, false))
      abort();
   audio_driver_set_nonblock_state(true);
   runloop_state_get_ptr()->flags     |= RUNLOOP_FLAG_CORE_RUNNING;

   printf("menu silence at display rate with pitch-preserving speed changes:\n");
   /* Behind the menu no core frame publishes the flags; the feed has to. */
   menu_state_get_ptr()->flags        |= MENU_ST_FLAG_ALIVE;
   dev_fill = dev_capacity;
   menu_frame(70000);
   expect("a full device is not waited on",
         dev_writes > 0 && dev_would_block == 0);

   menu_state_get_ptr()->flags        &= ~MENU_ST_FLAG_ALIVE;
   runloop_state_get_ptr()->flags     |= RUNLOOP_FLAG_FASTMOTION;
   audio_driver_publish_runloop();
   dev_fill = dev_capacity;
   menu_frame(70000);
   expect("fast-forward outside the menu waits for room",
         dev_would_block > 0);
   expect("and leaves the device non-blocking", dev_nonblock);

   dev_would_block                     = 0;
   menu_state_get_ptr()->flags        |= MENU_ST_FLAG_ALIVE;
   dev_fill = dev_capacity;
   menu_frame(70000);
   expect("the menu opened over fast-forward does not",
         dev_would_block == 0);

   settings->bools.menu_pause_libretro = false;
   dev_fill = dev_capacity;
   menu_frame(70000);
   expect("a core fast-forwarding behind the menu waits for room",
         dev_would_block > 0);

   menu_state_get_ptr()->flags        &= ~MENU_ST_FLAG_ALIVE;
   runloop_state_get_ptr()->flags     &= ~RUNLOOP_FLAG_CORE_RUNNING;
   runloop_state_get_ptr()->flags     &= ~RUNLOOP_FLAG_FASTMOTION;
   audio_driver_deinit();

   st->input = 44100;
   if (!audio_driver_init_internal(settings, false))
      abort();
   expect("a device opened again is not taken for a non-blocking one",
         !(AUDIO_FLAGS_GET(st) & AUDIO_FLAG_NONBLOCK) == !dev_nonblock);
   audio_driver_deinit();
}

int main(void)
{
   audio_driver_state_t *st     = &audio_driver_st;
   settings_t *settings         = config_get_ptr();
   recording_state_t *record_st = recording_state_get_ptr();
   size_t min_fill              = (size_t)-1;
   unsigned i, writes;

   audio_null.init               = test_init;
   audio_null.write              = test_write;
   audio_null.stop               = test_stop;
   audio_null.start              = test_start;
   audio_null.alive              = test_alive;
   audio_null.set_nonblock_state = test_nonblock;
   audio_null.free               = test_free;
   audio_null.use_float          = test_float;
   audio_null.write_avail        = test_avail;
   audio_null.buffer_size        = test_size;
   audio_null.wait_writable      = test_wait;

   memset(settings, 0, sizeof(*settings));
   settings->bools.audio_enable             = true;
   settings->bools.audio_sync               = true;
   settings->bools.audio_threaded_pipeline  = false;
   settings->uints.audio_output_sample_rate = OUT_RATE;
   settings->uints.audio_latency            = LATENCY_MS;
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
   /* What the wrapper stands in front of: a core with an audio callback,
    * paused behind the menu */
   st->callback.callback = test_core_callback;
   audio_driver_publish_runloop();
   record_st->data     = &recorded_frames;
   record_st->driver   = &test_recorder;
   record_st->channels = 8;
   record_st->layout   = AUDIO_LAYOUT_7POINT1;

   printf("menu silence at display rate behind a callback core:\n");

   /* The core's audio thread left the device full when it paused */
   dev_fill = dev_capacity;
   menu_frame(0);
   writes = dev_writes;
   recorded_frames = 0;
   menu_frame(20000);
   expect("a full device takes nothing and is not waited on",
         dev_writes == writes && dev_would_block == 0);
   expect("the recording still gets the 20 ms that passed",
         recorded_frames >= 44100 / 50 - 1);

   /* 23,220 us at 44.1 kHz yields 1024 input frames. Give the
    * device room for exactly the first 512 after the half-buffer reserve. */
   {
      size_t frame_bytes = audio_driver_dev_frame_bytes(st);
      size_t room_frames = (size_t)ceil(512 * st->src_ratio_curr);
      dev_fill = dev_capacity - st->buffer_size / 2 - room_frames * frame_bytes;
      writes = dev_writes;
      recorded_frames = recorded_chunks = 0;
      menu_frame(23220);
      expect("the recorder gets two complete chunks at an exact boundary",
            recorded_frames == 1024 && recorded_chunks == 2 && last_recorded_chunk == 512);
      expect("the capped device takes the first chunk without blocking",
            dev_writes > writes && dev_would_block == 0
            && dev_fill <= dev_capacity / 2 + ms_bytes(1));
      dev_fill = dev_capacity;
   }

   drain(ms_bytes(LATENCY_MS / 4));
   writes = dev_writes;
   menu_frame(LATENCY_MS / 4 * 1000);
   expect("a device above half full is left to drain",
         dev_writes == writes && dev_would_block == 0);

   drain(dev_capacity);
   menu_frame(100000);
   expect("a drained device is topped up without a wait",
         dev_writes > writes && dev_would_block == 0);
   expect("and only to its half",
         dev_fill <= dev_capacity / 2 + ms_bytes(1));

   /* A 300 Hz menu: each frame the device plays what passed */
   for (i = 0; i < 3000; i++)
   {
      drain(ms_bytes(10) / 3);
      if (i > 30 && dev_fill < min_fill)
         min_fill = dev_fill;
      menu_frame(3333);
   }
   expect("a steady menu never waits on the device", dev_would_block == 0);
   expect("and keeps it fed", min_fill > ms_bytes(LATENCY_MS / 4));

   record_st->data   = NULL;
   record_st->driver = NULL;
   dev_fill = dev_capacity;
   writes = dev_writes;
   menu_frame(100000);
   expect("a full device takes no menu silence with recording off",
         dev_writes == writes && dev_would_block == 0);
   drain(dev_capacity);
   menu_frame(100000);
   expect("with recording off the device still gets its capped feed",
         dev_writes > writes && dev_fill <= dev_capacity / 2 + ms_bytes(1));
   audio_driver_deinit();

   test_inline_rate(settings);
   test_inline_stretch(settings);

   if (failures)
   {
      printf("menu silence: %u failure(s)\n", failures);
      return 1;
   }
   printf("menu silence: never blocks, keeps the device fed\n");
   return 0;
}
