/* Sink rate estimation: the frontend's slow, integral rate term, put
 * through its paces.
 *
 * A scripted driver on a synthetic clock, the estimator driven with
 * the same clock, so every run is instant and every figure exact. The
 * device counts what it took in whole 480-frame periods, as a shared
 * WASAPI engine does; the writer can refuse a fraction of what it is
 * offered, as a non-blocking writer against a small buffer does; the
 * core can pause, run off rate, or warm up; the threaded pipeline's
 * ring can fill and drain; the main thread can stall. Each scenario
 * is one of those, from a field report or a harness that found it,
 * and asserts what the estimator must do about it.
 *
 * Includes audio/audio_driver.c so the shipping estimator runs. */

#include <stdio.h>
#include <string.h>
#include <math.h>

/* audio_driver_sink_poll() reads the clock and takes its marks through
 * these: the test moves both and counts the clock's reads */
#include <features/features_cpu.h>
static int64_t  poll_clock;
static uint64_t poll_ticks;
static unsigned poll_clock_reads;
static bool     poll_rate_known = true;
static retro_time_t poll_time_usec(void)
{
   poll_clock_reads++;
   return poll_clock;
}
static retro_perf_tick_t poll_perf_counter(void) { return poll_ticks; }
static retro_time_t poll_perf_to_usec(retro_perf_tick_t t)
{
   return poll_rate_known ? (retro_time_t)t : 0;
}
#define cpu_features_get_time_usec    poll_time_usec
#define cpu_features_get_perf_counter poll_perf_counter
#define cpu_features_perf_to_usec     poll_perf_to_usec
#include "../../../audio/audio_driver.c"
#undef cpu_features_get_time_usec
#undef cpu_features_get_perf_counter
#undef cpu_features_perf_to_usec

static unsigned failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { printf("      FAIL: "); printf(__VA_ARGS__); printf("\n"); failures++; } } while (0)

/* --- the device and the source ---------------------------------------- */

static double   dev_ppm       = 0.0;     /* the device's clock against the host's */
static int64_t  clock_usec    = 0;
static bool     dev_frozen    = false;   /* the device stopped consuming */
static size_t   dev_frozen_at = 0;
static unsigned dev_quantum   = 480;     /* it counts in whole periods */
static double   drop_fraction = 0.0;     /* the writer refuses this much */
static double   core_pause_sec = 0.0;    /* per second: time the core produced nothing */
static double   src_ppm       = 0.0;     /* the source's own clock, apart from the ratio */

static size_t dev_frames_consumed(void *data)
{
   double exact;
   (void)data;
   if (dev_frozen)
      return dev_frozen_at;
   exact = (double)clock_usec / 1e6 * 48000.0 * (1.0 + dev_ppm / 1e6);
   return (size_t)(exact / dev_quantum) * dev_quantum;
}
static size_t dev_write_avail(void *data)  { (void)data; return 500; }
static size_t dev_buffer_size(void *data)  { (void)data; return 1000; }
static void  *dev_init(const char *d, unsigned r, unsigned l, unsigned *n)
{ static int h; (void)d; (void)r; (void)l; (void)n; return &h; }
static ssize_t dev_write(void *d, const void *b, size_t s) { (void)d; (void)b; return (ssize_t)s; }
static bool   dev_stop(void *d)               { (void)d; return true; }
static bool   dev_start(void *d, bool s)      { (void)d; (void)s; return true; }
static bool   dev_alive(void *d)              { (void)d; return true; }
static void   dev_nonblock(void *d, bool s)   { (void)d; (void)s; }
static void   dev_free(void *d)               { (void)d; }
static bool   dev_use_float(void *d)          { (void)d; return false; }
static audio_driver_t scripted = {
   dev_init, dev_write, dev_stop, dev_start, dev_alive, dev_nonblock,
   dev_free, dev_use_float, "scripted", NULL, NULL, dev_write_avail,
   dev_buffer_size, NULL, NULL, dev_frames_consumed
};

/* A span of synthetic time, as the write sites account for it: the
 * frontend offered 48000 x ratio frames a second, the driver took all
 * but the refused fraction, and the estimator ran. */
static void run_usec(audio_driver_state_t *st, int64_t usec)
{
   double ratio   = st->src_ratio_curr / st->src_ratio_orig;
   double span    = (double)usec / 1e6;
   double offered = 48000.0 * span * ratio * (1.0 + src_ppm / 1e6)
         * (1.0 - core_pause_sec);
   clock_usec           += usec;
   st->sink_offered_raw += (uint64_t)offered;
   st->sink_offered     += offered / ratio;
   st->sink_accepted    += (uint64_t)(offered * (1.0 - drop_fraction));
   audio_driver_sink_refused(st);
   audio_driver_sink_update(st, clock_usec);
}
static void run_second(audio_driver_state_t *st) { run_usec(st, 1000000); }

/* A second's worth of publishes - the count of one second - arriving
 * @late_usec after the second is up: the source produced at rate, the
 * publish that closes the window was late. */
static void run_second_late(audio_driver_state_t *st, int64_t late_usec)
{
   double ratio   = st->src_ratio_curr / st->src_ratio_orig;
   double offered = 48000.0 * ratio * (1.0 + src_ppm / 1e6);
   clock_usec           += 1000000 + late_usec;
   st->sink_offered_raw += (uint64_t)offered;
   st->sink_offered     += offered / ratio;
   st->sink_accepted    += (uint64_t)offered;
   audio_driver_sink_refused(st);
   audio_driver_sink_update(st, clock_usec);
}
static void run_seconds(audio_driver_state_t *st, int n)
{
   int i;
   for (i = 0; i < n; i++)
      run_second(st);
}

static void reset(audio_driver_state_t *st, bool control)
{
   memset(st, 0, sizeof(*st));
   src_ppm               = 0.0;
   st->current_audio     = &scripted;
   st->src_ratio_orig    = 1.0;
   st->src_ratio_curr    = 1.0;
   st->sink_bias         = 1.0;
   st->rate_control_delta = 0.005f;
   /* A non-blocking writer: the source has its own clock. */
   AUDIO_FLAGS_SET(st, AUDIO_FLAG_ACTIVE | AUDIO_FLAG_NONBLOCK);
   if (control)
      AUDIO_FLAGS_SET(st, AUDIO_FLAG_CONTROL);
   clock_usec     = 0;
   dev_ppm        = 0.0;
   dev_frozen     = false;
   dev_quantum    = 480;
   drop_fraction  = 0.0;
   core_pause_sec = 0.0;
   config_get_ptr()->bools.audio_sink_rate_estimation = true;
   config_get_ptr()->uints.audio_output_sample_rate   = 48000;
   st->out_rate = 48000;
   audio_driver_publish_runloop();
   audio_driver_sink_update(st, clock_usec); /* opens the baseline */
}

static double bias_ppm(const audio_driver_state_t *st) { return (st->sink_bias - 1.0) * 1e6; }
static double dev_meas_ppm(const audio_driver_state_t *st) { return (st->sink_rate_hz / 48000.0 - 1.0) * 1e6; }
static double src_meas_ppm(const audio_driver_state_t *st) { return (st->sink_source_hz / 48000.0 - 1.0) * 1e6; }

/* --- the clocks ------------------------------------------------------- */

/* A device 120 ppm fast, counting in periods, rate control off. Nothing
 * before thirty seconds; the first application within a period's worth
 * of noise over thirty seconds; after five minutes within 40. */
static void s_fast_device(audio_driver_state_t *st)
{
   reset(st, false);
   dev_ppm = 120.0;
   run_seconds(st, 29);
   CHECK(st->sink_applied == 0 && st->sink_bias == 1.0, "a bias was applied before thirty seconds");
   run_seconds(st, 9);
   printf("      at 38 s: bias %+.0f ppm, device measured %+.0f ppm\n", bias_ppm(st), dev_meas_ppm(st));
   CHECK(st->sink_applied >= 1, "no bias applied by 38 s");
   CHECK(fabs(bias_ppm(st) - 120.0) < 400.0, "first application %+.0f ppm, off by more than a period's worth", bias_ppm(st));
   run_seconds(st, 262);
   printf("      at 300 s: bias %+.0f ppm, applied %u times\n", bias_ppm(st), st->sink_applied);
   CHECK(fabs(bias_ppm(st) - 120.0) < 40.0, "after five minutes bias %+.0f ppm, expected +120", bias_ppm(st));
   CHECK(fabs(audio_driver_sink_bias(st) - st->sink_bias) < 1e-7, "the bias the resampler reads is not the bias");
}

/* The other direction. */
static void s_slow_device(audio_driver_state_t *st)
{
   reset(st, false);
   dev_ppm = -80.0;
   run_seconds(st, 300);
   printf("      bias %+.0f ppm\n", bias_ppm(st));
   CHECK(fabs(bias_ppm(st) + 80.0) < 40.0, "bias %+.0f ppm, expected -80", bias_ppm(st));
}

/* Two hours: the sums are doubles over a session, and must neither
 * drift nor lose the crystal. */
static void s_long_session(audio_driver_state_t *st)
{
   reset(st, false);
   dev_ppm = 37.0;
   run_seconds(st, 7200);
   printf("      after two hours: bias %+.0f ppm, applied %u times\n", bias_ppm(st), st->sink_applied);
   CHECK(fabs(bias_ppm(st) - 37.0) < 5.0, "after two hours bias %+.0f ppm, expected +37", bias_ppm(st));
}

/* The estimator is driven from every write; a core writing per frame
 * and one writing per second must measure the same clock. */
static void s_write_cadence(audio_driver_state_t *st)
{
   double per_frame, per_second;
   int i;
   reset(st, false);
   dev_ppm = 120.0;
   for (i = 0; i < 300 * 60; i++)
      run_usec(st, 16667);
   per_frame = bias_ppm(st);
   reset(st, false);
   dev_ppm = 120.0;
   run_seconds(st, 300);
   per_second = bias_ppm(st);
   printf("      per frame %+.0f ppm, per second %+.0f ppm\n", per_frame, per_second);
   CHECK(fabs(per_frame - per_second) < 30.0, "the write cadence changed the estimate: %+.0f vs %+.0f", per_frame, per_second);
}

/* --- what is not a clock ---------------------------------------------- */

/* A writer refusing half a percent: the ratio is on offered frames, so
 * the bias still finds the device; the refusal is warned about once. */
static void s_refused_frames(audio_driver_state_t *st)
{
   reset(st, false);
   dev_ppm = 120.0;
   drop_fraction = 0.005;
   run_seconds(st, 300);
   printf("      bias %+.0f ppm, drop warning %s\n", bias_ppm(st),
         (st->sink_warned_flush & AUDIO_SINK_WARNED_DROPPED) ? "raised" : "not raised");
   CHECK(fabs(bias_ppm(st) - 120.0) < 40.0, "with refused frames the bias is %+.0f ppm, expected +120", bias_ppm(st));
   CHECK(st->sink_warned_flush & AUDIO_SINK_WARNED_DROPPED, "half a percent refused for five minutes and no warning");
}

/* Too far off to be a crystal: refused, never clamped, and the rate is
 * still measured and shown so a mismeasuring driver can be found. */
static void s_implausible_device(audio_driver_state_t *st)
{
   reset(st, false);
   dev_ppm = 5000.0;
   run_seconds(st, 120);
   printf("      +5000 ppm: bias %+.0f ppm, device shown at %+.0f ppm\n", bias_ppm(st), dev_meas_ppm(st));
   CHECK(fabs(st->sink_bias - 1.0) < 1e-9, "bias %.6f, expected none at all", st->sink_bias);
   CHECK(fabs(dev_meas_ppm(st) - 5000.0) < 500.0, "the rate must still be measured and shown, got %+.0f", dev_meas_ppm(st));
   CHECK(st->sink_warned & AUDIO_SINK_WARNED_IMPLAUSIBLE, "no refusal was logged");

   reset(st, false);
   dev_ppm = 400.0;
   run_seconds(st, 300);
   printf("      +400 ppm: bias %+.0f ppm (inside the band)\n", bias_ppm(st));
   CHECK(fabs(bias_ppm(st) - 400.0) < 60.0, "+400 ppm: bias %+.0f, expected +400", bias_ppm(st));

   reset(st, false);
   dev_ppm = 900.0;
   run_seconds(st, 300);
   printf("      +900 ppm: bias %+.0f ppm (outside it)\n", bias_ppm(st));
   CHECK(st->sink_bias == 1.0, "+900 ppm: bias %+.0f, expected refused", bias_ppm(st));
}

/* A source paced at the display's rate rather than its own - video
 * sync off, a 60.00 Hz panel against a 59.94 core - is +1000 ppm for
 * the whole session. It never comes into the band, no bias is ever
 * applied, the rates are shown, and it is said once. */
static void s_source_at_display_rate(audio_driver_state_t *st)
{
   reset(st, false);
   dev_ppm = 20.0;
   src_ppm = 1000.0;
   run_seconds(st, 180);
   printf("      bias %+.0f ppm, source shown at %+.0f ppm, device at %+.0f\n",
         bias_ppm(st), src_meas_ppm(st), dev_meas_ppm(st));
   CHECK(st->sink_bias == 1.0 && st->sink_applied == 0, "a display-paced source was biased: %+.0f ppm", bias_ppm(st));
   CHECK(fabs(src_meas_ppm(st) - 1000.0) < 100.0, "the source's rate is not shown: %+.0f", src_meas_ppm(st));
   CHECK(st->sink_warned & AUDIO_SINK_WARNED_UNSETTLED, "a source off the band for three minutes was never said");
}

/* Rate control on with a non-blocking writer: its adjustment sits at
 * its bound and is in the ratio; divided out of the offered count, the
 * bias must still find the device's +150. */
static void s_rate_control_pinned(audio_driver_state_t *st)
{
   int i;
   reset(st, true);
   dev_ppm = 150.0;
   for (i = 0; i < 300; i++)
   {
      st->src_ratio_curr = st->src_ratio_orig * (1.0 - 0.005) * st->sink_bias;
      run_second(st);
   }
   printf("      bias %+.0f ppm\n", bias_ppm(st));
   CHECK(fabs(bias_ppm(st) - 150.0) < 40.0, "bias %+.0f ppm, expected +150; rate control's adjustment leaked in", bias_ppm(st));
}

/* The core pauses half a second every ten - save states loading - and
 * the device plays on. Those windows are out; the bias finds +120. */
static void s_core_pauses(audio_driver_state_t *st)
{
   int i;
   reset(st, false);
   dev_ppm = 120.0;
   for (i = 0; i < 300; i++)
   {
      core_pause_sec = (i % 10 == 0) ? 0.5 : 0.0;
      run_second(st);
   }
   core_pause_sec = 0.0;
   printf("      bias %+.0f ppm\n", bias_ppm(st));
   CHECK(fabs(bias_ppm(st) - 120.0) < 40.0, "bias %+.0f ppm, expected +120; pauses leaked into the ratio", bias_ppm(st));
}

/* The main thread held for 50 ms once every two minutes - a state save,
 * a shader built on first use - with the device at rate. In a window
 * that is a source 1.25% slow; diluted it is -416 ppm, plausible. The
 * source has to be within the band in every kept window. */
static void s_main_thread_stalls(audio_driver_state_t *st)
{
   int i;
   reset(st, false);
   run_seconds(st, 40);
   for (i = 0; i < 240; i++)
   {
      core_pause_sec = (i % 120 == 0) ? 0.05 : 0.0;
      run_second(st);
   }
   core_pause_sec = 0.0;
   printf("      bias %+.0f ppm\n", bias_ppm(st));
   CHECK(fabs(bias_ppm(st)) < 60.0, "the stalls were summed as a slow source: bias %+.0f ppm", bias_ppm(st));
}

/* The device frozen for a window - a stall - moves nothing and is left
 * out; the estimate goes on from the next window. */
static void s_device_stall(audio_driver_state_t *st)
{
   double before;
   reset(st, false);
   dev_ppm = 100.0;
   run_seconds(st, 40);
   before        = st->sink_bias;
   dev_frozen_at = dev_frames_consumed(NULL);
   dev_frozen    = true;
   run_seconds(st, 5);
   CHECK(st->sink_bias == before, "a stalled window moved the bias");
   CHECK(st->sink_discarded >= 1, "a stalled window was not left out");
   dev_frozen = false;
   run_seconds(st, 200);
   printf("      bias %+.0f ppm after the stall\n", bias_ppm(st));
   CHECK(fabs(bias_ppm(st) - 100.0) < 40.0, "after a stall the bias is %+.0f, expected +100", bias_ppm(st));
}

/* A source slow for its first half minute - a core warming up after
 * load - then at nominal. The sums open only once the source has been
 * in the band for two windows, so the warm-up is never in them. */
static void s_slow_start(audio_driver_state_t *st)
{
   reset(st, false);
   src_ppm = -1500.0;
   run_seconds(st, 12);
   CHECK(st->sink_rate_hz > 0.0 && src_meas_ppm(st) < -1000.0,
         "unsettled, the rates are not shown or wrong: device %.1f source %+.0f ppm", st->sink_rate_hz, src_meas_ppm(st));
   run_seconds(st, 18);
   src_ppm = 0.0;
   run_seconds(st, 90);
   printf("      bias %+.0f ppm at 120 s, source shown at %+.0f ppm\n", bias_ppm(st), src_meas_ppm(st));
   CHECK(fabs(bias_ppm(st)) < 60.0, "the slow start is in the estimate two minutes on: bias %+.0f ppm", bias_ppm(st));
   CHECK(st->sink_applied > 0, "the bias was never applied after the source settled");
   CHECK(fabs(src_meas_ppm(st)) < 100.0, "the shown source still carries the warm-up: %+.0f ppm", src_meas_ppm(st));
}

/* A window closes at a publish, and the closing publish is late by
 * the core's run time - here 6 ms one window, 0 the next, so windows
 * read alternately -1500 and +1500 ppm on their own. Judged one at a
 * time none would be kept and the estimate would never settle; the
 * lateness cancels over the horizon, and the bias finds the device. */
static void s_closing_jitter(audio_driver_state_t *st)
{
   int i;
   reset(st, false);
   dev_ppm = 90.0;
   for (i = 0; i < 300; i++)
   {
      /* One window in two closes 6 ms late - its span gains 6 ms - and
       * the next closes on time, its span 6 ms short. */
      if (i % 8 == 3)
         run_second_late(st, 6000);
      else if (i % 8 == 7)
         run_second_late(st, -6000);
      else
         run_second(st);
   }
   printf("      bias %+.0f ppm, applied %u times\n", bias_ppm(st), st->sink_applied);
   CHECK(st->sink_applied > 0, "with a jittering close the estimate never settled");
   CHECK(fabs(bias_ppm(st) - 90.0) < 60.0, "bias %+.0f ppm, expected +90", bias_ppm(st));
}

/* --- the threaded pipeline ---------------------------------------------- */

/* On the threaded pipeline the source is counted where it is exact:
 * what the core published into the ring, at the producer, where the
 * windows close. Neither the ring's occupancy nor what it refused is
 * in the count, so a window holds whole publishes. Modelled here as
 * publishes of 800 frames every 1/60 s with a device at +50 ppm: the
 * bias must find the device, not the burst. The end-to-end run, with
 * the shipping producer and consumer against a real-time device, is
 * samples/audio/pipeline_rate_control. */
static void s_publishes(audio_driver_state_t *st)
{
   int i;
   reset(st, true);
   st->pipe_threaded    = true;
   st->pipe_frame_bytes = 2 * sizeof(int16_t);
   dev_ppm = 50.0;
   for (i = 0; i < 300 * 60; i++)
   {
      clock_usec += 16667;
      st->sink_offered += 800.0 * st->src_ratio_orig;
      audio_driver_sink_update(st, clock_usec);
   }
   printf("      bias %+.0f ppm\n", bias_ppm(st));
   CHECK(fabs(bias_ppm(st) - 50.0) < 40.0, "publishes measured as a source: bias %+.0f ppm, expected +50", bias_ppm(st));
   st->pipe_threaded = false;
}

/* --- modes and lifetimes ---------------------------------------------- */

/* A blocking writer: the core runs as fast as the resampler drains, so
 * the source carries no clock of its own and a bias would feed back.
 * The rate is measured and shown; nothing is applied. */
static void s_blocking_writer(audio_driver_state_t *st)
{
   reset(st, false);
   AUDIO_FLAGS_CLEAR(st, AUDIO_FLAG_NONBLOCK);
   dev_ppm = 120.0;
   run_seconds(st, 120);
   printf("      measured %+.0f ppm, bias %+.0f ppm\n", dev_meas_ppm(st), bias_ppm(st));
   CHECK(fabs(dev_meas_ppm(st) - 120.0) < 60.0, "blocking: the rate was not measured (%+.0f)", dev_meas_ppm(st));
   CHECK(st->sink_bias == 1.0, "blocking: a bias was applied, %+.0f ppm", bias_ppm(st));
}

/* Off: nothing at all, and no rates shown. Turned off mid-session the
 * bias is dropped at once; turned back on, it is measured afresh. */
static void s_disabled_and_toggled(audio_driver_state_t *st)
{
   reset(st, false);
   config_get_ptr()->bools.audio_sink_rate_estimation = false;
   audio_driver_publish_runloop();
   dev_ppm = 120.0;
   run_seconds(st, 60);
   CHECK(st->sink_bias == 1.0 && st->sink_applied == 0, "disabled, yet the bias moved");
   CHECK(st->sink_rate_hz == 0.0, "disabled, yet a rate is shown");

   reset(st, false);
   dev_ppm = 120.0;
   run_seconds(st, 120);
   CHECK(st->sink_bias != 1.0, "no bias to drop");
   config_get_ptr()->bools.audio_sink_rate_estimation = false;
   audio_driver_publish_runloop();
   run_second(st);
   CHECK(st->sink_bias == 1.0 && audio_driver_sink_bias(st) == 1.0, "turned off, the bias stayed");
   config_get_ptr()->bools.audio_sink_rate_estimation = true;
   audio_driver_publish_runloop();
   run_seconds(st, 120);
   printf("      off then on: bias %+.0f ppm\n", bias_ppm(st));
   CHECK(fabs(bias_ppm(st) - 120.0) < 60.0, "turned back on, the bias is %+.0f, expected +120 afresh", bias_ppm(st));
}

/* A driver reinit starts the estimate over - the counts are the new
 * driver's - and the bias stands until re-derived. */
static void s_driver_restart(audio_driver_state_t *st)
{
   double before;
   reset(st, false);
   dev_ppm = 90.0;
   run_seconds(st, 120);
   before = st->sink_bias;
   st->sink_started = 0;          /* what init does, with the counts */
   st->sink_offered = 0.0; st->sink_offered_raw = 0; st->sink_accepted = 0;
   clock_usec += 500000;
   run_second(st);
   CHECK(st->sink_bias == before, "a restart dropped the bias before it was re-derived");
   run_seconds(st, 200);
   printf("      bias %+.0f ppm after the restart\n", bias_ppm(st));
   CHECK(fabs(bias_ppm(st) - 90.0) < 40.0, "after a restart the bias is %+.0f, expected +90", bias_ppm(st));
}

/* --- the buffer it corrects ------------------------------------------- */

/* From a CoreAudio field report: a 10.7 ms buffer, the device at +47,
 * the source at -442, audio breaking up about a minute in, when the
 * first bias lands. The buffer is modelled: it is empty long before
 * any bias exists, so whatever broke it was not the correction - and
 * the correction, when it comes, is what would hold it. */
static void s_small_buffer_report(audio_driver_state_t *st)
{
   const double cap = 0.0107 * 48000.0;
   int sink_on, i;
   for (sink_on = 0; sink_on < 2; sink_on++)
   {
      double level = cap * 0.5;
      int    unders = 0, first = -1;
      reset(st, false);
      dev_ppm = 47.0;
      src_ppm = -442.0;
      for (i = 0; i < 180; i++)
      {
         double ratio, delivered, consumed;
         if (sink_on)
            run_second(st);
         else
            clock_usec += 1000000;
         ratio     = st->src_ratio_curr / st->src_ratio_orig;
         delivered = 48000.0 * ratio * (1.0 + src_ppm / 1e6);
         consumed  = 48000.0 * (1.0 + dev_ppm / 1e6);
         level    += delivered - consumed;
         if (level < 0.0)
         {
            unders++;
            if (first < 0)
               first = i + 1;
            level = 0.0;
         }
         else if (level > cap)
            level = cap;
      }
      printf("      estimation %s: first underrun at %d s, %d underrunning second(s), bias %+.0f ppm\n",
            sink_on ? "on " : "off", first, unders, bias_ppm(st));
      CHECK(first > 0 && first < 30, "expected the buffer to drain before any bias could be applied, first underrun at %d s", first);
      if (sink_on)
         CHECK(bias_ppm(st) > 300.0, "the correction should have found the mismatch, got %+.0f ppm", bias_ppm(st));
   }
}

/* A correction every thirty seconds holds only a buffer that lasts
 * thirty seconds of the mismatch; a smaller one is said so, once. */
static void s_cadence_warning(audio_driver_state_t *st)
{
   struct { size_t bytes; double ppm; const char *what; int want; } cases[] = {
      { (size_t)(0.0107 * 48000) * 4, 490.0, "10.7 ms, 490 ppm apart", 1 },
      { (size_t)(0.0107 * 48000) * 4,  11.0, "10.7 ms, 11 ppm apart",  0 },
      { (size_t)(0.200  * 48000) * 4, 490.0, "200 ms, 490 ppm apart",  0 }
   };
   size_t c;
   for (c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
   {
      int fired;
      reset(st, false);
      st->buffer_size = cases[c].bytes;
      dev_ppm = cases[c].ppm;
      run_seconds(st, 120);
      fired = (st->sink_warned & AUDIO_SINK_WARNED_TOO_SLOW) != 0;
      printf("      %-24s -> %s\n", cases[c].what, fired ? "too small for the cadence" : "the cadence can hold it");
      CHECK(fired == cases[c].want, "%s: expected the warning to %sfire", cases[c].what, cases[c].want ? "" : "not ");
   }
}

/* --- the runner ------------------------------------------------------- */

typedef struct
{
   const char *name;
   void (*run)(audio_driver_state_t *st);
} scenario_t;

/* The write paths' poll: no clock read while the window is open, one
 * for the update that closes it, none with the estimate off; and the
 * clock decides while the mark's rate is not known. */
static void poll_advance(int64_t usec)
{
   poll_clock += usec;
   poll_ticks += (uint64_t)usec;
   clock_usec  = poll_clock;
}
static void s_poll_clock_reads(audio_driver_state_t *st)
{
   unsigned i;
   int64_t window_at;

   reset(st, false);
   poll_clock = 5000000; poll_ticks = 777; clock_usec = poll_clock;
   poll_rate_known = true;
   st->sink_started = 0;
   audio_driver_sink_poll(st);                 /* opens the baseline */
   CHECK(st->sink_started == poll_clock, "the poll did not open the baseline");
   window_at        = st->sink_window_at;
   poll_clock_reads = 0;
   for (i = 0; i < 100; i++)
   {
      poll_advance(AUDIO_SINK_WINDOW_USEC / 200);
      audio_driver_sink_poll(st);
   }
#ifdef CPU_FEATURES_PERF_COUNTER_CHEAP
   CHECK(poll_clock_reads == 0,
         "100 polls inside the window read the clock %u times", poll_clock_reads);
#endif
   CHECK(st->sink_window_at == window_at, "a poll inside the window closed it");
   poll_advance(AUDIO_SINK_WINDOW_USEC / 2 + 1);
   poll_clock_reads = 0;
   audio_driver_sink_poll(st);
   CHECK(st->sink_window_at == poll_clock + AUDIO_SINK_WINDOW_USEC,
         "the poll past the window's end did not close it");
#ifdef CPU_FEATURES_PERF_COUNTER_CHEAP
   CHECK(poll_clock_reads == 1,
         "closing the window read the clock %u times, want once", poll_clock_reads);
#endif

   /* The rate not known: every poll reads the clock, and the window
    * closes on it all the same */
   poll_rate_known  = false;
   window_at        = st->sink_window_at;
   poll_advance(1000);
   audio_driver_sink_poll(st);
   CHECK(st->sink_window_at == window_at, "the clock closed a window early");
   poll_advance(AUDIO_SINK_WINDOW_USEC);
   audio_driver_sink_poll(st);
   CHECK(st->sink_window_at == poll_clock + AUDIO_SINK_WINDOW_USEC,
         "with no rate for the mark the clock did not close the window");
   poll_rate_known  = true;

   /* Off: nothing is read, and the estimate is put away */
   config_get_ptr()->bools.audio_sink_rate_estimation = false;
   audio_driver_publish_runloop();
   poll_clock_reads = 0;
   for (i = 0; i < 10; i++)
   {
      poll_advance(AUDIO_SINK_WINDOW_USEC);
      audio_driver_sink_poll(st);
   }
   CHECK(poll_clock_reads == 0,
         "10 polls with the estimate off read the clock %u times", poll_clock_reads);
   CHECK(st->sink_started == 0, "the estimate stayed up with the option off");
}

/* --- the pipe between the clocks, rate control off --------------------- */

/* The shipping ring, a core publishing 800 frames every 1/60 s into it
 * and a consumer taking out what the device asks for at the ratio in
 * force. What the clocks differ by stays in the ring or comes out of
 * it, so the two counts agree whatever the clocks do: with nothing else
 * steering the fill, it ran down to an underrun every few minutes at
 * +150 ppm, for good, and up to a full ring at -150. The bias has to
 * find the difference from the fill, before the pipe is spent, and put
 * back what ran down meanwhile. */
#define PIPE_PRIMED 1600
/* What it holds after a publish, as the estimate samples it */
#define PIPE_HELD   (PIPE_PRIMED + 800)
static size_t   pipe_underruns;
static size_t   pipe_underruns_get(void *d) { (void)d; return pipe_underruns; }
static double   pipe_fill_min, pipe_fill_max;
/* the core's cadence and what the pipe primes to: 800 frames at 60 Hz
 * over 1600 unless a scenario says otherwise */
static unsigned pipe_publish  = 800;
static int64_t  pipe_tick     = 16667;
static size_t   pipe_primed   = PIPE_PRIMED;
static int      pipe_rate_hz  = 60;
static double   pipe_last_underrun_sec, pipe_underrun_gap_min, pipe_underrun_gap_max;
static double   pipe_t_sec;
/* every this many core frames, one misses its refresh and lands with
 * the next: a frame late by a whole period, then caught up; 0 never */
static int      pipe_late_every;
/* the core frame that never comes: a display-paced core that misses a
 * refresh and does not catch up; 0 none */
static int      pipe_lose_at;
/* one to four frames lost for good, every eighteen seconds or so */
static bool     pipe_lose_often;
static uint32_t pipe_dice;
static int      pipe_losing;
static uint32_t pipe_roll(uint32_t of)
{
   pipe_dice = pipe_dice * 1664525u + 1013904223u;
   return (pipe_dice >> 8) % of;
}
/* what a full ring did not take, in core frames */
static size_t   pipe_refused;
/* prime from the driver's own target, and let it react to an underrun
 * as the consumer does; the older scenarios keep their fixed prime */
static bool     pipe_prime_from_driver;
/* pipe_run()'s carries and priming, cleared by pipe_up() so one
 * scenario's phase is not the next one's start */
static double   pipe_out_carry, pipe_in_carry;
static bool     pipe_priming;

static void pipe_run(audio_driver_state_t *st, int seconds)
{
   static const int16_t silence[2 * 1024];
   int i;
   for (i = 0; i < seconds * pipe_rate_hz; i++)
   {
      double out, in;
      size_t held, take;
      poll_advance(pipe_tick);
      pipe_t_sec += (double)pipe_tick / 1e6;
      /* the core's frame, and the estimate's poll after it */
      pipe_in_carry += (double)pipe_publish * (1.0 + src_ppm / 1e6);
      take      = (size_t)pipe_in_carry;
      if (pipe_late_every && i % pipe_late_every == pipe_late_every - 1)
         take   = 0; /* held over: published with the next frame */
      pipe_in_carry -= (double)take;
      if (pipe_lose_often && !pipe_losing && !pipe_roll(120 * 18))
         pipe_losing = 1 + (int)pipe_roll(4);
      if (pipe_losing)
      {
         pipe_losing--;
         take   = 0;
      }
      if (pipe_lose_at && !--pipe_lose_at)
         take   = 0; /* lost */
      {
         size_t took = retro_spsc_write(&st->pipe_ring, silence,
               take * st->pipe_frame_bytes) / st->pipe_frame_bytes;
         audio_driver_sink_count(st, took, take - took);
         pipe_refused += take - took;
      }
      audio_driver_sink_poll(st);
      held = retro_spsc_read_avail(&st->pipe_ring) / st->pipe_frame_bytes;
      if ((double)held < pipe_fill_min) pipe_fill_min = (double)held;
      if ((double)held > pipe_fill_max) pipe_fill_max = (double)held;
      /* the device's frame's worth, at the ratio the flush would use */
      st->src_ratio_curr = st->src_ratio_orig * audio_driver_sink_bias(st);
      out        = 48000.0 * (1.0 + dev_ppm / 1e6) * (double)pipe_tick / 1e6;
      in         = out * st->src_ratio_orig / st->src_ratio_curr + pipe_out_carry;
      take       = (size_t)in;
      pipe_out_carry  = in - (double)take;
      if (pipe_priming)
      {
         if (held < pipe_primed)
            continue;
         pipe_priming = false;
      }
      if (take > held)
      {
         /* ran dry: silence, and the pipe primes again */
         if (pipe_underruns)
         {
            double gap = pipe_t_sec - pipe_last_underrun_sec;
            if (gap < pipe_underrun_gap_min) pipe_underrun_gap_min = gap;
            if (gap > pipe_underrun_gap_max) pipe_underrun_gap_max = gap;
         }
         pipe_last_underrun_sec = pipe_t_sec;
         pipe_underruns++;
         /* as the consumer does at every underrun with sync off */
         audio_driver_pipe_late_grow(st);
         if (pipe_prime_from_driver)
         {
            /* the model drains a tick right after each publish, so its
             * low point is a publish over the real pipe's: one publish
             * under the driver's target puts the two at the same phase */
            pipe_primed = audio_driver_pipe_target_frames(st) - pipe_publish;
         }
         pipe_priming = true;
         take    = held;
      }
      retro_spsc_skip(&st->pipe_ring, take * st->pipe_frame_bytes);
   }
}

static void pipe_up(audio_driver_state_t *st, bool control, double ppm)
{
   static audio_driver_t piped;
   static const int16_t silence[2 * PIPE_PRIMED];
   pipe_t_sec = pipe_last_underrun_sec = 0.0;
   pipe_out_carry = pipe_in_carry = 0.0;
   pipe_priming   = false;
   pipe_underrun_gap_min = 1e9;
   pipe_underrun_gap_max = 0.0;
   reset(st, control);
   piped                = scripted;
   piped.underruns      = pipe_underruns_get;
   st->current_audio    = &piped;
   st->context_audio_data = &piped;
   st->pipe_threaded    = true;
   st->pipe_frame_bytes = 2 * sizeof(int16_t);
   retro_atomic_int_init(&st->pipe_late_slack_passes, 0);
   retro_spsc_init(&st->pipe_ring, 4096 * st->pipe_frame_bytes);
   if (pipe_prime_from_driver)
   {
      /* the field report's pass and device buffer, for the target */
      st->pipe_pass_frames = pipe_publish;
      st->buffer_size      = 64 * 2 * sizeof(int16_t);
      pipe_primed          = audio_driver_pipe_target_frames(st) - pipe_publish;
   }
   retro_spsc_write(&st->pipe_ring, silence,
         pipe_primed * st->pipe_frame_bytes);
   poll_clock = 9000000; poll_ticks = 9000000; clock_usec = poll_clock;
   poll_rate_known = true;
   dev_quantum     = 1;
   dev_ppm         = ppm;
   pipe_underruns  = 0;
   pipe_refused    = 0;
   pipe_fill_min   = 1e9;
   pipe_fill_max   = 0.0;
   st->sink_started = 0;
   audio_driver_sink_poll(st); /* opens the baseline on this clock */
}

static void pipe_down(audio_driver_state_t *st)
{
   retro_spsc_free(&st->pipe_ring);
   st->pipe_threaded      = false;
   st->current_audio      = &scripted;
   st->context_audio_data = NULL;
}

static void s_pipe_steered(audio_driver_state_t *st)
{
   static const double ppm[] = { 150.0, -150.0, 400.0, -400.0, 0.0 };
   size_t i;
   for (i = 0; i < sizeof(ppm) / sizeof(ppm[0]); i++)
   {
      pipe_up(st, false, ppm[i]);
      pipe_run(st, 600);
      printf("      device %+4.0f ppm: bias %+.0f ppm, %u underruns, the pipe between %.0f and %.0f frames\n",
            ppm[i], bias_ppm(st), (unsigned)pipe_underruns, pipe_fill_min, pipe_fill_max);
      CHECK(pipe_underruns == 0, "device %+.0f ppm: the pipe ran dry %u times in ten minutes",
            ppm[i], (unsigned)pipe_underruns);
      CHECK(fabs(bias_ppm(st) - ppm[i]) < 40.0, "device %+.0f ppm: bias %+.0f ppm", ppm[i], bias_ppm(st));
      CHECK(pipe_fill_min > PIPE_HELD - 500 && pipe_fill_max < PIPE_HELD + 500,
            "device %+.0f ppm: the pipe went from %.0f to %.0f frames around the %u it started with",
            ppm[i], pipe_fill_min, pipe_fill_max, (unsigned)PIPE_HELD);
      /* and it is back where it was primed, not left where it had got to */
      pipe_fill_min = 1e9;
      pipe_fill_max = 0.0;
      pipe_run(st, 60);
      printf("         eleven minutes in: %.0f to %.0f frames\n", pipe_fill_min, pipe_fill_max);
      CHECK(pipe_fill_min > PIPE_HELD - 150 && pipe_fill_max < PIPE_HELD + 150,
            "device %+.0f ppm: eleven minutes in the pipe holds %.0f to %.0f frames, started with %u",
            ppm[i], pipe_fill_min, pipe_fill_max, (unsigned)PIPE_HELD);
      pipe_down(st);
   }

   /* The first setting does not wait out the baseline: at +300 ppm a
    * pipe of 400 frames is spent in under thirty seconds. */
   pipe_up(st, false, 300.0);
   pipe_run(st, 20);
   CHECK(st->sink_applied >= 1 && bias_ppm(st) > 150.0,
         "twenty seconds at +300 ppm and the bias is %+.0f ppm, set %u times", bias_ppm(st), st->sink_applied);
   pipe_down(st);

   /* Past a crystal, within the steering's bound: the pipe's slope is
    * real whichever clock moved, and nothing else holds the fill. The
    * crystal bound refused it and the pipe ran down for good. */
   pipe_up(st, false, 900.0);
   pipe_run(st, 300);
   printf("      device +900 ppm: bias %+.0f ppm, %u underruns\n",
         bias_ppm(st), (unsigned)pipe_underruns);
   CHECK(fabs(bias_ppm(st) - 900.0) < 80.0, "+900 ppm: bias %+.0f ppm", bias_ppm(st));
   CHECK(pipe_underruns == 0, "+900 ppm: the pipe ran dry %u times", (unsigned)pipe_underruns);
   pipe_down(st);

   /* Past the steering's bound: refused and said. */
   pipe_up(st, false, 6000.0);
   pipe_run(st, 120);
   CHECK(st->sink_bias == 1.0, "+6000 ppm: bias %+.0f ppm, expected refused", bias_ppm(st));
   CHECK(st->sink_warned & AUDIO_SINK_WARNED_IMPLAUSIBLE, "+6000 ppm: no refusal was logged");
   pipe_down(st);

   /* With rate control on the fill is rate control's: the bias is the
    * sums', which with the pipe taking up the difference say nothing. */
   pipe_up(st, true, 150.0);
   pipe_run(st, 120);
   CHECK(fabs(bias_ppm(st)) < 40.0, "rate control on: the fill steered the bias to %+.0f ppm", bias_ppm(st));
   pipe_down(st);
}

/* The field report: 120 Hz, 400 frames a publish, rate control and
 * audio sync off, the device's buffer 64 frames. A display-paced core
 * that misses a refresh every two seconds and catches up on the next
 * ran the two-publish pipe dry at every miss - 300 silences in ten
 * minutes, two seconds apart, and the steering, restarted by each,
 * never set a bias. The pipe now takes a publish of cushion per such
 * underrun, at most AUDIO_PIPE_LATE_SLACK_MAX; a core that keeps time
 * never pays for it. */
static void s_pipe_late_frames(audio_driver_state_t *st)
{
   int late;
   pipe_publish = 400; pipe_tick = 8333; pipe_rate_hz = 120;
   pipe_prime_from_driver = true;
   for (late = 0; late < 2; late++)
   {
      int slack;
      pipe_up(st, false, -4.0);
      src_ppm         = -142.0;
      pipe_late_every = late ? 240 : 0;
      pipe_run(st, 600);
      slack = retro_atomic_load_acquire_int(&st->pipe_late_slack_passes);
      printf("      late frame %s: %u underruns, cushion +%d, bias %+.0f ppm (applied %u), pipe %.0f..%.0f\n",
            late ? "every 2 s" : "never", (unsigned)pipe_underruns, slack,
            bias_ppm(st), st->sink_applied, pipe_fill_min, pipe_fill_max);
      if (!late)
      {
         CHECK(pipe_underruns == 0, "a core that keeps time ran dry %u times", (unsigned)pipe_underruns);
         CHECK(slack == 0, "a core that keeps time was given %d publishes of cushion", slack);
      }
      else
      {
         CHECK(pipe_underruns <= AUDIO_PIPE_LATE_SLACK_MAX,
               "%u underruns: the cushion did not stop them", (unsigned)pipe_underruns);
         CHECK(st->sink_applied > 0, "the steering never set a bias");
      }
      CHECK(slack <= AUDIO_PIPE_LATE_SLACK_MAX, "cushion %d past its bound", slack);
      CHECK(fabs(bias_ppm(st)) <= 400.0, "bias %+.0f ppm", bias_ppm(st));
      pipe_down(st);
      src_ppm = 0.0; pipe_late_every = 0;
   }
   pipe_prime_from_driver = false;
   pipe_publish = 800; pipe_tick = 16667; pipe_rate_hz = 60; pipe_primed = PIPE_PRIMED;
}

/* The threaded wrapper parks a callback core's loop on the park it
 * hands audio_driver; a resume has to wake it, from either place a
 * pause is lifted - pause_fade(), and a snapshot that stops saying
 * paused - and the bound it parks for has to be the guard while the
 * core is paused and a pass of the buffer while it is not. */
extern uint32_t stub_runloop_flags;
static void s_callback_park(audio_driver_state_t *st)
{
   retro_eventcount_t ec;
   int key;
   int64_t us;
   reset(st, false);
   st->context_audio_data = &scripted;
   st->out_rate           = 48000;
   st->buffer_size        = 1024 * 2 * sizeof(int16_t);
   CHECK(retro_eventcount_init(&ec), "eventcount");
   audio_driver_callback_park_set(&ec);

   us = audio_driver_callback_idle_us();
   printf("      playing: parks %.2f ms\n", us / 1000.0);
   CHECK(us > 5000 && us < 5500, "a 1024-frame buffer's pass is 5.33 ms, not %.2f", us / 1000.0);

   audio_driver_pause_fade(true);
   us = audio_driver_callback_idle_us();
   printf("      paused: parks %.0f ms, the resume to wake it\n", us / 1000.0);
   CHECK(us >= 100000, "paused, the park is a guard, not %.2f ms", us / 1000.0);
   key = retro_eventcount_prepare_wait(&ec);
   audio_driver_pause_fade(false);
   CHECK(retro_eventcount_commit_wait_timeout(&ec, key, 1000),
         "pause_fade(false) did not wake the park");

   stub_runloop_flags = RUNLOOP_FLAG_PAUSED;
   audio_driver_publish_runloop();
   CHECK(audio_driver_callback_idle_us() >= 100000, "a paused snapshot is not a guard park");
   key = retro_eventcount_prepare_wait(&ec);
   stub_runloop_flags = 0;
   audio_driver_publish_runloop();
   CHECK(retro_eventcount_commit_wait_timeout(&ec, key, 1000),
         "the snapshot's pause lifted did not wake the park");
   key = retro_eventcount_prepare_wait(&ec);
   audio_driver_publish_runloop();
   CHECK(!retro_eventcount_commit_wait_timeout(&ec, key, 1000),
         "a snapshot that changed nothing woke the park");

   audio_driver_callback_park_clear(&ec);
   key = retro_eventcount_prepare_wait(&ec);
   audio_driver_pause_fade(true);
   audio_driver_pause_fade(false);
   CHECK(!retro_eventcount_commit_wait_timeout(&ec, key, 1000),
         "a cleared park was notified");
   retro_eventcount_free(&ec);
   st->buffer_size = 0;
   st->context_audio_data = NULL;
}

/* The second field report: parallel-xbox with a game's 120 fps mode,
 * rate control off, a sample dropped every eight to sixteen seconds. A
 * source a few hundred to a thousand parts per million off the device
 * - an NTSC game's own 59.94 Hz timing in a 120 fps mode is a thousand
 * - was past the crystal bound, so the steering found the slope and
 * refused it: the pipe ran dry every nine to thirty-eight seconds for
 * good, or, a source fast, filled the ring. Now a drift no crystal
 * makes is taken from the first line it reads, before the cushion runs
 * out; an underrun that comes first sets the bias from the line it
 * ends and grows no cushion, the frames not being late. */
static void s_pipe_source_off(audio_driver_state_t *st)
{
   static const double sp[] = { -1000.0, -700.0, 1000.0 };
   size_t i;
   pipe_publish = 400; pipe_tick = 8333; pipe_rate_hz = 120;
   pipe_prime_from_driver = true;
   for (i = 0; i < sizeof(sp) / sizeof(sp[0]); i++)
   {
      size_t early;
      pipe_up(st, false, 0.0);
      src_ppm = sp[i];
      pipe_run(st, 60);
      early = pipe_underruns;
      pipe_run(st, 240);
      printf("      source %+5.0f ppm: %u underruns in the first minute, %u in the four after; bias %+.0f ppm, cushion +%d, pipe %.0f..%.0f\n",
            sp[i], (unsigned)early, (unsigned)(pipe_underruns - early),
            bias_ppm(st), retro_atomic_load_acquire_int(&st->pipe_late_slack_passes),
            pipe_fill_min, pipe_fill_max);
      CHECK(early == 0,
            "source %+.0f ppm: %u underruns while the line was drawn", sp[i], (unsigned)early);
      CHECK(!retro_atomic_load_acquire_int(&st->pipe_late_slack_passes),
            "source %+.0f ppm: a cushion of %d publishes grown for frames that were not late",
            sp[i], retro_atomic_load_acquire_int(&st->pipe_late_slack_passes));
      CHECK(pipe_underruns == early,
            "source %+.0f ppm: %u more underruns once steered", sp[i], (unsigned)(pipe_underruns - early));
      CHECK(fabs(bias_ppm(st) + sp[i]) < 100.0,
            "source %+.0f ppm: bias %+.0f ppm", sp[i], bias_ppm(st));
      CHECK(pipe_fill_max < 3000.0,
            "source %+.0f ppm: the pipe filled to %.0f", sp[i], pipe_fill_max);
      pipe_down(st);
      src_ppm = 0.0;
   }
   pipe_prime_from_driver = false;
   pipe_publish = 800; pipe_tick = 16667; pipe_rate_hz = 60; pipe_primed = PIPE_PRIMED;
}

/* The third field report: the same game, the bias at +3684 ppm for a
 * quarter of an hour and neither rate moving. A display-paced core that
 * misses a refresh and does not catch up leaves the pipe a publish
 * lower, once; a line of two points read that as a drift, 400 frames
 * over two seconds, and the bias was set from it. Past two thousand
 * parts per million no window was within its band again, the bias being
 * in what left the pipe, so nothing took it back: the ring filled and
 * every publish after lost a frame or two, which nothing counts. */
static void s_pipe_lost_frame(audio_driver_state_t *st)
{
   int    at, worst_at = 0;
   double worst = 0.0;
   size_t refused = 0;
   pipe_publish = 400; pipe_tick = 8333; pipe_rate_hz = 120;
   pipe_prime_from_driver = true;
   for (at = 60; at <= 120 * 40; at += 30)
   {
      double peak = 0.0;
      int    sec;
      pipe_up(st, false, 46.0);
      src_ppm      = -110.0;
      pipe_lose_at = at;
      for (sec = 0; sec < 90; sec++)
      {
         pipe_run(st, 1);
         if (fabs(bias_ppm(st)) > fabs(peak))
            peak = bias_ppm(st);
      }
      if (fabs(peak) > fabs(worst))
      {
         worst    = peak;
         worst_at = at;
      }
      refused += pipe_refused;
      CHECK(fabs(bias_ppm(st) - 156.0) < 450.0,
            "a frame lost at %.2f s: bias %+.0f ppm after 90 s", at / 120.0, bias_ppm(st));
      pipe_down(st);
   }
   printf("      one frame lost, at any time in forty seconds: the bias went to %+.0f ppm at most (lost at %.2f s), %u frames refused by a full ring\n",
         worst, worst_at / 120.0, (unsigned)refused);
   CHECK(fabs(worst) < 1000.0, "one lost frame set the bias to %+.0f ppm", worst);
   CHECK(refused == 0, "%u frames refused", (unsigned)refused);

   /* A core that loses frames now and then, for sixteen minutes: nine
    * sessions in ten ended past two thousand, for good */
   {
      unsigned seed, past = 0;
      size_t   most = 0;
      for (seed = 1; seed <= 20; seed++)
      {
         pipe_up(st, false, 46.0);
         src_ppm         = -110.0;
         pipe_dice       = seed * 7919u;
         pipe_losing     = 0;
         pipe_lose_often = true;
         pipe_run(st, 960);
         pipe_lose_often = false;
         pipe_losing     = 0;
         pipe_run(st, 120);
         if (fabs(bias_ppm(st) - 156.0) > 1000.0)
            past++;
         if (pipe_refused > most)
            most = pipe_refused;
         pipe_down(st);
      }
      printf("      frames lost now and then for sixteen minutes: %u of 20 sessions ended a thousand off, %u frames refused at most\n",
            past, (unsigned)most);
      CHECK(!past, "%u of 20 sessions ended with a wrong bias", past);
      CHECK(most < 2000, "%u frames refused in a session", (unsigned)most);
   }

   /* A bias that is wrong however it came about, anywhere within the
    * steering's bound, is found out, the ring full or not */
   {
      static const double wrong[] = { 3684.0, 4900.0, 2100.0, 1000.0, -2100.0, -4900.0 };
      size_t i;
      for (i = 0; i < sizeof(wrong) / sizeof(wrong[0]); i++)
      {
         size_t late;
         pipe_up(st, false, 46.0);
         src_ppm = -110.0;
         pipe_run(st, 30);
         st->sink_bias = 1.0 + wrong[i] / 1e6;
         retro_atomic_store_release_int(&st->sink_bias_q, (int)(wrong[i] * 100.0));
         st->sink_fill.points = 0;
         pipe_run(st, 60);
         late = pipe_refused;
         pipe_run(st, 120);
         printf("      set wrong to %+.0f ppm: %+.0f a minute on, refused %u then and %u after, %u underruns; source %+.0f ppm\n",
               wrong[i], bias_ppm(st), (unsigned)late, (unsigned)(pipe_refused - late),
               (unsigned)pipe_underruns, (st->sink_source_hz / 48000.0 - 1.0) * 1e6);
         CHECK(fabs(bias_ppm(st) - 156.0) < 450.0,
               "set wrong to %+.0f ppm, the bias is %+.0f", wrong[i], bias_ppm(st));
         CHECK(pipe_refused == late, "%u frames refused after a minute",
               (unsigned)(pipe_refused - late));
         CHECK(fabs((st->sink_source_hz / 48000.0 - 1.0) * 1e6 + 110.0) < 120.0,
               "source shown at %+.0f ppm, it is -110",
               (st->sink_source_hz / 48000.0 - 1.0) * 1e6);
         pipe_down(st);
      }
   }
   src_ppm = 0.0;
   pipe_prime_from_driver = false;
   pipe_publish = 800; pipe_tick = 16667; pipe_rate_hz = 60; pipe_primed = PIPE_PRIMED;
}

static void s_pipe_capped_late(audio_driver_state_t *st)
{
   reset(st, false);
   st->input            = 48000;
   st->pipe_latency     = 4;
   st->pipe_pass_frames = 400;
   st->pipe_frame_bytes = 2 * sizeof(int16_t);
   st->buffer_size      = 192 * st->pipe_frame_bytes;
   retro_atomic_int_init(&st->runloop_snapshot, AUDIO_SNAP_PIPE_CAP);
   retro_atomic_int_init(&st->pipe_late_slack_passes, 0);
   retro_spsc_init(&st->pipe_ring, 4096 * st->pipe_frame_bytes);

   CHECK(audio_driver_pipe_prime_frames(st) == 800, "initial fill changed");
   audio_driver_pipe_late_grow(st);
   CHECK(audio_driver_pipe_target_frames(st) == 1200, "missing late frame");
   CHECK(audio_driver_pipe_prime_frames(st) == 1200,
         "underrun trim discards the extra publish");
   retro_spsc_free(&st->pipe_ring);
}

static const scenario_t scenarios[] = {
   { "one lost frame, and a bias that is wrong",            s_pipe_lost_frame },
   { "a capped 120 Hz pipe retains its late frame", s_pipe_capped_late },
   { "a source a thousand parts per million off, rate control off", s_pipe_source_off },
   { "a callback core's park: woken by a resume, a pass when playing", s_callback_park },
   { "a display-paced core late by a refresh now and then",  s_pipe_late_frames },
   { "the write paths' poll reads the clock once a window", s_poll_clock_reads },
   { "a device 120 ppm fast, counting in periods",        s_fast_device },
   { "a device 80 ppm slow",                               s_slow_device },
   { "two hours at +37 ppm",                               s_long_session },
   { "written per frame and per second",                   s_write_cadence },
   { "a writer refusing half a percent",                   s_refused_frames },
   { "ratios too far off to be a crystal",                 s_implausible_device },
   { "a source paced at the display's rate",               s_source_at_display_rate },
   { "rate control pinned at its bound",                   s_rate_control_pinned },
   { "the core pausing half a second every ten",           s_core_pauses },
   { "the main thread stalling 50 ms every two minutes",   s_main_thread_stalls },
   { "the device frozen for a window",                     s_device_stall },
   { "the closing publish late by a few milliseconds",     s_closing_jitter },
   { "a slow start, then nominal",                         s_slow_start },
   { "publishes counted at the producer",                  s_publishes },
   { "the pipe between the clocks, rate control off",       s_pipe_steered },
   { "a blocking writer",                                  s_blocking_writer },
   { "disabled, and toggled off and on",                   s_disabled_and_toggled },
   { "a driver restart",                                   s_driver_restart },
   { "the CoreAudio small-buffer report",                  s_small_buffer_report },
   { "the correction's cadence against the buffer",        s_cadence_warning },
};

int main(void)
{
   size_t i;
   printf("sink rate estimation, %u scenarios:\n", (unsigned)(sizeof(scenarios) / sizeof(scenarios[0])));
   for (i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++)
   {
      unsigned before = failures;
      printf("   %s\n", scenarios[i].name);
      scenarios[i].run(&audio_driver_st);
      if (failures != before)
         printf("      -> FAILED\n");
   }
   if (failures)
   {
      printf("%u failure(s)\n", failures);
      return 1;
   }
   printf("sink rate: every scenario measures the clocks and nothing else\n");
   return 0;
}
