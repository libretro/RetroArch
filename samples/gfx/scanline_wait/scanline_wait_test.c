/* scanline_wait_test.c -- what ends Scanline Sync's wait for the beam.
 *
 * Runs video_driver_scanline_after_frame() from gfx/video_driver.c
 * (pulled out by extract_scanline.awk) against a scripted beam, a
 * clock and a perf counter of the test's own:
 *
 *   1. The beam reaching the target ends the wait.
 *   2. A display that cannot report the beam ends it at once, and is
 *      left alone for about a second before its lines are read again.
 *   3. The beam wrapping above the target twice ends it.
 *   4. A beam that never arrives is waited for one frame's time and no
 *      longer, with the clock not read once a poll where the perf
 *      counter is a register read.
 *   5. While the perf counter's rate is not known, the clock holds the
 *      same bound.
 *   6. The target is found for a mode without blanking lines, and
 *      there is none for a core slower than many refreshes or a frame
 *      time of zero. */

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <libretro.h>
#include <features/features_cpu.h>

/* The clock and the perf counter the wait reads: a microsecond is a
 * tick, and each look at the beam takes POLL_USEC of both */
#define POLL_USEC 50
static retro_time_t t_now;
static unsigned     clock_reads;
static bool         rate_known = true;

static retro_time_t t_time_usec(void)
{
   clock_reads++;
   return t_now;
}
static retro_perf_tick_t t_perf_counter(void) { return (retro_perf_tick_t)t_now; }
static retro_perf_tick_t t_perf_from_usec(retro_time_t usec)
{
   return (rate_known && usec > 0) ? (retro_perf_tick_t)usec : 0;
}
#define cpu_features_get_time_usec    t_time_usec
#define cpu_features_get_perf_counter t_perf_counter
#define cpu_features_perf_from_usec   t_perf_from_usec

/* The sleep ahead of the polls passes its time and nothing else */
static void t_sleep(unsigned msec) { t_now += (retro_time_t)msec * 1000; }
#define retro_sleep t_sleep

/* The beam: the lines it is seen on, one a poll, the last one repeated */
static const int16_t *beam;
static unsigned       beam_len;
static unsigned       beam_at;
static unsigned       polls;

static int16_t video_driver_scanline_get(void)
{
   int16_t line = beam[beam_at];
   if (beam_at + 1 < beam_len)
      beam_at++;
   polls++;
   t_now += POLL_USEC;
   return line;
}

#define VIDEO_NOINLINE
#define VIDEO_SCALE_W(d) ((d) & 0xffff)
#define VIDEO_SCALE_H(d) ((d) >> 16)

/* What the automatic offset is made from, and the setting that
 * replaces it */
static unsigned frame_cache_dims = (224u << 16) | 256;
static struct { struct { unsigned video_scanline_sync_offset; } uints; } t_settings;
#define config_get_ptr() (&t_settings)
#define video_driver_is_hw_context() false

static void video_driver_scanline_init(void);

/* The slice of video_driver_state_t the wait reads; room for its
 * indices is checked below, once the driver's own are in. */
#define SCANLINE_ROOM 8
typedef struct
{
   uint16_t scanline[SCANLINE_ROOM];
} video_driver_state_t;

/* Run the menu path up to core_run(), then the video callback's
 * elapsed-time calculation with a 5 ms core. */
typedef struct
{
   retro_time_t core_run_time;
   retro_time_t core_runtime_last;
   unsigned flags;
} test_loop_t;
typedef struct { unsigned flags; } test_input_t;
#define INP_FLAG_BLOCK_LIBRETRO_INPUT 1
#define RUNLOOP_FLAG_PAUSED 1
#define RUNLOOP_NOW(st, mark) t_now
#define video_driver_ff_frameskip_decide(t) ((void)(t))
#define calendar_time_set_held(x) ((void)0)
static void test_video_sample(test_loop_t *runloop_st, retro_time_t new_time);
#include "scanline_wait_driver.h"

/* What the display server answers */
static unsigned inits;
static video_driver_state_t *t_state;
static void video_driver_scanline_init(void)
{
   inits++;
   t_state->scanline[SCANLINE_ACTIVE] = 1080;
   t_state->scanline[SCANLINE_TOTAL]  = 1125;
}

static unsigned failures;
#define CHECK(c, m) do { if (!(c)) { printf("   FAIL: %s\n", m); failures++; } } while (0)

#define FRAME_USEC 16667
#define ACTIVE     1080
#define TOTAL      1125
#define TARGET     600
#define CORE_USEC  4000

/* The offset that puts the target on TARGET for CORE_USEC */
#define OFFSET     (ACTIVE - TOTAL * CORE_USEC / FRAME_USEC - TARGET)

/* One wait: the beam's script, the core having run @core_usec. The
 * frame before has left a target, without which there is no wait. */
static retro_time_t wait_for(video_driver_state_t *st, const int16_t *lines,
      unsigned n, uint16_t core_usec, retro_time_t *polled)
{
   retro_time_t began, polling;
   memset(st, 0, sizeof(*st));
   st->scanline[SCANLINE_TARGET] = TARGET;
   st->scanline[SCANLINE_ACTIVE] = ACTIVE;
   st->scanline[SCANLINE_TOTAL]  = TOTAL;
   beam        = lines;
   beam_len    = n;
   beam_at     = 0;
   polls       = 0;
   clock_reads = 0;
   began       = t_now;
   video_driver_scanline_after_frame(st, FRAME_USEC, core_usec);
   polling     = (retro_time_t)polls * POLL_USEC;
   if (polled)
      *polled  = polling;
   return t_now - began;
}

int main(void)
{
   video_driver_state_t st;
   retro_time_t polled;
   static const int16_t arrives[]     = { 100, 300, 500, 640, 700 };
   static const int16_t unsupported[] = { -1 };
   static const int16_t wraps[]       = { 500, 100, 400, 50, 300, 20 };
   static const int16_t stuck[]       = { 200 };

   CHECK(SCANLINE_LAST <= SCANLINE_ROOM, "the test's state is too small");
   t_settings.uints.video_scanline_sync_offset = OFFSET;
   t_state = &st;
   t_now = 1000000;
   {
      test_loop_t loop = { 0, 990000, 0 };
      test_input_t input = { 0 };
      menu_frame(&loop, &input, false, t_now - 500);
      CHECK(!input.flags && !loop.core_run_time, "cached frame skips the core");
      menu_frame(&loop, &input, true, t_now - 500);
      CHECK(loop.core_run_time == 5000, "menu measures the core from its actual start");
      memset(&st, 0, sizeof(st));
      st.scanline[SCANLINE_TARGET] = TARGET;
      st.scanline[SCANLINE_ACTIVE] = ACTIVE;
      st.scanline[SCANLINE_TOTAL]  = TOTAL;
      beam = arrives + 3;
      beam_len = 1;
      beam_at = 0;
      video_driver_scanline_after_frame(&st, 8333, (uint16_t)loop.core_run_time);
      CHECK(t_now - 1000000 + 5000 < 8333, "menu sleep fits the 120 Hz frame");
   }

   wait_for(&st, arrives, 5, CORE_USEC, &polled);
   CHECK(polls == 4 && st.scanline[SCANLINE_TARGET] == TARGET,
         "the beam at the target ends the wait");

   wait_for(&st, unsupported, 1, CORE_USEC, &polled);
   CHECK(polls == 1 && st.scanline[SCANLINE_TARGET] == 0,
         "a display that cannot report the beam ends the wait at once");
   {
      int i;
      for (i = 0; i < 59; i++)
         video_driver_scanline_after_frame(&st, FRAME_USEC, CORE_USEC);
      CHECK(polls == 1 && !inits && !st.scanline[SCANLINE_TARGET],
            "and it is not asked again for about a second");
      for (i = 0; i < 2; i++)
         video_driver_scanline_after_frame(&st, FRAME_USEC, CORE_USEC);
      CHECK(polls == 1 && inits == 1, "then its lines are read again");
      beam = arrives + 3;
      for (i = 0; i < 2; i++)
         video_driver_scanline_after_frame(&st, FRAME_USEC, CORE_USEC);
      CHECK(polls == 2 && st.scanline[SCANLINE_TARGET] == TARGET,
            "and a beam that is back is waited for");
   }

   wait_for(&st, wraps, 6, CORE_USEC, &polled);
   CHECK(polls == 4, "the beam wrapping twice ends the wait");

   wait_for(&st, stuck, 1, CORE_USEC, &polled);
   CHECK(polled >= FRAME_USEC && polled <= FRAME_USEC + POLL_USEC,
         "a beam that never arrives is polled for a frame's time");
#ifdef CPU_FEATURES_PERF_COUNTER_CHEAP
   CHECK(clock_reads == 0, "and the clock is not read for it");
#endif

   rate_known = false;
   wait_for(&st, stuck, 1, CORE_USEC, &polled);
   CHECK(polled >= FRAME_USEC - POLL_USEC && polled <= FRAME_USEC + POLL_USEC,
         "with no rate for the counter the clock holds the same bound");
   CHECK(clock_reads > 1, "and it is the clock that holds it");
   rate_known = true;

   /* The automatic offset, for a mode without blanking lines */
   t_settings.uints.video_scanline_sync_offset = 0;
   memset(&st, 0, sizeof(st));
   st.scanline[SCANLINE_ACTIVE] = ACTIVE;
   st.scanline[SCANLINE_TOTAL]  = ACTIVE;
   video_driver_scanline_after_frame(&st, FRAME_USEC, CORE_USEC);
   CHECK(st.scanline[SCANLINE_TARGET] > 0 && st.scanline[SCANLINE_TARGET] < ACTIVE,
         "a mode without blanking lines has a target");

   /* 2160 lines at 240 Hz, the core taking 15 refreshes */
   memset(&st, 0, sizeof(st));
   st.scanline[SCANLINE_ACTIVE] = 2160;
   st.scanline[SCANLINE_TOTAL]  = 2250;
   video_driver_scanline_after_frame(&st, 4166, 65000);
   CHECK(!st.scanline[SCANLINE_TARGET] && st.scanline[SCANLINE_HOLD],
         "a core many refreshes long has no target");

   memset(&st, 0, sizeof(st));
   st.scanline[SCANLINE_ACTIVE] = ACTIVE;
   st.scanline[SCANLINE_TOTAL]  = TOTAL;
   video_driver_scanline_after_frame(&st, 0, CORE_USEC);
   CHECK(!st.scanline[SCANLINE_TARGET], "a frame time of zero has no target");

   if (failures)
   {
      printf("%u check(s) failed\n", failures);
      return 1;
   }
   puts("scanline wait: the beam, the display or a frame's time ends it");
   return 0;
}
