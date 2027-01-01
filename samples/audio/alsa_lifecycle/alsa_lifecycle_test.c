/* Harness for the ALSA driver's stop/start and its blocking paths.
 *
 * stop() and start() are the frontend's notion, and alive() must
 * follow them on every device: one that can pause, one that cannot,
 * and one that says it can and refuses when asked. The null PCM is
 * opened for real; the libasound calls that decide the outcome -
 * can_pause, pause, drop, prepare - are interposed with -Wl,--wrap and
 * scripted, and each one records that it was called.
 *
 * The blocking write is exercised the same way: writei and wait are
 * scripted so the harness can count how often the driver waits, hand
 * it EAGAIN, and hand it an XRUN, and assert that the write returns.
 * The capture read runs against the same scripted wait, since it is
 * the same contract on the other stream. Its stream state can be
 * scripted too - an overrun, a suspend, a pause - with snd_pcm_start
 * refusing a stream that is not prepared, as libasound does. Every wait the driver makes
 * passes through the wrap, which fails the run on an unbounded one,
 * and a watchdog thread turns a hang into an abort. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
#include <limits.h>

#include <alsa/asoundlib.h>
#include <boolean.h>
#include <retro_atomic.h>

#include "../../../audio/audio_driver.h"
#include "../../../audio/microphone_driver.h"

extern audio_driver_t audio_alsa;
extern microphone_driver_t microphone_alsa;

static unsigned failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { printf("      FAIL: "); printf(__VA_ARGS__); printf("\n"); failures++; } } while (0)

/* --- the script ------------------------------------------------------- */

static int      scr_can_pause  = 1;   /* what hw_params reports */
static int      scr_pause_rc   = 0;   /* what snd_pcm_pause() returns */
static unsigned n_pause_on, n_pause_off, n_drop, n_prepare;
static int      scr_state = -1;

/* The write loop: what writei returns each call, and how many waits. */
static int      scr_writei_seq[16];   /* frames accepted or a negative error; unscripted calls accept all */
static unsigned scr_writei_i, scr_writei_n;
static unsigned n_writei, n_wait, n_recover;
static int      scr_wait_rc = 1;

int __real_snd_pcm_hw_params_can_pause(const snd_pcm_hw_params_t *params);
int __wrap_snd_pcm_hw_params_can_pause(const snd_pcm_hw_params_t *params)
{
   (void)params;
   return scr_can_pause;
}

int __real_snd_pcm_pause(snd_pcm_t *pcm, int enable);
int __wrap_snd_pcm_pause(snd_pcm_t *pcm, int enable)
{
   (void)pcm;
   if (enable) n_pause_on++; else n_pause_off++;
   return scr_pause_rc;
}

int __real_snd_pcm_drop(snd_pcm_t *pcm);
int __wrap_snd_pcm_drop(snd_pcm_t *pcm)
{
   n_drop++;
   if (scr_state >= 0)
   {
      scr_state = SND_PCM_STATE_SETUP;
      return 0;
   }
   return __real_snd_pcm_drop(pcm);
}

int __real_snd_pcm_prepare(snd_pcm_t *pcm);
int __wrap_snd_pcm_prepare(snd_pcm_t *pcm)
{
   n_prepare++;
   if (scr_state >= 0)
   {
      scr_state = SND_PCM_STATE_PREPARED;
      return 0;
   }
   return __real_snd_pcm_prepare(pcm);
}

snd_pcm_sframes_t __real_snd_pcm_writei(snd_pcm_t *pcm, const void *buffer, snd_pcm_uframes_t size);
snd_pcm_sframes_t __wrap_snd_pcm_writei(snd_pcm_t *pcm, const void *buffer, snd_pcm_uframes_t size)
{
   int r;
   (void)pcm; (void)buffer;
   n_writei++;
   if (scr_writei_i < scr_writei_n)
   {
      r = scr_writei_seq[scr_writei_i++];
      if (r < 0)
         return r;
      return r < (int)size ? r : (snd_pcm_sframes_t)size;
   }
   return (snd_pcm_sframes_t)size;
}

int __real_snd_pcm_wait(snd_pcm_t *pcm, int timeout);
int __wrap_snd_pcm_wait(snd_pcm_t *pcm, int timeout)
{
   (void)pcm;
   n_wait++;
   CHECK(timeout >= 0, "a blocking path waited without a bound (timeout %d)", timeout);
   return scr_wait_rc;
}

/* The stream state, scripted: -1 is the real one. snd_pcm_recover()
 * prepares an overrun or suspended stream - or, when a resume is
 * scripted, takes a suspended one straight back to running - and
 * snd_pcm_start() refuses anything that is not prepared. */
static int      scr_resume_running;
static unsigned n_start;
static int fail_next_start;

snd_pcm_state_t __real_snd_pcm_state(snd_pcm_t *pcm);
snd_pcm_state_t __wrap_snd_pcm_state(snd_pcm_t *pcm)
{
   if (scr_state >= 0)
      return (snd_pcm_state_t)scr_state;
   return __real_snd_pcm_state(pcm);
}

int __real_snd_pcm_start(snd_pcm_t *pcm);
int __wrap_snd_pcm_start(snd_pcm_t *pcm)
{
   n_start++;
   if (fail_next_start)
   {
      fail_next_start = 0;
      return -EIO;
   }
   if (scr_state < 0)
      return __real_snd_pcm_start(pcm);
   if (scr_state != SND_PCM_STATE_PREPARED)
      return -EBADFD;
   scr_state = SND_PCM_STATE_RUNNING;
   return 0;
}

/* The capture read: what readi returns, and how often it was called. */
static int      scr_readi_rc = -EAGAIN;
static int      scr_after_partial = -EAGAIN;
static unsigned n_readi;
static void *stop_on_read_drv, *stop_on_read_mic;

snd_pcm_sframes_t __real_snd_pcm_readi(snd_pcm_t *pcm, void *buffer, snd_pcm_uframes_t size);
snd_pcm_sframes_t __wrap_snd_pcm_readi(snd_pcm_t *pcm, void *buffer, snd_pcm_uframes_t size)
{
   (void)pcm; (void)buffer;
   n_readi++;
   if (scr_readi_rc == 0)
      return (snd_pcm_sframes_t)size;
   if (scr_readi_rc > 0)
   {
      int frames = scr_readi_rc;
      if (stop_on_read_mic)
      {
         microphone_alsa.stop_mic(stop_on_read_drv, stop_on_read_mic);
         stop_on_read_mic = NULL;
      }
      scr_readi_rc = scr_after_partial;
      return (snd_pcm_uframes_t)frames < size ? frames : (snd_pcm_sframes_t)size;
   }
   /* An overrun stops the stream, as the device does. */
   if (scr_readi_rc == -EPIPE && scr_state >= 0)
      scr_state = SND_PCM_STATE_XRUN;
   return scr_readi_rc;
}

/* Nonzero: the next avail returns it once, and an overrun stops the
 * stream the way the device does. */
static int scr_avail_rc;

snd_pcm_sframes_t __real_snd_pcm_avail(snd_pcm_t *pcm);
snd_pcm_sframes_t __wrap_snd_pcm_avail(snd_pcm_t *pcm)
{
   if (scr_avail_rc)
   {
      int rc       = scr_avail_rc;
      scr_avail_rc = 0;
      if (rc == -EPIPE && scr_state >= 0)
         scr_state = SND_PCM_STATE_XRUN;
      return rc;
   }
   return __real_snd_pcm_avail(pcm);
}

int __real_snd_pcm_recover(snd_pcm_t *pcm, int err, int silent);
int __wrap_snd_pcm_recover(snd_pcm_t *pcm, int err, int silent)
{
   (void)pcm; (void)err; (void)silent;
   n_recover++;
   if (scr_state == SND_PCM_STATE_XRUN)
      scr_state = SND_PCM_STATE_PREPARED;
   else if (scr_state == SND_PCM_STATE_SUSPENDED)
      scr_state = scr_resume_running ? SND_PCM_STATE_RUNNING
                                     : SND_PCM_STATE_PREPARED;
   return 0;
}

/* --- watchdog ---------------------------------------------------------- */

static void *watchdog(void *arg)
{
   (void)arg;
   sleep(20);
   printf("      FAIL: watchdog: a call did not return within 20 s\n");
   fflush(stdout);
   abort();
   return NULL;
}

/* --- scenarios ---------------------------------------------------------- */

static void reset_counts(void)
{
   n_pause_on = n_pause_off = n_drop = n_prepare = 0;
   n_writei = n_wait = n_recover = n_readi = n_start = 0;
   scr_state = -1;
   scr_resume_running = 0;
   scr_readi_rc = -EAGAIN;
   scr_avail_rc = 0;
   scr_writei_i = scr_writei_n = 0;
   scr_wait_rc = 1;
}

static void *open_null(void)
{
   unsigned new_rate = 0;
   void *ctx = audio_alsa.init("null", 48000, 64, &new_rate);
   CHECK(ctx != NULL, "the null PCM did not open");
   return ctx;
}

/* stop() then start() on each kind of device: alive() follows, and the
 * PCM sees the right call. */
static void s_stop_start(int can_pause, int pause_rc, const char *what,
      unsigned want_pause_on, unsigned want_drop, unsigned want_pause_off, unsigned want_prepare)
{
   void *ctx;
   printf("   %s\n", what);
   scr_can_pause = can_pause;
   scr_pause_rc  = pause_rc;
   reset_counts();
   ctx = open_null();
   if (!ctx)
      return;
   CHECK(audio_alsa.alive(ctx), "alive() false right after init");
   CHECK(audio_alsa.stop(ctx), "stop() reported failure");
   CHECK(!audio_alsa.alive(ctx), "alive() true after stop()");
   CHECK(n_pause_on == want_pause_on && n_drop == want_drop,
         "stop() made pause(1) x%u, drop x%u; wanted %u and %u", n_pause_on, n_drop, want_pause_on, want_drop);
   CHECK(audio_alsa.stop(ctx), "a second stop() reported failure");
   CHECK(n_pause_on == want_pause_on && n_drop == want_drop, "a second stop() touched the PCM again");
   CHECK(audio_alsa.start(ctx, false), "start() reported failure");
   CHECK(audio_alsa.alive(ctx), "alive() false after start()");
   CHECK(n_pause_off == want_pause_off && n_prepare >= want_prepare,
         "start() made pause(0) x%u, prepare x%u; wanted %u and at least %u", n_pause_off, n_prepare, want_pause_off, want_prepare);
   audio_alsa.free(ctx);
}

/* A hundred stop/start rounds on a device that drops: nothing leaks,
 * nothing wedges, and the state is right at every step. */
static void s_repeated(void)
{
   void *ctx;
   unsigned i;
   printf("   a hundred stop/start rounds on a device that drops\n");
   scr_can_pause = 0;
   reset_counts();
   ctx = open_null();
   if (!ctx)
      return;
   for (i = 0; i < 100; i++)
   {
      if (!audio_alsa.stop(ctx) || audio_alsa.alive(ctx)) { CHECK(0, "round %u: stop", i); break; }
      if (!audio_alsa.start(ctx, false) || !audio_alsa.alive(ctx)) { CHECK(0, "round %u: start", i); break; }
   }
   CHECK(n_drop == 100 && n_prepare >= 100, "drops %u, prepares %u", n_drop, n_prepare);
   audio_alsa.free(ctx);
}

/* The blocking write: writei first, wait only when the device says
 * EAGAIN, and each wait bounded. */
static void s_blocking_write(void)
{
   void *ctx;
   int16_t buf[256 * 2];
   ssize_t w;
   printf("   the blocking write\n");
   scr_can_pause = 1;
   scr_pause_rc  = 0;
   reset_counts();
   ctx = open_null();
   if (!ctx)
      return;
   audio_alsa.set_nonblock_state(ctx, false);
   memset(buf, 0, sizeof(buf));

   /* Accepted at once: no wait at all. */
   reset_counts();
   w = audio_alsa.write(ctx, buf, sizeof(buf));
   CHECK(w == (ssize_t)sizeof(buf), "a write the device took whole returned %ld", (long)w);
   CHECK(n_wait == 0, "the device took the write whole and the driver waited %u times first", n_wait);

   /* Half now, EAGAIN, then the rest: one wait, for the EAGAIN. */
   reset_counts();
   scr_writei_seq[0] = 128; scr_writei_seq[1] = -EAGAIN; scr_writei_n = 2;
   w = audio_alsa.write(ctx, buf, sizeof(buf));
   CHECK(w == (ssize_t)sizeof(buf), "a write completed across an EAGAIN returned %ld", (long)w);
   CHECK(n_wait == 1, "one EAGAIN, %u waits", n_wait);
   CHECK(n_writei == 3, "three writei calls expected, %u made", n_writei);

   /* An XRUN mid-write: recovered, the write returns what got through. */
   reset_counts();
   scr_writei_seq[0] = 64; scr_writei_seq[1] = -EPIPE; scr_writei_n = 2;
   w = audio_alsa.write(ctx, buf, sizeof(buf));
   CHECK(n_recover == 1, "an XRUN and %u recoveries", n_recover);
   CHECK(w >= 0, "a recovered XRUN returned an error: %ld", (long)w);

   /* EAGAIN forever with a wait that reports nothing: the write must
    * still return - bounded - rather than hold the audio thread. */
   reset_counts();
   scr_writei_seq[0] = -EAGAIN; scr_writei_seq[1] = -EAGAIN; scr_writei_seq[2] = -EAGAIN;
   scr_writei_seq[3] = -EAGAIN; scr_writei_seq[4] = -EAGAIN; scr_writei_seq[5] = -EAGAIN;
   scr_writei_n = 6;
   scr_wait_rc  = 0;
   w = audio_alsa.write(ctx, buf, sizeof(buf));
   CHECK(w >= 0 && w < (ssize_t)sizeof(buf), "a device that never accepts: write returned %ld", (long)w);
   CHECK(n_wait >= 1 && n_wait <= 4, "a device that never accepts was waited on %u times", n_wait);

   /* After one accepted stereo frame, a PCM may repeatedly return zero
    * even though its wait says it is writable. */
   reset_counts();
   scr_writei_seq[0] = 1;
   scr_writei_seq[1] = scr_writei_seq[2] = scr_writei_seq[3] = 0;
   scr_writei_n = 4;
   scr_wait_rc = 1;
   w = audio_alsa.write(ctx, buf, sizeof(buf));
   CHECK(w == (audio_alsa.use_float(ctx) ? 8 : 4) && n_wait == 2 && n_writei == 4,
         "zero progress after one frame: %ld bytes, %u waits, %u writes", (long)w, n_wait, n_writei);

   /* Non-blocking: EAGAIN returns at once, no wait. */
   reset_counts();
   audio_alsa.set_nonblock_state(ctx, true);
   scr_writei_seq[0] = -EAGAIN; scr_writei_n = 1;
   w = audio_alsa.write(ctx, buf, sizeof(buf));
   CHECK(w == 0 && n_wait == 0, "non-blocking EAGAIN: returned %ld after %u waits", (long)w, n_wait);
   reset_counts();
   scr_writei_seq[0] = 0;
   scr_writei_n = 1;
   w = audio_alsa.write(ctx, buf, sizeof(buf));
   CHECK(w == 0 && !n_wait && n_writei == 1,
         "non-blocking zero progress: %ld bytes, %u waits, %u writes", (long)w, n_wait, n_writei);

   {
      unsigned mode;
      ssize_t frame = audio_alsa.use_float(ctx) ? 8 : 4;
      for (mode = 0; mode < 2; mode++)
      {
         audio_alsa.set_nonblock_state(ctx, mode != 0);
         reset_counts();
         scr_writei_seq[0] = 1;
         scr_writei_seq[1] = -ENODEV;
         scr_writei_n = 2;
         w = audio_alsa.write(ctx, buf, sizeof(buf));
         CHECK(w == frame, "write error lost the accepted frame: %ld bytes", (long)w);
         reset_counts();
         scr_writei_seq[0] = -ENODEV;
         scr_writei_n = 1;
         CHECK(audio_alsa.write(ctx, buf, sizeof(buf)) < 0,
               "initial device removal did not fail the write");
      }
      audio_alsa.set_nonblock_state(ctx, false);
      reset_counts();
      scr_writei_seq[0] = 1;
      scr_writei_seq[1] = -EAGAIN;
      scr_writei_n = 2;
      scr_wait_rc = -ENODEV;
      w = audio_alsa.write(ctx, buf, sizeof(buf));
      CHECK(w == frame && n_writei == 2 && n_wait == 1,
            "device removal during wait: %ld bytes, %u writes, %u waits", (long)w, n_writei, n_wait);
   }
   audio_alsa.free(ctx);
}

/* The capture counterpart. A microphone that stops delivering must cost
 * the caller a short read, not the thread: the wait is bounded and the
 * laps run out. #13708 is the playback side of this, long since fixed;
 * the capture read kept the unbounded wait. */
static void s_blocking_read(void)
{
   void *drv, *mic;
   uint8_t buf[2048];
   unsigned new_rate = 0;
   int      got;

   printf("   the blocking capture read\n");
   reset_counts();
   if (!(drv = microphone_alsa.init()))
   {
      CHECK(false, "the microphone driver did not initialize");
      return;
   }
   if (!(mic = microphone_alsa.open_mic(drv, "null", 48000, 64, &new_rate)))
   {
      /* No capture on the null PCM here; the bound is still asserted by
       * every other lane's wrap, so this is not a failure. */
      printf("      no capture device; skipped\n");
      microphone_alsa.free(drv);
      return;
   }
   microphone_alsa.start_mic(drv, mic);

   /* The device never delivers: wait reports a timeout and readi keeps
    * saying EAGAIN. The read has to come back anyway. */
   reset_counts();
   scr_wait_rc  = 0;
   scr_readi_rc = -EAGAIN;
   got = microphone_alsa.read(drv, mic, buf, sizeof(buf));
   CHECK(got >= 0 && got < (int)sizeof(buf),
         "a microphone that never delivers: read returned %d", got);
   CHECK(n_wait >= 1 && n_wait <= 16,
         "a microphone that never delivers was waited on %u times", n_wait);

   /* Delivering again: the read fills and does not wait its laps out. */
   reset_counts();
   scr_wait_rc  = 1;
   scr_readi_rc = 0;
   got = microphone_alsa.read(drv, mic, buf, sizeof(buf));
   CHECK(got == (int)sizeof(buf) && !n_wait,
         "a ready microphone delivered %d bytes with %u waits", got, n_wait);

   /* The device delivers one frame, then stalls. */
   reset_counts();
   scr_wait_rc  = 0;
   scr_readi_rc = 1;
   got = microphone_alsa.read(drv, mic, buf, sizeof(buf));
   CHECK(got == (microphone_alsa.mic_use_float(drv, mic) ? 4 : 2),
         "a stalled read lost its one captured frame (returned %d bytes)", got);

   /* Device removal can surface either on the next read or in a wait. */
   scr_readi_rc = 1;
   scr_after_partial = -ENODEV;
   got = microphone_alsa.read(drv, mic, buf, sizeof(buf));
   CHECK(got == (microphone_alsa.mic_use_float(drv, mic) ? 4 : 2),
         "read error lost the captured frame (returned %d bytes)", got);
   CHECK(microphone_alsa.read(drv, mic, buf, sizeof(buf)) < 0,
         "read error before any frames did not reach the caller");

   scr_readi_rc = 1;
   scr_after_partial = -EAGAIN;
   scr_wait_rc = -ENODEV;
   got = microphone_alsa.read(drv, mic, buf, sizeof(buf));
   CHECK(got == (microphone_alsa.mic_use_float(drv, mic) ? 4 : 2),
         "wait error lost the captured frame (returned %d bytes)", got);
   CHECK(microphone_alsa.read(drv, mic, buf, sizeof(buf)) < 0,
         "wait error before any frames did not reach the caller");

   /* A readiness notification can race with a read that sees EAGAIN. */
   reset_counts();
   scr_wait_rc  = 1;
   scr_readi_rc = -EAGAIN;
   got = microphone_alsa.read(drv, mic, buf, sizeof(buf));
   CHECK(got == 0 && n_wait > 0 && n_wait <= 16,
         "stale readiness returned %d bytes after %u waits", got, n_wait);

   /* Use the real null PCM state transitions after the scripted refusal. */
   reset_counts();
   scr_pause_rc = -ENOSYS;
   CHECK(microphone_alsa.stop_mic(drv, mic), "stop failed after pause refusal");
   CHECK(!microphone_alsa.mic_alive(drv, mic) && n_drop == 1,
         "pause refusal did not stop capture with one drop");
   CHECK(microphone_alsa.stop_mic(drv, mic) && n_drop == 1,
         "repeated stop dropped the device again");
   fail_next_start = 1;
   CHECK(!microphone_alsa.start_mic(drv, mic), "failed start reported success");
   got = microphone_alsa.read(drv, mic, buf, sizeof(buf));
   CHECK(!got && !n_readi && n_start == 1 && !microphone_alsa.mic_alive(drv, mic),
         "read retried a failed start: %d bytes, %u starts, %u reads", got, n_start, n_readi);
   CHECK(microphone_alsa.start_mic(drv, mic) && n_prepare == 1 && n_start == 2
         && microphone_alsa.mic_alive(drv, mic), "dropped capture did not restart");
   scr_pause_rc = 0;

   microphone_alsa.close_mic(drv, mic);
   microphone_alsa.free(drv);
}

/* A capture the caller did not read in time overruns and stops; a
 * suspend stops it too. The read has to bring it back - recover, then
 * start - rather than call snd_pcm_start() on it, which refuses, and
 * fail every read from then on. A stream the frontend paused is left
 * alone. */
static void s_stopped_capture(void)
{
   void *drv, *mic;
   uint8_t buf[2048];
   unsigned new_rate = 0;
   int      got;

   printf("   a capture stopped by an overrun or a suspend\n");
   reset_counts();
   if (!(drv = microphone_alsa.init()))
   {
      CHECK(false, "the microphone driver did not initialize");
      return;
   }
   if (!(mic = microphone_alsa.open_mic(drv, "null", 48000, 64, &new_rate)))
   {
      printf("      no capture device; skipped\n");
      microphone_alsa.free(drv);
      return;
   }
   microphone_alsa.start_mic(drv, mic);

   /* Overrun: recovered, started, and the read delivers. */
   reset_counts();
   scr_state    = SND_PCM_STATE_XRUN;
   scr_wait_rc  = 1;
   scr_readi_rc = 0;
   got = microphone_alsa.read(drv, mic, buf, sizeof(buf));
   CHECK(got == (int)sizeof(buf), "after an overrun: read returned %d", got);
   CHECK(n_recover == 1 && n_start == 1,
         "after an overrun: %u recover(s), %u start(s)", n_recover, n_start);

   /* And the next read is an ordinary one. */
   n_recover = n_start = 0;
   got = microphone_alsa.read(drv, mic, buf, sizeof(buf));
   CHECK(got == (int)sizeof(buf) && n_recover == 0 && n_start == 0,
         "the read after: returned %d, %u recover(s), %u start(s)", got, n_recover, n_start);

   /* Suspended, prepared on recovery: started. */
   reset_counts();
   scr_state    = SND_PCM_STATE_SUSPENDED;
   scr_readi_rc = 0;
   got = microphone_alsa.read(drv, mic, buf, sizeof(buf));
   CHECK(got == (int)sizeof(buf) && n_start == 1,
         "after a suspend: read returned %d, %u start(s)", got, n_start);

   /* Suspended, resumed straight to running: not started again. */
   reset_counts();
   scr_state          = SND_PCM_STATE_SUSPENDED;
   scr_resume_running = 1;
   scr_readi_rc       = 0;
   got = microphone_alsa.read(drv, mic, buf, sizeof(buf));
   CHECK(got == (int)sizeof(buf) && n_start == 0,
         "after a suspend and a resume: read returned %d, %u start(s)", got, n_start);

   /* Paused by the frontend: the read leaves it paused. */
   reset_counts();
   scr_state = SND_PCM_STATE_PAUSED;
   got = microphone_alsa.read(drv, mic, buf, sizeof(buf));
   CHECK(got < 0 && n_start == 0 && n_recover == 0,
         "a paused capture: read returned %d, %u start(s)", got, n_start);

   /* The frontend asks alive() before every read, so an overrun has to
    * pass for alive or the read that mends it never comes. Stop and
    * start have to take the stream from there as well, and a stop must
    * not keep the queue, as a pause would. */
   {
      static const int down[] = { SND_PCM_STATE_XRUN, SND_PCM_STATE_SUSPENDED };
      unsigned i;
      for (i = 0; i < 2; i++)
      {
         reset_counts();
         scr_state = down[i];
         CHECK(microphone_alsa.mic_alive(drv, mic), "state %d is not alive", down[i]);
         CHECK(microphone_alsa.start_mic(drv, mic) && scr_state == SND_PCM_STATE_RUNNING,
               "start from state %d left %d", down[i], scr_state);
         scr_state = down[i];
         CHECK(microphone_alsa.stop_mic(drv, mic) && !microphone_alsa.mic_alive(drv, mic),
               "stop from state %d", down[i]);
         CHECK(microphone_alsa.start_mic(drv, mic) && microphone_alsa.mic_alive(drv, mic),
               "restart after state %d", down[i]);
      }
      reset_counts();
      scr_state = SND_PCM_STATE_RUNNING;
      CHECK(microphone_alsa.stop_mic(drv, mic) && n_drop == 1 && !n_pause_on,
            "a stop kept the queue: %u drops, %u pauses", n_drop, n_pause_on);
      CHECK(microphone_alsa.start_mic(drv, mic), "restart after a drop");
      scr_state = SND_PCM_STATE_DISCONNECTED;
      CHECK(!microphone_alsa.mic_alive(drv, mic), "a device that is gone is alive");
   }

   /* A plugin whose server is gone fails every call and still reads as
    * running: the frontend has to be told, to open another. */
   {
      unsigned i;
      reset_counts();
      scr_state    = SND_PCM_STATE_RUNNING;
      scr_readi_rc = -EIO;
      for (i = 0; i < 7; i++)
         microphone_alsa.read(drv, mic, buf, sizeof(buf));
      scr_readi_rc = 0;
      microphone_alsa.read(drv, mic, buf, sizeof(buf));
      CHECK(microphone_alsa.mic_alive(drv, mic), "errors that ended made it a lost device");
      scr_readi_rc = -EIO;
      for (i = 0; i < 8; i++)
         microphone_alsa.read(drv, mic, buf, sizeof(buf));
      CHECK(!microphone_alsa.mic_alive(drv, mic), "a microphone that only fails is alive");
      microphone_alsa.close_mic(drv, mic);
      reset_counts();
      mic = microphone_alsa.open_mic(drv, "null", 48000, 64, &new_rate);
      microphone_alsa.start_mic(drv, mic);
   }

   /* Stop while readi is returning its first frame. */
   reset_counts();
   scr_state = SND_PCM_STATE_RUNNING;
   scr_readi_rc = 1;
   stop_on_read_drv = drv;
   stop_on_read_mic = mic;
   got = microphone_alsa.read(drv, mic, buf, sizeof(buf));
   CHECK(got == (microphone_alsa.mic_use_float(drv, mic) ? 4 : 2)
         && n_readi == 1 && !n_wait, "stop after one frame: %d bytes, %u reads, %u waits",
         got, n_readi, n_wait);

   reset_counts();
   scr_state = SND_PCM_STATE_PREPARED;
   got = microphone_alsa.read(drv, mic, buf, sizeof(buf));
   CHECK(got == 0 && !n_start && !n_readi && !n_wait,
         "late read after stop: %d bytes, %u starts, %u reads, %u waits",
         got, n_start, n_readi, n_wait);

   reset_counts();
   microphone_alsa.close_mic(drv, mic);
   microphone_alsa.free(drv);
}

/* The capture worker waits on the microphone whether or not the core
 * has it on. A wait must not start a stream the core has off, or the
 * host microphone records anyway (melonds-ds#252). A stream that
 * overran must still restart, or capture stops for good. */
static void s_capture_start(void)
{
   void *drv, *mic;
   uint8_t buf[2048];
   unsigned new_rate = 0;
   size_t   ready;
   int      got;

   printf("   a capture wait starts only a stream that overran\n");
   reset_counts();
   if (!(drv = microphone_alsa.init()))
   {
      CHECK(false, "the microphone driver did not initialize");
      return;
   }
   if (!(mic = microphone_alsa.open_mic(drv, "null", 48000, 64, &new_rate)))
   {
      printf("      no capture device; skipped\n");
      microphone_alsa.free(drv);
      return;
   }

   /* Opened and never started: the core has it off. */
   reset_counts();
   scr_wait_rc = 0;
   ready = microphone_alsa.wait_readable(drv, mic, sizeof(buf));
   CHECK(ready == 0, "a microphone the core has off had %zu bytes ready", ready);
   CHECK(n_start == 0, "a wait started a microphone the core has off (%u start(s))", n_start);
   CHECK(!microphone_alsa.mic_alive(drv, mic), "a wait left a microphone the core has off running");

   /* On, and the wait finds an overrun: recovered and restarted. */
   microphone_alsa.start_mic(drv, mic);
   reset_counts();
   scr_state    = SND_PCM_STATE_RUNNING;
   scr_avail_rc = -EPIPE;
   scr_wait_rc  = 0;
   ready = microphone_alsa.wait_readable(drv, mic, sizeof(buf));
   CHECK(n_recover == 1 && n_start == 1,
         "an overrun in the wait: %u recover(s), %u start(s)", n_recover, n_start);
   CHECK(microphone_alsa.mic_alive(drv, mic), "a microphone that overran in the wait is not running");

   /* On, and the read finds an overrun: the same. */
   reset_counts();
   scr_state    = SND_PCM_STATE_RUNNING;
   scr_wait_rc  = 1;
   scr_readi_rc = -EPIPE;
   got = microphone_alsa.read(drv, mic, buf, sizeof(buf));
   CHECK(got >= 0, "an overrun in the read returned %d", got);
   CHECK(n_recover == 1 && n_start == 1,
         "an overrun in the read: %u recover(s), %u start(s)", n_recover, n_start);
   CHECK(microphone_alsa.mic_alive(drv, mic), "a microphone that overran in the read is not running");

   /* Off again: a signal or a suspend in the wait leaves it off. */
   microphone_alsa.stop_mic(drv, mic);
   reset_counts();
   scr_state    = SND_PCM_STATE_PREPARED;
   scr_avail_rc = -EINTR;
   scr_wait_rc  = 0;
   microphone_alsa.wait_readable(drv, mic, sizeof(buf));
   CHECK(n_start == 0, "a signal in the wait started a microphone the core has off (%u start(s))", n_start);

   reset_counts();
   scr_state    = SND_PCM_STATE_SUSPENDED;
   scr_avail_rc = -ESTRPIPE;
   scr_wait_rc  = 0;
   microphone_alsa.wait_readable(drv, mic, sizeof(buf));
   CHECK(n_recover == 1 && n_start == 0,
         "a suspend in the wait of a microphone the core has off: %u recover(s), %u start(s)",
         n_recover, n_start);

   /* On, suspended, and the device cannot resume: restarted. */
   microphone_alsa.start_mic(drv, mic);
   reset_counts();
   scr_state    = SND_PCM_STATE_SUSPENDED;
   scr_avail_rc = -ESTRPIPE;
   scr_wait_rc  = 0;
   microphone_alsa.wait_readable(drv, mic, sizeof(buf));
   CHECK(n_recover == 1 && n_start == 1,
         "a suspend in the wait of a microphone the core has on: %u recover(s), %u start(s)",
         n_recover, n_start);

   reset_counts();
   microphone_alsa.close_mic(drv, mic);
   microphone_alsa.free(drv);
}

static void s_latency_overflow(void)
{
   unsigned latency = UINT_MAX / 1000 + 1;
   unsigned rate = 0;
   void *pcm = audio_alsa.init("null", 48000, latency, &rate);
   void *drv = microphone_alsa.init();
   CHECK(!pcm, "playback accepted a wrapped buffer duration");
   if (pcm)
      audio_alsa.free(pcm);
   CHECK(drv != NULL, "microphone initialization failed");
   if (drv)
   {
      void *mic = microphone_alsa.open_mic(drv, "null", 48000, latency, &rate);
      CHECK(!mic, "capture accepted a wrapped buffer duration");
      if (mic)
         microphone_alsa.close_mic(drv, mic);
      microphone_alsa.free(drv);
   }
}

/* An unplugged card says so; a plugin whose server is gone may only go
 * on failing. An underrun is neither. */
static void s_lost(void)
{
   static uint8_t buf[256];
   unsigned i;
   void *ctx;

   printf("   a device that is gone\n");
   reset_counts();
   if (!(ctx = open_null()))
      return;
   audio_alsa.write(ctx, buf, sizeof(buf));
   scr_writei_seq[0] = -EPIPE;
   scr_writei_n      = 1;
   audio_alsa.write(ctx, buf, sizeof(buf));
   CHECK(!audio_alsa.lost(ctx), "an underrun passed for a lost device");
   for (i = 0; i < 16; i++)
   {
      /* Failures with audio between them are not a lost device. */
      scr_writei_i      = 0;
      scr_writei_n      = 1;
      scr_writei_seq[0] = -EIO;
      audio_alsa.write(ctx, buf, sizeof(buf));
      audio_alsa.write(ctx, buf, sizeof(buf));
   }
   CHECK(!audio_alsa.lost(ctx), "scattered errors passed for a lost device");
   for (i = 0; i < 8; i++)
   {
      scr_writei_i = 0;
      audio_alsa.write(ctx, buf, sizeof(buf));
   }
   CHECK(audio_alsa.lost(ctx), "a device that only fails is not lost");
   audio_alsa.free(ctx);

   reset_counts();
   if (!(ctx = open_null()))
      return;
   scr_writei_seq[0] = -ENODEV;
   scr_writei_n      = 1;
   CHECK(audio_alsa.write(ctx, buf, sizeof(buf)) < 0 && audio_alsa.lost(ctx),
         "an unplugged device is not lost");
   audio_alsa.free(ctx);
   reset_counts();
}

int main(void)
{
   pthread_t wd;
   pthread_create(&wd, NULL, watchdog, NULL);
   pthread_detach(wd);

   printf("alsa lifecycle:\n");
   s_stop_start(1,  0,    "a device that can pause: stop pauses, start unpauses",         1, 0, 1, 0);
   s_stop_start(0,  0,    "a device that cannot pause: stop drops, start prepares",       0, 1, 0, 1);
   s_stop_start(1, -EIO,  "a device that says it can pause and refuses: stop drops",      1, 1, 0, 1);
   s_latency_overflow();
   s_repeated();
   s_blocking_write();
   s_blocking_read();
   s_stopped_capture();
   s_capture_start();
   s_lost();

   if (failures)
   {
      printf("%u failure(s)\n", failures);
      return 1;
   }
   printf("alsa lifecycle: alive() follows stop and start on every device, and neither blocking path waits without a bound\n");
   return 0;
}
