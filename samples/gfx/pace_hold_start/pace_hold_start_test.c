/* pace_hold_start_test.c -- where display pacing's hold ends.
 *
 * Runs video_thread_hold_until() from gfx/video_thread_wrapper.c
 * (pulled out by extract_hold.awk) against a clock, a perf counter and
 * sleeps of the test's own. The hold is handed a "now" from before the
 * frame was handed over; the handover - a copy of the frame, a drain of
 * the ring - took time since:
 *
 *   1. Where a mark is a perf counter reading, the hold ends at its
 *      target, not the handover's time past it, and reads no clock to
 *      do so.
 *   2. A sleep woken early is followed by one for what is left.
 *   3. A target the handover ran past is not slept for.
 *   4. While the counter's rate is not known the hold uses the clock
 *      to account for the handover before sleeping.
 *   5. Where a mark is the clock the hold is as it was.
 *   6. Periodic misses at 120 Hz do not accumulate lost deadlines. */

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include <retro_inline.h>
#include <boolean.h>
#include <retro_common_api.h>
#include <libretro.h>
#include <features/features_cpu.h>

/* The clock and the perf counter: a microsecond is a tick */
static retro_time_t t_now;
static unsigned     clock_reads;
static bool         rate_known = true;

static retro_time_t t_time_usec(void)
{
   clock_reads++;
   return t_now;
}
static retro_perf_tick_t t_perf_counter(void) { return (retro_perf_tick_t)t_now; }
static retro_time_t t_perf_to_usec(retro_perf_tick_t ticks)
{
   return (rate_known && !(ticks >> 63)) ? (retro_time_t)ticks : 0;
}
#define cpu_features_get_time_usec    t_time_usec
#define cpu_features_get_perf_counter t_perf_counter
#define cpu_features_perf_to_usec     t_perf_to_usec

/* What the wait reads of its surroundings */
typedef struct
{
   bool ring_timeout_precise, display_pacing, fast_forward, nonblock;
   bool core_running, menu_content_rate, vblank_pacing;
   int content_period_us, margin_extra_us, drain_pending, driver_released;
   struct { unsigned drains; } handoff;
   double pace_rate_fps;
   retro_time_t pace_rate_us, content_due, content_period, core_time, run_start;
   int64_t pace_rate_ns, content_period_ns;
   unsigned content_carry_ns;
} thread_video_t;
typedef struct
{
   retro_time_t      frame_time;
   retro_perf_tick_t frame_mark;
} video_frame_info_t;

/* The sleeps: as long as asked, or half of it when woken early; the
 * clock's reads ahead of the first are kept */
static unsigned sleeps;
static unsigned wake_early;
static unsigned reads_before_sleep;

static void t_sleep(retro_time_t usec)
{
   if (!sleeps++)
      reads_before_sleep = clock_reads;
   if (wake_early)
   {
      wake_early--;
      usec /= 2;
   }
   t_now += usec;
}
static int  video_thread_ring_load(thread_video_t *thr) { (void)thr; return 0; }
static void video_thread_ring_sleep_until(thread_video_t *thr, int state,
      retro_time_t target, int64_t timeout_us)
{
   (void)thr; (void)state; (void)target;
   t_sleep((retro_time_t)timeout_us);
}

/* A fixed presenter snapshot for the duration of a hold. */
enum { VIDEO_THREAD_STAT_PERIOD_LO, VIDEO_THREAD_STAT_NEXT_LO,
       VIDEO_THREAD_STAT_RENDER_LO };
#define VIDEO_THREAD_STAT_F_PHASE_DISPLAY (1 << 1)
#define VIDEO_THREAD_STAT_F_PRESENT_IMMEDIATE (1 << 2)
static int present_flags;
static retro_time_t next_vblank;
static int video_thread_read_stats(thread_video_t *thr,
      const unsigned char *slots, uint64_t *vals, unsigned count)
{
   (void)thr; (void)slots;
   vals[0] = 8333;
   vals[1] = next_vblank;
   if (count == 3)
      vals[2] = 0;
   return present_flags;
}

/* Single-threaded, with the rate cached and explicit vblank waits off. */
#define VIDEO_NOINLINE
#define video_thread_pace_rate(thr) ((void)0)
#define video_thread_hold_vblank(thr, info, now, content, period) false
#define retro_atomic_load_acquire_int(p) (*(p))
#define retro_atomic_store_release_int(p, v) (*(p) = (v))
static int retro_atomic_fetch_and_int(int *p, int mask)
{
   int old = *p;
   *p &= mask;
   return old;
}
static void t_sleep_us(unsigned usec) { t_sleep((retro_time_t)usec); }
#define retro_sleep_us t_sleep_us

#include "pace_hold_start_driver.h"

static unsigned failures;
#define CHECK(c, m) do { if (!(c)) { printf("   FAIL: %s\n", m); failures++; } } while (0)

/* One hold: the frame read the clock, the handover began @entry_usec
 * after and took @handover_usec; the hold is to end @left_usec after
 * that. How far past its target it ended. */
static retro_time_t hold(retro_time_t entry_usec, retro_time_t handover_usec,
      retro_time_t left_usec)
{
   thread_video_t thr;
   video_frame_info_t info;
   retro_time_t now, target;

   memset(&thr, 0, sizeof(thr));
   t_now          += 1000000;
   info.frame_time = t_now;
   info.frame_mark = (retro_perf_tick_t)t_now;
   t_now          += entry_usec;
   now             = t_now;
   t_now          += handover_usec;
   target          = t_now + left_usec;
   sleeps          = 0;
   clock_reads     = 0;
   reads_before_sleep = 0;
   video_thread_hold_until(&thr, &info, now, target, NULL);
   (void)video_thread_ring_load;
   (void)video_thread_ring_sleep_until;
   (void)t_sleep_us;
   return t_now - target;
}

/* A 120 fps core supplies 400 audio frames per run at 48 kHz. Moving
 * the deadline forward on each miss loses those frames permanently.
 * Use an independent display clock, including the fractional period. */
static void check_content_clock(void)
{
   thread_video_t thr;
   video_frame_info_t info;
   const retro_time_t base = 1000000;
   unsigned i;
   memset(&thr, 0, sizeof(thr));
   memset(&info, 0, sizeof(info));
   thr.display_pacing = thr.nonblock = thr.core_running = true;
   thr.pace_rate_fps  = 120.0;
   thr.pace_rate_us   = 8333;
   thr.pace_rate_ns   = 8333333;
   thr.content_due    = base;
   present_flags      = VIDEO_THREAD_STAT_F_PHASE_DISPLAY
                      | VIDEO_THREAD_STAT_F_PRESENT_IMMEDIATE;
   for (i = 1; i <= 120; i++)
   {
      retro_time_t due = base + (retro_time_t)i * 1000000 / 120;
      bool missed      = (i % 10 == 0);
      next_vblank      = due + (missed ? 8333 : 0);
      t_now            = due + (missed ? 1000 : -2000);
      info.frame_time  = t_now;
      info.frame_mark  = (retro_perf_tick_t)t_now;
      video_thread_pace_hold(&thr, &info, t_now, false, 8333);
   }
   CHECK(thr.content_due >= base + 999999 && thr.content_due <= base + 1000000,
         "120 publishes with periodic misses must advance by 120 content periods");
   CHECK(t_now == base + 1001000,
         "a missed immediate present must not sleep until another refresh");

   /* Longer stalls still restart on the grid. */
   t_now += 50000;
   info.frame_time = t_now;
   info.frame_mark = (retro_perf_tick_t)t_now;
   next_vblank = t_now + 4000;
   video_thread_pace_hold(&thr, &info, t_now, false, 8333);
   CHECK(thr.content_due == next_vblank, "long stall left a backlog");

   present_flags = VIDEO_THREAD_STAT_F_PHASE_DISPLAY;
   t_now = thr.content_due + 9500;
   info.frame_time = t_now;
   info.frame_mark = (retro_perf_tick_t)t_now;
   next_vblank = t_now + 4000;
   video_thread_pace_hold(&thr, &info, t_now, false, 8333);
   CHECK(thr.content_due == next_vblank, "non-immediate present left the grid");
}

int main(void)
{
   retro_time_t past;

   t_now = 5000000;

#ifdef CPU_FEATURES_PERF_COUNTER_CHEAP
   past = hold(20, 470, 6000);
   CHECK(past == 0, "a handover of 470 us leaves the hold ending at its target");
   CHECK(sleeps == 1 && clock_reads == 0,
         "in one sleep, with no clock read");

   wake_early = 1;
   past = hold(20, 470, 6000);
   CHECK(past == 0 && sleeps == 2,
         "a sleep woken early is followed by one for what is left");

   past = hold(20, 9000, -500);
   CHECK(sleeps == 0 && past == 500,
         "a target the handover ran past is not slept for");

   rate_known = false;
   past = hold(20, 470, 6000);
   CHECK(past >= 0 && past <= 470 + 20,
         "with no rate for the counter the hold ends no earlier than its target");
   CHECK(reads_before_sleep == 1 && past == 0,
         "one fallback clock read accounts for the handover before sleeping");
   rate_known = true;
#else
   past = hold(20, 470, 6000);
   CHECK(past >= 0 && past <= 470,
         "where a mark is the clock the hold ends no earlier than its target");
   past = hold(0, 0, -500);
   CHECK(sleeps == 0, "a target already passed is not slept for");
#endif

   check_content_clock();
   if (failures)
   {
      printf("%u check(s) failed\n", failures);
      return 1;
   }
   puts("pace hold: handover timing and content deadlines passed");
   return 0;
}
