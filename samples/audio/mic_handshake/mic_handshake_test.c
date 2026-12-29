/* What the microphone capture handshake costs, against a device with a
 * clock.
 *
 * The threaded capture path splits the same way the playback pipeline
 * does: a worker owns the blocking device read, the dual-mono
 * up-channel and the resampler, and the core's microphone_driver_read()
 * is left with a ring read. Between them sits one condition variable
 * used in both directions - the worker waits on it when the ring is too
 * full to take another slice, the core waits on it when the ring is too
 * empty to answer, and each signals it after doing its half.
 *
 * That is the last hand-rolled condvar handshake in the audio path, and
 * the shape retro_eventcount exists for: outgoing_samples is already a
 * retro_spsc, so the lock carries no data, only the parking. Before
 * converting it, this measures it.
 *
 * The awkward part, and the reason for measuring rather than
 * converting straight away: one condition variable, two predicates.
 * scond_signal() releases one waiter, an eventcount notify releases
 * every one, so a conversion either splits it in two or accepts that
 * each side may be woken by the other's announcement.
 *
 * The answer is that one is enough, and it is arithmetic rather than
 * luck. The ring is AUDIO_CHUNK_SIZE_NONBLOCKING * AUDIO_MAX_RATIO =
 * 32768 samples; the worker parks when it has room for less than one
 * 2048-sample slice, so above 30720 held, and the core parks when it
 * holds less than the frame it was asked for, which is at most a
 * slice. Both at once would need the ring to hold more than 30720 and
 * fewer than 2048 samples. The column below measures it anyway rather
 * than trusting the sum - 0.00% at every setting - because the sum
 * depends on three constants that a later change could move, and this
 * is where that would show up.
 *
 * Reported per setting:
 *
 *   device reads   calls the worker made into the device, per second,
 *                  and how many of its wait_readable() calls came back
 *                  empty.
 *   both parked    samples, taken on the device clock, where the worker
 *                  was inside its ring-full wait and the core inside
 *                  its ring-empty wait at the same moment. The two
 *                  predicates are near-complements, so this is expected
 *                  to be small; if it is zero, one eventcount will do.
 *   core read us   how long microphone_driver_read() took, p50/p99/max.
 *                  The core's wait is bounded at 10 ms, so a p99 near
 *                  that is the worker failing to keep up rather than
 *                  the handshake being slow.
 *   silence        frames the core was given as padding because the
 *                  ring was short. The device writes a non-zero
 *                  pattern, so a zero in the core's buffer is padding
 *                  and nothing else.
 *
 * No pass/fail line beyond the fixture coming up: the numbers are a
 * baseline to compare a converted handshake against, and the
 * comparison is the test.
 *
 * Includes audio/audio_driver.c so the shipping worker and the shipping
 * read run, and brings the microphone up through microphone_driver_open_mic()
 * rather than assembling the state by hand, so the resampler, the ring
 * sizing and the worker's own start-up are the real ones.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <pthread.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>

#include <boolean.h>
#include <retro_atomic.h>

#include <audio/conversion/simd.h>
#include "../../../audio/audio_driver.c"
#include "../../../audio/common/mic_blocks.h"
#include "../../../audio/common/fd_microphone.h"

#define DEV_RATE      48000
#define CORE_RATE     48000
#define FPS           60.0
#define MAX_SAMPLES   65536

/* --- the device ------------------------------------------------------ */

/* Credited on a clock: one period's worth of samples every period, as a
 * capture device fills its own buffer whether or not anyone reads. */
static retro_atomic_size_t dev_avail;       /* bytes ready to be read   */
static retro_atomic_size_t dev_overruns;    /* periods dropped, buffer full */
static retro_atomic_int_t  dev_running     = RETRO_ATOMIC_INT_INITIALIZER(1);
static size_t              dev_capacity;    /* bytes the device holds   */
static size_t              dev_period;      /* bytes credited per tick  */
static int16_t             dev_pattern     = 0;

static retro_atomic_size_t cnt_reads;
static retro_atomic_size_t cnt_read_bytes;
static retro_atomic_size_t cnt_waits;
static retro_atomic_size_t cnt_waits_empty;

/* Whether each side's park condition holds, sampled on the device
 * clock. Not a flag either side raises - the worker's park is inside
 * shipping code and there is no hook in it, and adding one would be
 * measuring the instrumentation. Both predicates are pure functions of
 * the ring, readable from any thread, so the sampler evaluates them
 * itself: the worker parks when the ring has no room for a slice, the
 * core parks when it holds less than a frame's worth. Whether those two
 * ever hold at once is the question a single eventcount stands or falls
 * on. */
static retro_atomic_size_t cnt_both_parked;
static retro_atomic_size_t cnt_worker_parks;
static retro_atomic_size_t cnt_core_parks;
static retro_atomic_size_t cnt_samples;
static size_t              core_want_bytes;

static retro_microphone_t *the_mic;

static pthread_mutex_t     dev_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t      dev_cond = PTHREAD_COND_INITIALIZER;

static void *dev_thread(void *arg)
{
   struct timespec next;
   long step_ns = (long)((double)(dev_period / sizeof(int16_t))
         * 1e9 / (double)DEV_RATE);
   (void)arg;
   clock_gettime(CLOCK_MONOTONIC, &next);
   while (retro_atomic_load_acquire_int(&dev_running))
   {
      size_t have;
      next.tv_nsec += step_ns;
      next.tv_sec  += next.tv_nsec / 1000000000L;
      next.tv_nsec %= 1000000000L;
      clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);

      have = retro_atomic_load_acquire_size(&dev_avail);
      if (have + dev_period <= dev_capacity)
         retro_atomic_fetch_add_size(&dev_avail, dev_period);
      else
         retro_atomic_fetch_add_size(&dev_overruns, 1);

      /* Sampled on the device's own clock rather than either
       * participant's, so neither side's timing biases the rate. */
      if (the_mic && the_mic->outgoing_init)
      {
         bool worker = microphone_outgoing_room(the_mic)
               < AUDIO_CHUNK_SIZE_NONBLOCKING * sizeof(int16_t);
         bool core   = retro_spsc_read_avail(&the_mic->outgoing_samples)
               < core_want_bytes;
         retro_atomic_fetch_add_size(&cnt_samples, 1);
         if (worker)
            retro_atomic_fetch_add_size(&cnt_worker_parks, 1);
         if (core)
            retro_atomic_fetch_add_size(&cnt_core_parks, 1);
         if (worker && core)
            retro_atomic_fetch_add_size(&cnt_both_parked, 1);
      }

      pthread_mutex_lock(&dev_lock);
      pthread_cond_broadcast(&dev_cond);
      pthread_mutex_unlock(&dev_lock);
   }
   return NULL;
}

/* --- the driver interface -------------------------------------------- */

static void *mdev_init(void)                 { static int h = 1; return &h; }
static void  mdev_free(void *d)              { (void)d; }
static bool  mdev_alive(const void *d, const void *m) { (void)d; (void)m; return true; }
/* Main thread only: the frontend starts and stops, the worker never does. */
static unsigned n_mdev_start;
static bool  mdev_start(void *d, void *m)    { (void)d; (void)m; n_mdev_start++; return true; }
static unsigned n_mdev_stop;
static bool  mdev_stop(void *d, void *m)     { (void)d; (void)m; n_mdev_stop++; return true; }
/* What open reports - zero for the rate asked - and the device format;
 * the resampler choice case is the only one to change them. */
static unsigned mdev_rate;
static bool     mdev_float;
static const char *mdev_resampler = "sinc";
static bool  mdev_use_float(const void *d, const void *m)
{ (void)d; (void)m; return mdev_float; }
static void  mdev_close(void *d, void *m)    { (void)d; (void)m; }

static void *mdev_open(void *d, const char *dev, unsigned rate,
      unsigned latency, unsigned *new_rate)
{
   static int h = 2;
   (void)d; (void)dev; (void)latency;
   if (new_rate) *new_rate = mdev_rate ? mdev_rate : rate;
   return &h;
}

/* Set by the teardown case: read() then honours the header's "all reads
 * should block until all requested frames are provided" instead of
 * returning what is there. The measurement runs above leave it off, so
 * their numbers are unchanged. */
static bool mdev_blocking;

/* The contract's read: it returns only once it has everything it was
 * asked for, so the only thing that ends the wait is more samples. */
static int mdev_read_blocking(void *buf, size_t size)
{
   size_t done = 0;
   int16_t *out = (int16_t*)buf;

   size -= size % sizeof(int16_t);
   while (done < size)
   {
      size_t i;
      size_t have = retro_atomic_load_acquire_size(&dev_avail);
      size_t take = (have < size - done) ? have : size - done;

      take -= take % sizeof(int16_t);
      if (!take)
      {
         pthread_mutex_lock(&dev_lock);
         pthread_cond_wait(&dev_cond, &dev_lock);
         pthread_mutex_unlock(&dev_lock);
         continue;
      }
      retro_atomic_fetch_sub_size(&dev_avail, take);
      for (i = 0; i < take / sizeof(int16_t); i++)
      {
         if (++dev_pattern == 0)
            dev_pattern = 1;
         out[done / sizeof(int16_t) + i] = dev_pattern;
      }
      done += take;
   }
   retro_atomic_fetch_add_size(&cnt_reads, 1);
   retro_atomic_fetch_add_size(&cnt_read_bytes, done);
   return (int)done;
}

static void *last_read_buf;

static int mdev_read(void *d, void *m, void *buf, size_t size)
{
   size_t have, take, i;
   int16_t *out = (int16_t*)buf;
   (void)d; (void)m;

   last_read_buf = buf;
   if (mdev_blocking)
      return mdev_read_blocking(buf, size);

   have = retro_atomic_load_acquire_size(&dev_avail);
   take = (have < size) ? have : size;
   take -= take % (mdev_float ? sizeof(float) : sizeof(int16_t));
   if (!take)
      return 0;
   retro_atomic_fetch_sub_size(&dev_avail, take);

   /* Never zero: a zero in the core's buffer is then padding and can be
    * counted as one. */
   if (mdev_float)
   {
      for (i = 0; i < take / sizeof(float); i++)
         ((float*)buf)[i] = 0.25f;
   }
   else
   {
      for (i = 0; i < take / sizeof(int16_t); i++)
      {
         if (++dev_pattern == 0)
            dev_pattern = 1;
         out[i] = dev_pattern;
      }
   }
   retro_atomic_fetch_add_size(&cnt_reads, 1);
   retro_atomic_fetch_add_size(&cnt_read_bytes, take);
   return (int)take;
}

static size_t mdev_wait_readable(void *d, void *m, size_t len)
{
   struct timespec ts;
   size_t have;
   int laps = 8;
   (void)d; (void)m;

   retro_atomic_fetch_add_size(&cnt_waits, 1);
   /* One period is the most this will wait for, as alsa.c does: the
    * worker asks for a whole AUDIO_CHUNK_SIZE_NONBLOCKING slice, which
    * is larger than a small device's entire buffer, and a wait for more
    * than the device can ever hold can only time out. */
   if (len > dev_period)
      len = dev_period;
   for (;;)
   {
      have = retro_atomic_load_acquire_size(&dev_avail);
      if (have >= len)
         return have;
      if (--laps < 0)
         break;
      pthread_mutex_lock(&dev_lock);
      clock_gettime(CLOCK_REALTIME, &ts);
      ts.tv_nsec += 20L * 1000000L;
      ts.tv_sec  += ts.tv_nsec / 1000000000L;
      ts.tv_nsec %= 1000000000L;
      pthread_cond_timedwait(&dev_cond, &dev_lock, &ts);
      pthread_mutex_unlock(&dev_lock);
   }
   retro_atomic_fetch_add_size(&cnt_waits_empty, 1);
   return 0;
}

static microphone_driver_t clocked_mic = {
   mdev_init, mdev_free, mdev_read, "clocked",
   NULL /* device_list_new */, NULL /* device_list_free */,
   mdev_open, mdev_close, mdev_alive, mdev_start, mdev_stop,
   mdev_use_float, mdev_wait_readable
};

/* A driver that answers at once when it is stopped, or has lost its
 * device, as several do. */
static retro_atomic_int_t idle_on;
static bool idle_alive(const void *d, const void *m)
{ (void)d; (void)m; return retro_atomic_load_acquire_int(&idle_on) != 0; }
static bool idle_start(void *d, void *m)
{ (void)d; (void)m; retro_atomic_store_release_int(&idle_on, 1); return true; }
static bool idle_stop(void *d, void *m)
{ (void)d; (void)m; retro_atomic_store_release_int(&idle_on, 0); return true; }
static size_t idle_wait(void *d, void *m, size_t len)
{
   size_t have;
   (void)d; (void)m;
   retro_atomic_fetch_add_size(&cnt_waits, 1);
   if (!retro_atomic_load_acquire_int(&idle_on))
      return 0;
   have = retro_atomic_load_acquire_size(&dev_avail);
   return have < len ? have : len;
}

/* --- fixture --------------------------------------------------------- */

static bool mic_up(unsigned latency_ms)
{
   microphone_driver_state_t *mic_st = &mic_driver_st;
   settings_t *settings              = config_get_ptr();
   retro_microphone_params_t params;

   dev_capacity = (size_t)((double)DEV_RATE * latency_ms / 1000.0)
         * sizeof(int16_t);
   dev_period   = dev_capacity / 4;
   dev_period  -= dev_period % sizeof(int16_t);
   if (!dev_period)
      return false;
   retro_atomic_size_init(&dev_avail, 0);
   retro_atomic_size_init(&dev_overruns, 0);
   retro_atomic_size_init(&cnt_reads, 0);
   retro_atomic_size_init(&cnt_read_bytes, 0);
   retro_atomic_size_init(&cnt_waits, 0);
   retro_atomic_size_init(&cnt_waits_empty, 0);
   retro_atomic_size_init(&cnt_both_parked, 0);
   retro_atomic_size_init(&cnt_worker_parks, 0);
   retro_atomic_size_init(&cnt_core_parks, 0);
   retro_atomic_size_init(&cnt_samples, 0);

   memset(mic_st, 0, sizeof(*mic_st));
   settings->bools.microphone_enable         = true;
   settings->bools.audio_threaded_pipeline   = true;
   settings->uints.microphone_latency        = latency_ms;
   settings->uints.microphone_resampler_quality = RESAMPLER_QUALITY_NORMAL;
   settings->arrays.microphone_device[0]     = '\0';
   strlcpy(settings->arrays.microphone_resampler, mdev_resampler,
         sizeof(settings->arrays.microphone_resampler));

   /* Everything microphone_driver_init_internal() would have set, short
    * of picking the driver out of the built-in table - the fake one is
    * not in it. From here down the shipping path runs. */
   mic_st->driver         = &clocked_mic;
   mic_st->driver_context = clocked_mic.init();
   strlcpy(mic_st->resampler_ident, mdev_resampler, sizeof(mic_st->resampler_ident));
   mic_st->resampler_quality = RESAMPLER_QUALITY_NORMAL;
   mic_st->flags         |= MICROPHONE_DRIVER_FLAG_ACTIVE;

   params.rate = CORE_RATE;
   if (!(the_mic = microphone_driver_open_mic(&params)))
      return false;
   if (!microphone_driver_set_mic_state(the_mic, true))
      return false;
   return the_mic->capture_thread != NULL;
}

static void mic_down(void)
{
   microphone_driver_close_mic(the_mic);
   the_mic = NULL;
   microphone_driver_deinit(false);
}

/* --- one run --------------------------------------------------------- */

static retro_time_t *lat_us;
static size_t        lat_n;

static int cmp_time(const void *a, const void *b)
{
   retro_time_t x = *(const retro_time_t*)a;
   retro_time_t y = *(const retro_time_t*)b;
   return (x > y) - (x < y);
}

static void run_one(unsigned latency_ms, double seconds)
{
   pthread_t dev;
   size_t    per_frame = (size_t)(CORE_RATE / FPS);
   size_t    i, frames = (size_t)(seconds * FPS);
   size_t    warm = (size_t)FPS, silence = 0, asked = 0;
   struct timespec next;
   long      step_ns = (long)(1e9 / FPS);
   int16_t  *buf;
   double    p50 = 0.0, p99 = 0.0, worst = 0.0;
   size_t    reads, waits, empty, both, samples, wparks, cparks;

   if (!mic_up(latency_ms))
   {
      printf("  %3u ms: fixture failed\n", latency_ms);
      return;
   }

   buf             = (int16_t*)malloc(per_frame * sizeof(int16_t));
   core_want_bytes = per_frame * sizeof(int16_t);
   lat_n           = 0;
   retro_atomic_store_release_int(&dev_running, 1);
   pthread_create(&dev, NULL, dev_thread, NULL);

   clock_gettime(CLOCK_MONOTONIC, &next);
   for (i = 0; i < frames; i++)
   {
      retro_time_t t0, t1;
      size_t j;

      next.tv_nsec += step_ns;
      next.tv_sec  += next.tv_nsec / 1000000000L;
      next.tv_nsec %= 1000000000L;
      clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);

      memset(buf, 0, per_frame * sizeof(int16_t));
      t0 = cpu_features_get_time_usec();
      microphone_driver_read(the_mic, buf, per_frame);
      t1 = cpu_features_get_time_usec();

      if (i < warm)
         continue;

      if (t1 > t0 && lat_n < MAX_SAMPLES)
         lat_us[lat_n++] = t1 - t0;
      asked += per_frame;
      for (j = 0; j < per_frame; j++)
         if (!buf[j])
            silence++;
   }

   retro_atomic_store_release_int(&dev_running, 0);
   pthread_join(dev, NULL);

   reads   = retro_atomic_load_acquire_size(&cnt_reads);
   waits   = retro_atomic_load_acquire_size(&cnt_waits);
   empty   = retro_atomic_load_acquire_size(&cnt_waits_empty);
   both    = retro_atomic_load_acquire_size(&cnt_both_parked);
   wparks  = retro_atomic_load_acquire_size(&cnt_worker_parks);
   cparks  = retro_atomic_load_acquire_size(&cnt_core_parks);
   samples = retro_atomic_load_acquire_size(&cnt_samples);

   if (lat_n)
   {
      qsort(lat_us, lat_n, sizeof(lat_us[0]), cmp_time);
      p50   = (double)lat_us[lat_n / 2];
      p99   = (double)lat_us[(lat_n * 99) / 100];
      worst = (double)lat_us[lat_n - 1];
   }

   printf("  %3u ms  %6u %6u %6u | %5.1f%% %5.1f%% %5.2f%% (%u) | %6.0f %6.0f %7.0f | %5.2f%%\n",
         latency_ms,
         (unsigned)reads, (unsigned)waits, (unsigned)empty,
         samples ? 100.0 * (double)wparks / (double)samples : 0.0,
         samples ? 100.0 * (double)cparks / (double)samples : 0.0,
         samples ? 100.0 * (double)both   / (double)samples : 0.0,
         (unsigned)samples,
         p50, p99, worst,
         asked ? 100.0 * (double)silence / (double)asked : 0.0);

   free(buf);
   mic_down();
}

/* Teardown while the worker is inside the device read.
 *
 * wait_readable() reports what the device has now, which is regularly
 * less than the slice asked for - this device cannot hold a whole one,
 * and alsa returns a period for the same reason. The worker used to
 * take the report as a yes/no and read the full slice anyway, so it sat
 * in a read that only more samples could end. Teardown joins the worker
 * unconditionally, so a device that stopped delivering hung the join,
 * and with it mic close, driver switch and shutdown. */
static unsigned failures;

static void teardown_alarm(int sig)
{
   /* Async-signal-safe, and the join it is firing on will not return. */
   static const char msg[] = "FAIL mic teardown: join did not return;"
         " the worker is blocked in read()\n";
   (void)sig;
   if (write(2, msg, sizeof(msg) - 1)) {}
   _exit(1);
}

static void teardown_case(void)
{
   pthread_t dev;

   mdev_blocking = true;
   if (!mic_up(32))
   {
      printf("FAIL mic teardown: could not bring the microphone up\n");
      failures++;
      mdev_blocking = false;
      return;
   }

   retro_atomic_store_release_int(&dev_running, 1);
   pthread_create(&dev, NULL, dev_thread, NULL);
   usleep(200 * 1000);

   /* The device goes quiet first, so nothing can complete a read that
    * asked for more than it had. */
   retro_atomic_store_release_int(&dev_running, 0);
   pthread_join(dev, NULL);
   usleep(50 * 1000);

   signal(SIGALRM, teardown_alarm);
   alarm(5);
   mic_down();
   alarm(0);
   signal(SIGALRM, SIG_DFL);

   mdev_blocking = false;
   printf("mic teardown: the worker leaves the device read and joins\n");
}

/* ASIO and WebAudio share this queue. A sub-sample request must
 * leave the reader position unchanged. */
static void float_block_loan_case(void)
{
   static mic_blocks_t q;
   size_t len = sizeof(float) - 1;
   const float *pcm;
   retro_atomic_int_init(&q.take, 1);
   retro_atomic_int_init(&q.head, 1);
   retro_atomic_int_init(&q.tail, 0);
   q.block[0].take = 1;
   q.block[0].frames = 2;
   q.block[0].data[0] = 0.25f;
   q.block[0].data[1] = -0.5f;
   if (mic_blocks_borrow(&q, &len) || len)
      goto fail;
   len = sizeof(float) + 1;
   pcm = (const float*)mic_blocks_borrow(&q, &len);
   if (!pcm || len != sizeof(float) || *pcm != 0.25f)
      goto fail;
   mic_blocks_release(&q, len);
   len = sizeof(float);
   pcm = (const float*)mic_blocks_borrow(&q, &len);
   if (pcm && len == sizeof(float) && *pcm == -0.5f)
   {
      mic_blocks_release(&q, len);
      return;
   }
fail:
   printf("FAIL partial float sample loan\n");
   failures++;
}

/* Inject one core notification inside a probe that returns empty. The
 * worker must retry once without requiring another core notification. */
static size_t empty_probe(void *d, void *m, size_t len)
{
   if (!retro_atomic_fetch_add_size(&cnt_waits, 1))
      retro_eventcount_notify(&mic_driver_st.microphone.capture_park);
   return 0;
}

static void empty_probe_case(void)
{
   unsigned i;
   clocked_mic.wait_readable = empty_probe;
   clocked_mic.bounded_device_read = true;
   if (mic_up(32))
   {
      for (i = 0; i < 1000 && retro_atomic_load_acquire_size(&cnt_waits) < 2; i++)
         usleep(1000);
      if (retro_atomic_load_acquire_size(&cnt_waits) != 2)
      {
         printf("FAIL mic demand during an empty probe\n");
         failures++;
      }
      mic_down();
   }
   else
      failures++;
   clocked_mic.wait_readable = mdev_wait_readable;
   clocked_mic.bounded_device_read = false;
}

/* A menu round trip - microphone_driver_stop(), then _start() - must
 * leave the microphone as the core set it. start() used to turn on one
 * the core had off (melonds-ds#252). */
static void resume_case(void)
{
   unsigned failed = failures;

   if (!mic_up(32))
   {
      printf("FAIL mic resume: could not bring the microphone up\n");
      failures++;
      return;
   }

   microphone_driver_set_mic_state(the_mic, false);
   n_mdev_start = 0;
   microphone_driver_stop();
   microphone_driver_start();
   if (n_mdev_start || microphone_driver_get_mic_state(the_mic))
   {
      printf("FAIL mic resume: a microphone the core had off came back on"
            " (%u device starts)\n", n_mdev_start);
      failures++;
   }

   microphone_driver_set_mic_state(the_mic, true);
   n_mdev_start = 0;
   microphone_driver_stop();
   microphone_driver_start();
   if (n_mdev_start != 1 || !microphone_driver_get_mic_state(the_mic))
   {
      printf("FAIL mic resume: a microphone the core had on did not come back"
            " (%u device starts)\n", n_mdev_start);
      failures++;
   }

   mic_down();
   if (failures == failed)
      printf("mic resume: the menu leaves the microphone as the core set it\n");
}

/* The platform takes the application away: the runloop asks for it on
 * every iteration while away, and an open microphone has to stop once
 * and come back once on return. One the core had off is left alone
 * both ways. */
static void away_case(void)
{
   unsigned failed = failures;

   if (!mic_up(32))
   {
      printf("FAIL mic away: could not bring the microphone up\n");
      failures++;
      return;
   }

   n_mdev_start = n_mdev_stop = 0;
   audio_driver_set_away(true);
   audio_driver_set_away(true);
   if (n_mdev_stop != 1 || n_mdev_start)
   {
      printf("FAIL mic away: the microphone kept capturing while away"
            " (%u device stops)\n", n_mdev_stop);
      failures++;
   }
   audio_driver_set_away(false);
   if (n_mdev_start != 1 || !microphone_driver_get_mic_state(the_mic))
   {
      printf("FAIL mic away: the microphone did not come back"
            " (%u device starts)\n", n_mdev_start);
      failures++;
   }

   microphone_driver_set_mic_state(the_mic, false);
   n_mdev_start = n_mdev_stop = 0;
   audio_driver_set_away(true);
   audio_driver_set_away(false);
   if (n_mdev_start || microphone_driver_get_mic_state(the_mic))
   {
      printf("FAIL mic away: a microphone the core had off came back on"
            " (%u device starts)\n", n_mdev_start);
      failures++;
   }

   mic_down();
   if (failures == failed)
      printf("mic away: stopped once while away, back as the core set it\n");
}

static unsigned n_slow_reads;
static int slow_read(void *d, void *m, void *buf, size_t size)
{
   size_t have = retro_atomic_load_acquire_size(&dev_avail);
   n_slow_reads++;
   if (!have)
   {
      usleep(30 * 1000);
      return 0;
   }
   return mdev_read(d, m, buf, size);
}

static bool fd_active(int fd, bool active) { return true; }
static unsigned fd_rate(int fd, unsigned rate) { return rate; }
static void *fd_open(void *ctx, const char *device, unsigned rate,
      unsigned latency, unsigned *new_rate)
{ return fd_mic_open(device, "/dev/null", rate, new_rate, fd_rate, fd_active); }
static const microphone_driver_t fd_driver = {
   NULL, fd_mic_free, fd_mic_read, "fd", NULL, NULL, fd_open, fd_mic_close,
   fd_mic_alive, fd_mic_start, fd_mic_stop, NULL, fd_mic_wait, NULL, NULL,
   true, NULL, fd_mic_drop
};

/* Without the worker the core waits on the device itself: one that has
 * stopped delivering may cost it a tenth of a second once, and nothing
 * after that until there is something to read. */
static void stall_case(void)
{
   static retro_microphone_t mic;
   microphone_driver_t driver        = clocked_mic;
   microphone_driver_state_t *mic_st = microphone_state_get_ptr();
   unsigned failed = failures, reads, k;
   int16_t got[16];
   int fds[2];
   retro_time_t t0, took;

   memset(&mic, 0, sizeof(mic));
   if (!retro_spsc_init(&mic.outgoing_samples, 64))
      abort();
   mic.outgoing_size          = 64;
   mic.effective_params.rate  = mic.actual_params.rate = 48000;
   mic.microphone_context     = (void*)&mic;
   mic.flags                  = MICROPHONE_FLAG_ACTIVE | MICROPHONE_FLAG_ENABLED;
   driver.read                = slow_read;
   mic_st->driver             = &driver;
   mic_st->driver_context     = (void*)&mic;
   mic_st->flags              = MICROPHONE_DRIVER_FLAG_ACTIVE;
   retro_atomic_store_release_size(&dev_avail, 0);

   t0   = cpu_features_get_time_usec();
   k    = microphone_driver_read(&mic, got, 16) != 16;
   took = cpu_features_get_time_usec() - t0;
   if (k || took > 1000000)
   {
      printf("FAIL mic stall: a silent device held the core %u ms\n", (unsigned)(took / 1000));
      failures++;
   }
   reads = n_slow_reads;
   for (k = 0; k < 60; k++)
      microphone_driver_read(&mic, got, 16);
   if (n_slow_reads != reads)
   {
      printf("FAIL mic stall: %u waits on a device known to be silent\n", n_slow_reads - reads);
      failures++;
   }
   retro_atomic_store_release_size(&dev_avail, sizeof(got));
   if (microphone_driver_read(&mic, got, 16) != 16 || !got[0] || !got[15])
   {
      printf("FAIL mic stall: the device came back and was not read\n");
      failures++;
   }

   /* The descriptor drivers' drop takes all there is and returns. */
   if (!pipe(fds))
   {
      static uint8_t bytes[10000];
      fd_mic_t m;
      m.fd         = fds[0];
      m.set_active = fd_active;
      retro_atomic_int_init(&m.take, 1);
      retro_atomic_int_init(&m.lost, 0);
      fcntl(fds[0], F_SETFL, O_NONBLOCK);
      if (     write(fds[1], bytes, sizeof(bytes)) != (ssize_t)sizeof(bytes)
            || (fd_driver.drop_queued(NULL, &m), fd_driver.read(NULL, &m, got, sizeof(got))) != 0)
      {
         printf("FAIL mic drop: samples left in the descriptor\n");
         failures++;
      }
      close(fds[0]);
      close(fds[1]);
      retro_atomic_int_init(&m.lost, 0);
      m.fd = -1;
      if (     !fd_driver.mic_alive(NULL, &m)
            || fd_driver.read(NULL, &m, got, sizeof(got)) != -1
            || fd_driver.mic_alive(NULL, &m))
      {
         printf("FAIL mic lost: a failed descriptor passes for alive\n");
         failures++;
      }
   }

   mic_st->flags          = 0;
   mic_st->driver         = NULL;
   mic_st->driver_context = NULL;
   retro_spsc_free(&mic.outgoing_samples);
   if (failures == failed)
      printf("mic stall: a silent device is given up on and picked up again\n");
}

static bool lost_refuse;
static unsigned lost_opens, lost_inits;
static void *lost_init(void) { lost_inits++; return mdev_init(); }
static void *lost_open(void *d, const char *dev, unsigned rate,
      unsigned latency, unsigned *new_rate)
{
   lost_opens++;
   return lost_refuse ? NULL : mdev_open(d, dev, rate, latency, new_rate);
}

/* A device that goes away and comes back: the core keeps its handle and
 * gets silence, the tries are spaced out, and capture goes on. */
static void lost_case(void)
{
   static int16_t out[64];
   microphone_driver_state_t *mic_st = &mic_driver_st;
   microphone_driver_t saved         = clocked_mic;
   unsigned failed = failures, pass, i;

   for (pass = 0; pass < 2; pass++)
   {
      retro_atomic_int_init(&idle_on, 0);
      clocked_mic.mic_alive = idle_alive;
      clocked_mic.start_mic = idle_start;
      clocked_mic.stop_mic  = idle_stop;
      clocked_mic.open_mic  = lost_open;
      clocked_mic.init      = lost_init;
      lost_refuse           = false;
      mdev_float            = false;
      if (!mic_up(32))
      {
         printf("FAIL mic lost: could not bring the microphone up\n");
         failures++;
         break;
      }
      lost_opens  = lost_inits = 0;
      lost_refuse = pass != 0;
      /* It comes back as another device, of another format. */
      mdev_float  = true;
      retro_atomic_store_release_int(&idle_on, 0);

      for (i = 0; i < 60; i++)
      {
         out[0] = 1;
         if (microphone_driver_read(the_mic, out, 64) != 64 || (pass && out[0]))
         {
            printf("FAIL mic lost: the core was not given silence\n");
            failures++;
            break;
         }
      }
      if (lost_opens != 1 || lost_inits)
      {
         printf("FAIL mic lost: %u opens in 60 reads\n", lost_opens);
         failures++;
      }
      if (pass)
      {
         if (microphone_driver_get_mic_status(the_mic) != RETRO_CAPTURE_STATUS_FAILED
               || !microphone_driver_get_mic_state(the_mic))
         {
            printf("FAIL mic lost: status %d\n", microphone_driver_get_mic_status(the_mic));
            failures++;
         }
         /* A new default is tried for without waiting, and once. */
         retro_atomic_store_release_int(&mic_st->reopen_request, 1);
         for (i = 0; i < 10; i++)
            microphone_driver_read(the_mic, out, 64);
         if (lost_opens != 2)
         {
            printf("FAIL mic lost: %u opens after a new default\n", lost_opens);
            failures++;
         }
         lost_refuse       = false;
         mic_st->reopen_at = 0;
         /* Told of the new default while still without one */
         retro_atomic_store_release_int(&mic_st->reopen_request, 1);
         microphone_driver_read(the_mic, out, 64);
         microphone_driver_read(the_mic, out, 64);
         if (lost_opens != 3 || lost_inits != 2)
         {
            printf("FAIL mic lost: %u opens, %u driver inits after the wait\n",
                  lost_opens, lost_inits);
            failures++;
         }
      }
      if (     microphone_driver_get_mic_status(the_mic) != RETRO_CAPTURE_STATUS_ACTIVE
            || !the_mic->capture_thread
            || the_mic->worker_sample_size != sizeof(float))
      {
         printf("FAIL mic lost: the microphone did not come back\n");
         failures++;
      }
      /* Having lasted, the next loss is tried for at once again. */
      mic_st->reopen_at = 0;
      microphone_driver_read(the_mic, out, 64);
      if (mic_st->reopen_tries)
         failures++;
      /* Another default device: opened again, once. */
      lost_opens = 0;
      retro_atomic_store_release_int(&mic_st->reopen_request, 1);
      for (i = 0; i < 10; i++)
         microphone_driver_read(the_mic, out, 64);
      if (     lost_opens != 1
            || microphone_driver_get_mic_status(the_mic) != RETRO_CAPTURE_STATUS_ACTIVE)
      {
         printf("FAIL mic lost: a new default was opened %u times\n", lost_opens);
         failures++;
      }
      mic_down();
   }

   /* A driver reset that finds no device leaves the handle to be tried. */
   lost_refuse = false;
   if (mic_up(32))
   {
      lost_refuse = true;
      microphone_driver_deinit(true);
      mic_st->driver_context = clocked_mic.init();
      mic_st->flags         |= MICROPHONE_DRIVER_FLAG_ACTIVE;
      microphone_driver_start();
      lost_refuse = false;
      microphone_driver_read(the_mic, out, 64);
      if (microphone_driver_get_mic_status(the_mic) != RETRO_CAPTURE_STATUS_ACTIVE)
      {
         printf("FAIL mic lost: a reset without a device lost the handle\n");
         failures++;
      }
      mic_down();
   }
   mdev_float  = false;
   clocked_mic = saved;
   if (failures == failed)
      printf("mic lost: opened again, with silence in between\n");
}

static bool idle_fill(size_t bytes)
{
   unsigned i;
   retro_atomic_fetch_add_size(&dev_avail, bytes);
   for (i = 0; i < 1000; i++)
   {
      if (retro_spsc_read_avail(&the_mic->outgoing_samples) >= bytes)
         return true;
      usleep(1000);
   }
   return false;
}

/* The worker must not poll a stopped device, must pace itself against
 * one that has nothing, and nothing captured while the core was not
 * listening may stay queued as delay. */
static void idle_case(void)
{
   static int16_t out[64];
   microphone_driver_t saved = clocked_mic;
   unsigned failed           = failures;
   size_t before, polls;

   retro_atomic_int_init(&idle_on, 0);
   clocked_mic.mic_alive     = idle_alive;
   clocked_mic.start_mic     = idle_start;
   clocked_mic.stop_mic      = idle_stop;
   clocked_mic.wait_readable = idle_wait;
   if (!mic_up(32))
   {
      printf("FAIL mic idle: could not bring the microphone up\n");
      failures++;
      clocked_mic = saved;
      return;
   }

   usleep(50 * 1000);
   before = retro_atomic_load_acquire_size(&cnt_waits);
   usleep(200 * 1000);
   polls  = retro_atomic_load_acquire_size(&cnt_waits) - before;
   if (polls > 100)
   {
      printf("FAIL mic idle: %u polls of a silent device in 200 ms\n", (unsigned)polls);
      failures++;
   }

   if (!idle_fill(4096))
   {
      printf("FAIL mic idle: the worker did not queue the samples\n");
      failures++;
   }
   runloop_state_get_ptr()->flags |= RUNLOOP_FLAG_FASTMOTION;
   microphone_driver_read(the_mic, out, 64);
   runloop_state_get_ptr()->flags &= ~RUNLOOP_FLAG_FASTMOTION;
   if (retro_spsc_read_avail(&the_mic->outgoing_samples))
   {
      printf("FAIL mic idle: fast-forward left samples queued\n");
      failures++;
   }

   /* What gathered while the core was held up goes, down to the latency. */
   if (idle_fill(40000))
   {
      microphone_driver_read(the_mic, out, 64);
      if (retro_spsc_read_avail(&the_mic->outgoing_samples) != 32 * 48 * 2)
      {
         printf("FAIL mic idle: %u bytes of arrears kept\n",
               (unsigned)retro_spsc_read_avail(&the_mic->outgoing_samples));
         failures++;
      }
   }
   else
      failures++;
   microphone_discard_queued(the_mic);

   if (!idle_fill(4096))
      failures++;
   /* Enabling one that is on already is a no-op. */
   microphone_driver_set_mic_state(the_mic, true);
   if (retro_spsc_read_avail(&the_mic->outgoing_samples) != 4096)
   {
      printf("FAIL mic idle: enabling a running microphone dropped samples\n");
      failures++;
   }
   microphone_driver_stop();
   usleep(50 * 1000);
   before = retro_atomic_load_acquire_size(&cnt_waits);
   usleep(100 * 1000);
   polls  = retro_atomic_load_acquire_size(&cnt_waits) - before;
   if (polls)
   {
      printf("FAIL mic idle: %u polls of a stopped device in 100 ms\n", (unsigned)polls);
      failures++;
   }
   microphone_driver_start();
   if (retro_spsc_read_avail(&the_mic->outgoing_samples))
   {
      printf("FAIL mic idle: a restart kept what was queued before it\n");
      failures++;
   }
   if (!idle_fill(1024))
   {
      printf("FAIL mic idle: the worker did not come back after a restart\n");
      failures++;
   }

   mic_down();
   clocked_mic = saved;
   if (failures == failed)
      printf("mic idle: a stopped device is left alone and nothing old is kept\n");
}

/* A driver reset keeps the core's microphone open on whatever device
 * comes next, which may not deliver the format the last one did. */
static void reset_format_case(void)
{
   microphone_driver_state_t *mic_st = &mic_driver_st;
   unsigned failed = failures, pass;
   for (pass = 0; pass < 2; pass++)
   {
      mdev_float = pass == 0;
      if (!mic_up(32))
      {
         printf("FAIL mic reset: could not bring the microphone up\n");
         failures++;
         continue;
      }
      microphone_driver_deinit(true);
      mdev_float             = !mdev_float;
      mic_st->driver_context = clocked_mic.init();
      mic_st->flags         |= MICROPHONE_DRIVER_FLAG_ACTIVE;
      if (     !microphone_driver_start() || !the_mic->capture_thread
            || !microphone_driver_get_mic_state(the_mic)
            || the_mic->worker_sample_size
                  != (mdev_float ? sizeof(float) : sizeof(int16_t)))
      {
         printf("FAIL mic reset: %s device read %u bytes a sample\n",
               mdev_float ? "a float" : "an int16",
               (unsigned)the_mic->worker_sample_size);
         failures++;
      }
      mic_down();
   }
   mdev_float = false;
   if (failures == failed)
      printf("mic reset: the format is the new device's\n");
}

/* Only the resampler the flush will use is built: none when the device
 * runs at the core's rate, the integer one for an int16 device at
 * another, the float one for a float device. Both paths must deliver samples. */
static void resampler_choice_case(void)
{
   static const struct { unsigned rate; bool fl; bool i16; bool f32; } cases[] = {
      { 0,     false, false, false },
      { 0,     true,  false, false },
      { 44100, false, true,  false },
      { 44100, true,  false, true  }
   };
   unsigned failed = failures;
   size_t c;
   for (c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
   {
      mdev_rate  = cases[c].rate;
      mdev_float = cases[c].fl;
      if (!mic_up(32))
      {
         printf("FAIL mic resampler: could not bring the microphone up\n");
         failures++;
         continue;
      }
      if (     (the_mic->resampler_data_int16 != NULL) != cases[c].i16
            || (the_mic->resampler_data       != NULL) != cases[c].f32)
      {
         printf("FAIL mic resampler: %u Hz %s device built%s%s\n",
               cases[c].rate ? cases[c].rate : CORE_RATE,
               cases[c].fl ? "float" : "int16",
               the_mic->resampler_data_int16 ? " integer" : "",
               the_mic->resampler_data ? " float" : "");
         failures++;
      }
      {
         bool stereo = cases[c].f32 && !sinc_resampler_has_mono(the_mic->resampler_data);
         bool direct = !cases[c].fl && !cases[c].i16;
         if ((direct && (mic_driver_st.arena_float || mic_driver_st.input_frames
                     || mic_driver_st.input_frames_length))
               || (!direct && !stereo && mic_driver_st.input_frames_length !=
                  AUDIO_CHUNK_SIZE_NONBLOCKING * mic_driver_get_sample_size(the_mic))
               || !!mic_driver_st.dual_mono_frames != stereo
               || !!mic_driver_st.dual_mono_frames_int16 != stereo)
            failures++;
      }
      if (cases[c].i16 || cases[c].fl)
      {
         pthread_t dev;
         size_t    per_frame = (size_t)(CORE_RATE / FPS), heard = 0, i, j;
         int16_t   buf[CORE_RATE / 30];
         struct timespec next;
         long      step_ns = (long)(1e9 / FPS);
         core_want_bytes = per_frame * sizeof(int16_t);
         retro_atomic_store_release_int(&dev_running, 1);
         pthread_create(&dev, NULL, dev_thread, NULL);
         clock_gettime(CLOCK_MONOTONIC, &next);
         for (i = 0; i < 30; i++)
         {
            next.tv_nsec += step_ns;
            next.tv_sec  += next.tv_nsec / 1000000000L;
            next.tv_nsec %= 1000000000L;
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
            memset(buf, 0, per_frame * sizeof(int16_t));
            microphone_driver_read(the_mic, buf, per_frame);
            for (j = 0; i >= 10 && j < per_frame; j++)
               if (buf[j])
                  heard++;
         }
         retro_atomic_store_release_int(&dev_running, 0);
         pthread_join(dev, NULL);
         if (!heard)
         {
            printf("FAIL mic resampler: %s path delivered nothing\n",
                  cases[c].fl ? "float" : "integer");
            failures++;
         }
      }
      mic_down();
   }
   mdev_rate  = 0;
   mdev_float = false;
   if (failures == failed)
      printf("mic resampler: only the one the flush uses is built\n");
}

/* The flush's last stage writes the core's samples straight into the
 * outgoing ring, in the one span or two its wrap leaves: at every
 * place the head can be, both fills - narrowed float, and the left of
 * int16 stereo - must leave in the ring exactly what the stage used to
 * produce on its own and copy in, sample for sample, the samples it
 * reports and no more. */
static void double_rate(void *context, struct resampler_data_int16 *data)
{
   size_t i;
   (void)context;
   data->output_frames = data->input_frames * 2;
   for (i = 0; i < data->output_frames; i++)
   {
      data->data_out[2 * i]     = data->data_in[2 * (i / 2)];
      data->data_out[2 * i + 1] = data->data_in[2 * (i / 2) + 1];
   }
}

/* 16-bit at the rate asked for: the device reads straight into the
 * ring, a span at a time, and a full ring still drains it. */
static void direct_read_case(void)
{
   static retro_microphone_t mic;
   static int16_t scratch[256];
   microphone_driver_state_t *mic_st = microphone_state_get_ptr();
   int16_t got[32];
   size_t frames, k;
   unsigned bad = 0;
   int16_t first;

   memset(&mic, 0, sizeof(mic));
   if (!retro_spsc_init(&mic.outgoing_samples, 64))
      abort();
   mic.outgoing_size            = 64;
   mic.effective_params.rate    = 48000;
   mic.actual_params.rate       = 48000;
   mic.worker_sample_size       = sizeof(int16_t);
   mic.microphone_context       = (void*)&mic;
   mic_st->driver               = &clocked_mic;
   mic_st->driver_context       = (void*)&mic;
   mic_st->input_frames         = NULL;
   mic_st->input_frames_length  = 0;

   retro_atomic_store_release_size(&dev_avail, 4096);
   first  = dev_pattern;
   frames = microphone_driver_flush(mic_st, &mic, 16, NULL);
   if (frames != 16 || last_read_buf == scratch)
      bad++;
   if (retro_spsc_read(&mic.outgoing_samples, got, 32) != 32)
      bad++;
   for (k = 0; k < 16; k++)
      if (got[k] != (int16_t)(first + 1 + k))
         bad++;

   /* The next 24 frames cross the end of the 32-frame ring. Each
    * backend read must stop at the end of its borrowed span. */
   first = dev_pattern;
   if (microphone_driver_flush(mic_st, &mic, 24, NULL) != 16
         || microphone_driver_flush(mic_st, &mic, 8, NULL) != 8
         || retro_spsc_read(&mic.outgoing_samples, got, 48) != 48)
      bad++;
   for (k = 0; k < 24; k++)
      if (got[k] != (int16_t)(first + 1 + k))
         bad++;

   /* Without a worker the backend can borrow the core buffer. */
   mic.flags = MICROPHONE_FLAG_ACTIVE | MICROPHONE_FLAG_ENABLED;
   mic_st->flags = MICROPHONE_DRIVER_FLAG_ACTIVE;
   first = dev_pattern;
   if (microphone_driver_read(&mic, got, 16) != 16 || last_read_buf != got
         || retro_spsc_read_avail(&mic.outgoing_samples))
      bad++;
   for (k = 0; k < 16; k++)
      if (got[k] != (int16_t)(first + 1 + k))
         bad++;

   /* Float capture needs staging, but conversion must bypass the ring.
    * Limit staging to five frames to exercise successive short slices. */
   {
      float input[5];
      size_t head = retro_atomic_load_relaxed_size(&mic.outgoing_samples.head);
      mdev_float = true;
      mic.flags |= MICROPHONE_FLAG_USE_FLOAT;
      mic.worker_sample_size = sizeof(float);
      mic_st->input_frames = input;
      mic_st->input_frames_length = sizeof(input);
      retro_atomic_store_release_size(&dev_avail, 17 * sizeof(float));
      got[0] = got[18] = -1;
      if (microphone_driver_read(&mic, got + 1, 17) != 17
            || last_read_buf != input || got[0] != -1 || got[18] != -1
            || retro_atomic_load_relaxed_size(&mic.outgoing_samples.head) != head)
         bad++;
      for (k = 1; k <= 17; k++)
         if (got[k] != 8192)
            bad++;
      mdev_float = false;
      mic.flags &= ~MICROPHONE_FLAG_USE_FLOAT;
      mic.worker_sample_size = sizeof(int16_t);
      mic_st->input_frames = NULL;
      mic_st->input_frames_length = 0;
   }

   /* Silence on stall must preserve the prefix ahead of the next read. */
   first = dev_pattern;
   retro_atomic_store_release_size(&dev_avail, 10);
   if (microphone_driver_read(&mic, got, 16) != 16
         || retro_spsc_read_avail(&mic.outgoing_samples) != 10)
      bad++;
   for (k = 0; k < 16; k++)
      if (got[k])
         bad++;
   retro_atomic_store_release_size(&dev_avail, 22);
   if (microphone_driver_read(&mic, got, 16) != 16)
      bad++;
   for (k = 0; k < 16; k++)
      if (got[k] != (int16_t)(first + 1 + k))
         bad++;
   /* The first half goes to the core and only the surplus goes
    * through the ring. Reading that surplus needs no device call. */
   {
      int16_t input[32], output[64];
      size_t head = retro_atomic_load_relaxed_size(&mic.outgoing_samples.head);
      mic_st->input_frames = scratch;
      mic_st->input_frames_length = sizeof(scratch);
      mic_st->dual_mono_frames_int16 = input;
      mic_st->resampled_frames_int16 = output;
      mic_st->resampled_frames_int16_length = sizeof(output);
      mic.actual_params.rate = 24000;
      mic.resampler_data_int16 = &mic;
      mic.resampler_int16_process = double_rate;
      retro_atomic_store_release_size(&dev_avail, 32);
      first = dev_pattern;
      if (microphone_driver_read(&mic, got, 16) != 16
            || retro_atomic_load_relaxed_size(&mic.outgoing_samples.head) - head != 32
            || retro_spsc_read_avail(&mic.outgoing_samples) != 32)
         bad++;
      last_read_buf = NULL;
      if (microphone_driver_read(&mic, got + 16, 16) != 16 || last_read_buf)
         bad++;
      for (k = 0; k < 32; k++)
         if (got[k] != (int16_t)(first + 1 + k / 2))
            bad++;
      mic.actual_params.rate = 48000;
      mic.resampler_data_int16 = NULL;
      mic.resampler_int16_process = NULL;
      mic_st->dual_mono_frames_int16 = NULL;
      mic_st->resampled_frames_int16 = NULL;
      mic_st->resampled_frames_int16_length = 0;
   }
   if (microphone_driver_read(&mic, got, SIZE_MAX / sizeof(*got) + 1) != -1)
      bad++;
   /* Muted, the device is emptied through the core's buffer, which is
    * silence when it comes back, and is not waited on. */
   {
      size_t empty = retro_atomic_load_acquire_size(&cnt_waits_empty);
      runloop_state_get_ptr()->flags |= RUNLOOP_FLAG_FASTMOTION;
      retro_atomic_store_release_size(&dev_avail, 200);
      got[0] = 1;
      if (microphone_driver_read(&mic, got, 16) != 16
            || retro_atomic_load_acquire_size(&dev_avail)
            || microphone_driver_read(&mic, got, 16) != 16
            || retro_atomic_load_acquire_size(&cnt_waits_empty) != empty)
         bad++;
      for (k = 0; k < 16; k++)
         if (got[k])
            bad++;
      runloop_state_get_ptr()->flags &= ~RUNLOOP_FLAG_FASTMOTION;
   }
   mic_st->flags = 0;

   /* The ring full: read into the frontend's buffer, the device drained */
   retro_spsc_write(&mic.outgoing_samples, got, 32);
   retro_spsc_write(&mic.outgoing_samples, got, 32);
   retro_atomic_store_release_size(&dev_avail, 32);
   microphone_driver_flush(mic_st, &mic, 16, NULL);
   if (last_read_buf != scratch
         || retro_atomic_load_acquire_size(&dev_avail) != 0)
      bad++;

   /* No spare staging on a fresh direct open. A full ring must leave
    * the device alone until the consumer makes room. */
   mic_st->input_frames = NULL;
   mic_st->input_frames_length = 0;
   retro_atomic_store_release_size(&dev_avail, 32);
   last_read_buf = NULL;
   if (microphone_driver_flush(mic_st, &mic, 16, NULL) || last_read_buf
         || retro_atomic_load_acquire_size(&dev_avail) != 32)
      bad++;

   /* The second slice must start immediately after the first. */
   {
      int16_t batch[AUDIO_CHUNK_SIZE_NONBLOCKING + 1];
      retro_spsc_free(&mic.outgoing_samples);
      mic.outgoing_size = sizeof(batch);
      if (!retro_spsc_init(&mic.outgoing_samples, sizeof(batch)))
         abort();
      mic_st->flags = MICROPHONE_DRIVER_FLAG_ACTIVE;
      retro_atomic_store_release_size(&dev_avail, sizeof(batch));
      first = dev_pattern;
      if (microphone_driver_read(&mic, batch, AUDIO_CHUNK_SIZE_NONBLOCKING + 1)
               != AUDIO_CHUNK_SIZE_NONBLOCKING + 1
            || last_read_buf != batch + AUDIO_CHUNK_SIZE_NONBLOCKING)
         bad++;
      for (k = 0; k <= AUDIO_CHUNK_SIZE_NONBLOCKING; k++)
         if (batch[k] != (int16_t)(first + 1 + k))
            bad++;
      mic_st->flags = 0;
   }

   mic_st->driver         = NULL;
   mic_st->driver_context = NULL;
   mic_st->input_frames   = NULL;
   retro_spsc_free(&mic.outgoing_samples);
   if (bad)
   {
      printf("FAIL: %u checks of the direct read\n", bad);
      failures++;
   }
   else
      printf("mic direct read: ring wrap, stalls and full-ring handling\n");
}

static void enqueue_case(void)
{
   retro_microphone_t mic;
   float   fin[64], stereo[128];
   int16_t sin_[128], want[64], got[64], junk[64];
   unsigned bad = 0, at, n, k;

   for (k = 0; k < 64; k++)
      fin[k] = (float)sin((double)k * 0.7) * 1.3f; /* past full scale too */
   for (k = 0; k < 128; k++)
      sin_[k] = (int16_t)((k & 1) ? -7 * (int)k : 300 * (int)k - 9000);
   for (k = 0; k < 64; k++)
   {
      stereo[2 * k] = fin[k];
      stereo[2 * k + 1] = -fin[k];
   }
   memset(junk, 0, sizeof(junk));
   for (at = 0; at < 64; at += 2)
      for (n = 0; n <= 32; n += 3)
      {
         int fill;
         for (fill = 0; fill < 3; fill++)
         {
            size_t sent;
            memset(&mic, 0, sizeof(mic));
            if (!retro_spsc_init(&mic.outgoing_samples, 64))
               abort();
            mic.outgoing_size = 64;
            /* the head moved round to @at, the ring empty again */
            retro_spsc_write(&mic.outgoing_samples, junk, at);
            retro_spsc_read(&mic.outgoing_samples, junk, at);
            if (fill != 1)
               convert_float_to_s16(want, fin, n);
            else
               for (k = 0; k < n; k++)
                  want[k] = sin_[k << 1];
            sent = microphone_enqueue(&mic, fill == 0 ? (const void*)fin
                  : fill == 1 ? (const void*)sin_ : (const void*)stereo, n,
                  fill == 0 ? MIC_FILL_FLOAT : fill == 1 ? MIC_FILL_LEFT_S16 : MIC_FILL_LEFT_FLOAT);
            if (     sent != n
                  || retro_spsc_read_avail(&mic.outgoing_samples) != n * sizeof(int16_t)
                  || retro_spsc_read(&mic.outgoing_samples, got, n * sizeof(int16_t))
                        != n * sizeof(int16_t)
                  || memcmp(got, want, n * sizeof(int16_t)))
               bad++;
            if (fill)
            {
               size_t split;
               mic.outgoing_size = 64;
               for (split = 1; split <= n; split++)
               {
                  size_t tail = (n - split) * sizeof(*got);
                  memset(got, 0, sizeof(got));
                  sent = microphone_resampled_output(&mic,
                        fill == 1 ? (const void*)sin_ : (const void*)stereo, n,
                        fill == 1 ? MIC_FILL_LEFT_S16 : MIC_FILL_LEFT_FLOAT,
                        got, split);
                  if (sent != split || retro_spsc_read_avail(&mic.outgoing_samples) != tail
                        || retro_spsc_read(&mic.outgoing_samples, got + split, tail) != tail
                        || memcmp(got, want, n * sizeof(*got)))
                     bad++;
               }
            }
            if (microphone_enqueue(&mic, sin_, 25, MIC_FILL_LEFT_S16) != 25
                  || microphone_enqueue(&mic, sin_, 12, MIC_FILL_LEFT_S16) != 7
                  || microphone_enqueue(&mic, sin_, 1, MIC_FILL_LEFT_S16)
                  || retro_spsc_read(&mic.outgoing_samples, got, 64) != 64)
               bad++;
            /* Limit a 64-byte ring to 46 bytes, leaving seven frames
             * after a 16-frame prefix. Exercise partial and full writes. */
            mic.outgoing_size = 46;
            if (retro_spsc_write(&mic.outgoing_samples, junk, 32) != 32
                  || microphone_enqueue(&mic, sin_, 12, MIC_FILL_LEFT_S16) != 7
                  || microphone_enqueue(&mic, sin_, 1, MIC_FILL_LEFT_S16)
                  || retro_spsc_read(&mic.outgoing_samples, got, 46) != 46)
               bad++;
            for (k = 0; k < 7; k++)
               if (got[16 + k] != sin_[2 * k])
                  bad++;
            retro_spsc_free(&mic.outgoing_samples);
         }
      }
   if (bad)
   {
      printf("FAIL: %u enqueues differ from what the stage produced\n", bad);
      failures++;
   }
   else
      printf("mic enqueue: every head position, both fills, the ring holds what the stage produced\n");
}

/* An oversized request must still expand at most one capture slice.
 * Leave the resampler unset to inspect its dual-mono input directly. */
static void capture_slice_case(void)
{
   microphone_driver_state_t st = {0};
   retro_microphone_t mic = {0};
   size_t n = AUDIO_CHUNK_SIZE_NONBLOCKING;
   unsigned pass;

   /* Reopen at a different rate, then reuse the larger allocation. */
   if (!mic_driver_allocate_frames(&st, false, sizeof(int16_t))
         || st.input_frames_length != n * sizeof(int16_t)
         || !mic_driver_allocate_frames(&st, false, sizeof(float))
         || st.input_frames_length != n * sizeof(float)
         || !st.input_frames
         || st.dual_mono_frames || st.resampled_frames
         || !mic_driver_allocate_frames(&st, true, sizeof(int16_t))
         || st.dual_mono_frames || !st.dual_mono_frames_int16
         || !mic_driver_allocate_frames(&st, true, sizeof(float))
         || !mic_driver_allocate_frames(&st, true, sizeof(int16_t))
         || !mic_driver_allocate_frames(&st, false, sizeof(float))
         || !st.dual_mono_frames || !st.resampled_frames
         || !retro_spsc_init(&mic.outgoing_samples, 64))
      abort();
   st.driver = &clocked_mic;
   st.driver_context = mic.microphone_context = (void*)&mic;
   mic.outgoing_size = 64;
   mic.actual_params.rate = 44100;
   mic.effective_params.rate = 48000;
   for (pass = 0; pass < 2; pass++)
   {
      size_t bytes = pass ? sizeof(float) : sizeof(int16_t);
      size_t last = 2 * n - 1;
      float expected;
      mdev_float = pass != 0;
      mic.worker_sample_size = bytes;
      retro_atomic_store_release_size(&dev_avail, (n + 1) * bytes);
      microphone_driver_flush(&st, &mic, n + 1, NULL);
      expected = pass ? 0.25f : dev_pattern * (1.0f / 32768.0f);
      if (retro_atomic_load_acquire_size(&dev_avail) != bytes
            || st.dual_mono_frames[last] != expected
            || st.dual_mono_frames[last - 1] != expected)
      {
         printf("FAIL mic capture slice (%u-byte samples)\n", (unsigned)bytes);
         failures++;
      }
   }
   mdev_float = false;
   retro_spsc_free(&mic.outgoing_samples);
   memalign_free(st.arena_float);
}

struct capture_loan
{
   void *data;
   size_t bytes;
};

static const void *capture_borrow(void *ctx, size_t len)
{
   struct capture_loan *loan = (struct capture_loan*)ctx;
   return len <= loan->bytes ? loan->data : NULL;
}

static const void *capture_borrow_some(void *ctx, size_t *len)
{
   struct capture_loan *loan = (struct capture_loan*)ctx;
   *len = MIN(*len, loan->bytes);
   return *len ? loan->data : NULL;
}

static void capture_release(void *ctx, size_t len)
{
   struct capture_loan *loan = (struct capture_loan*)ctx;
   if (!len || len != loan->bytes)
      abort();
   memset(loan->data, 0, len);
   loan->bytes = 0;
}

static void capture_loan_case(void)
{
   microphone_driver_t driver = clocked_mic;
   microphone_driver_state_t st = {0};
   retro_microphone_t mic = {0};
   float scratch[32], samples[16];
   int16_t mono[24], stereo[48], ref_out[128], got[64];
   struct capture_loan loan = {samples, sizeof(samples)};
   void *ref = sinc_resampler_int16_init(2.0, SINC_INT16_QUALITY_NORMAL);
   unsigned i, pass;
   driver.borrow_read = capture_borrow;
   driver.release_read = capture_release;
   st.driver = &driver;
   st.driver_context = mic.microphone_context = &loan;
   st.input_frames = scratch;
   st.input_frames_length = sizeof(scratch);
   mic.worker_sample_size = sizeof(float);
   mic.actual_params.rate = mic.effective_params.rate = 48000;
   mic.outgoing_size = 64;
   if (!ref || !retro_spsc_init(&mic.outgoing_samples, 64))
      abort();

   last_read_buf = NULL;
   for (i = 0; i < 16; i++)
      samples[i] = 0.5f;
   if (microphone_driver_flush(&st, &mic, 16, got) != 16
         || last_read_buf || loan.bytes || got[0] != 16384 || got[15] != 16384)
      failures++;
   /* A short loan leaves the normal partial read in charge. */
   loan.bytes = sizeof(float);
   mdev_float = true;
   retro_atomic_store_release_size(&dev_avail, 4 * sizeof(float));
   if (microphone_driver_flush(&st, &mic, 16, got) != 4
         || last_read_buf != scratch || loan.bytes != sizeof(float))
      failures++;
   mdev_float = false;
   last_read_buf = NULL;
   driver.borrow_read_some = capture_borrow_some;
   samples[0] = 0.25f;
   if (microphone_driver_flush(&st, &mic, 16, got) != 1
         || last_read_buf || loan.bytes || got[0] != 8192)
      failures++;
   driver.borrow_read_some = NULL;

   mic.worker_sample_size = sizeof(int16_t);
   mic.actual_params.rate = 24000;
   mic.resampler_int16_process = sinc_resampler_int16_process;
   mic.resampler_data_int16 = sinc_resampler_int16_init_capture(
         2.0, SINC_INT16_QUALITY_NORMAL, 0);
   if (!mic.resampler_data_int16)
      abort();
   for (pass = 0; pass < 12; pass++)
   {
      struct resampler_data_int16 data = {0};
      size_t direct = pass & 1 ? 24 : 0;
      size_t queued;
      for (i = 0; i < 24; i++)
         mono[i] = stereo[2*i] = stereo[2*i+1] = (int16_t)((pass*24+i)*7919);
      data.input_frames = 24;
      data.ratio = 2.0;
      data.data_in = stereo;
      data.data_out = ref_out;
      sinc_resampler_int16_process(ref, &data);
      queued = MIN(32, data.output_frames - direct);
      loan.data = mono;
      loan.bytes = sizeof(mono);
      if (microphone_driver_flush(&st, &mic, 24, direct ? got : NULL)
               != (direct ? direct : queued) || loan.bytes
            || retro_spsc_read(&mic.outgoing_samples, got + direct,
                  queued * sizeof(*got)) != queued * sizeof(*got))
         abort();
      for (i = 0; i < direct + queued; i++)
         if (got[i] != ref_out[2*i])
            failures++;
   }
   sinc_resampler_int16_free(ref);
   sinc_resampler_int16_free(mic.resampler_data_int16);
   retro_spsc_free(&mic.outgoing_samples);
}

static unsigned int16_mono_compare(double ratio, void *ref, void *state,
      void (*process)(void*, struct resampler_data_int16*), void (*release)(void*))
{
   retro_microphone_t mic = {0};
   int16_t mono[257], stereo[514], out[2100], got[64];
   unsigned i, pass, bad = 0;

   mic.resampler_int16_process = process;
   mic.resampler_data_int16 = state;
   mic.outgoing_size = 64;
   if (!ref || !mic.resampler_data_int16 || !retro_spsc_init(&mic.outgoing_samples, 64))
      abort();
   for (pass = 0; pass < 160; pass++)
   {
      struct resampler_data_int16 data;
      size_t cap = pass % 17;
      size_t direct, queued, sent;
      bool discard = process == sinc_resampler_int16_process && pass % 7 == 0;
      data.input_frames = discard && (pass & 1) ? 257 : 1 + pass % 31;
      for (i = 0; i < data.input_frames; i++)
         mono[i] = stereo[2*i] = stereo[2*i+1] = (int16_t)((pass * 31 + i) * 7919);
      data.data_in = stereo;
      data.data_out = out;
      data.output_frames = 0;
      data.ratio = ratio;
      process(ref, &data);
      if (discard)
      {
         const int16_t *input = mono;
         size_t frames = data.input_frames;
         if (sinc_resampler_int16_mono(state, &input, &frames, ratio, NULL, 0)
               || input || frames)
            bad++;
         continue;
      }
      direct = MIN(cap, data.output_frames);
      queued = MIN(32, data.output_frames - direct);
      sent = microphone_resample_mono(&mic, mono, data.input_frames, data.ratio, cap ? got : NULL, cap);
      if (sent != (cap ? direct : queued)
            || retro_spsc_read_avail(&mic.outgoing_samples) != queued * sizeof(*got)
            || retro_spsc_read(&mic.outgoing_samples, got + direct, queued * sizeof(*got))
                  != queued * sizeof(*got))
         bad++;
      for (i = 0; i < direct + queued; i++)
         if (got[i] != out[2*i])
            bad++;
   }
   retro_spsc_free(&mic.outgoing_samples);
   release(ref);
   release(state);
   return bad;
}

static unsigned sinc_mono_compare(double ratio, enum sinc_int16_quality quality)
{
   return int16_mono_compare(ratio, sinc_resampler_int16_init(ratio, quality),
         sinc_resampler_int16_init_capture(ratio, quality, (unsigned)cpu_features_get()),
         sinc_resampler_int16_process, sinc_resampler_int16_free);
}

static unsigned float_mono_compare(const retro_resampler_t *driver,
      double ratio, enum resampler_quality quality, unsigned mask)
{
   retro_microphone_t mic = {0};
   void *ref = driver->init(NULL, ratio, quality, mask);
   float mono[31], stereo[62], out[256];
   int16_t got[64];
   unsigned i, pass, bad = 0;

   mic.resampler = driver;
   mic.resampler_data = driver == &sinc_resampler
         ? sinc_resampler_init_capture(ratio, quality, mask)
         : driver->init(NULL, ratio, quality, mask);
   if (!ref || !mic.resampler_data)
      abort();
#if defined(HAVE_CC_RESAMPLER) && !defined(_MIPS_ARCH_ALLEGREX)
   if (driver == &CC_resampler)
   {
      bool expected = ratio < 0.75;
#if !defined(CC_RESAMPLER_PRECISION) || CC_RESAMPLER_PRECISION <= 4
#if defined(__SSE__) && defined(__SSE2__) && !(defined(__FAST_MATH__) && defined(__FMA__))
      if ((mask & RESAMPLER_SIMD_SSE) && (mask & RESAMPLER_SIMD_SSE2))
         expected = true;
#elif (defined(AUDIO_HAVE_NEON) || defined(HAVE_NEON)) && !(defined(__clang__) && defined(__FAST_MATH__) && defined(__ARM_FEATURE_FMA))
      if (mask & RESAMPLER_SIMD_NEON)
         expected = true;
#endif
#endif
      if (cc_resampler_has_mono(mic.resampler_data) != expected)
         bad++;
   }
#endif
   if (!microphone_uses_mono_resampler(&mic, sizeof(float)))
   {
      driver->free(ref);
      driver->free(mic.resampler_data);
      return bad;
   }
   mic.outgoing_size = 64;
   if (!retro_spsc_init(&mic.outgoing_samples, 64))
      abort();
   for (pass = 0; pass < 160; pass++)
   {
      struct resampler_data data = {0};
      size_t cap = pass % 17;
      size_t direct, queued, sent;
      for (i = 0; i < 31; i++)
         mono[i] = stereo[2*i] = stereo[2*i+1] = (int16_t)((pass * 31 + i) * 7919) / 30000.0f;
      data.data_in = stereo;
      data.data_out = out;
      data.input_frames = 1 + pass % 31;
      data.output_frames = 0;
      data.ratio = ratio;
      driver->process(ref, &data);
      /* Drop a complete batch, including downsampling cases with no
       * output ticks. The next batch must still match stereo history. */
      if (driver == &sinc_resampler && pass % 7 == 0)
      {
         const float *input = mono;
         size_t frames = data.input_frames;
         if (sinc_resampler_float_mono_s16(mic.resampler_data, &input,
                  &frames, ratio, NULL, 0) || input || frames)
            bad++;
         continue;
      }
      direct = MIN(cap, data.output_frames);
      queued = MIN(32, data.output_frames - direct);
      sent = microphone_resample_mono(&mic, mono, data.input_frames, data.ratio, cap ? got : NULL, cap);
      if (sent != (cap ? direct : queued)
            || retro_spsc_read_avail(&mic.outgoing_samples) != queued * sizeof(*got)
            || retro_spsc_read(&mic.outgoing_samples, got + direct, queued * sizeof(*got))
                  != queued * sizeof(*got))
         bad++;
      for (i = 0; i < direct + queued; i++)
         if (got[i] != audio_float_to_s16_sat(out[2*i]))
            bad++;
   }
   retro_spsc_free(&mic.outgoing_samples);
   driver->free(ref);
   driver->free(mic.resampler_data);

   return bad;
}

static unsigned sinc_float_compare(double ratio, enum resampler_quality quality,
      unsigned mask)
{
   return float_mono_compare(&sinc_resampler, ratio, quality, mask);
}

#ifdef HAVE_CC_RESAMPLER
static void cc_mono_case(void)
{
   static const double rates[] = { 0.125, 1.0 / 3, 0.749, 0.75, 48000.0 / 44100, 3.75 };
   unsigned i, bad = 0;
   for (i = 0; i < sizeof(rates) / sizeof(rates[0]); i++)
      bad += int16_mono_compare(rates[i], cc_resampler_int16_init(rates[i]),
            cc_resampler_int16_init(rates[i]), cc_resampler_int16_process,
            cc_resampler_int16_free);
   mdev_rate = 44100;
   mdev_resampler = "cc";
   if (!mic_up(32))
      abort();
   if (the_mic->resampler_int16_process != cc_resampler_int16_process
         || mic_driver_st.dual_mono_frames_int16
         || mic_driver_st.input_frames_length != AUDIO_CHUNK_SIZE_NONBLOCKING * sizeof(int16_t))
      bad++;
   mic_down();
#ifndef _MIPS_ARCH_ALLEGREX
   for (i = 0; i < sizeof(rates) / sizeof(rates[0]); i++)
   {
      bad += float_mono_compare(&CC_resampler, rates[i], RESAMPLER_QUALITY_NORMAL, 0);
      bad += float_mono_compare(&CC_resampler, rates[i], RESAMPLER_QUALITY_NORMAL,
            (unsigned)cpu_features_get());
   }
   bad += float_mono_compare(&CC_resampler, 1.5, RESAMPLER_QUALITY_NORMAL,
         (unsigned)cpu_features_get() & ~(RESAMPLER_SIMD_SSE2 | RESAMPLER_SIMD_NEON));
   mdev_float = true;
   mdev_rate = 96000;
   if (!mic_up(32))
      abort();
   if (the_mic->resampler != &CC_resampler || mic_driver_st.dual_mono_frames
         || mic_driver_st.input_frames_length != AUDIO_CHUNK_SIZE_NONBLOCKING * sizeof(float))
      bad++;
   mic_down();
   mdev_float = false;
#endif
   mdev_rate = 0;
   mdev_resampler = "sinc";
   if (bad)
      failures++;
   printf("mic CC mono: %u mismatches\n", bad);
}
#endif

static void sinc_mono_case(void)
{
   static const unsigned features[] = {
      RESAMPLER_SIMD_SSE, RESAMPLER_SIMD_AVX, RESAMPLER_SIMD_AVX512,
      RESAMPLER_SIMD_NEON
   };
   unsigned q, bad = 0;
   unsigned mask = (unsigned)cpu_features_get();
   for (q = RESAMPLER_QUALITY_LOWEST; q <= RESAMPLER_QUALITY_NORMAL; q++)
   {
      enum resampler_quality quality = (enum resampler_quality)q;
      bad += sinc_float_compare(0.125, quality, mask);
      bad += sinc_float_compare(0.5, quality, mask);
      bad += sinc_float_compare(48000.0 / 44100, quality, mask);
      bad += sinc_float_compare(3.75, quality, mask);
   }
   /* A zero feature mask selects the C kernels even on SIMD hosts. */
   for (q = RESAMPLER_QUALITY_LOWEST; q <= RESAMPLER_QUALITY_HIGHEST; q++)
   {
      enum resampler_quality quality = (enum resampler_quality)q;
      bad += sinc_float_compare(0.5, quality, 0);
      bad += sinc_float_compare(48000.0 / 44100, quality, 0);
      bad += sinc_float_compare(3.75, quality, 0);
   }
   /* Exercise each available tier, including the eight-tap tails of
    * the 72- and 296-tap filters and planar history across short reads. */
   for (q = 0; q < sizeof(features) / sizeof(features[0]); q++)
   {
      unsigned feature = features[q];
      if (mask & feature)
      {
         bad += sinc_float_compare(0.5, RESAMPLER_QUALITY_HIGHER, feature);
         bad += sinc_float_compare(0.9, RESAMPLER_QUALITY_HIGHER, feature);
         bad += sinc_float_compare(3.75, RESAMPLER_QUALITY_HIGHER, feature);
         bad += sinc_float_compare(0.875, RESAMPLER_QUALITY_HIGHEST, feature);
         bad += sinc_float_compare(3.75, RESAMPLER_QUALITY_HIGHEST, feature);
      }
   }
   for (q = 0; q <= SINC_INT16_QUALITY_HIGHEST; q++)
   {
      enum sinc_int16_quality quality = (enum sinc_int16_quality)q;
      bad += sinc_mono_compare(1.0 / 3, quality);
      bad += sinc_mono_compare(48000.0 / 44100, quality);
      bad += sinc_mono_compare(3.75, quality);
   }
   if (bad)
      failures++;
   printf("mic sinc mono: %u mismatches\n", bad);
}

#ifdef HAVE_NEAREST_RESAMPLER
static void nearest_mono_case(void)
{
   static const double ratios[] = { 2.0, 0.25, 48000.0 / 44100, 3.75, 0.8 };
   retro_microphone_t mic = {0};
   void *ref = nearest_resampler_int16_init();
   int16_t mono[31], stereo[62], out[256], got[64];
   unsigned i, pass, bad = 0;

   mic.resampler_data_int16 = nearest_resampler_int16_init();
   mic.outgoing_size = 64;
   if (!ref || !mic.resampler_data_int16 || !retro_spsc_init(&mic.outgoing_samples, 64))
      abort();
   for (pass = 0; pass < 160; pass++)
   {
      struct resampler_data_int16 data;
      size_t cap = pass % 17;
      size_t direct, queued, sent;
      for (i = 0; i < 31; i++)
         mono[i] = stereo[2*i] = stereo[2*i+1] = (int16_t)(pass * 31 + i);
      data.data_in = stereo;
      data.data_out = out;
      data.input_frames = 31;
      data.output_frames = 0;
      data.ratio = ratios[pass % 5];
      nearest_resampler_int16_process(ref, &data);
      direct = MIN(cap, data.output_frames);
      queued = MIN(32, data.output_frames - direct);
      sent = microphone_resample_mono(&mic, mono, 31, data.ratio, cap ? got : NULL, cap);
      if (sent != (cap ? direct : queued)
            || retro_spsc_read_avail(&mic.outgoing_samples) != queued * sizeof(*got)
            || retro_spsc_read(&mic.outgoing_samples, got + direct, queued * sizeof(*got))
                  != queued * sizeof(*got))
         bad++;
      for (i = 0; i < direct + queued; i++)
         if (got[i] != out[2*i])
            bad++;
   }
   retro_spsc_free(&mic.outgoing_samples);
   nearest_resampler_int16_free(ref);
   nearest_resampler_int16_free(mic.resampler_data_int16);

   {
      float src[31], pair[62], result[256];
      mic.resampler_data_int16 = NULL;
      mic.resampler_data = nearest_resampler.init(NULL, 1.0, 0, 0);
      ref = nearest_resampler.init(NULL, 1.0, 0, 0);
      if (!ref || !mic.resampler_data || !retro_spsc_init(&mic.outgoing_samples, 64))
         abort();
      for (pass = 0; pass < 160; pass++)
      {
         struct resampler_data data = {0};
         size_t cap = pass % 17;
         size_t direct, queued, sent;
         for (i = 0; i < 31; i++)
            src[i] = pair[2*i] = pair[2*i+1] =
                  ((int)((i * 13 + pass) % 39) - 19) * 0.0625f + 0.5f / 32768;
         data.data_in = pair;
         data.data_out = result;
         data.input_frames = 31;
         data.ratio = ratios[pass % 5];
         nearest_resampler.process(ref, &data);
         direct = MIN(cap, data.output_frames);
         queued = MIN(32, data.output_frames - direct);
         sent = microphone_resample_mono(&mic, src, 31, data.ratio, cap ? got : NULL, cap);
         if (sent != (cap ? direct : queued)
               || retro_spsc_read_avail(&mic.outgoing_samples) != queued * sizeof(*got)
               || retro_spsc_read(&mic.outgoing_samples, got + direct, queued * sizeof(*got))
                     != queued * sizeof(*got))
            bad++;
         for (i = 0; i < direct + queued; i++)
            if (got[i] != audio_float_to_s16_sat(result[2*i]))
               bad++;
      }
      retro_spsc_free(&mic.outgoing_samples);
      nearest_resampler.free(ref);
      nearest_resampler.free(mic.resampler_data);
   }

   mdev_rate = 44100;
   mdev_resampler = "nearest";
   if (!mic_up(32))
      abort();
   if (the_mic->resampler_int16_process != nearest_resampler_int16_process
         || mic_driver_st.dual_mono_frames_int16
         || mic_driver_st.input_frames_length != AUDIO_CHUNK_SIZE_NONBLOCKING * sizeof(int16_t))
      bad++;
   mic_down();
   mdev_float = true;
   if (!mic_up(32))
      abort();
   if (the_mic->resampler != &nearest_resampler || mic_driver_st.dual_mono_frames
         || mic_driver_st.input_frames_length != AUDIO_CHUNK_SIZE_NONBLOCKING * sizeof(float))
      bad++;
   mic_down();
   mdev_float = false;
   mdev_rate = 0;
   mdev_resampler = "sinc";
   if (bad)
      failures++;
   printf("mic nearest mono: %u mismatches\n", bad);
}
#endif

int main(int argc, char **argv)
{
   static const unsigned sweep[] = { 8, 16, 32, 64 };
   double seconds = (argc > 1) ? atof(argv[1]) : 3.0;
   size_t i;

   if (!(lat_us = (retro_time_t*)malloc(MAX_SAMPLES * sizeof(retro_time_t))))
      return 1;

   enqueue_case();
   convert_float_to_s16_init_simd();
   enqueue_case();
   direct_read_case();
   capture_slice_case();
   capture_loan_case();

   printf("threaded microphone capture against a clocked device,"
         " %.0f s per setting, %g fps core\n", seconds, FPS);
   printf("  device                     | park conditions held      |"
         " core read us          | padding\n");
   printf("   lat     reads  waits  empty| worker  core   both (n)   |"
         "    p50    p99     max |\n");
   for (i = 0; i < sizeof(sweep) / sizeof(sweep[0]); i++)
      run_one(sweep[i], seconds);

   free(lat_us);
   teardown_case();
   empty_probe_case();
   float_block_loan_case();
   resume_case();
   away_case();
   idle_case();
   stall_case();
   lost_case();
   reset_format_case();
   resampler_choice_case();
   sinc_mono_case();
#ifdef HAVE_CC_RESAMPLER
   cc_mono_case();
#endif
#ifdef HAVE_NEAREST_RESAMPLER
   nearest_mono_case();
#endif
   printf("mic handshake: baseline taken\n");
   return failures ? 1 : 0;
}
