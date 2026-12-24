/* The threaded audio pipeline against a device with a clock.
 *
 * Every other pipeline harness answers a contract question with a
 * scripted device: it takes what it is given, when it is asked. That
 * cannot show an underrun, because nothing in it runs to a clock. This
 * one does. The device drains its ring in real time, a period at a
 * time, and counts the pulls that found less than a period there -
 * which is what a buzz is.
 *
 * The fixture is the reported CoreAudio configuration on a MacBook Pro:
 * 48 kHz stereo float out, a ring of the latency setting, a HAL IO
 * period of a quarter of that ring, a core publishing one video frame's
 * worth of int16 at a time, Audio Sync on and rate control on. The
 * driver's write, its lend pair, wait_writable and render callback
 * are modelled on coreaudio.c rather than simplified: whole frames
 * only, a semaphore the callback signals, a bounded wait, the flush
 * writing into the lent ring. NO_LEND=1 takes the staged write()
 * instead.
 *
 * Sweeping the latency setting is the point. If the underruns fall off
 * a cliff somewhere, that number is the pipeline's real floor and can
 * be compared against the one measured by ear on hardware.
 *
 * Then the same device with Audio Sync as the only pacer, the core
 * blocking in the publish, against the display-paced core, with
 * audio_pipeline_fill_cap off and on: what each publish waits behind.
 * Then display-paced against the frame-synchronous path's setpoint;
 * rate control with audio the only clock, inline and threaded, and
 * with a present that blocks behind the runloop's back; and Audio
 * Sync off, display-paced, the pipe deep and shallow; and the second
 * after fast-forward or a pause, which FF_EXIT_ONLY runs alone.
 * PACED_ONLY=1 runs those lanes alone; PACED_ONLY=audio_paced, setpoint,
 * rate_control, sync_off, pass, low_latency, setting or ff_exit just that
 * one; audio_paced_16, _32
 * or _64, setpoint_16, _32 or _64 and rate_control_32 or _64 one device
 * latency of it, and ff_exit_1 to _5 one of its five transitions, so CI
 * can run every setting at once. PACED_ONLY=sweep is the latency sweep
 * alone and PACED_ONLY=stall the stall, so 'make check' runs the whole
 * of it that way too. A name that matches nothing fails.
 * JITTER_US makes the display-paced core up to that late on each frame,
 * its schedule kept.
 *
 * A sanitized build does not measure the clock: the sanitizer's
 * slowdown starves the consumer whatever the pipe does. It runs every
 * lane once, for the sanitizer's own report, and the lane's findings
 * are printed and not counted.
 *
 * Includes audio/audio_driver.c so the shipping producer and consumer
 * run.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <time.h>
#ifdef __linux__
#include <fcntl.h>
#include <sys/syscall.h>
#endif

#include <boolean.h>
#include <retro_atomic.h>

#include "../../../audio/audio_driver.c"

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define CLOCK_MEASURED 0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define CLOCK_MEASURED 0
#endif
#endif
#ifndef CLOCK_MEASURED
#define CLOCK_MEASURED 1
#endif
/* Runs a lane gets to come out clean; one where the clock is not
 * measured */
#define TRIES(n) (CLOCK_MEASURED ? (n) : 1)

#define OUT_RATE      48000
#define CORE_RATE     48000
#define FPS           60.0
#define CHANNELS      2

/* --- the device ------------------------------------------------------ */

static float              *dev_ring;
static size_t              dev_usable;      /* samples the ring may hold */
static size_t              dev_capacity;    /* power of two container */
static size_t              dev_period;      /* frames per pull */
static size_t              dev_write_ptr;
static size_t              dev_read_ptr;
static retro_atomic_size_t dev_filled;
static retro_atomic_size_t dev_underruns;
static retro_atomic_size_t dev_pulls;
static retro_atomic_size_t dev_silent_samples;
static pthread_mutex_t     dev_wake_lock  = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t      dev_wake_cond  = PTHREAD_COND_INITIALIZER;
static retro_atomic_int_t  dev_waiters    = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t  dev_running    = RETRO_ATOMIC_INT_INITIALIZER(1);

/* Samples the ring may hold past dev_usable, as allowed through
 * set_pass_bytes(): the consumer's thread sets it, and write_avail()
 * reads it on any thread - the rate sink's poll asks on the main one.
 * And what the capacity is sized to hold for it, set before
 * pipeline_up. */
static retro_atomic_size_t dev_pass_room;
static size_t              dev_pass_reserve;
static retro_atomic_size_t dev_writes;

static size_t dev_rb_write_avail(void)
{
   size_t filled = retro_atomic_load_acquire_size(&dev_filled);
   size_t limit  = dev_usable + retro_atomic_load_acquire_size(&dev_pass_room);
   return (filled < limit) ? limit - filled : 0;
}

static void dev_signal(void)
{
   if (retro_atomic_load_acquire_int(&dev_waiters))
   {
      pthread_mutex_lock(&dev_wake_lock);
      pthread_cond_broadcast(&dev_wake_cond);
      pthread_mutex_unlock(&dev_wake_lock);
   }
}

static void dev_wait(size_t want, unsigned ms)
{
   struct timespec ts;
   retro_atomic_fetch_add_int(&dev_waiters, 1);
   pthread_mutex_lock(&dev_wake_lock);
   if (dev_rb_write_avail() < want)
   {
      clock_gettime(CLOCK_REALTIME, &ts);
      ts.tv_nsec += (long)ms * 1000000L;
      ts.tv_sec  += ts.tv_nsec / 1000000000L;
      ts.tv_nsec %= 1000000000L;
      pthread_cond_timedwait(&dev_wake_cond, &dev_wake_lock, &ts);
   }
   pthread_mutex_unlock(&dev_wake_lock);
   retro_atomic_fetch_sub_int(&dev_waiters, 1);
}

/* The render callback, as coreaudio_audio_write_cb() does it: take what
 * is there in whole frames, pad the rest with silence, count it. */
static void dev_render(void)
{
   size_t needed = dev_period * CHANNELS;
   size_t avail  = retro_atomic_load_acquire_size(&dev_filled);
   size_t take;

   if (avail > needed)
      avail = needed;
   avail -= avail % CHANNELS;
   take   = avail;

   if (take)
   {
      dev_read_ptr = (dev_read_ptr + take) & (dev_capacity - 1);
      retro_atomic_fetch_sub_size(&dev_filled, take);
   }
   if (take < needed)
   {
      retro_atomic_fetch_add_size(&dev_underruns, 1);
      retro_atomic_fetch_add_size(&dev_silent_samples, needed - take);
   }
   retro_atomic_fetch_add_size(&dev_pulls, 1);
   dev_signal();
}

/* How late the device's own wakes come, while dev_measure is set: a
 * device woken late pulls its overdue periods back to back, which
 * drains the cushion as surely as a late core does. */
static retro_atomic_int_t dev_measure;
static long               dev_worst_late_ns;

/* How long the pipeline's consumer takes to answer a frame, while
 * dev_measure is set: the core thread stamps each signal, in
 * microseconds from the window's start, unless one is still waiting,
 * and the next write to the device takes the stamp. A consumer held off - descheduled, or slowed
 * several-fold by a sanitizer - starves the device whatever the pipe
 * does, so that run says nothing about priming. */
static struct timespec    measure_t0;
static retro_atomic_int_t signal_at_us;
static long               consumer_worst_ns;

static int measure_now_us(void)
{
   struct timespec now;
   clock_gettime(CLOCK_MONOTONIC, &now);
   return (int)((now.tv_sec - measure_t0.tv_sec) * 1000000L
         + (now.tv_nsec - measure_t0.tv_nsec) / 1000L) + 1;
}

static void *dev_thread(void *arg)
{
   /* The HAL's IO thread: one pull every period, on the clock. */
   struct timespec next;
   long step_ns = (long)((double)dev_period * 1e9 / (double)OUT_RATE);
   (void)arg;
   /* A unit that starts before there is anything to play spends the
    * priming wait pulling silence. With defer_start the device holds
    * off until the ring first has a period in it, which is what the
    * driver does. EAGER_START in the environment restores the old
    * behaviour, for comparing the two. */
   if (!getenv("EAGER_START"))
      while (retro_atomic_load_acquire_int(&dev_running)
            && retro_atomic_load_acquire_size(&dev_filled) < dev_period * CHANNELS)
         usleep(200);
   clock_gettime(CLOCK_MONOTONIC, &next);
   while (retro_atomic_load_acquire_int(&dev_running))
   {
      next.tv_nsec += step_ns;
      next.tv_sec  += next.tv_nsec / 1000000000L;
      next.tv_nsec %= 1000000000L;
      clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
      if (retro_atomic_load_acquire_int(&dev_measure))
      {
         struct timespec now;
         long late;
         clock_gettime(CLOCK_MONOTONIC, &now);
         late = (now.tv_sec - next.tv_sec) * 1000000000L
            + (now.tv_nsec - next.tv_nsec);
         if (late > dev_worst_late_ns)
            dev_worst_late_ns = late;
      }
      dev_render();
   }
   return NULL;
}

/* --- the driver interface, as coreaudio.c implements it -------------- */

static void *cdev_init(const char *device, unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   static int handle = 1;
   (void)device; (void)latency;
   if (new_rate) *new_rate = rate;
   return &handle;
}

/* A delivery to the device, staged or lent: counted, and while
 * dev_measure is set, the consumer's answer to the frame stamped */
static void cdev_delivered(void)
{
   retro_atomic_fetch_add_size(&dev_writes, 1);
   if (retro_atomic_load_acquire_int(&dev_measure))
   {
      int at = retro_atomic_exchange_int(&signal_at_us, 0);
      if (at)
      {
         long late = (long)(measure_now_us() - at) * 1000L;
         if (late > consumer_worst_ns)
            consumer_worst_ns = late;
      }
   }
}

static ssize_t cdev_write(void *data, const void *buf, size_t len)
{
   size_t samples = len / sizeof(float);
   size_t written = 0;
   int    laps    = 8;
   (void)data; (void)buf;

   cdev_delivered();

   while (samples > 0)
   {
      size_t avail    = dev_rb_write_avail();
      size_t to_write = (avail < samples) ? avail : samples;
      to_write       -= to_write % CHANNELS;
      if (to_write > 0)
      {
         dev_write_ptr = (dev_write_ptr + to_write) & (dev_capacity - 1);
         retro_atomic_fetch_add_size(&dev_filled, to_write);
         written += to_write;
         samples -= to_write;
      }
      if (samples > 0)
      {
         if (--laps < 0)
            break;
         dev_wait(1, 100);
      }
   }
   return (ssize_t)(written * sizeof(float));
}

static size_t cdev_wait_writable(void *data, size_t len)
{
   size_t want = len / sizeof(float);
   int    laps = 8;
   (void)data;
   if (want % CHANNELS)
      want += CHANNELS - want % CHANNELS;
   {
      size_t limit = dev_usable + retro_atomic_load_acquire_size(&dev_pass_room);
      if (want > limit)
         want = limit;
   }
   for (;;)
   {
      size_t avail = dev_rb_write_avail();
      if (avail >= want)
         return avail * sizeof(float);
      if (--laps < 0)
         break;
      dev_wait(want, 100);
   }
   return 0;
}

/* The lend pair, as coreaudio.c's: the ring the render drains, handed
 * out to its wrap in whole frames, so the flush makes the audio where
 * the device plays it instead of in a buffer write() then takes */
static size_t cdev_write_begin(void *data, size_t len, void **region)
{
   size_t span = dev_capacity - dev_write_ptr;
   size_t room = dev_rb_write_avail();
   (void)data;
   *region = NULL;
   if (span > room)
      span = room;
   if (span > len / sizeof(float))
      span = len / sizeof(float);
   span -= span % CHANNELS;
   if (!span)
      return 0;
   *region = dev_ring + dev_write_ptr;
   return span * sizeof(float);
}

static ssize_t cdev_write_end(void *data, size_t len)
{
   size_t samples = len / sizeof(float);
   (void)data;
   samples -= samples % CHANNELS;
   if (samples)
   {
      cdev_delivered();
      dev_write_ptr = (dev_write_ptr + samples) & (dev_capacity - 1);
      retro_atomic_fetch_add_size(&dev_filled, samples);
   }
   return (ssize_t)(samples * sizeof(float));
}

static bool   cdev_stop(void *d)                { (void)d; return true; }
static bool   cdev_start(void *d, bool s)       { (void)d; (void)s; return true; }
static bool   cdev_alive(void *d)               { (void)d; return true; }
static void   cdev_set_nonblock(void *d, bool s){ (void)d; (void)s; }
static void   cdev_free(void *d)                { (void)d; }
static bool   cdev_use_float(void *d)           { (void)d; return true; }
static size_t cdev_write_avail(void *d)         { (void)d; return dev_rb_write_avail() * sizeof(float); }
static size_t cdev_buffer_size(void *d)         { (void)d; return dev_usable * sizeof(float); }
static size_t cdev_underruns(void *d)           { (void)d; return retro_atomic_load_acquire_size(&dev_underruns); }
static size_t cdev_frames_consumed(void *d)
{
   (void)d;
   return retro_atomic_load_acquire_size(&dev_pulls) * dev_period;
}

/* A driver with a queue of its own, as wdmks's WaveRT ring is */
static size_t cdev_set_pass_bytes(void *d, size_t bytes)
{
   size_t samples = bytes / sizeof(float);
   (void)d;
   if (samples > dev_pass_reserve)
      samples = dev_pass_reserve;
   samples       -= samples % CHANNELS;
   retro_atomic_store_release_size(&dev_pass_room, samples);
   return samples * sizeof(float);
}

static audio_driver_t clocked_driver = {
   cdev_init, cdev_write, cdev_stop, cdev_start, cdev_alive,
   cdev_set_nonblock, cdev_free, cdev_use_float, "clocked", NULL, NULL,
   cdev_write_avail, cdev_buffer_size, NULL /* write_raw */,
   cdev_wait_writable, cdev_frames_consumed, cdev_underruns,
   NULL /* layout */, NULL /* frames_consumed_fallback */,
   NULL /* device_clock_ppm */, NULL /* thread_grant */,
   cdev_write_begin, cdev_write_end
};

/* --- threads --------------------------------------------------------- */

static retro_atomic_int_t consumer_run = RETRO_ATOMIC_INT_INITIALIZER(1);
static unsigned stall_failures;

/* Rate control's adjustment, summed on the thread that computes it
 * once adj_on is set; read after the join. */
static retro_atomic_int_t adj_on = RETRO_ATOMIC_INT_INITIALIZER(0);
static double             cons_adj_sum;
static long               cons_adj_n;

/* Thread @tid's schedstat, opened once for every read of a run: -1
 * where the kernel does not say (not Linux, no schedstat, no tid) */
static int thread_cpu_wait_open(int tid)
{
#ifdef __linux__
   char path[64];
   if (tid <= 0)
      return -1;
   snprintf(path, sizeof(path), "/proc/self/task/%d/schedstat", tid);
   return open(path, O_RDONLY | O_CLOEXEC);
#else
   (void)tid;
   return -1;
#endif
}

static void thread_cpu_wait_close(int *fd)
{
   if (*fd >= 0)
      close(*fd);
   *fd = -1;
}

/* How long the thread behind @fd has waited, runnable, for a CPU, in
 * ns: what a host busy with other work took from it. One pread from
 * the start, so the read itself sits as little as it can outside the
 * window it brackets. 0 for -1. */
static long long thread_cpu_wait_ns(int fd)
{
#ifdef __linux__
   char      buf[96];
   long long run = 0, wait = 0;
   ssize_t   len;
   if (fd < 0 || (len = pread(fd, buf, sizeof(buf) - 1, 0)) <= 0)
      return 0;
   buf[len] = '\0';
   if (sscanf(buf, "%lld %lld", &run, &wait) != 2)
      return 0;
   return wait;
#else
   (void)fd;
   return 0;
#endif
}

/* The kernel's id of the calling thread, for thread_cpu_wait_open(); 0
 * where there is none, which that reads as no wait */
static int thread_id(void)
{
#ifdef __linux__
   return (int)syscall(SYS_gettid);
#else
   return 0;
#endif
}

/* The consumer's thread id, for thread_cpu_wait_open(); 0 until the
 * running consumer has set it */
static retro_atomic_int_t consumer_tid = RETRO_ATOMIC_INT_INITIALIZER(0);

static void *consumer(void *arg)
{
   (void)arg;
   retro_atomic_store_release_int(&consumer_tid, thread_id());
   cons_adj_sum = 0.0;
   cons_adj_n   = 0;
   while (retro_atomic_load_acquire_int(&consumer_run))
   {
      audio_driver_pipeline_consume(&audio_driver_st);
      if (retro_atomic_load_acquire_int(&adj_on))
      {
         cons_adj_sum += audio_driver_st.cached_rate_adjust;
         cons_adj_n++;
      }
   }
   return NULL;
}

static int16_t frame_audio[4096 * 2];

/* --- fixture --------------------------------------------------------- */

static bool pipeline_up(unsigned latency_ms)
{
   audio_driver_state_t *st = &audio_driver_st;
   size_t per_frame = (size_t)(CORE_RATE / FPS);
   size_t ring_bytes;

   /* The device, sized as coreaudio.c sizes it. */
   dev_usable   = (size_t)((latency_ms * OUT_RATE) / 1000) * CHANNELS;
   dev_period   = (size_t)((latency_ms * OUT_RATE) / 1000 / 4);
   dev_capacity = 1;
   while (dev_capacity < dev_usable + dev_pass_reserve)
      dev_capacity <<= 1;
   dev_ring      = (float*)calloc(dev_capacity, sizeof(float));
   dev_write_ptr = dev_read_ptr = 0;
   retro_atomic_store_release_size(&dev_pass_room, 0);
   retro_atomic_size_init(&dev_writes, 0);
   retro_atomic_size_init(&dev_filled, 0);
   retro_atomic_size_init(&dev_underruns, 0);
   retro_atomic_size_init(&dev_pulls, 0);
   retro_atomic_size_init(&dev_silent_samples, 0);

   /* coreaudio.c lends its ring; NO_LEND takes the staged write() */
   clocked_driver.write_begin = getenv("NO_LEND") ? NULL : cdev_write_begin;
   clocked_driver.write_end   = getenv("NO_LEND") ? NULL : cdev_write_end;

   memset(st, 0, sizeof(*st));
   st->current_audio        = &clocked_driver;
   st->context_audio_data   = clocked_driver.init(NULL, OUT_RATE, latency_ms, NULL);
   st->input                = (double)CORE_RATE;
   st->src_ratio_orig       = (double)OUT_RATE / (double)CORE_RATE;
   st->src_ratio_curr       = st->src_ratio_orig;
   st->cached_rate_adjust   = 1.0;
   st->volume_gain          = 1.0f;
   st->out_channels         = CHANNELS;
   st->buffer_size          = clocked_driver.buffer_size(st->context_audio_data);
   st->output_samples_buf   = (float*)malloc(1 << 20);
   st->output_samples_buf_length = 1 << 20;
   st->input_data           = (float*)malloc(1 << 20);
   st->input_data_length    = 1 << 20;
   st->synth_buf            = (float*)calloc(1, 1 << 20);
   st->output_samples_int16 = (int16_t*)malloc(1 << 20);
   st->output_samples_int16_length = 1 << 20;
   st->pipe_scratch         = (uint8_t*)malloc(1 << 20);
   st->pipe_pass_frames     = per_frame;
   st->pipe_latency         = latency_ms;
   st->pipe_float           = false;
   st->pipe_frame_bytes     = CHANNELS * sizeof(int16_t);
   AUDIO_FLAGS_SET(st, AUDIO_FLAG_USE_FLOAT);
   strcpy(st->resampler_ident, "sinc");
   st->resampler_quality    = RESAMPLER_QUALITY_NORMAL;
   if (!retro_resampler_realloc(&st->resampler_data, &st->resampler,
            st->resampler_ident, st->resampler_quality, st->src_ratio_orig))
      return false;
   retro_atomic_store_release_int(&st->pipe_ctrl_avail, -1);
   st->rate_control_delta   = 0.005f;
   st->drc_threshold_int16s = 1600;
   st->sink_bias            = 1.0;
   config_get_ptr()->bools.audio_sink_rate_estimation = true;
   config_get_ptr()->uints.audio_output_sample_rate   = OUT_RATE;
   st->out_rate = OUT_RATE;
   config_get_ptr()->bools.audio_sync                 = true;
   audio_driver_publish_runloop();

   ring_bytes = per_frame * 6 * st->pipe_frame_bytes;
   if (!retro_spsc_init(&st->pipe_ring, ring_bytes))
      return false;
   retro_eventcount_init(&st->pipe_space);
   retro_eventcount_init(&st->pipe_data);
   st->state_lock     = slock_new();
   st->pipe_park_ready = true;
   st->pipe_threaded  = true;
   st->pipe_priming   = true;
   AUDIO_FLAGS_SET(st, AUDIO_FLAG_ACTIVE | AUDIO_FLAG_STARTED
         | AUDIO_FLAG_PIPELINE_THREADED | AUDIO_FLAG_CONTROL);
   return st->state_lock && st->output_samples_buf && st->pipe_scratch
      && st->input_data && st->synth_buf && dev_ring;
}

static void pipeline_down(void)
{
   audio_driver_state_t *st = &audio_driver_st;
   /* The resampler is built per run by retro_resampler_realloc and is
    * the driver's to release, the way audio_driver_deinit releases
    * it; seven runs of this oracle left seven of them behind. */
   if (st->resampler && st->resampler_data)
      st->resampler->free(st->resampler_data);
   st->resampler      = NULL;
   st->resampler_data = NULL;
   retro_spsc_free(&st->pipe_ring);
   retro_eventcount_free(&st->pipe_space);
   retro_eventcount_free(&st->pipe_data);
   slock_free(st->state_lock);
   free(st->output_samples_buf);
   free(st->pipe_scratch);
   free(st->input_data);
   free(st->synth_buf);
   free(st->output_samples_int16);
   free(dev_ring);
   dev_ring = NULL;
}

/* --- one run --------------------------------------------------------- */

static void run_one(unsigned latency_ms, double seconds)
{
   pthread_t cons, dev;
   size_t    per_frame = (size_t)(CORE_RATE / FPS);
   size_t    i, frames = (size_t)(seconds * FPS);
   struct timespec next;
   long      step_ns   = (long)(1e9 / FPS);
   size_t    under, pulls, silent;
   size_t    warm_under = 0, warm_pulls = 0, warm_silent = 0;

   if (!pipeline_up(latency_ms))
   {
      printf("  %3u ms: fixture failed\n", latency_ms);
      return;
   }

   retro_atomic_store_release_int(&dev_running, 1);
   retro_atomic_store_release_int(&consumer_run, 1);
   pthread_create(&dev,  NULL, dev_thread, NULL);
   pthread_create(&cons, NULL, consumer,   NULL);

   clock_gettime(CLOCK_MONOTONIC, &next);
   for (i = 0; i < frames; i++)
   {
      next.tv_nsec += step_ns;
      next.tv_sec  += next.tv_nsec / 1000000000L;
      next.tv_nsec %= 1000000000L;
      clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
      retro_atomic_store_release_int(&audio_driver_st.pipe_first_publish, 1);
      audio_driver_submit(&audio_driver_st, 1.0f, frame_audio,
            per_frame * 2, false, false, false, true);
      audio_driver_pipeline_signal(&audio_driver_st);
      /* One second in, take the startup transient out of the count so
       * what remains is steady state. */
      if (i == (size_t)FPS)
      {
         warm_under  = retro_atomic_load_acquire_size(&dev_underruns);
         warm_pulls  = retro_atomic_load_acquire_size(&dev_pulls);
         warm_silent = retro_atomic_load_acquire_size(&dev_silent_samples);
      }
   }

   /* Let the tail drain, then stop. */
   usleep(50000);
   retro_atomic_store_release_int(&consumer_run, 0);
   retro_atomic_store_release_int(&dev_running, 0);
   audio_driver_pipeline_wake();
   dev_signal();
   pthread_join(cons, NULL);
   pthread_join(dev,  NULL);

   under  = retro_atomic_load_acquire_size(&dev_underruns);
   pulls  = retro_atomic_load_acquire_size(&dev_pulls);
   silent = retro_atomic_load_acquire_size(&dev_silent_samples);
   printf("  %3u ms  ring %5u  period %4u | startup: short %4u, %6.1f ms silence"
          " | steady: %5u pulls, short %4u (%5.2f%%), %6.2f ms silence\n",
         latency_ms,
         (unsigned)(dev_usable / CHANNELS), (unsigned)dev_period,
         (unsigned)warm_under,
         (double)warm_silent / CHANNELS * 1000.0 / OUT_RATE,
         (unsigned)(pulls - warm_pulls), (unsigned)(under - warm_under),
         (pulls - warm_pulls) ? 100.0 * (double)(under - warm_under)
               / (double)(pulls - warm_pulls) : 0.0,
         (double)(silent - warm_silent) / CHANNELS * 1000.0 / OUT_RATE);
   pipeline_down();
}

/* --- audio-paced ----------------------------------------------------- */
/* Audio Sync the only pacer: no vsync, so the core runs a frame in a
 * couple of milliseconds and then blocks in the publish until there is
 * room.  Where it blocks is the latency: everything queued ahead of the
 * frame it just published plays before it.  Measured right after each
 * publish returns, as the pipe's fill plus the device's, in ms.
 *
 * cap set publishes the pipeline's fill cap; off is what ships by
 * default, the core held only by a full ring. */
static unsigned paced_failures;

/* Knobs the rate control lane turns: the frame-synchronous path in
 * place of the pipeline; the pace the runloop reports, where it differs
 * from what holds the loop - a present that blocks with vsync off; the
 * display's rate against the content's. And what it reads back: rate
 * control's adjustment, averaged over the steady state. */
static bool     paced_inline;
static unsigned paced_pace;
/* Rate control off for the run: nothing regulates the fill, and the
 * pipe keeps two publishes instead (audio_driver_pipe_target_frames) */
static bool     paced_no_control;
static double   paced_fps_scale = 1.0;
static double   paced_adjust;
static double   paced_startup_min;
static unsigned paced_schedule_slips;

static retro_atomic_int_t canary_run;
static long               canary_worst_ns;

static void *canary(void *arg)
{
   (void)arg;
   while (retro_atomic_load_acquire_int(&canary_run))
   {
      struct timespec at, now;
      long late;
      clock_gettime(CLOCK_MONOTONIC, &at);
      at.tv_nsec += 1000000L;
      at.tv_sec  += at.tv_nsec / 1000000000L;
      at.tv_nsec %= 1000000000L;
      clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &at, NULL);
      clock_gettime(CLOCK_MONOTONIC, &now);
      late = (now.tv_sec - at.tv_sec) * 1000000000L
         + (now.tv_nsec - at.tv_nsec);
      if (late > canary_worst_ns)
         canary_worst_ns = late;
   }
   return NULL;
}

/* How late the host woke a sleeping thread during the last paced run:
 * past a quarter frame it held the fixture's threads off too, and a
 * hole or a hold in that run is the host's */
static long paced_host_late_ns;
#define PACED_HOST_LATE_NS 4000000L
#define PACED_HOST_RUNS    TRIES(20)
/* Every run the host's: the lane has shown nothing either way, and
 * says so instead of failing, as the stall case does */
#define PACED_HOST_ONLY(attempt, runs) \
   ((runs) >= PACED_HOST_RUNS && (attempt) < TRIES(5))
#define PACED_INCONCLUSIVE \
   "  the host never left the fixture alone for a run; inconclusive\n"

static void audio_paced_once(unsigned latency_ms, double seconds, bool cap,
      bool video_paced, bool sync, unsigned jitter_us,
      double *avg_ms, double *max_ms, size_t *short_pulls, size_t *held)
{
   audio_driver_state_t *st = &audio_driver_st;
   pthread_t cons, dev, can;
   size_t    per_frame = (size_t)(CORE_RATE / FPS);
   size_t    i, frames = (size_t)(seconds * FPS), counted = 0;
   size_t    warm_under = 0;
   double    sum = 0.0, worst = 0.0;
   struct timespec next;
   long      step_ns   = video_paced
      ? (long)(1e9 / (FPS * paced_fps_scale)) : 2000000L;
   double    adjust_sum = 0.0;
   double    startup_min = 1e9;
   unsigned  seed      = 12345;
   if (getenv("JITTER_US"))
      jitter_us = (unsigned)atoi(getenv("JITTER_US"));

   paced_schedule_slips = 0;
   *avg_ms = *max_ms = 0.0;
   *short_pulls = *held = 0;
   if (!pipeline_up(latency_ms))
   {
      printf("  paced %u ms: fixture failed\n", latency_ms);
      paced_failures++;
      return;
   }
   config_get_ptr()->bools.audio_pipeline_fill_cap = cap;
   if (paced_no_control)
      AUDIO_FLAGS_CLEAR(st, AUDIO_FLAG_CONTROL);
   /* What the runloop's last pace decision says held it: the display
    * pacing hold, or the publish itself. */
   runloop_state_get_ptr()->pace = paced_pace ? paced_pace : video_paced
      ? RUNLOOP_PACE_DISPLAY : RUNLOOP_PACE_AUDIO;
   /* Audio Sync off: the publish never waits, as the frontend's
    * non-blocking state has it. */
   if (!sync)
   {
      config_get_ptr()->bools.audio_sync = false;
      AUDIO_FLAGS_SET(st, AUDIO_FLAG_NONBLOCK);
   }
   audio_driver_publish_runloop();

   retro_atomic_store_release_int(&dev_running, 1);
   retro_atomic_store_release_int(&consumer_run, 1);
   if (paced_inline)
   {
      AUDIO_FLAGS_CLEAR(st, AUDIO_FLAG_PIPELINE_THREADED);
      st->pipe_threaded = false;
   }
   canary_worst_ns = 0;
   retro_atomic_store_release_int(&canary_run, 1);
   pthread_create(&can, NULL, canary, NULL);
   pthread_create(&dev,  NULL, dev_thread, NULL);
   if (!paced_inline)
      pthread_create(&cons, NULL, consumer, NULL);

   clock_gettime(CLOCK_MONOTONIC, &next);
   for (i = 0; i < frames; i++)
   {
      /* Video-paced: the schedule. Audio-paced: two milliseconds of
       * emulation from wherever the last publish let go. */
      if (!video_paced)
         clock_gettime(CLOCK_MONOTONIC, &next);
      else
      {
         /* A display does not catch up on frames it missed: a frame
          * more than a period late is followed by the next vblank, not
          * a burst. Catching up instead ran the core at the audio's
          * pace for seconds after any host stall, against a schedule
          * no runloop keeps. */
         struct timespec now;
         clock_gettime(CLOCK_MONOTONIC, &now);
         if ((now.tv_sec - next.tv_sec) * 1000000000L
               + (now.tv_nsec - next.tv_nsec) > step_ns)
         {
            paced_schedule_slips++;
            next = now;
         }
      }
      next.tv_nsec += step_ns;
      next.tv_sec  += next.tv_nsec / 1000000000L;
      next.tv_nsec %= 1000000000L;
      {
         struct timespec at = next;
         if (video_paced && jitter_us)
         {
            seed = seed * 1103515245u + 12345u;
            at.tv_nsec += (long)((seed >> 16) % (jitter_us + 1)) * 1000L;
            at.tv_sec  += at.tv_nsec / 1000000000L;
            at.tv_nsec %= 1000000000L;
         }
         clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &at, NULL);
      }
      {
         struct timespec t0, t1;
         long held_us;
         clock_gettime(CLOCK_MONOTONIC, &t0);
         /* As the runloop does before each core run */
         audio_driver_publish_runloop();
         retro_atomic_store_release_int(&st->pipe_first_publish, 1);
         audio_driver_submit(st, 1.0f, frame_audio, per_frame * 2,
               false, false, false, true);
         clock_gettime(CLOCK_MONOTONIC, &t1);
         held_us = (t1.tv_sec - t0.tv_sec) * 1000000L
            + (t1.tv_nsec - t0.tv_nsec) / 1000L;
         /* A publish that waited: under a display-paced core that is
          * time the display pacing hold reads as the core's */
         if (i >= (size_t)FPS && held_us > 1000)
            (*held)++;
      }
      audio_driver_pipeline_signal(st);
      if (i == (size_t)FPS)
         retro_atomic_store_release_int(&adj_on, 1);
      if (i == (size_t)FPS)
         warm_under = retro_atomic_load_acquire_size(&dev_underruns);
      /* What is queued just after each publish over the first second,
       * past the first few, where priming left the device */
      if (i >= 3 && i < (size_t)FPS)
      {
         double q0 = ((double)retro_spsc_read_avail(&st->pipe_ring)
               / st->pipe_frame_bytes
            + (double)retro_atomic_load_acquire_size(&dev_filled) / CHANNELS)
            * 1000.0 / OUT_RATE;
         if (q0 < startup_min)
            startup_min = q0;
      }
      if (i >= (size_t)FPS)
      {
         double q;
         if (paced_inline)
            adjust_sum += st->cached_rate_adjust;
         q = (double)retro_spsc_read_avail(&st->pipe_ring)
               / st->pipe_frame_bytes
            + (double)retro_atomic_load_acquire_size(&dev_filled) / CHANNELS;
         q = q * 1000.0 / OUT_RATE;
         sum += q;
         if (q > worst)
            worst = q;
         counted++;
      }
   }
   *short_pulls = retro_atomic_load_acquire_size(&dev_underruns) - warm_under;

   usleep(50000);
   retro_atomic_store_release_int(&consumer_run, 0);
   retro_atomic_store_release_int(&dev_running, 0);
   audio_driver_pipeline_wake();
   dev_signal();
   if (!paced_inline)
      pthread_join(cons, NULL);
   pthread_join(dev,  NULL);
   retro_atomic_store_release_int(&canary_run, 0);
   pthread_join(can, NULL);
   paced_host_late_ns = canary_worst_ns;
   retro_atomic_store_release_int(&adj_on, 0);
   pipeline_down();
   config_get_ptr()->bools.audio_pipeline_fill_cap = false;
   runloop_state_get_ptr()->pace = 0;
   paced_adjust      = 1.0;
   paced_startup_min = startup_min;
   if (counted)
   {
      *avg_ms = sum / (double)counted;
      *max_ms = worst;
      paced_adjust = paced_inline ? adjust_sum / (double)counted
         : cons_adj_n ? cons_adj_sum / (double)cons_adj_n : 1.0;
   }
}

/* @only_lat: one device latency of the three, 0 for all of them */
static void audio_paced_case(double seconds, unsigned only_lat)
{
   static const unsigned lat[] = { 16, 32, 64 };
   size_t i;
   printf("queued ahead of each publish (pipe + device), steady state:\n");
   for (i = 0; i < sizeof(lat) / sizeof(lat[0]); i++)
   {
      int mode;
      if (only_lat && lat[i] != only_lat)
         continue;
      for (mode = 0; mode < 4; mode++)
      {
         bool   video = (mode & 2) != 0, cap = (mode & 1) != 0;
         double avg, mx;
         size_t sp, held;
         int    attempt, runs;
         /* The cap is to bring the audio-paced queue down to what the
          * video-paced one already holds, and not to buy that with
          * holes: an audio-paced core is never late, so a short pull
          * there is either the cap starving the device or the host
          * taking the consumer off its core - which a full ring, cap
          * off, shows here too, on a small runner. A cap that starves
          * does it every run; the host does not. So a run with holes is
          * tried again, and only a cap that never runs clean fails. */
         for (attempt = 0, runs = 0; attempt < TRIES(5) && runs < PACED_HOST_RUNS;
               runs++)
         {
            audio_paced_once(lat[i], seconds, cap, video, true, 0,
                  &avg, &mx, &sp, &held);
            if (!(cap && ((!video && sp) || (video && held))))
               break;
            if (paced_host_late_ns > PACED_HOST_LATE_NS)
            {
               printf("  host held a thread off %.1f ms; again\n",
                     paced_host_late_ns / 1e6);
               continue;
            }
            attempt++;
            printf("  %3u ms  %-12s cap on  | %u short pulls, %u held; host or cap, again\n",
                  lat[i], video ? "video-paced" : "audio-paced",
                  (unsigned)sp, (unsigned)held);
         }
         printf("  %3u ms  %-12s cap %-3s | avg %6.1f ms, max %6.1f ms, short %u, held %u\n",
               lat[i], video ? "video-paced" : "audio-paced",
               cap ? "on" : "off", avg, mx, (unsigned)sp, (unsigned)held);
         if (PACED_HOST_ONLY(attempt, runs))
         {
            printf(PACED_INCONCLUSIVE);
            continue;
         }
         if (cap && !video && sp)
         {
            printf("FAIL: the cap starved the device in every run\n");
            paced_failures++;
         }
         /* A display-paced core is the display's to hold: the cap
          * holding it moves the display pacing hold's estimate. */
         if (cap && video && held)
         {
            printf("FAIL: the cap held a display-paced core in every run\n");
            paced_failures++;
         }
         /* And it is to lower the queue to where a blocking inline
          * write leaves it: the device's buffer, and no more than a
          * publish past it - against the whole ring, cap off. */
         if (!video && cap && !(avg < lat[i] + 1000.0 / FPS + 4.0))
         {
            printf("FAIL: the cap left %.1f ms queued; the device holds %u ms\n",
                  avg, lat[i]);
            paced_failures++;
         }
      }
   }
}

/* Audio Sync on, the core paced by the display: with the fill cap,
 * rate control holds the device and the pipe together where the
 * frame-synchronous path holds the device alone - half the buffer
 * before the publish, or the publish where the buffer is smaller -
 * so each publish waits behind that and itself. Without it the device
 * runs between three quarters and full, a publish on top. */
/* Settings a PACED_ONLY lane ran: none is a lane name that matched
 * nothing, which must fail rather than pass on no run. */
static unsigned paced_settings_run;

/* only_lat: one device latency alone, so a runner can take them in
 * parallel; 0 runs them all. */
static void setpoint_case(double seconds, unsigned only_lat)
{
   static const unsigned lat[] = { 16, 32, 64 };
   size_t i;
   printf("Audio Sync on, display-paced, against the inline setpoint:\n");
   for (i = 0; i < sizeof(lat) / sizeof(lat[0]); i++)
   {
      if (only_lat && lat[i] != only_lat)
         continue;
      paced_settings_run++;
      {
      double half  = lat[i] / 2.0, publish = 1000.0 / FPS;
      double set   = (half > publish ? half : publish) + publish;
      /* Priming lands on a whole publish past the setpoint, and rate
       * control's half percent bleeds that off over seconds: half a
       * publish of allowance for a run this short. */
      double bound = set + publish / 2.0 + 4.0;
      double avg[2], mx, shallow_start = 0.0;
      size_t sp = 0, held = 0;
      int    cap, attempt;
      for (cap = 0; cap < 2; cap++)
      {
         /* Retried as above: the host taking the consumer off its core
          * runs any device dry, and drains the first second below the
          * setpoint as well. Priming short of the setpoint does that in
          * every run, so only that fails below. */
         for (attempt = 0; attempt < TRIES(5); attempt++)
         {
            bool start_short;
            audio_paced_once(lat[i], seconds, cap != 0, true, true, 0,
                  &avg[cap], &mx, &sp, &held);
            start_short = paced_startup_min < set - publish / 2.0;
            /* and a queue the host let build, where its canary woke late */
            if (!(cap && (sp || held || start_short
                        || (!(avg[cap] < bound)
                           && paced_host_late_ns > PACED_HOST_LATE_NS))))
               break;
            printf("  %3u ms  shallow | %u short pulls, %u held, first "
                  "second at least %.1f ms; host or setpoint, again\n",
                  lat[i], (unsigned)sp, (unsigned)held, paced_startup_min);
         }
         printf("  %3u ms  %-7s | avg %6.1f ms, max %6.1f ms, short %u, first second at least %.1f ms\n",
               lat[i], cap ? "shallow" : "deep", avg[cap], mx, (unsigned)sp,
               paced_startup_min);
         if (cap)
            shallow_start = paced_startup_min;
      }
      if (sp || held)
      {
         printf("FAIL: the shallow setpoint ran the device dry or held the core in every run\n");
         paced_failures++;
      }
      /* Primed to that and a publish, not to the setpoint alone: a
       * device that started on one publish held next to nothing at
       * each of the next ones for a second and more, while rate
       * control climbed to the setpoint at its half percent. */
      if (!(shallow_start >= set - publish / 2.0))
      {
         printf("FAIL: the first second held %.1f ms after a publish in every run; the setpoint and a publish are %.1f ms\n",
               shallow_start, set);
         paced_failures++;
      }
      if (!(avg[1] < bound))
      {
         printf("FAIL: shallow queued %.1f ms; the inline setpoint is %.1f ms\n",
               avg[1], set);
         paced_failures++;
      }
      }
   }
}

/* Rate control with audio the only clock. The write blocks until there
 * is room, so the device sits full, which the controller read as
 * overfill and corrected at its whole delta: the core ran half a
 * percent fast and the audio as much sharp, inline as on the threaded
 * pipeline. It is to stand aside there - and only there: a present
 * that blocks with vsync off is a second clock the runloop cannot see,
 * and there the controller must still hold the fill short of the full
 * ring, a display faster than the content or slower. */
static void rate_control_case(double seconds, unsigned only_lat)
{
   static const unsigned lat[] = { 32, 64 };
   size_t i;
   printf("rate control, audio the only clock:\n");
   for (i = 0; i < sizeof(lat) / sizeof(lat[0]); i++)
   {
      double avg, mx;
      size_t sp, held;
      int    path, attempt;
      if (only_lat && lat[i] != only_lat)
         continue;
      paced_settings_run++;
      for (path = 0; path < 2; path++)
      {
         paced_inline = path == 0;
         audio_paced_once(lat[i], seconds, false, false, true, 0,
               &avg, &mx, &sp, &held);
         paced_inline = false;
         printf("  %3u ms  %-8s audio-paced  | adjust %.5f, avg %6.1f ms\n",
               lat[i], path ? "threaded" : "inline", paced_adjust, avg);
         if (!(paced_adjust > 0.9995))
         {
            printf("FAIL: rate control corrected a single clock by %.3f%%\n",
                  (1.0 - paced_adjust) * 100.0);
            paced_failures++;
         }
      }
      /* A present that blocks: the display's schedule, at 0.2% either
       * side of the content's rate, with the runloop reporting audio as
       * the only pace */
      for (path = 0; path < 2; path++)
      {
         double scale = path ? 0.998 : 1.002;
         paced_pace      = RUNLOOP_PACE_AUDIO;
         paced_fps_scale = scale;
         for (attempt = 0; attempt < TRIES(5); attempt++)
         {
            audio_paced_once(lat[i], seconds, false, true, true, 0,
                  &avg, &mx, &sp, &held);
            if (!(sp || held))
               break;
         }
         paced_pace      = 0;
         paced_fps_scale = 1.0;
         printf("  %3u ms  display %s  | adjust %.5f, avg %6.1f ms, short %u, held %u\n",
               lat[i], path ? "0.2% slow" : "0.2% fast", paced_adjust, avg,
               (unsigned)sp, (unsigned)held);
         if (sp || held)
         {
            printf("FAIL: with a second clock the fill left the setpoint in every run\n");
            paced_failures++;
         }
      }
   }
}

/* Audio Sync off, the core paced by the display: the pipe holds a
 * device buffer ahead of the device as cushion, and the setting gives
 * that up for the publish floors.  It has to take the queue down, and
 * a core up to a frame late on every frame must still not reach the
 * device as silence. */
static void sync_off_case(double seconds)
{
   static const unsigned lat[] = { 32, 64 };
   size_t i;
   printf("Audio Sync off, display-paced, frames up to 16 ms late:\n");
   for (i = 0; i < sizeof(lat) / sizeof(lat[0]); i++)
   {
      double deep = 0.0;
      int    cap;
      bool   comparable = true;
      for (cap = 0; cap < 2; cap++)
      {
         double avg, mx;
         size_t sp, held;
         int    attempt, runs;
         /* Both runs must keep the same display schedule. */
         for (attempt = 0, runs = 0; attempt < TRIES(5) && runs < PACED_HOST_RUNS;
               runs++)
         {
            audio_paced_once(lat[i], seconds, cap != 0, true, false, 16000,
                  &avg, &mx, &sp, &held);
            if (!sp && !paced_schedule_slips)
               break;
            if (paced_host_late_ns > PACED_HOST_LATE_NS)
            {
               printf("  host held a thread off %.1f ms; again\n",
                     paced_host_late_ns / 1e6);
               continue;
            }
            attempt++;
            printf("  %3u ms  %-7s | %u short pulls, %u schedule slips; again\n",
                  lat[i], cap ? "shallow" : "deep", (unsigned)sp, paced_schedule_slips);
         }
         printf("  %3u ms  %-7s | avg %6.1f ms, max %6.1f ms, short %u, schedule slips %u\n",
               lat[i], cap ? "shallow" : "deep", avg, mx, (unsigned)sp, paced_schedule_slips);
         if (PACED_HOST_ONLY(attempt, runs))
         {
            printf(PACED_INCONCLUSIVE);
            comparable = false;
            continue;
         }
         if (paced_schedule_slips)
         {
            printf("FAIL: %s did not keep the display schedule in every run\n",
                  cap ? "shallow" : "deep");
            paced_failures++;
            comparable = false;
         }
         if (!cap)
         {
            deep = avg;
            if (sp)
            {
               printf("FAIL: the deep baseline ran the device dry in every run\n");
               paced_failures++;
               comparable = false;
            }
         }
         else
         {
            if (sp)
            {
               printf("FAIL: the shallow pipe let a late frame through in every run\n");
               paced_failures++;
            }
            if (comparable && !sp && !(avg < deep * 0.85))
            {
               printf("FAIL: shallow left %.1f ms queued against %.1f ms deep\n",
                     avg, deep);
               paced_failures++;
            }
         }
      }
   }
}

/* The lowest latency setup there is on Windows: a 2 ms device that
 * takes a whole pass into a queue of its own, as wdmks at its floor
 * does, Audio Sync and rate control off, the fill cap on, and the core
 * paced by a 120 Hz display - so a 60 fps frame lands up to a display
 * period late, which is as far as the display pacing hold moves one.
 * None of that may reach the device as silence, and the device's
 * buffer is to be part of the two publishes the pipe keeps, not on
 * top of them: priming counts it (audio_driver_pipe_prime_frames). */
static void low_latency_case(double seconds)
{
   double avg = 0.0, mx = 0.0;
   size_t sp = 0, held = 0;
   int    attempt, runs;
   printf("Audio Sync and rate control off, a 2 ms whole-pass device,"
         " frames up to 14 ms late:\n");
   dev_pass_reserve              = 2048 * CHANNELS;
   clocked_driver.set_pass_bytes = cdev_set_pass_bytes;
   paced_no_control              = true;
   /* a host that takes the consumer off its core shows as short pulls
    * whatever the pipe holds: tried again, and only a setup that never
    * runs clean fails */
   for (attempt = 0, runs = 0; attempt < TRIES(5) && runs < PACED_HOST_RUNS; runs++)
   {
      bool deep;
      audio_paced_once(2, seconds, true, true, false, 14000,
            &avg, &mx, &sp, &held);
      deep = !(avg < 2.0 * 1000.0 / FPS + 6.0);
      if (!sp && !paced_schedule_slips && !deep)
         break;
      if (paced_host_late_ns > PACED_HOST_LATE_NS)
      {
         printf("  host held a thread off %.1f ms; again\n",
               paced_host_late_ns / 1e6);
         continue;
      }
      /* a queue that deep with the host out of the way is the pipe's */
      if (!sp && !paced_schedule_slips)
         break;
      attempt++;
      printf("    2 ms  | %u short pulls, %u schedule slips; again\n",
            (unsigned)sp, paced_schedule_slips);
   }
   paced_no_control              = false;
   clocked_driver.set_pass_bytes = NULL;
   dev_pass_reserve              = 0;
   printf("    2 ms  | avg %6.1f ms, max %6.1f ms, short %u, schedule slips %u\n",
         avg, mx, (unsigned)sp, paced_schedule_slips);
   if (PACED_HOST_ONLY(attempt, runs))
   {
      printf(PACED_INCONCLUSIVE);
      return;
   }
   if (paced_schedule_slips)
   {
      printf("FAIL: the display schedule was not kept in any run\n");
      paced_failures++;
   }
   else if (sp)
   {
      printf("FAIL: a frame a display period late reached the device as silence in every run\n");
      paced_failures++;
   }
   /* two publishes just after one, the device's share inside them */
   else if (!(avg < 2.0 * 1000.0 / FPS + 6.0))
   {
      printf("FAIL: %.1f ms queued; two publishes are %.1f ms\n",
            avg, 2.0 * 1000.0 / FPS);
      paced_failures++;
   }
}

/* Without rate control the threaded pipe kept two publishes whatever
 * the latency setting said, and the frame-synchronous path, which keeps
 * the setting's worth in the device, ran with less. A setting between
 * one publish and two now decides what the pipe and the device keep
 * between them (audio_driver_pipe_keep_frames): at 22 ms it has to be
 * under what two publishes were, with frames up to 4 ms late not
 * reaching the device as silence and the core never held. A setting
 * under a publish sizes the device and nothing else: two publishes
 * still, as before. */
static void setting_case(double seconds)
{
   static const unsigned lat[] = { 22, 4 };
   double two = 2.0 * 1000.0 / FPS;
   size_t i;
   printf("Audio Sync and rate control off, a whole-pass device, the"
         " latency setting against two publishes (%.1f ms):\n", two);
   for (i = 0; i < sizeof(lat) / sizeof(lat[0]); i++)
   {
      double avg = 0.0, mx = 0.0;
      size_t sp = 0, held = 0;
      int    attempt, runs;
      dev_pass_reserve              = 2048 * CHANNELS;
      clocked_driver.set_pass_bytes = cdev_set_pass_bytes;
      paced_no_control              = true;
      for (attempt = 0, runs = 0; attempt < TRIES(5) && runs < PACED_HOST_RUNS;
            runs++)
      {
         bool off;
         audio_paced_once(lat[i], seconds, true, true, false, 4000,
               &avg, &mx, &sp, &held);
         off = lat[i] == 22 ? !(avg < two - 3.0)
            : !(avg > two - 3.0 && avg < two + 6.0);
         /* a hold the host caused comes and goes; the publish's own
          * comes every run */
         if (!sp && !paced_schedule_slips && !held && !off)
            break;
         if (paced_host_late_ns > PACED_HOST_LATE_NS)
         {
            printf("  host held a thread off %.1f ms; again\n",
                  paced_host_late_ns / 1e6);
            continue;
         }
         /* a queue off the setting with the host out of the way is
          * the pipe's */
         if (!sp && !paced_schedule_slips && !held)
            break;
         attempt++;
         printf("  %3u ms  | %u short pulls, %u schedule slips, %u held;"
               " again\n", lat[i], (unsigned)sp, paced_schedule_slips,
               (unsigned)held);
      }
      paced_no_control              = false;
      clocked_driver.set_pass_bytes = NULL;
      dev_pass_reserve              = 0;
      printf("  %3u ms  | avg %6.1f ms, max %6.1f ms, short %u, held %u\n",
            lat[i], avg, mx, (unsigned)sp, (unsigned)held);
      if (PACED_HOST_ONLY(attempt, runs))
      {
         printf(PACED_INCONCLUSIVE);
         continue;
      }
      if (sp || paced_schedule_slips)
      {
         printf("FAIL: silence or a lost schedule in every run\n");
         paced_failures++;
      }
      else if (held)
      {
         printf("FAIL: the publish held a display-paced core %u times in"
               " every run\n", (unsigned)held);
         paced_failures++;
      }
      /* the setting's worth: well under two publishes */
      else if (lat[i] == 22 && !(avg < two - 3.0))
      {
         printf("FAIL: %.1f ms queued at a %u ms setting; two publishes"
               " are %.1f ms\n", avg, lat[i], two);
         paced_failures++;
      }
      /* a setting under a publish: two publishes, as it was */
      else if (lat[i] == 4 && !(avg > two - 3.0 && avg < two + 6.0))
      {
         printf("FAIL: %.1f ms queued at a %u ms setting; two publishes"
               " are %.1f ms\n", avg, lat[i], two);
         paced_failures++;
      }
   }
}

/* --- a driver that takes a whole pass -------------------------------- */
/* A small device - 2 ms, as wdmks at its floor - with Audio Sync and
 * rate control off. Fed a fraction of its buffer a pass, the consumer
 * runs a pass every few hundred microseconds; a driver with a queue of
 * its own (set_pass_bytes) takes a core frame's worth at once, and the
 * passes come at the core's rate. Neither run may play more silence or
 * hold more audio in flight than the other: priming fixes what is in
 * flight, and the queue only moves where it waits. */
static void pass_once(bool with_pass, double seconds, size_t *writes,
      size_t *under, double *inflight_ms)
{
   audio_driver_state_t *st = &audio_driver_st;
   pthread_t cons, dev;
   size_t    per_frame = (size_t)(CORE_RATE / FPS);
   long      step_ns   = (long)(1e9 / FPS);
   struct timespec next;
   size_t    i, n = (size_t)(FPS * seconds), u0 = 0, w0 = 0;
   double    sum = 0.0;
   long      samples = 0;

   dev_pass_reserve = with_pass ? 2048 * CHANNELS : 0;
   clocked_driver.set_pass_bytes = with_pass ? cdev_set_pass_bytes : NULL;
   *writes = *under = 0; *inflight_ms = 0.0;
   if (!pipeline_up(2))
   {
      printf("pass: fixture failed\n");
      paced_failures++;
      return;
   }
   config_get_ptr()->bools.audio_sync = false;
   AUDIO_FLAGS_CLEAR(st, AUDIO_FLAG_CONTROL);
   audio_driver_publish_runloop();
   retro_atomic_store_release_int(&dev_running, 1);
   retro_atomic_store_release_int(&consumer_run, 1);
   pthread_create(&dev,  NULL, dev_thread, NULL);
   pthread_create(&cons, NULL, consumer,   NULL);
   clock_gettime(CLOCK_MONOTONIC, &next);
   for (i = 0; i < n + (size_t)FPS; i++)
   {
      next.tv_nsec += step_ns;
      next.tv_sec  += next.tv_nsec / 1000000000L;
      next.tv_nsec %= 1000000000L;
      clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
      audio_driver_submit(st, 1.0f, frame_audio, per_frame * 2,
            false, false, false, true);
      audio_driver_pipeline_signal(st);
      /* a second to settle, then measured */
      if (i == (size_t)FPS)
      {
         u0 = retro_atomic_load_acquire_size(&dev_underruns);
         w0 = retro_atomic_load_acquire_size(&dev_writes);
      }
      if (i >= (size_t)FPS)
      {
         /* in flight just before the next publish: the pipe and the
          * device's queue together */
         size_t pipe = retro_spsc_read_avail(&st->pipe_ring) / st->pipe_frame_bytes;
         size_t devq = retro_atomic_load_acquire_size(&dev_filled) / CHANNELS;
         sum += (double)(pipe + devq);
         samples++;
      }
   }
   *writes = retro_atomic_load_acquire_size(&dev_writes) - w0;
   *under  = retro_atomic_load_acquire_size(&dev_underruns) - u0;
   *inflight_ms = samples ? sum / samples * 1000.0 / OUT_RATE : 0.0;
   retro_atomic_store_release_int(&consumer_run, 0);
   retro_atomic_store_release_int(&dev_running, 0);
   audio_driver_pipeline_wake();
   dev_signal();
   pthread_join(cons, NULL);
   pthread_join(dev,  NULL);
   pipeline_down();
   clocked_driver.set_pass_bytes = NULL;
   dev_pass_reserve = 0;
}

static void pass_case(double seconds)
{
   size_t w[2], u[2];
   double f[2];
   int    k;
   printf("Audio Sync and rate control off, a 2 ms device, with and without set_pass_bytes:\n");
   for (k = 0; k < 2; k++)
   {
      int attempt;
      /* a host that takes the consumer off its core shows as short
       * pulls whatever the pass size: the whole-pass run is retried,
       * and only one that never runs as clean as the chunks fails */
      for (attempt = 0; attempt < TRIES(3); attempt++)
      {
         pass_once(k != 0, seconds, &w[k], &u[k], &f[k]);
         if (!k || u[1] <= u[0])
            break;
      }
      printf("  %-14s | %6.0f writes/s, %u short pulls, %.2f ms in flight\n",
            k ? "whole pass" : "buffer chunks", w[k] / seconds,
            (unsigned)u[k], f[k]);
   }
   if (!(w[1] * 4 < w[0]))
   {
      printf("FAIL: whole passes took %u writes against %u in chunks\n",
            (unsigned)w[1], (unsigned)w[0]);
      paced_failures++;
   }
   if (u[1] > u[0])
   {
      printf("FAIL: whole passes ran the device short %u times against %u\n",
            (unsigned)u[1], (unsigned)u[0]);
      paced_failures++;
   }
   if (f[1] > f[0] * 1.05 + 0.5)
   {
      printf("FAIL: whole passes held %.2f ms in flight against %.2f ms\n",
            f[1], f[0]);
      paced_failures++;
   }
}

/* --- fast-forward, then back to speed -------------------------------- */
/* Fast-forward runs the writer non-blocking at five times the content's
 * rate, which leaves the ring and the device full. Back at speed the
 * writer blocks again, and everything fast-forward queued would hold
 * the core, a frame at a time, until it had played out: a hitch of a
 * hundred milliseconds and a second or more of frames held, which a
 * VRR display shows as judder. audio_driver_fastforward_end() has to
 * clear it, threaded and inline, under a schedule of either kind.
 *
 * A pause - the menu - drains the device instead, and the resume tops it
 * up with silence; past rate control's setpoint, that top-up held the
 * first frames back the same way. */
static unsigned ff_exit_failures;


static bool ff_exit_once(bool inline_path, unsigned pace, bool paused,
      unsigned *held, double *worst, double *host)
{
   audio_driver_state_t *st = &audio_driver_st;
   runloop_state_t      *rs = runloop_state_get_ptr();
   int       core_fd   = thread_cpu_wait_open(thread_id());
   int       cons_fd   = -1;
   pthread_t cons, dev;
   size_t    per_frame = (size_t)(CORE_RATE / FPS);
   long      step_ns   = (long)(1e9 / FPS);
   struct timespec next;
   int       phase, i;

   *held  = 0;
   *worst = 0.0;
   *host  = 0.0;
   if (!pipeline_up(64))
   {
      printf("ff_exit: fixture failed\n");
      ff_exit_failures++;
      thread_cpu_wait_close(&core_fd);
      return false;
   }
   config_get_ptr()->bools.audio_pipeline_fill_cap = true;
   rs->pace = pace;
   if (inline_path)
   {
      AUDIO_FLAGS_CLEAR(st, AUDIO_FLAG_PIPELINE_THREADED);
      st->pipe_threaded = false;
   }
   audio_driver_publish_runloop();
   retro_atomic_store_release_int(&dev_running, 1);
   retro_atomic_store_release_int(&consumer_run, 1);
   pthread_create(&dev, NULL, dev_thread, NULL);
   if (!inline_path)
      pthread_create(&cons, NULL, consumer, NULL);

   clock_gettime(CLOCK_MONOTONIC, &next);
   /* A second and a half at speed, one fast-forwarding or paused, one
    * back */
   for (phase = 0; phase < 3; phase++)
   {
      int  n      = phase == 0 ? 90 : phase == 1 ? (paused ? 60 : 300) : 60;
      long period = (phase == 1 && !paused) ? step_ns / 5 : step_ns;
      if (paused)
      {
         if (phase)
            audio_driver_pause_fade(phase == 1);
      }
      else if (phase == 1)
      {
         rs->flags |= RUNLOOP_FLAG_FASTMOTION;
         rs->pace   = RUNLOOP_PACE_TIMER;
         AUDIO_FLAGS_SET(st, AUDIO_FLAG_NONBLOCK);
      }
      else if (phase == 2)
      {
         /* As the runloop leaves it: before the writer blocks again */
         rs->flags &= ~RUNLOOP_FLAG_FASTMOTION;
         rs->pace   = pace;
         audio_driver_fastforward_end();
         AUDIO_FLAGS_CLEAR(st, AUDIO_FLAG_NONBLOCK);
      }
      /* Running for two phases, the consumer has set its id */
      if (phase == 2 && !inline_path)
         cons_fd = thread_cpu_wait_open(
               retro_atomic_load_acquire_int(&consumer_tid));
      for (i = 0; i < n; i++)
      {
         struct timespec now, t0, t1;
         double ms;
         long long core_w = 0, cons_w = 0;
         clock_gettime(CLOCK_MONOTONIC, &now);
         if ((now.tv_sec - next.tv_sec) * 1000000000L
               + (now.tv_nsec - next.tv_nsec) > period)
            next = now;
         next.tv_nsec += period;
         next.tv_sec  += next.tv_nsec / 1000000000L;
         next.tv_nsec %= 1000000000L;
         clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
         if (phase == 2)
         {
            core_w = -thread_cpu_wait_ns(core_fd);
            cons_w = -thread_cpu_wait_ns(cons_fd);
         }
         clock_gettime(CLOCK_MONOTONIC, &t0);
         audio_driver_publish_runloop();
         retro_atomic_store_release_int(&st->pipe_first_publish, 1);
         if (!(paused && phase == 1))
            audio_driver_submit(st, 1.0f, frame_audio, per_frame * 2,
                  false, false, phase == 1, true);
         clock_gettime(CLOCK_MONOTONIC, &t1);
         if (phase == 2)
         {
            cons_w += thread_cpu_wait_ns(cons_fd);
            core_w += thread_cpu_wait_ns(core_fd);
         }
         audio_driver_pipeline_signal(st);
         ms = (t1.tv_sec - t0.tv_sec) * 1000.0
            + (t1.tv_nsec - t0.tv_nsec) / 1e6;
         if (phase == 2)
         {
            /* Time the core or the consumer spent ready to run but
             * without a CPU, between the reads around t0 and t1, is
             * the host's, not the pipe's. Summed, as the core waits on
             * the consumer and then on a CPU one after the other; where
             * both wait at once, or the reads catch a tick either side
             * of the publish, that is more than the publish took, so
             * never more than the publish itself. */
            double waited = (core_w + cons_w) / 1e6;
            if (waited > ms)
               waited = ms;
            if (waited > *host)
               *host = waited;
            ms -= waited;
            if (ms > 1.0)
               (*held)++;
            if (ms > *worst)
               *worst = ms;
         }
      }
   }

   retro_atomic_store_release_int(&consumer_run, 0);
   retro_atomic_store_release_int(&dev_running, 0);
   audio_driver_pipeline_wake();
   dev_signal();
   if (!inline_path)
      pthread_join(cons, NULL);
   pthread_join(dev, NULL);
   /* A later run must not read this consumer's id before its own
    * consumer has set one: the kernel can hand the id on */
   retro_atomic_store_release_int(&consumer_tid, 0);
   thread_cpu_wait_close(&cons_fd);
   thread_cpu_wait_close(&core_fd);
   pipeline_down();
   rs->flags = 0;
   rs->pace  = 0;
   config_get_ptr()->bools.audio_pipeline_fill_cap = false;
   return true;
}

/* only: lane index + 1, so a runner can take them in parallel; 0 runs
 * them all. */
static void ff_exit_case(unsigned only)
{
   static const struct { bool inl; unsigned pace; bool paused; const char *name; } lane[] = {
      { false, RUNLOOP_PACE_TIMER, false, "fast-forward, threaded, frame limiter" },
      { false, RUNLOOP_PACE_VSYNC, false, "fast-forward, threaded, vsync" },
      { true,  RUNLOOP_PACE_TIMER, false, "fast-forward, inline, frame limiter" },
      { false, RUNLOOP_PACE_TIMER, true,  "pause, threaded, frame limiter" },
      { true,  RUNLOOP_PACE_TIMER, true,  "pause, inline, frame limiter" }
   };
   size_t i;
   printf("the second after fast-forward or a pause, 64 ms:\n");
   for (i = 0; i < sizeof(lane) / sizeof(lane[0]); i++)
   {
      unsigned held = 0;
      double   worst = 0.0, host = 0.0;
      int      attempt;
      if (only && i + 1 != only)
         continue;
      paced_settings_run++;
      /* Held: over a millisecond, once the time the host kept the core
       * or the consumer from a CPU is taken off; the longest under a
       * frame. A host can hold a publish in ways this does not count,
       * so only a lane that never runs clean fails. */
      for (attempt = 0; attempt < TRIES(3); attempt++)
      {
         if (!ff_exit_once(lane[i].inl, lane[i].pace, lane[i].paused,
                  &held, &worst, &host))
            break;
         if (held <= 6 && worst < 16.0)
            break;
      }
      printf("  %-38s | %2u frames held, longest %6.1f ms, host %5.1f ms\n",
            lane[i].name, held, worst, host);
      if (held > 6 || !(worst < 16.0))
      {
         printf("FAIL: %s held the core on its way back\n", lane[i].name);
         ff_exit_failures++;
      }
   }
}

/* --- a stall, then jitter -------------------------------------------- */
/* Audio Sync and rate control off: the pipe's fill is regulated by
 * nothing, so the cushion it holds ahead of the device is what priming
 * put there.  One stall - the core away for longer than that cushion,
 * and, as a core paced to the display does, not catching up afterwards
 * - burns it.  From then on the core's ordinary jitter, well inside the
 * cushion, reaches the device as silence unless the pipe primes again.
 *
 * The device holds 8 ms; the jitter is up to 12 ms, past the device and
 * well short of the cushion of a frame plus the device.  Passes when
 * the tail after the stall has no short pull. */

/* A thread that only sleeps a millisecond at a time and notes how late
 * each wake comes. The fixture's own threads - the pipeline's consumer
 * above all, which a sanitizer slows several-fold - run on the same
 * cores; when this is held off past a quarter frame, so were they, and
 * an underrun in that window is the host's, not the pipe's. */
static bool stall_case_once(void)
{
   audio_driver_state_t *st = &audio_driver_st;
   long      host_stall_ns  = 0;
   pthread_t cons, dev, can;
   size_t    per_frame = (size_t)(CORE_RATE / FPS);
   size_t    i;
   struct timespec next;
   long      step_ns   = (long)(1e9 / FPS);
   size_t    before_under, before_silent, after_under, after_silent;
   unsigned  seed = 12345;

   if (!pipeline_up(8))
   {
      printf("stall: fixture failed\n");
      stall_failures++;
      return true;
   }
   /* The unregulated path: no sync, no rate control. */
   config_get_ptr()->bools.audio_sync = false;
   AUDIO_FLAGS_CLEAR(st, AUDIO_FLAG_CONTROL);
   audio_driver_publish_runloop();

   retro_atomic_store_release_int(&dev_running, 1);
   retro_atomic_store_release_int(&consumer_run, 1);
   pthread_create(&dev,  NULL, dev_thread, NULL);
   pthread_create(&cons, NULL, consumer,   NULL);

   clock_gettime(CLOCK_MONOTONIC, &next);
   /* Steady for a second */
   for (i = 0; i < (size_t)FPS; i++)
   {
      next.tv_nsec += step_ns;
      next.tv_sec  += next.tv_nsec / 1000000000L;
      next.tv_nsec %= 1000000000L;
      clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
      audio_driver_submit(st, 1.0f, frame_audio, per_frame * 2,
            false, false, false, true);
      audio_driver_pipeline_signal(st);
   }
   /* The stall: 60 ms away, and the schedule moves with it */
   next.tv_nsec += 60000000L;
   next.tv_sec  += next.tv_nsec / 1000000000L;
   next.tv_nsec %= 1000000000L;
   clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
   /* Half a second for the stall's own silence and the re-prime to
    * settle, then the count that matters */
   for (i = 0; i < (size_t)(FPS / 2); i++)
   {
      next.tv_nsec += step_ns;
      next.tv_sec  += next.tv_nsec / 1000000000L;
      next.tv_nsec %= 1000000000L;
      clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
      audio_driver_submit(st, 1.0f, frame_audio, per_frame * 2,
            false, false, false, true);
      audio_driver_pipeline_signal(st);
   }
   before_under  = retro_atomic_load_acquire_size(&dev_underruns);
   before_silent = retro_atomic_load_acquire_size(&dev_silent_samples);

   canary_worst_ns   = 0;
   dev_worst_late_ns = 0;
   consumer_worst_ns = 0;
   clock_gettime(CLOCK_MONOTONIC, &measure_t0);
   retro_atomic_store_release_int(&signal_at_us, 0);
   retro_atomic_store_release_int(&dev_measure, 1);
   retro_atomic_store_release_int(&canary_run, 1);
   pthread_create(&can, NULL, canary, NULL);

   /* Three seconds of jitter: frames up to 12 ms late, the schedule
    * kept, so each late frame is made up by the next */
   for (i = 0; i < (size_t)(FPS * 3); i++)
   {
      struct timespec at = next;
      long late_ns;
      next.tv_nsec += step_ns;
      next.tv_sec  += next.tv_nsec / 1000000000L;
      next.tv_nsec %= 1000000000L;
      at = next;
      seed    = seed * 1103515245u + 12345u;
      late_ns = (long)((seed >> 16) % 12001) * 1000L;
      at.tv_nsec += late_ns;
      at.tv_sec  += at.tv_nsec / 1000000000L;
      at.tv_nsec %= 1000000000L;
      clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &at, NULL);
      /* How late this thread actually woke past the lateness it
       * meant: a host that descheduled the whole process for a frame
       * or more makes the device's count meaningless, and the run is
       * retried rather than read. */
      {
         struct timespec now;
         long overshoot_ns;
         clock_gettime(CLOCK_MONOTONIC, &now);
         overshoot_ns = (now.tv_sec - at.tv_sec) * 1000000000L
            + (now.tv_nsec - at.tv_nsec);
         if (overshoot_ns > host_stall_ns)
            host_stall_ns = overshoot_ns;
      }
      audio_driver_submit(st, 1.0f, frame_audio, per_frame * 2,
            false, false, false, true);
      /* The oldest frame the consumer has not answered keeps its
       * stamp: a consumer frames behind is measured from the first. */
      retro_atomic_cas_int(&signal_at_us, 0, measure_now_us());
      audio_driver_pipeline_signal(st);
   }
   /* Counted at the last publish, before the tail drains: the drain
    * is the run ending, not the core being late. */
   after_under  = retro_atomic_load_acquire_size(&dev_underruns);
   after_silent = retro_atomic_load_acquire_size(&dev_silent_samples);
   retro_atomic_store_release_int(&canary_run, 0);
   retro_atomic_store_release_int(&dev_measure, 0);
   pthread_join(can, NULL);
   usleep(50000);

   retro_atomic_store_release_int(&consumer_run, 0);
   retro_atomic_store_release_int(&dev_running, 0);
   audio_driver_pipeline_wake();
   dev_signal();
   pthread_join(cons, NULL);
   pthread_join(dev,  NULL);

   pipeline_down();

   /* Any of the fixture's threads held off for more than a quarter
    * frame - the core's wake, the device's, a canary's on the same
    * cores, or the consumer's answer to a frame - is the host, not the
    * pipe: inconclusive, whichever way the count went. Reads after the
    * joins above. */
   if (     host_stall_ns     > 4000000L
         || dev_worst_late_ns > 4000000L
         || canary_worst_ns   > 4000000L
         || consumer_worst_ns > 4000000L)
   {
      printf("stall: the host held a fixture thread off (core %.1f ms, device"
            " %.1f ms, canary %.1f ms, consumer %.1f ms); retrying\n",
            host_stall_ns / 1e6, dev_worst_late_ns / 1e6,
            canary_worst_ns / 1e6, consumer_worst_ns / 1e6);
      return false;
   }

   printf("stall: %u short pull%s through the stall; after it, with jitter"
         " to 12 ms: %u short pull%s, %.2f ms silence\n",
         (unsigned)before_under, before_under == 1 ? "" : "s",
         (unsigned)(after_under - before_under),
         (after_under - before_under) == 1 ? "" : "s",
         (double)(after_silent - before_silent) / CHANNELS * 1000.0 / OUT_RATE);
   if (!before_under)
   {
      printf("FAIL: the stall did not reach the device; the lane is not exercised\n");
      stall_failures++;
   }
   if (after_under != before_under)
   {
      printf("FAIL: the pipe did not prime again after the stall - jitter inside"
            " the cushion reached the device\n");
      stall_failures++;
   }
   else
      printf("ok: the pipe primed again after the stall\n");
   return true;
}

static void stall_case(void)
{
   int attempt;
   for (attempt = 0; attempt < TRIES(10); attempt++)
      if (stall_case_once())
         return;
   printf("stall: the host never left the fixture alone for a run; inconclusive\n");
}

int main(int argc, char **argv)
{
   static const unsigned sweep[] = { 8, 12, 16, 24, 32, 40, 48, 64 };
   /* The first second primes; a sanitized build runs one more */
   double seconds = (argc > 1) ? atof(argv[1]) : CLOCK_MEASURED ? 3.0 : 2.0;
   const char *only;
   size_t i;

   memset(frame_audio, 0, sizeof(frame_audio));
   for (i = 0; i < 4096 * 2; i++)
      frame_audio[i] = (int16_t)(8000.0 * sin((double)i * 0.05));

   printf("threaded pipeline against a clocked device, %.0f s per setting, %g fps core\n",
         seconds, FPS);
   if (getenv("SYNC_OFF_ONLY"))
   {
      sync_off_case(seconds);
      return (CLOCK_MEASURED && paced_failures) ? 1 : 0;
   }
   if ((only = getenv("PACED_ONLY")))
   {
      /* PACED_ONLY=1 runs them all; a lane's name runs that one, so a
       * runner can take the lanes in parallel, each in real time */
      bool all = !strcmp(only, "1");
      /* What no lane above covers, by name only */
      if (!strcmp(only, "sweep"))
      {
         for (i = 0; i < sizeof(sweep) / sizeof(sweep[0]); i++)
            run_one(sweep[i], seconds);
         return 0;
      }
      if (!strcmp(only, "stall"))
      {
         stall_case();
         return (CLOCK_MEASURED && stall_failures) ? 1 : 0;
      }
      if (all || !strcmp(only, "audio_paced"))
      {
         audio_paced_case(seconds, 0);
         paced_settings_run++;
      }
      /* audio_paced_16, _32 or _64: that device latency alone */
      else if (!strncmp(only, "audio_paced_", 12))
      {
         unsigned l = (unsigned)atoi(only + 12);
         if (l != 16 && l != 32 && l != 64)
         {
            printf("PACED_ONLY=%s: no such lane\n", only);
            return 1;
         }
         audio_paced_case(seconds, l);
         paced_settings_run++;
      }
      /* setpoint_16/_32/_64, rate_control_32/_64 and ff_exit_1 to _5:
       * one setting alone, so the longest lane, not the longest case,
       * sets how long a runner waits */
      if (all || !strcmp(only, "setpoint"))
         setpoint_case(seconds, 0);
      else if (!strncmp(only, "setpoint_", 9))
         setpoint_case(seconds, (unsigned)atoi(only + 9));
      if (all || !strcmp(only, "rate_control"))
         rate_control_case(seconds, 0);
      else if (!strncmp(only, "rate_control_", 13))
         rate_control_case(seconds, (unsigned)atoi(only + 13));
      if (all || !strcmp(only, "sync_off"))
      {
         sync_off_case(seconds);
         paced_settings_run++;
      }
      if (all || !strcmp(only, "pass"))
      {
         pass_case(seconds);
         paced_settings_run++;
      }
      if (all || !strcmp(only, "low_latency"))
      {
         low_latency_case(seconds);
         paced_settings_run++;
      }
      if (all || !strcmp(only, "setting"))
      {
         setting_case(seconds);
         paced_settings_run++;
      }
      if (all || !strcmp(only, "ff_exit"))
         ff_exit_case(0);
      else if (!strncmp(only, "ff_exit_", 8))
         ff_exit_case((unsigned)atoi(only + 8));
      if (!paced_settings_run)
      {
         printf("PACED_ONLY=%s: no such lane\n", only);
         return 1;
      }
      return (CLOCK_MEASURED && (paced_failures || ff_exit_failures)) ? 1 : 0;
   }
   if (getenv("FF_EXIT_ONLY"))
   {
      ff_exit_case(0);
      return (CLOCK_MEASURED && ff_exit_failures) ? 1 : 0;
   }
   for (i = 0; i < sizeof(sweep) / sizeof(sweep[0]); i++)
      run_one(sweep[i], seconds);
   audio_paced_case(seconds, 0);
   setpoint_case(seconds, 0);
   rate_control_case(seconds, 0);
   sync_off_case(seconds);
   pass_case(seconds);
   low_latency_case(seconds);
   setting_case(seconds);
   ff_exit_case(0);
   stall_case();
   if (!CLOCK_MEASURED)
   {
      printf("sanitized: the clock is not measured; %u finding(s) above not counted\n",
            stall_failures + paced_failures + ff_exit_failures);
      return 0;
   }
   return (stall_failures || paced_failures || ff_exit_failures) ? 1 : 0;
}
