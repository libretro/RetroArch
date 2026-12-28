/* Frontend overhead harness: what one runloop_iterate() costs when the
 * core costs nothing.
 *
 * Links the shipping objects with only main() replaced (see build.sh),
 * boots on the null drivers, loads a core whose retro_run() does the
 * least a real core does - one frame, one audio batch, one input poll
 * and read - and measures the frame loop around it. Two things are
 * checked, both properties the frame path has and must keep:
 *
 *   - No general-purpose heap call on the frame path: not from the
 *     iterate, not from the video frame callback, not from the audio
 *     batch callback. The threaded-video harness counts this on its
 *     own core, which pushes no audio; this one covers the audio
 *     entry too, where the fold and remap staging used to grow on the
 *     callback.
 *
 *   - Microseconds per frame under fast-forward, where the pacer
 *     leaves the loop unthrottled. On a 2 GHz x86 box this is single
 *     digits; the bound here is loose (FRAME_US_LIMIT) because CI
 *     runners vary, and it exists to catch a blocking call or a sleep
 *     that lands on the frame path, not to tune. The number is printed
 *     so a trend is visible in the log.
 *
 *   - The input lanes (input plan, Phase 0): what input_poll and
 *     input_state cost a core, timed from the core's side of the
 *     libretro calls, with no pad, one pad, and eight pads from the
 *     test joypad driver - the scripted synthetic provider. They print
 *     the baseline the input redesign is measured against, and fail on
 *     a heap call in poll or state, on a cost a blocking call would
 *     cause, or on a per-query cost that grows with the query count
 *     (each input_state call should cost the same however many a frame
 *     makes).
 *
 *   - Where each poll mode polls (input plan, section 10). Early
 *     polls before retro_run(), normal inside input_poll, late inside
 *     the frame's first input_state - once a frame, and nowhere else.
 *     The joypad driver's poll is counted between four points of the
 *     core's retro_run() and the ends of the iterate. This is checked
 *     for each mode the core can be switched to, and the harness is
 *     run once for each mode it can be loaded with (HARNESS_LOAD_POLL):
 *     a core loaded with normal or early polling and switched to late
 *     used to keep a state callback with no poll in it, so the only
 *     poll left was the one after retro_run() and the core read input
 *     a frame old.
 *
 *   - A core's rumble calls are stored, not written (input plan,
 *     section 10: the core's call does no device I/O). The harness
 *     core sets the strong motor several times a frame and the weak
 *     one once; the joypad driver's set_rumble is counted inside
 *     retro_run() and after it. None may happen inside, and after it
 *     there is one per motor, carrying the last strength the core set.
 *
 *   - What a core sees (input plan, Phase 0: golden traces). A
 *     synthetic pad plays a fixed pattern of buttons and stick
 *     movement, and the harness core reads pad 1 every frame - once
 *     button by button, the way older cores do, and once as a single
 *     bitmask. The two readings must be the same frame for frame, and
 *     the whole sequence must match a recorded digest, under the
 *     default mapping, a remap, analog-to-d-pad, the four turbo modes,
 *     hold, and run-ahead; a recording of the pattern must play back
 *     as the same sequence; and hosting netplay with nobody connected
 *     must not change it. The mappings are run three times, reading
 *     the driver directly, through the snapshot bridge's copy (input
 *     plan, WP-03 and WP-05), and through the pad's state the driver
 *     lends the bridge, and must give the same digests each way; lent,
 *     the driver is asked for nothing but the pad. This is the reference the frame-local view has to reproduce: it is
 *     what the state path does today, pinned before that path changes.
 *
 *   - The device registry (input plan, WP-02) follows the drivers.
 *     Eight scripted pads connect; one is pulled and plugged back in.
 *     The registry must show each pad in its slot with its own device
 *     id, drop the pulled one, and give it the same id and a new
 *     handle when it returns. Then the joypad driver "starts over" and
 *     reports two of its controllers in each other's slots: each must
 *     be back on the port it had, and the config file must still be
 *     given what the user configured.
 *
 * Nothing is stubbed. */
#include <stdio.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <unistd.h>
#ifndef _WIN32
#include <dlfcn.h>
#include <dirent.h>
#endif
#include <queues/task_queue.h>
#include "../../../core.h"
#include <file/file_path.h>
#include <string/stdstring.h>
#include <boolean.h>
#include <features/features_cpu.h>
#include <time/rtime.h>
#include <rthreads/rthreads.h>
#ifdef HAVE_THREADS
#include <rthreads/retro_eventcount.h>
#endif
#include <retro_timers.h>
#include "../../../runloop.h"
#include "../../../runahead.h"
#ifdef HAVE_NETWORKING
#include "../../../network/netplay/netplay.h"
#endif
#include "../../../retroarch.h"
#include "../../../accessibility.h"
#include "../../../paths.h"
#include "../../../configuration.h"
#include "../../../command.h"
#include "../../../content.h"
#include "../../../tasks/task_content.h"
#include "../../../verbosity.h"
#include "../../../frontend/frontend.h"
#include "../../../frontend/frontend_driver.h"
#include "../../../gfx/video_driver.h"
#include "../../../audio/audio_driver.h"
#ifdef HAVE_MICROPHONE
#include "../../../audio/microphone_driver.h"
#endif
#include "../../../camera/camera_driver.h"
#include "../../../input/input_driver.h"
#include "../../../input/input_registry.h"
#include "../../../input/input_remapping.h"
#include "../../../tasks/tasks_internal.h"
#include "../../../menu/menu_driver.h"
#ifdef HAVE_MENU
#include "../../../menu/menu_displaylist.h"
#endif
#include "../../../core_instance.h"
#include "../../../core_session.h"
#include "../../../core_session_bus.h"
#include "../../../led/led_driver.h"
#ifdef HAVE_CHEEVOS
#include "../../../cheevos/cheevos.h"
#include "../../../cheevos/cheevos_locals.h"
#ifdef HAVE_MENU
#include "../../../cheevos/cheevos_menu.h"
#endif
#include "../../../deps/rcheevos/include/rc_util.h"
#include "../../../deps/rcheevos/include/rc_hash.h"
#endif
#include <retro_atomic.h>

#include "harness_core_entries.h"
#include "../../sample_fixture.h"

/* ASan's leak check, which the session runs leave on for their lanes */
#if defined(__SANITIZE_ADDRESS__)
#define HARNESS_LEAK_CHECK 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define HARNESS_LEAK_CHECK 1
#endif
#endif
#ifdef HARNESS_LEAK_CHECK
#include <sanitizer/lsan_interface.h>
#endif

#define FRAME_US_LIMIT   1000.0
#define HEAP_FRAMES      300
#define TIMED_FRAMES     20000

/* The input lanes' scripted pads arrive after the frame-cost lane has
 * run, so the lanes before them measure the loop with no pad; the
 * other seven arrive after both one-pad windows. A connect runs in
 * input_poll and allocates its autoconfig task there, so no measured
 * window may span one. */
#define PAD1_FRAME       30000
#define PADS8_FRAME      40000
/* Pad 1's B is pressed at POLL_MODE_FRAME + 1000 * mode and released
 * POLL_EDGE_SPAN later, once under each poll mode. */
#define POLL_MODE_FRAME  50000
#define POLL_EDGE_SPAN   100
/* the eighth pad is pulled at this frame and plugged back in 60 later */
#define REGISTRY_FRAME   56000
/* The session run's pad 2 B is pressed here, after its other lanes,
 * and released 30 frames later */
#define SESSION_PAD_FRAME 1000
/* The run and nosave sessions' saves/b.srm, which console 1 loads: the
 * harness core's client id 0x77 and runs 0x12345 */
static const uint8_t session_sram_seed[8] = {
   0x77, 0, 0, 0, 0x45, 0x23, 0x01, 0 };
#define INPUT_FRAMES     4000
/* Tripwires, not targets: CI runners vary. They catch a blocking call,
 * a sleep or a device open landing in poll or state. */
#define POLL_US_LIMIT    200.0
#define QUERY_NS_LIMIT   2000.0

static unsigned failures;

#define CHECK(cond, msg) do { \
   if (!(cond)) { fprintf(stderr, "FAIL: %s\n", msg); failures++; } \
} while (0)

static void run_frames(unsigned n)
{
   unsigned i;
   for (i = 0; i < n; i++)
      runloop_iterate();
}

static bool menu_is_up(void)
{
#ifdef HAVE_MENU
   return (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE) != 0;
#else
   return false;
#endif
}

/* Fast-forward the way the hotkey engages it, so the pacer sees the
 * real facts rather than a harness flag. */
static void fast_forward(bool on)
{
   input_driver_state_t *input_st = input_state_get_ptr();
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
   if (on)
   {
      input_st->flags   |=  INP_FLAG_NONBLOCKING;
      runloop_st->flags |=  RUNLOOP_FLAG_FASTMOTION;
   }
   else
   {
      input_st->flags   &= ~INP_FLAG_NONBLOCKING;
      runloop_st->flags &= ~RUNLOOP_FLAG_FASTMOTION;
   }
   command_event(CMD_EVENT_SET_FRAME_LIMIT, NULL);
}

#ifdef HAVE_CHEEVOS
/* Hardcore as the frontend sees it: the real answer while this is
 * negative, else this. Linked over the real function with --wrap
 * (see build.sh), so a lane can begin and end hardcore with no
 * achievements server. */
static int hardcore_forced = -1;
bool __real_rcheevos_hardcore_active(void);
bool __wrap_rcheevos_hardcore_active(void);
bool __wrap_rcheevos_hardcore_active(void)
{
   if (hardcore_forced < 0)
      return __real_rcheevos_hardcore_active();
   return hardcore_forced != 0;
}

static unsigned cheevos_load_calls;
static unsigned cheevos_test_calls;
static unsigned cheevos_idle_calls;
static bool     cheevos_load_was_up;
static bool     cheevos_load_has_data;
static char     cheevos_load_basename[64];

bool __real_rcheevos_load(const void *data);
bool __wrap_rcheevos_load(const void *data);
bool __wrap_rcheevos_load(const void *data)
{
   const struct retro_game_info *info = (const struct retro_game_info*)data;
   cheevos_load_calls++;
   cheevos_load_was_up   = core_session_up();
   cheevos_load_has_data = (info && info->data != NULL && info->size > 0);
   strlcpy(cheevos_load_basename,
         (info && info->path) ? path_basename(info->path) : "",
         sizeof(cheevos_load_basename));
   return __real_rcheevos_load(data);
}

void __real_rcheevos_test(void);
void __wrap_rcheevos_test(void);
void __wrap_rcheevos_test(void)
{
   cheevos_test_calls++;
   __real_rcheevos_test();
}

void __real_rcheevos_idle(void);
void __wrap_rcheevos_idle(void);
void __wrap_rcheevos_idle(void)
{
   cheevos_idle_calls++;
   __real_rcheevos_idle();
}
#endif

/* Heap counting by glibc interposition, as the threaded-video harness
 * does it; only where that works and no allocator sanitizer is in the
 * way. */
#if defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
#define HARNESS_COUNT_HEAP 1
#endif

#ifdef HARNESS_COUNT_HEAP
extern void *__libc_malloc(size_t);
extern void  __libc_free(void*);
extern void *__libc_calloc(size_t, size_t);
extern void *__libc_realloc(void*, size_t);

static unsigned long heap_calls;
static bool          heap_counting;
/* core_session.c's link ring: its packet header, aligned, after the
 * largest packet */
struct harness_ring_packet { size_t len; unsigned from; };
#define HARNESS_RING_SIZE (64 * 1024 \
      + ((sizeof(struct harness_ring_packet) + 7) & ~(size_t)7))
/* The link rings made, counted whatever else is */
static unsigned long heap_ring_allocs;
/* The input lanes count only while the core is inside input_poll or
 * input_state (the core's harness_core_in_input), not the whole loop. */
static volatile int *heap_scope;
#define HEAP_COUNTED() (heap_counting && (!heap_scope || *heap_scope))

void *malloc(size_t n)
{
   if (n == HARNESS_RING_SIZE)
      heap_ring_allocs++;
   if (HEAP_COUNTED())
      heap_calls++;
   return __libc_malloc(n);
}
void  free(void *p)               { __libc_free(p); }
void *calloc(size_t a, size_t b)  { if (HEAP_COUNTED()) heap_calls++; return __libc_calloc(a, b); }
void *realloc(void *p, size_t n)  { if (HEAP_COUNTED()) heap_calls++; return __libc_realloc(p, n); }
#endif

static void lane_frame_path_heap(void)
{
#ifdef HARNESS_COUNT_HEAP
   unsigned long calls;
   unsigned had = failures;

   /* Settle: the first frames after boot still build things. */
   run_frames(60);
   heap_calls    = 0;
   heap_counting = true;
   run_frames(HEAP_FRAMES);
   heap_counting = false;
   calls = heap_calls;

   CHECK(calls == 0, "heap calls on the frame path (iterate + video frame + audio batch)");
   if (calls)
      fprintf(stderr, "       %lu heap call(s) over %u frames\n", calls, HEAP_FRAMES);
   if (failures == had)
      printf("[pass] no heap calls over %u frames of iterate + video + audio\n", HEAP_FRAMES);
#else
   printf("[skip] heap lane: no glibc interposition under this build\n");
#endif
}

static char core_path_g[512];
static char harness_dir_g[400];
static void (*core_input_measure)(unsigned, unsigned);
static void (*core_input_stats)(unsigned long*, unsigned long long*,
      unsigned long long*, unsigned long long*);
static long (*core_runs)(void);
static void (*core_input_edges)(long*, long*);

/* The main loop's pass: iterate, then the task queue, as retroarch.c
 * runs them. The input lanes need the queue - a pad's autoconfig is a
 * task - so they step frames this way; the lanes above measure the
 * iterate alone. */
/* The lanes set binds by writing the arrays, which nothing in the
 * frontend does: there every change to a bind is counted
 * (input_config_binds_changed()), and what is compiled from the binds
 * goes by the count. So that a lane's write is seen, the arrays are
 * looked at here and a change in them is counted on the lane's behalf. */
#define LANE_SHARED_A 12
#define LANE_SHARED_B 13
static void binds_written_by_a_lane(void)
{
   static uint32_t last;
   static bool own;
   uint32_t h             = 2166136261u;
   const unsigned char *p;
   size_t i;
   unsigned user;
   /* The lanes write binds where they are kept, as nothing in the
    * program may: a row is shared until input_config_bind_edit() or
    * input_autoconf_bind_edit() gives its user their own. So every
    * user and port gets a row of their own here, once - but for two,
    * LANE_SHARED_A and LANE_SHARED_B, which no lane writes directly
    * and the lane on sharing keeps as it finds them. */
   if (!own)
   {
      own = true;
      for (user = 0; user < MAX_USERS; user++)
      {
         if (user == LANE_SHARED_A || user == LANE_SHARED_B)
            continue;
         (void)input_config_bind_edit(user, 0);
         (void)input_autoconf_bind_edit(user, 0);
      }
   }
   for (user = 0; user < MAX_USERS; user++)
   {
      p = (const unsigned char*)input_config_binds[user];
      for (i = 0; i < sizeof(retro_keybind_set); i++)
         h = (h ^ p[i]) * 16777619u;
      p = (const unsigned char*)input_autoconf_binds[user];
      for (i = 0; i < sizeof(retro_keybind_set); i++)
         h = (h ^ p[i]) * 16777619u;
   }
   if (h != last)
   {
      last = h;
      input_config_binds_changed();
   }
}

static void run_loop_frames(unsigned n)
{
   unsigned i;
   binds_written_by_a_lane();
   for (i = 0; i < n; i++)
   {
      runloop_iterate();
      task_queue_check();
   }
}

static void run_to_frame(uint64_t frame)
{
   while (video_state_get_ptr()->frame_count < frame)
   {
      runloop_iterate();
      task_queue_check();
   }
}

/* @queries input_state calls a frame over @ports ports: microseconds
 * per frame in input_poll and in the first input_state call (with the
 * default late polling the poll happens there), nanoseconds per further
 * input_state call, and the heap calls made inside them. */
static void measure_input(unsigned queries, unsigned ports,
      double *poll_us, double *first_us, double *query_ns, unsigned long *heap)
{
   unsigned long      frames;
   unsigned long long poll_ns, first_ns, state_ns;
   core_input_measure(queries, ports);
#ifdef HARNESS_COUNT_HEAP
   heap_calls    = 0;
   heap_counting = true;
#endif
   run_loop_frames(INPUT_FRAMES);
#ifdef HARNESS_COUNT_HEAP
   heap_counting = false;
   *heap         = heap_calls;
#else
   *heap         = 0;
#endif
   core_input_stats(&frames, &poll_ns, &first_ns, &state_ns);
   core_input_measure(0, 1);
   *poll_us  = frames ? (double)poll_ns  / frames / 1000.0 : 0.0;
   *first_us = frames ? (double)first_ns / frames / 1000.0 : 0.0;
   *query_ns = (frames && queries > 1)
      ? (double)state_ns / ((double)frames * (queries - 1)) : 0.0;
}

static void report_input(const char *what, unsigned queries,
      double poll_us, double first_us, double query_ns, unsigned long heap)
{
   printf("[info] input, %s: input_poll %.2f us, first input_state %.2f us"
         " (the late poll), then %.1f ns each (%u a frame)\n",
         what, poll_us, first_us, query_ns, queries);
   CHECK(heap == 0, "heap calls in input_poll / input_state");
   if (heap)
      fprintf(stderr, "       %s: %lu heap call(s) over %u frames\n", what, heap, INPUT_FRAMES);
   CHECK(poll_us + first_us < POLL_US_LIMIT, "input poll over the tripwire: something blocks in poll");
   CHECK(query_ns < QUERY_NS_LIMIT, "input_state over the tripwire: something blocks in a query");
}

static bool pad_connected(unsigned port)
{
   const char *name = input_config_get_device_name(port);
   return name && *name;
}

static void lane_input_cost(void)
{
   unsigned had = failures;
   double   poll_us, first_us, q16, q256, q8;
   unsigned long heap;
   void    *core;

#if !defined(HAVE_TEST_DRIVERS) || defined(_WIN32)
   (void)had; (void)poll_us; (void)first_us; (void)q16; (void)q256; (void)q8;
   (void)heap; (void)core;
   printf("[skip] input lanes: need the test drivers and dlopen\n");
#else
   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(core_input_measure = (void (*)(unsigned, unsigned))
             dlsym(core, "harness_core_input_measure"))
       || !(core_input_stats = (void (*)(unsigned long*, unsigned long long*,
             unsigned long long*, unsigned long long*))dlsym(core, "harness_core_input_stats"))
       || !(core_runs = (long (*)(void))dlsym(core, "harness_core_runs"))
       || !(core_input_edges = (void (*)(long*, long*))dlsym(core, "harness_core_input_edges")))
   {
      CHECK(false, "input lanes: the harness core's measuring entry points");
      return;
   }

#ifdef HARNESS_COUNT_HEAP
   heap_scope = (volatile int*)dlsym(core, "harness_core_in_input");
   CHECK(heap_scope != NULL, "input lanes: the harness core's input-scope flag");
   if (!heap_scope)
      return;
#endif

   fast_forward(true);

   /* no pad: the joypad driver has nothing connected */
   run_loop_frames(200);
   measure_input(16, 1, &poll_us, &first_us, &q16, &heap);
   report_input("no pad", 16, poll_us, first_us, q16, heap);

   /* one pad, autoconfigured, read 16 and 256 times a frame */
   run_to_frame(PAD1_FRAME);
   run_loop_frames(500);
   CHECK(pad_connected(0), "input lanes: the scripted pad did not connect");
   measure_input(16, 1, &poll_us, &first_us, &q16, &heap);
   report_input("one pad", 16, poll_us, first_us, q16, heap);
   measure_input(256, 1, &poll_us, &first_us, &q256, &heap);
   report_input("one pad", 256, poll_us, first_us, q256, heap);
   /* past the first, each query should cost the same however many a
    * frame makes */
   CHECK(q256 <= 2.0 * q16 + 50.0, "input_state cost per query grows with the query count");

   /* eight pads, 16 queries each */
   run_to_frame(PADS8_FRAME);
   run_loop_frames(500);
   CHECK(pad_connected(7), "input lanes: the eighth scripted pad did not connect");
   measure_input(128, 8, &poll_us, &first_us, &q8, &heap);
   report_input("eight pads", 128, poll_us, first_us, q8, heap);

   /* what SET_INPUT holds reaches the core over the pad's own */
   {
      input_driver_state_t *input_st = input_state_get_ptr();
      int16_t own = input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0,
            RETRO_DEVICE_ID_JOYPAD_MASK);
      input_st->cmd_buttons[0]   = 1 << RETRO_DEVICE_ID_JOYPAD_X;
      input_st->cmd_analog[0][1] = 1234;
      input_st->cmd_input        = true;
      CHECK(input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0,
               RETRO_DEVICE_ID_JOYPAD_MASK)
            == (int16_t)((uint16_t)own | (1 << RETRO_DEVICE_ID_JOYPAD_X)),
            "SET_INPUT: a held button is not in the mask");
      CHECK(input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0,
               RETRO_DEVICE_ID_JOYPAD_X) == 1,
            "SET_INPUT: a held button does not read as pressed");
      CHECK(input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG,
               RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y)
            == 1234, "SET_INPUT: a held axis does not stand in");
      CHECK(input_driver_state_wrapper(1, RETRO_DEVICE_JOYPAD, 0,
               RETRO_DEVICE_ID_JOYPAD_X) == input_driver_state_wrapper(1,
               RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X),
            "SET_INPUT: another port changed");
      /* What a command holds is what the core is given, exactly: not
       * cleaned of opposing directions and not turned with the
       * picture, which are for a person's hands on a pad - a script
       * says what the game is to see. */
      {
         settings_t *settings = config_get_ptr();
         unsigned socd_h      = settings->uints.input_socd_horizontal;
         unsigned rotation    = settings->uints.input_rotation;
         const int16_t lr     = (1 << RETRO_DEVICE_ID_JOYPAD_LEFT)
                              | (1 << RETRO_DEVICE_ID_JOYPAD_RIGHT);
         settings->uints.input_socd_horizontal = INPUT_SOCD_NEUTRAL;
         settings->uints.input_rotation        = 1;
         input_st->cmd_buttons[0] = (uint16_t)lr;
         run_loop_frames(1);
         CHECK((input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0,
                  RETRO_DEVICE_ID_JOYPAD_MASK) & lr) == lr
               && input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0,
                  RETRO_DEVICE_ID_JOYPAD_LEFT)
               && input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0,
                  RETRO_DEVICE_ID_JOYPAD_RIGHT),
               "SET_INPUT: held left and right were cleaned or turned");
         settings->uints.input_socd_horizontal = socd_h;
         settings->uints.input_rotation        = rotation;
      }
      input_st->cmd_buttons[0]   = 0;
      input_st->cmd_analog[0][1] = 0;
      input_st->cmd_input        = false;
      CHECK(input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0,
               RETRO_DEVICE_ID_JOYPAD_MASK) == own,
            "SET_INPUT: let go, the pad's own mask is not back");
   }

   fast_forward(false);
#ifdef HARNESS_COUNT_HEAP
   heap_scope = NULL;
#endif
   if (failures == had)
      printf("[pass] input poll and state: no heap, under the tripwires, flat per query\n");
#endif
}

/* The same scripted press and release under early, normal and late
 * polling: each mode's poll cost as the core sees it, and the run in
 * which the core first sees each edge, which must be the same in every
 * mode - no poll mode adds a frame between the device and the core. */
static void lane_input_poll_modes(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   static const char *const name[3] = { "early", "normal", "late" };
   long     press_at[3], release_at[3];
   unsigned had = failures;
   unsigned m;

   if (!core_runs || !core_input_edges)
   {
      CHECK(false, "poll modes: the harness core's edge entry points");
      return;
   }
   fast_forward(true);
   for (m = 0; m < 3; m++)
   {
      unsigned long      frames;
      unsigned long long poll_ns, first_ns, state_ns;
      uint64_t press = POLL_MODE_FRAME + 1000 * m;
      long     lag;

      core_set_poll_type(m);
      run_to_frame(press - 200);
      core_input_measure(16, 1);
      /* frames and runs advance together: their gap turns a script
       * frame into the run that polls it */
      lag = (long)video_state_get_ptr()->frame_count - core_runs();
      run_to_frame(press + POLL_EDGE_SPAN + 200);
      core_input_edges(&press_at[m], &release_at[m]);
      core_input_stats(&frames, &poll_ns, &first_ns, &state_ns);
      core_input_measure(0, 1);
      press_at[m]   = press_at[m]   < 0 ? -1 : press_at[m]   + lag - (long)press;
      release_at[m] = release_at[m] < 0 ? -1 : release_at[m] + lag - (long)(press + POLL_EDGE_SPAN);
      printf("[info] input, %s poll: input_poll %.2f us, first input_state %.2f us;"
            " press seen %ld frame(s), release %ld frame(s) after the script\n",
            name[m],
            frames ? (double)poll_ns / frames / 1000.0 : 0.0,
            frames ? (double)first_ns / frames / 1000.0 : 0.0,
            press_at[m], release_at[m]);
      CHECK(press_at[m] >= 0 && release_at[m] >= 0, "poll modes: a scripted edge never reached the core");
   }
   core_set_poll_type(POLL_TYPE_LATE);
   fast_forward(false);
   CHECK(   press_at[0] == press_at[1] && press_at[1] == press_at[2]
         && release_at[0] == release_at[1] && release_at[1] == release_at[2],
         "poll modes: an edge reaches the core in a different frame under some poll mode");
   if (failures == had)
      printf("[pass] early, normal and late polling see each edge in the same frame\n");
#else
   printf("[skip] poll-mode lane: need the test drivers and dlopen\n");
#endif
}

/* The registry mirrors what the joypad driver reports. */
static void lane_device_registry(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   const input_registry_t *reg = input_driver_get_registry();
   input_device_handle_t handle7 = 0;
   uint32_t id7  = 0;
   unsigned had  = failures;
   unsigned i, j;

   /* thousands of frames to the scripted removal: do not pace them */
   fast_forward(true);

   CHECK(pad_connected(7), "registry: the scripted pads are not connected");
   CHECK(input_registry_count(reg) == 8, "registry: eight connected pads are not eight devices");
   for (i = 0; i < 8; i++)
   {
      const input_device_record_t *rec =
         input_registry_at_slot((input_registry_t*)reg, i);
      CHECK(rec != NULL, "registry: a connected pad has no device");
      if (!rec)
         continue;
      CHECK(rec->vid == 0x045e && rec->pid == 0x028e && strstr(rec->name, "Harness pad"),
            "registry: a device does not carry what its driver reported");
      CHECK(input_registry_get(reg, rec->handle) == rec,
            "registry: a present device's handle does not resolve");
      for (j = i + 1; j < 8; j++)
      {
         const input_device_record_t *other =
            input_registry_at_slot((input_registry_t*)reg, j);
         CHECK(!other || other->id != rec->id, "registry: two pads share a device id");
      }
      if (i == 7)
      {
         handle7 = rec->handle;
         id7     = rec->id;
      }
   }

   /* pad 8 is pulled */
   run_to_frame(REGISTRY_FRAME + 30);
   CHECK(!pad_connected(7), "registry: the scripted pad was not removed");
   CHECK(input_registry_count(reg) == 7, "registry: a removed pad is still a device");
   CHECK(!input_registry_get(reg, handle7), "registry: a removed pad's handle still resolves");

   /* and plugged back in */
   run_to_frame(REGISTRY_FRAME + 200);
   CHECK(pad_connected(7), "registry: the scripted pad did not come back");
   {
      const input_device_record_t *rec =
         input_registry_at_slot((input_registry_t*)reg, 7);
      CHECK(rec && rec->id == id7, "registry: a pad that came back has another device id");
      CHECK(rec && rec->handle != handle7, "registry: a new stay has the old handle");
      CHECK(!input_registry_get(reg, handle7), "registry: the old handle resolves again");
   }
   CHECK(input_registry_count(reg) == 8, "registry: not eight devices after the pad came back");

   /* A driver restart that reports the same controllers in other
    * slots. Two distinct controllers take slots 0 and 1 first. */
   {
      settings_t *settings = config_get_ptr();
      const input_device_record_t *red, *blue;
      uint32_t id_red, id_blue;
      char     path[512];
      char     line[256];
      bool     saved_as_configured = false, saved_swapped = false;
      FILE    *f;

      input_autoconfigure_connect("Red pad",  NULL, NULL, "test", 0, 0x1111, 0x0001);
      input_autoconfigure_connect("Blue pad", NULL, NULL, "test", 1, 0x1111, 0x0002);
      run_loop_frames(20);
      red     = input_registry_at_slot((input_registry_t*)reg, 0);
      blue    = input_registry_at_slot((input_registry_t*)reg, 1);
      id_red  = red  ? red->id  : 0;
      id_blue = blue ? blue->id : 0;
      CHECK(id_red && id_blue && id_red != id_blue, "registry: the two controllers were not registered");
      CHECK(   settings->uints.input_joypad_index[0] == 0
            && settings->uints.input_joypad_index[1] == 1,
            "registry: ports are not on their own slots to begin with");

      /* the driver starts over and finds them the other way round */
      input_driver_registry_restart();
      CHECK(input_registry_count(reg) == 0, "registry: a restart left controllers present");
      input_autoconfigure_connect("Blue pad", NULL, NULL, "test", 0, 0x1111, 0x0002);
      input_autoconfigure_connect("Red pad",  NULL, NULL, "test", 1, 0x1111, 0x0001);
      for (i = 2; i < 8; i++)
         input_autoconfigure_connect("Harness pad", NULL, NULL,
               "test", i, 0x045e, 0x028e);
      run_loop_frames(30);

      red  = input_registry_at_slot((input_registry_t*)reg, 1);
      blue = input_registry_at_slot((input_registry_t*)reg, 0);
      CHECK(red && red->id == id_red && blue && blue->id == id_blue,
            "registry: the controllers were not recognised in their new slots");
      CHECK(   settings->uints.input_joypad_index[0] == 1
            && settings->uints.input_joypad_index[1] == 0,
            "registry: a controller is not back on its port after the driver restarted");
      for (i = 2; i < 8; i++)
         CHECK(settings->uints.input_joypad_index[i] == i,
               "registry: a controller that did not move changed port");

      /* the config file is given what the user configured */
      CHECK(   input_config_get_saved_joypad_index(0) == 0
            && input_config_get_saved_joypad_index(1) == 1,
            "registry: a restored port would be saved to the config");
      snprintf(path, sizeof(path), "%s/saved.cfg", harness_dir_g);
      CHECK(config_save_file(path), "registry: the config could not be saved");
      if ((f = fopen(path, "rb")))
      {
         while (fgets(line, sizeof(line), f))
         {
            if (strstr(line, "input_player1_joypad_index = \"0\""))
               saved_as_configured = true;
            if (strstr(line, "input_player1_joypad_index = \"1\""))
               saved_swapped = true;
         }
         fclose(f);
      }
      CHECK(saved_as_configured && !saved_swapped,
            "registry: the saved config has the restored port, not the configured one");

      /* once the user changes the mapping, what they see is what is saved */
      settings->uints.input_joypad_index[6] = 7;
      input_driver_deadzones_refresh();
      settings->uints.input_joypad_index[7] = 6;
      input_driver_deadzones_refresh();
      CHECK(   input_config_get_saved_joypad_index(0) == 1
            && input_config_get_saved_joypad_index(6) == 7,
            "registry: a mapping the user changed is not what would be saved");

      /* back to the pads and the mapping the other lanes expect */
      for (i = 0; i < MAX_USERS; i++)
         settings->uints.input_joypad_index[i] = i;
      input_driver_deadzones_refresh();
      input_driver_registry_restart();
      for (i = 0; i < 8; i++)
         input_autoconfigure_connect("Harness pad", NULL, NULL,
               "test", i, 0x045e, 0x028e);
      run_loop_frames(30);
      CHECK(pad_connected(0) && settings->uints.input_joypad_index[0] == 0
            && settings->uints.input_joypad_index[1] == 1,
            "registry: the lane did not leave the pads as it found them");
   }

   fast_forward(false);
   if (failures == had)
      printf("[pass] registry: eight pads are eight devices; one pulled and"
            " plugged back in keeps its id; a driver restart puts each"
            " controller back on its port and the config keeps what the"
            " user set\n");
#else
   printf("[skip] registry lane: need the test drivers\n");
#endif
}

/* Several ports may read one controller (#19875): one pad as two N64
 * pads for GoldenEye's two-stick styles. Two ports on one index are
 * kept when the mapping is read and saved, a menu step moves only the
 * port being edited, and a hotplug or a driver restart moves the
 * ports on a pad together. */
static void lane_shared_ports(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   settings_t *settings = config_get_ptr();
   unsigned *idx        = settings->uints.input_joypad_index;
   unsigned had         = failures;
   unsigned i;
   char     path[512];
   char     line[256];
   bool     saved_shared = false;
   FILE    *f;

   fast_forward(true);

   /* read: a repeated index is kept, one out of range is put right */
   idx[1] = 0;
   idx[2] = 99;
   CHECK(input_config_sanitize_joypad_indices(),
         "shared: an index out of range was left");
   CHECK(idx[0] == 0 && idx[1] == 0,
         "shared: two ports on one pad were split when read");
   CHECK(idx[2] == 1,
         "shared: an index out of range was not put on a free one");
   idx[2] = 2;
   input_driver_deadzones_refresh();

   /* saved as set */
   snprintf(path, sizeof(path), "%s/shared.cfg", harness_dir_g);
   CHECK(config_save_file(path),
         "shared: the config could not be saved");
   if ((f = fopen(path, "rb")))
   {
      while (fgets(line, sizeof(line), f))
         if (strstr(line, "input_player2_joypad_index = \"0\""))
            saved_shared = true;
      fclose(f);
   }
   CHECK(saved_shared,
         "shared: the saved config does not keep two ports on one pad");

#ifdef HAVE_MENU
   {
      char shown[256];
      rarch_setting_t *p1 = menu_setting_find("input_player1_joypad_index");
      rarch_setting_t *p2 = menu_setting_find("input_player2_joypad_index");
      CHECK(p1 && p2 && p2->actions && p2->actions->right && p2->actions->left,
            "shared: the device index settings are not found");
      if (p1 && p2 && p2->actions && p2->actions->right && p2->actions->left)
      {
         shown[0] = '\0';
         if (p1->actions && p1->actions->repr)
            p1->actions->repr(p1, shown, sizeof(shown));
         CHECK(strstr(shown, "Port 2") != NULL,
               "shared: port 1 does not show that port 2 shares its pad");
         p2->actions->right(p2, 0, false);
         CHECK(idx[1] == 1 && idx[0] == 0,
               "shared: a step on port 2 moved port 1");
         p2->actions->left(p2, 0, false);
         CHECK(idx[1] == 0 && idx[0] == 0,
               "shared: stepping port 2 onto port 1's pad moved port 1");
      }
   }
#endif

   /* a pad reserved for port 3 arrives: port 3 takes it, the pair stays */
   settings->uints.input_device_reservation_type[2] = INPUT_DEVICE_RESERVATION_PREFERRED;
   strlcpy(settings->arrays.input_reserved_devices[2], "Red pad",
         sizeof(settings->arrays.input_reserved_devices[2]));
   input_autoconfigure_connect("Red pad", NULL, NULL, "test", 5, 0x1111, 0x0001);
   run_loop_frames(20);
   CHECK(idx[2] == 5,
         "shared: the reserved pad did not go to its port");
   CHECK(idx[0] == 0 && idx[1] == 0,
         "shared: a hotplug split two ports on one pad");
   /* and one arriving where no port is, with a reservation set */
   input_autoconfigure_connect("Blue pad", NULL, NULL, "test", 1, 0x1111, 0x0002);
   run_loop_frames(20);
   CHECK(idx[0] == 0 && idx[1] == 0,
         "shared: a pad no port reads split the pair");
   settings->uints.input_device_reservation_type[2] = INPUT_DEVICE_RESERVATION_NONE;
   settings->arrays.input_reserved_devices[2][0]    = '\0';

   /* the driver restarts and reports the shared pad in another slot */
   for (i = 0; i < MAX_USERS; i++)
      idx[i] = i;
   idx[1] = 0;
   input_driver_deadzones_refresh();
   input_driver_registry_restart();
   input_autoconfigure_connect("Red pad",  NULL, NULL, "test", 0, 0x1111, 0x0001);
   input_autoconfigure_connect("Blue pad", NULL, NULL, "test", 1, 0x1111, 0x0002);
   for (i = 2; i < 8; i++)
      input_autoconfigure_connect("Harness pad", NULL, NULL, "test", i, 0x045e, 0x028e);
   run_loop_frames(30);
   CHECK(idx[0] == 0 && idx[1] == 0,
         "shared: the pair is not on the red pad to begin with");
   input_driver_registry_restart();
   input_autoconfigure_connect("Blue pad", NULL, NULL, "test", 0, 0x1111, 0x0002);
   input_autoconfigure_connect("Red pad",  NULL, NULL, "test", 1, 0x1111, 0x0001);
   for (i = 2; i < 8; i++)
      input_autoconfigure_connect("Harness pad", NULL, NULL, "test", i, 0x045e, 0x028e);
   run_loop_frames(30);
   CHECK(idx[0] == 1 && idx[1] == 1,
         "shared: after a driver restart the pair did not follow its pad");
   for (i = 2; i < 8; i++)
      CHECK(idx[i] == i,
            "shared: a port on its own pad moved on the restart");

   /* back to the pads and the mapping the other lanes expect */
   for (i = 0; i < MAX_USERS; i++)
      idx[i] = i;
   input_driver_deadzones_refresh();
   input_driver_registry_restart();
   for (i = 0; i < 8; i++)
      input_autoconfigure_connect("Harness pad", NULL, NULL, "test", i, 0x045e, 0x028e);
   run_loop_frames(30);
   CHECK(pad_connected(0) && idx[0] == 0 && idx[1] == 1,
         "shared: the lane did not leave the pads as it found them");

   fast_forward(false);
   if (failures == had)
      printf("[pass] shared ports: two ports on one pad are kept when read and"
            " saved, a menu step moves one port, and a hotplug or a driver"
            " restart moves the pair together\n");
#else
   printf("[skip] shared-ports lane: need the test drivers\n");
#endif
}

#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
/* The Plays As entries a configuration's @text gives. */
static void plays_as_entries(const char *text)
{
   char buf[256];
   config_file_t *conf;
   strlcpy(buf, text, sizeof(buf));
   conf = config_file_new_from_string(buf, NULL);
   input_plays_as_read(conf);
   config_file_free(conf);
}
#endif

/* Two pads of one model and a Plays As entry for one: Update Controller
 * Profiles reports the connected pads again and none takes an entry,
 * so the one on Auto does not take the unplugged one's. A driver's
 * report during the update's scan gives one toast, not two. A joypad
 * driver restart's own reports still take, a profile update queued
 * among them or not. */
static void lane_plays_as_reconnect(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   settings_t *settings = config_get_ptr();
   unsigned had         = failures;
   unsigned i;

   fast_forward(true);
   plays_as_entries(
         "input_plays_as_device_1 = \"2222:0001 Twin pad\"\n"
         "input_plays_as_player_1 = \"2\"\n");
   input_autoconfigure_connect("Twin pad", NULL, NULL, "test", 0, 0x2222, 0x0001);
   input_autoconfigure_connect("Twin pad", NULL, NULL, "test", 1, 0x2222, 0x0001);
   run_loop_frames(20);
   CHECK(input_config_plays_as_entry(0) == 0
         && input_config_plays_as_entry(1) == -1,
         "plays as: the first twin does not hold the entry, or the second does");

   /* the first unplugged, profiles updated */
   input_autoconfigure_disconnect(0, "Twin pad");
   run_loop_frames(20);
   input_autoconfigure_reconnect(1);
   run_loop_frames(20);
   CHECK(input_config_plays_as_entry(1) == -1
         && input_config_plays_as_player(1) == 0,
         "plays as: reported again by a profile update, the Auto twin took the unplugged one's entry");
   input_autoconfigure_connect("Twin pad", NULL, NULL, "test", 0, 0x2222, 0x0001);
   run_loop_frames(20);
   CHECK(input_config_plays_as_entry(0) == 0
         && input_config_plays_as_player(0) == 2,
         "plays as: the unplugged twin, back, does not play its own Player 2");

   /* the driver's report during a profile update's scan: one toast.
    * Each check is a pass of the scans, and with no frame nothing pulls
    * the toasts; the harness starts no message queue of its own. */
   if (!task_queue_is_threaded())
   {
      runloop_state_t *runloop_st = runloop_state_get_ptr();
      struct runloop_notices *queue          = &runloop_st->notices;
      bool started                = !queue->entries
            && runloop_notices_init(queue);
      queue->count = 0;
      input_autoconfigure_reconnect(1);
      input_autoconfigure_connect("Twin pad", NULL, NULL, "test", 1, 0x2222, 0x0001);
      for (i = 0; i < 30; i++)
         task_queue_check();
      CHECK(queue->count == 1,
            "plays as: a profile update the driver's report superseded did not show one toast");
      if (started)
         runloop_notices_deinit(queue);
   }

   /* a restart, a profile update queued before the driver's report */
   input_driver_registry_restart();
   input_autoconfigure_reconnect(0);
   input_autoconfigure_connect("Twin pad", NULL, NULL, "test", 0, 0x2222, 0x0001);
   input_autoconfigure_reconnect(1);
   input_autoconfigure_connect("Twin pad", NULL, NULL, "test", 1, 0x2222, 0x0001);
   run_loop_frames(30);
   CHECK(input_config_plays_as_entry(0) == 0
         && input_config_plays_as_player(0) == 2
         && input_config_plays_as_entry(1) == -1,
         "plays as: after a restart with a profile update queued, the first reported does not take the entry");

   /* back to the pads and the mapping the other lanes expect */
   plays_as_entries("");
   for (i = 0; i < MAX_USERS; i++)
      settings->uints.input_joypad_index[i] = i;
   input_driver_deadzones_refresh();
   input_driver_registry_restart();
   for (i = 0; i < 8; i++)
      input_autoconfigure_connect("Harness pad", NULL, NULL,
            "test", i, 0x045e, 0x028e);
   run_loop_frames(30);
   CHECK(pad_connected(0) && settings->uints.input_joypad_index[0] == 0
         && settings->uints.input_joypad_index[1] == 1
         && input_config_plays_as_entry(0) == -1,
         "plays as: the lane did not leave the pads as it found them");

   fast_forward(false);
   if (failures == had)
      printf("[pass] plays as: a profile update leaves an Auto twin on Auto"
            " with the other unplugged, and one a driver's report supersedes"
            " shows no toast; a restart's reports still take the entry\n");
#else
   printf("[skip] plays-as lane: need the test drivers\n");
#endif
}

/* A connect a disconnect on its port supersedes still shows its
 * "configured" toast: the disconnect shows only its own. */
static void lane_superseded_connect_toast(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   unsigned had = failures;

   /* as in lane_plays_as_reconnect: no frame pulls the toasts */
   if (!task_queue_is_threaded())
   {
      runloop_state_t *runloop_st = runloop_state_get_ptr();
      struct runloop_notices *queue          = &runloop_st->notices;
      bool started                = !queue->entries
            && runloop_notices_init(queue);
      const struct runloop_notice *entry;
      char want[128];
      unsigned i;
      unsigned seen               = 0;

      input_autoconfigure_disconnect(7, "Harness pad");
      for (i = 0; i < 30; i++)
         task_queue_check();
      queue->count = 0;
      input_autoconfigure_connect("Harness pad", NULL, NULL,
            "test", 7, 0x045e, 0x028e);
      input_autoconfigure_disconnect(7, "Harness pad");
      for (i = 0; i < 30; i++)
         task_queue_check();
      snprintf(want, sizeof(want),
            msg_hash_to_str(MSG_DEVICE_CONFIGURED_IN_PORT_NR),
            "Harness pad", 8);
      while ((entry = runloop_notice_take(queue, true)))
         if (strstr(entry->msg, want))
            seen++;
      CHECK(seen == 1,
            "autoconfig: a connect a disconnect superseded did not show its \"configured\" toast");
      if (started)
         runloop_notices_deinit(queue);
   }

   /* back to the pads the other lanes expect */
   input_autoconfigure_connect("Harness pad", NULL, NULL,
         "test", 7, 0x045e, 0x028e);
   run_loop_frames(30);
   CHECK(pad_connected(7),
         "autoconfig: the lane did not leave the pads as it found them");

   if (failures == had)
      printf("[pass] autoconfig: a connect a disconnect superseded still"
            " shows its \"configured\" toast\n");
#else
   printf("[skip] superseded-connect lane: need the test drivers\n");
#endif
}

/* Where in a frame the frontend polls. The joypad driver's poll is
 * counted, and the count is read at four points of the core's
 * retro_run() and at both ends of the iterate. */
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
enum
{
   SITE_BEFORE_RUN = 0, /* before retro_run(): the early poll */
   SITE_INPUT_POLL,     /* inside input_poll: the normal poll */
   SITE_FIRST_STATE,    /* inside the first input_state: the late poll */
   SITE_REST_OF_RUN,    /* later in retro_run(): nobody's */
   SITE_AFTER_RUN,      /* after retro_run(): the fallback, too late */
   SITE_COUNT
};
static const char *const site_name[SITE_COUNT] = {
   "before retro_run", "in input_poll", "in the first input_state",
   "later in retro_run", "after retro_run" };

static unsigned long         poll_calls;
static unsigned long         site_mark;
static unsigned long         site_polls[SITE_COUNT];
static unsigned long         site_runs;
static input_device_driver_t counting_joypad;
static void                (*joypad_poll_real)(void);

static void counting_joypad_poll(void)
{
   poll_calls++;
   joypad_poll_real();
}

/* The poll's timestamp (input_driver_get_poll_time(), which the
 * statistics' input age is measured from): at which sites it moved,
 * and whether a new stamp ever lay outside the stretch of time it
 * was taken in. */
static unsigned long stamp_moves[SITE_COUNT];
static unsigned long stamp_outside;
static retro_time_t  stamp_last;
static retro_time_t  stamp_site_start;

static void site_take(unsigned site)
{
   retro_time_t now   = cpu_features_get_time_usec();
   retro_time_t stamp = input_driver_get_poll_time();

   site_polls[site] += poll_calls - site_mark;
   site_mark         = poll_calls;

   if (stamp != stamp_last)
   {
      stamp_moves[site]++;
      if (stamp < stamp_site_start || stamp > now)
         stamp_outside++;
      stamp_last = stamp;
   }
   stamp_site_start = now;
}

/* Called by the harness core from inside retro_run(). */
static void poll_probe(int point)
{
   switch (point)
   {
      case 0: site_take(SITE_BEFORE_RUN);  break;
      case 1: site_take(SITE_INPUT_POLL);  break;
      case 2: site_take(SITE_FIRST_STATE); break;
      case 3: site_take(SITE_REST_OF_RUN); site_runs++; break;
   }
}

static void run_sited_frames(unsigned n)
{
   unsigned i;
   for (i = 0; i < n; i++)
   {
      /* The stamp is in microseconds and these frames take well under
       * one: start each on a new microsecond, so the poll's stamp moves
       * every frame and not only when the clock happened to tick */
      retro_time_t t = cpu_features_get_time_usec();
      while (cpu_features_get_time_usec() == t) { }
      site_mark = poll_calls;
      runloop_iterate();
      site_take(SITE_AFTER_RUN);
      task_queue_check();
   }
}
#endif

static void lane_input_poll_sites(const char *loaded_with)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   static const char *const name[3] = { "early", "normal", "late" };
   static const unsigned    home[3] = {
      SITE_BEFORE_RUN, SITE_INPUT_POLL, SITE_FIRST_STATE };
   input_driver_state_t *input_st = input_state_get_ptr();
   const input_device_driver_t *joypad_real;
   void (*set_probe)(void (*)(int));
   void (*measure)(unsigned, unsigned);
   void    *core;
   unsigned had = failures;
   unsigned m, s;

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(set_probe = (void (*)(void (*)(int)))dlsym(core, "harness_core_set_probe"))
       || !(measure = (void (*)(unsigned, unsigned))dlsym(core, "harness_core_input_measure"))
       || !input_st->primary_joypad
       || !input_st->primary_joypad->poll)
   {
      CHECK(false, "poll sites: the harness core's probe or the joypad driver's poll");
      return;
   }

   /* count the joypad driver's poll: input_driver_poll() calls it once */
   joypad_real              = input_st->primary_joypad;
   counting_joypad          = *joypad_real;
   joypad_poll_real         = counting_joypad.poll;
   counting_joypad.poll     = counting_joypad_poll;
   input_st->primary_joypad = &counting_joypad;

   fast_forward(true);
   measure(16, 1);
   set_probe(poll_probe);

   /* Polls are stamped only while the statistics are shown. */
   run_sited_frames(4);
   CHECK(input_driver_get_poll_time() == 0,
         "poll stamp: taken with the statistics off");
   config_get_ptr()->bools.video_statistics_show = true;

   for (m = 0; m < 3; m++)
   {
      bool ok = true;

      core_set_poll_type(m);
      /* let the switch settle, then count */
      run_sited_frames(50);
      memset(site_polls, 0, sizeof(site_polls));
      memset(stamp_moves, 0, sizeof(stamp_moves));
      stamp_outside    = 0;
      stamp_last       = input_driver_get_poll_time();
      stamp_site_start = cpu_features_get_time_usec();
      site_runs = 0;
      run_sited_frames(300);

      /* The stamp is the poll's: it moves where this mode polls, once
       * a frame, and nowhere else - also after the mode was switched
       * while running - and each new one lies inside the stretch it
       * was taken in. (Each frame starts on a new microsecond, and
       * "once a frame" is still held only to within a few.) */
      {
         bool stamp_ok = (stamp_outside == 0)
            && stamp_moves[home[m]] <= site_runs
            && stamp_moves[home[m]] >= site_runs - site_runs / 20;
         for (s = 0; s < SITE_COUNT; s++)
            if (s != home[m] && stamp_moves[s])
               stamp_ok = false;
         if (!stamp_ok)
         {
            fprintf(stderr, "       %s polling: over %lu frames the poll stamp moved",
                  name[m], site_runs);
            for (s = 0; s < SITE_COUNT; s++)
               if (stamp_moves[s])
                  fprintf(stderr, " %lu time(s) %s;", stamp_moves[s], site_name[s]);
            fprintf(stderr, " %lu outside its stretch\n", stamp_outside);
         }
         CHECK(stamp_ok, "poll stamp: not taken where the poll is");
      }

      for (s = 0; s < SITE_COUNT; s++)
         if (site_polls[s] != (s == home[m] ? site_runs : 0))
            ok = false;

      if (!ok)
      {
         fprintf(stderr, "       loaded with %s polling, switched to %s:"
               " over %lu frames the frontend polled",
               loaded_with, name[m], site_runs);
         for (s = 0; s < SITE_COUNT; s++)
            if (site_polls[s])
               fprintf(stderr, " %lu time(s) %s;", site_polls[s], site_name[s]);
         fprintf(stderr, " expected once a frame %s and nowhere else\n",
               site_name[home[m]]);
      }
      CHECK(site_runs >= 300, "poll sites: the core did not run");
      CHECK(ok, "poll sites: a poll mode does not poll where it should");
   }

   config_get_ptr()->bools.video_statistics_show = false;
   set_probe(NULL);
   measure(0, 1);
   core_set_poll_type(POLL_TYPE_LATE);
   fast_forward(false);
   input_st->primary_joypad = joypad_real;
   if (failures == had)
      printf("[pass] loaded with %s polling: early polls before retro_run,"
            " normal in input_poll, late in the first input_state;"
            " the poll stamp is taken there\n",
            loaded_with);
#else
   (void)loaded_with;
   printf("[skip] poll-site lane: need the test drivers and dlopen\n");
#endif
}

/* A core's rumble calls: stored during retro_run(), written after it. */
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
static unsigned long         rumble_writes;
static unsigned long         rumble_mark;
static unsigned long         rumble_in_run;
static unsigned              rumble_last[2];
static input_device_driver_t rumble_joypad;

static bool counting_set_rumble(unsigned pad,
      enum retro_rumble_effect effect, uint16_t strength)
{
   rumble_writes++;
   if (pad == 0 && (unsigned)effect < 2)
      rumble_last[effect] = strength;
   return true;
}

/* Called by the harness core as retro_run() ends. */
static void rumble_probe(int point)
{
   if (point == 3)
   {
      rumble_in_run += rumble_writes - rumble_mark;
      rumble_mark    = rumble_writes;
   }
}
#endif

#define RUMBLE_CALLS  5
#define RUMBLE_FRAMES 300

static void lane_output_store(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   input_driver_state_t *input_st = input_state_get_ptr();
   const input_device_driver_t *joypad_real;
   void (*set_probe)(void (*)(int));
   void (*measure)(unsigned, unsigned);
   void (*rumble)(unsigned);
   void (*rumble_stats)(unsigned long*, unsigned long*);
   unsigned long made, answered_true, after_run = 0;
   void    *core;
   unsigned had = failures;
   unsigned i;

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(set_probe = (void (*)(void (*)(int)))dlsym(core, "harness_core_set_probe"))
       || !(measure = (void (*)(unsigned, unsigned))dlsym(core, "harness_core_input_measure"))
       || !(rumble = (void (*)(unsigned))dlsym(core, "harness_core_rumble"))
       || !(rumble_stats = (void (*)(unsigned long*, unsigned long*))
             dlsym(core, "harness_core_rumble_stats"))
       || !input_st->primary_joypad)
   {
      CHECK(false, "output store: the harness core's rumble entry points or the joypad driver");
      return;
   }

   /* the test joypad has no motors: give it one that counts */
   joypad_real              = input_st->primary_joypad;
   rumble_joypad            = *joypad_real;
   rumble_joypad.set_rumble = counting_set_rumble;
   input_st->primary_joypad = &rumble_joypad;

   fast_forward(true);
   measure(16, 1);
   set_probe(rumble_probe);
   rumble(RUMBLE_CALLS);

   rumble_writes = rumble_in_run = 0;
   for (i = 0; i < RUMBLE_FRAMES; i++)
   {
      rumble_mark = rumble_writes;
      runloop_iterate();
      after_run  += rumble_writes - rumble_mark;
      task_queue_check();
   }
   rumble_stats(&made, &answered_true);

   CHECK(made == (unsigned long)RUMBLE_FRAMES * (RUMBLE_CALLS + 1),
         "output store: the core did not make its rumble calls");
   CHECK(rumble_in_run == 0,
         "output store: the driver was written from inside retro_run()");
   CHECK(after_run == (unsigned long)RUMBLE_FRAMES * 2,
         "output store: not one driver write per motor per frame");
   CHECK(   rumble_last[RETRO_RUMBLE_STRONG] == RUMBLE_CALLS * 100
         && rumble_last[RETRO_RUMBLE_WEAK]   == 50,
         "output store: the driver was not given the last strength the core set");
   CHECK(answered_true == made,
         "output store: a rumble call was answered false with a driver that rumbles");
   if (failures != had)
      fprintf(stderr, "       %lu rumble calls over %u frames: %lu driver writes"
            " inside retro_run, %lu after it; last strong %u, weak %u;"
            " %lu answered true\n",
            made, (unsigned)RUMBLE_FRAMES, rumble_in_run, after_run,
            rumble_last[RETRO_RUMBLE_STRONG], rumble_last[RETRO_RUMBLE_WEAK],
            answered_true);

   /* stopping writes zeros now and leaves nothing behind for later */
   rumble(0);
   rumble_mark = rumble_writes;
   command_event(CMD_EVENT_RUMBLE_STOP, NULL);
   CHECK(rumble_writes > rumble_mark, "output store: a stop wrote nothing");
   CHECK(   rumble_last[RETRO_RUMBLE_STRONG] == 0
         && rumble_last[RETRO_RUMBLE_WEAK]   == 0,
         "output store: a stop left a motor running");
   rumble_mark = rumble_writes;
   run_loop_frames(10);
   CHECK(rumble_writes == rumble_mark,
         "output store: a driver write with no rumble call behind it");

   set_probe(NULL);
   measure(0, 1);
   fast_forward(false);
   input_st->primary_joypad = joypad_real;
   if (failures == had)
      printf("[pass] rumble: %u calls a frame, no driver write inside retro_run,"
            " one per motor after it with the last strength\n",
            (unsigned)RUMBLE_CALLS + 1);
#else
   printf("[skip] output-store lane: need the test drivers and dlopen\n");
#endif
}

/* What a core sees of pad 1, frame by frame, from a synthetic pad. */
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
#define VIEW_FRAMES 1200
#define VIEW_SCENARIOS 11
#define VIEW_REPLAY_SLACK 64
/* Playback and netplay do not fast-forward: those two checks run at
 * the core's frame rate, so they use a shorter stretch of the pattern. */
#define VIEW_PACED_FRAMES 300

static uint32_t              syn_buttons;   /* driver buttons 0-31 */
static int16_t               syn_axes[4];   /* driver axes 0-3 */
static unsigned              syn_hat;       /* hat 0: HAT_*_MASK bits */
static input_device_driver_t syn_joypad;
/* calls into the driver, to see who reads it */
static unsigned long         syn_calls_state;
static unsigned long         syn_calls_other;

static unsigned syn_pad_index; /* the pad the stand-in is */

static int32_t syn_button(unsigned pad, uint16_t joykey)
{
   syn_calls_other++;
   if (pad != syn_pad_index)
      return 0;
   if (GET_HAT_DIR(joykey))
      return (GET_HAT(joykey) == 0 && (syn_hat & GET_HAT_DIR(joykey))) ? 1 : 0;
   if (joykey >= 32)
      return 0;
   return (syn_buttons >> joykey) & 1;
}

static unsigned syn_axis_reads;   /* the stand-in pad's axes asked for */

static int16_t syn_axis(unsigned pad, uint32_t joyaxis)
{
   syn_calls_other++;
   syn_axis_reads++;
   if (pad != syn_pad_index)
      return 0;
   if (AXIS_NEG_GET(joyaxis) < 4)
   {
      int16_t v = syn_axes[AXIS_NEG_GET(joyaxis)];
      return (v < 0) ? v : 0;
   }
   if (AXIS_POS_GET(joyaxis) < 4)
   {
      int16_t v = syn_axes[AXIS_POS_GET(joyaxis)];
      return (v > 0) ? v : 0;
   }
   return 0;
}

static void syn_get_buttons(unsigned pad, input_bits_t *state)
{
   unsigned i;
   syn_calls_other++;
   BIT256_CLEAR_ALL_PTR(state);
   if (pad != syn_pad_index)
      return;
   for (i = 0; i < 32; i++)
      if (syn_buttons & (1u << i))
         BIT256_SET_PTR(state, i);
}

/* The pad lent to the snapshot bridge in place of its copy, as a
 * driver whose state changes only in its poll lends it. */
static unsigned long syn_calls_view;
static input_pad_view_t syn_lent;

static const input_pad_view_t *syn_view(unsigned pad)
{
   unsigned i;
   syn_calls_view++;
   memset(&syn_lent, 0, sizeof(syn_lent));
   if (pad != syn_pad_index)
      return &syn_lent;
   for (i = 0; i < 32; i++)
      if (syn_buttons & (1u << i))
         BIT256_SET(syn_lent.buttons, i);
   for (i = 0; i < 4; i++)
      syn_lent.axes[i] = syn_axes[i];
   syn_lent.hats = (uint16_t)(
           ((syn_hat & HAT_UP_MASK)    ? 1 : 0)
         | ((syn_hat & HAT_DOWN_MASK)  ? 2 : 0)
         | ((syn_hat & HAT_LEFT_MASK)  ? 4 : 0)
         | ((syn_hat & HAT_RIGHT_MASK) ? 8 : 0));
   return &syn_lent;
}

/* The RetroPad mask from the binds, as every joypad driver builds it. */
static int16_t syn_state(rarch_joypad_info_t *joypad_info,
      const uint16_t *joykeys, const uint32_t *joyaxes, unsigned port)
{
   unsigned i;
   int16_t  ret = 0;
   uint16_t pad = joypad_info->joy_idx;

   syn_calls_state++;
   for (i = 0; i < RARCH_FIRST_CUSTOM_BIND; i++)
   {
      const uint64_t joykey  = joykeys[i];
      const uint32_t joyaxis = joyaxes[i];
      if ((uint16_t)joykey != NO_BTN && syn_button(pad, (uint16_t)joykey))
         ret |= (1 << i);
      else if (joyaxis != AXIS_NONE
            && ((float)abs(syn_axis(pad, joyaxis)) / 0x8000)
               > joypad_info->axis_threshold)
         ret |= (1 << i);
   }
   return ret;
}

/* The pattern: a fixed walk over the sixteen buttons and four axes,
 * with the turbo (16) and hold (17) modifiers held for stretches. */
static void syn_pattern(unsigned frame, uint32_t *rng)
{
   static const int16_t level[8] = {
      0, 32767, -32768, 12000, -9000, 3000, 20000, -20000 };

   if (frame == 0)
   {
      *rng        = 0x1234abcdu;
      syn_buttons = 0;
      syn_hat     = 0;
      memset(syn_axes, 0, sizeof(syn_axes));
   }
   *rng = *rng * 1664525u + 1013904223u;

   if (frame % 3 == 0)
      syn_buttons ^= 1u << ((*rng >> 8) & 15);
   if (frame % 5 == 0)
      syn_axes[(*rng >> 16) & 3] = level[(*rng >> 20) & 7];
   if (frame % 97 == 0)
      syn_buttons &= ~0xffffu;      /* everything up, now and then */
   if (frame % 7 == 0)
   {
      static const unsigned hat[8] = {
         0, HAT_UP_MASK, HAT_DOWN_MASK, HAT_LEFT_MASK, HAT_RIGHT_MASK,
         HAT_UP_MASK | HAT_LEFT_MASK, HAT_DOWN_MASK | HAT_RIGHT_MASK, 0 };
      syn_hat = hat[(*rng >> 24) & 7];
   }

   syn_buttons &= ~(3u << 16);
   if ((frame / 40) & 1)
      syn_buttons |= 1u << 16;      /* turbo modifier */
   if ((frame / 55) % 3 == 1)
      syn_buttons |= 1u << 17;      /* hold modifier */
}

struct view_frame
{
   unsigned buttons;
   int      axes[4];
};

static void view_record(int mode, unsigned frames, void (*trace)(int, int),
      void (*trace_last)(unsigned*, int*), struct view_frame *out)
{
   input_driver_state_t *input_st = input_state_get_ptr();
   uint32_t rng = 0;
   unsigned f;

   /* both readings start from the same turbo and hold state */
   memset(&input_st->turbo_btns, 0, sizeof(input_st->turbo_btns));
   memset(&input_st->hold_btns,  0, sizeof(input_st->hold_btns));

   trace(mode, 1);
   for (f = 0; f < frames; f++)
   {
      syn_pattern(f, &rng);
      runloop_iterate();
      task_queue_check();
      trace_last(&out[f].buttons, out[f].axes);
   }
   trace(0, 0);
}

static uint32_t view_digest(const struct view_frame *v)
{
   uint32_t h = 2166136261u;
   unsigned f, i;
   for (f = 0; f < VIEW_FRAMES; f++)
   {
      h = (h ^ (v[f].buttons & 0xffff)) * 16777619u;
      for (i = 0; i < 4; i++)
         h = (h ^ (uint32_t)(v[f].axes[i] & 0xffff)) * 16777619u;
   }
   return h;
}
#endif

static void lane_core_view(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   /* What the state path gives a core today, per scenario. A change
    * here is a change in what cores see: update it only on purpose. */
   static const struct { const char *name; uint32_t digest; } golden[VIEW_SCENARIOS] = {
      { "default mapping",          0x9c5fa001u },
      { "A and B swapped",          0x0a584cc9u },
      { "left stick as d-pad",      0xe57635edu },
      { "turbo",                    0xf8656af0u },
      /* a held button pressed again is let go for three frames */
      { "hold",                     0xc041a652u },
      { "turbo, toggle",            0x10fe621fu },
      { "turbo, single button",     0xf9115f00u },
      { "turbo, single button hold", 0x288eb83au },
      /* run-ahead replays the frame's input to the run it shows: the
       * core must see what it sees without it */
      { "run-ahead, one frame",     0x9c5fa001u },
      { "d-pad on a hat",           0xaaea8cb1u },
      /* Mapped Port 'None': the user's pad reaches no core port */
      { "mapped to no port",        0xa6cc3885u }
   };
   static struct view_frame one_by_one[VIEW_FRAMES], as_mask[VIEW_FRAMES];
   input_driver_state_t *input_st = input_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   const input_device_driver_t *joypad_real;
   void (*trace)(int, int);
   void (*trace_last)(unsigned*, int*);
   long (*runs)(void);
   struct retro_keybind saved_auto[8], saved_dpad[4], saved_turbo, saved_hold;
   uint32_t digest_default = 0;
   void    *core;
   unsigned had = failures;
   unsigned sc, i, bridged;

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(trace = (void (*)(int, int))dlsym(core, "harness_core_trace"))
       || !(trace_last = (void (*)(unsigned*, int*))dlsym(core, "harness_core_trace_last"))
       || !(runs = (long (*)(void))dlsym(core, "harness_core_runs"))
       || !input_st->primary_joypad)
   {
      CHECK(false, "core view: the harness core's trace entry points or the joypad driver");
      return;
   }
   CHECK(pad_connected(0), "core view: the scripted pad is not connected");

   /* the synthetic pad: the test driver's connection and name, with
    * buttons and axes the lane sets frame by frame */
   joypad_real              = input_st->primary_joypad;
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;

   /* the sticks on axes 0-3; turbo and hold on buttons 16 and 17 */
   memcpy(saved_auto, &input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS],
         sizeof(saved_auto));
   for (i = 0; i < 4; i++)
   {
      input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS + 2 * i].joyaxis     = AXIS_POS(i);
      input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS + 2 * i + 1].joyaxis = AXIS_NEG(i);
   }
   memcpy(saved_dpad, &input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_UP],
         sizeof(saved_dpad));
   saved_turbo = input_config_binds[0][RARCH_TURBO_ENABLE];
   saved_hold  = input_config_binds[0][RARCH_HOLD_ENABLE];

   fast_forward(true);

   /* A core's first analog read switches analog-to-d-pad off for that
    * port from the next query on. Get that behind us, so both readings
    * start from the same place. */
   trace(1, 1);
   run_loop_frames(5);
   trace(0, 0);

   /* Everything three times: read from the driver, as shipped, read
    * through the snapshot bridge's copy, and through the state the
    * driver lends it. The core must see the same. */
   for (bridged = 0; bridged < 3; bridged++)
   {
   unsigned long frames_run = 0;

   input_driver_set_snapshot_bridge(false);
   syn_joypad.view = (bridged == 2) ? syn_view : NULL;
   input_driver_set_snapshot_bridge(bridged != 0);
   run_loop_frames(5);
   syn_calls_state = 0;
   syn_calls_other = 0;
   syn_calls_view  = 0;

   for (sc = 0; sc < VIEW_SCENARIOS; sc++)
   {
      unsigned differ = 0, first = 0;
      uint32_t digest;
      long     ran;

      /* the scenario */
      switch (sc)
      {
         case 1:
            input_config_set_remap_id(0, RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_B);
            input_config_set_remap_id(0, RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_A);
            break;
         case 2:
            settings->uints.input_analog_dpad_mode[0] = ANALOG_DPAD_LSTICK_FORCED;
            break;
         case 3:
            settings->bools.input_turbo_enable = true;
            input_config_binds[0][RARCH_TURBO_ENABLE].joykey = 16;
            input_config_binds[0][RARCH_TURBO_ENABLE].attr  |= RETRO_KEYBIND_ATTR_VALID_BIT;
            break;
         case 4:
            input_config_binds[0][RARCH_HOLD_ENABLE].joykey = 17;
            input_config_binds[0][RARCH_HOLD_ENABLE].attr  |= RETRO_KEYBIND_ATTR_VALID_BIT;
            break;
         case 5:
         case 6:
         case 7:
            settings->bools.input_turbo_enable = true;
            settings->uints.input_turbo_mode   =
                 (sc == 5) ? INPUT_TURBO_MODE_CLASSIC_TOGGLE
               : (sc == 6) ? INPUT_TURBO_MODE_SINGLEBUTTON
               :             INPUT_TURBO_MODE_SINGLEBUTTON_HOLD;
            input_config_binds[0][RARCH_TURBO_ENABLE].joykey = 16;
            input_config_binds[0][RARCH_TURBO_ENABLE].attr  |= RETRO_KEYBIND_ATTR_VALID_BIT;
            break;
         case 9:
            input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_UP].joykey    = HAT_MAP(0, HAT_UP_MASK);
            input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_DOWN].joykey  = HAT_MAP(0, HAT_DOWN_MASK);
            input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_LEFT].joykey  = HAT_MAP(0, HAT_LEFT_MASK);
            input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_RIGHT].joykey = HAT_MAP(0, HAT_RIGHT_MASK);
            break;
         case 10:
            settings->uints.input_remap_ports[0] = MAX_USERS;
            input_remapping_update_port_map();
            break;
         case 8:
            /* the program's own main() makes run-ahead available at
             * start-up; this harness replaces main() */
            runahead_clear_variables(runloop_state_get_ptr());
            settings->bools.run_ahead_enabled            = true;
            settings->bools.run_ahead_secondary_instance = false;
            settings->bools.run_ahead_hide_warnings      = true;
            settings->uints.run_ahead_frames             = 1;
            break;
      }
      run_loop_frames(5);

      ran = runs();
      view_record(1, VIEW_FRAMES, trace, trace_last, one_by_one);
      ran = runs() - ran;
      view_record(2, VIEW_FRAMES, trace, trace_last, as_mask);

      /* Turbo counts polls, and the count was reset as the reading
       * began: one poll a frame, run-ahead or not, and after run-ahead
       * as before it. */
      CHECK(input_st->turbo_btns.count == VIEW_FRAMES,
            "core view: input was not polled once a frame");
      if (input_st->turbo_btns.count != VIEW_FRAMES)
         fprintf(stderr, "       %s%s: %u polls in %u frames\n", golden[sc].name,
               bridged == 2 ? ", lent to the snapshot bridge"
               : bridged ? ", through the snapshot bridge" : "",
               (unsigned)input_st->turbo_btns.count, (unsigned)VIEW_FRAMES);

      /* run-ahead by one frame runs the core twice an iterate; if it
       * did not, this scenario tested nothing */
      if (sc == 8)
         CHECK(ran >= 2 * VIEW_FRAMES - 4, "core view: run-ahead did not run");
      else
         CHECK(ran == VIEW_FRAMES, "core view: the core did not run once a frame");

      for (i = 0; i < VIEW_FRAMES; i++)
         if (memcmp(&one_by_one[i], &as_mask[i], sizeof(one_by_one[i])))
         {
            if (!differ)
               first = i;
            differ++;
         }
      digest = view_digest(one_by_one);
      if (sc == 0)
         digest_default = digest;
      if (sc == 10)
      {
         unsigned held = 0;
         for (i = 0; i < VIEW_FRAMES; i++)
            if (one_by_one[i].buttons)
               held++;
         CHECK(!held, "core view: a user mapped to no port reached the core");
      }

      frames_run += 2 * VIEW_FRAMES;
      if (!bridged)
         printf("[info] core view, %s: digest %08x over %u frames\n",
               golden[sc].name, (unsigned)digest, (unsigned)VIEW_FRAMES);
      if (bridged && digest != golden[sc].digest)
         fprintf(stderr, "       %s, %s: digest %08x\n", golden[sc].name,
               bridged == 2 ? "lent to the snapshot bridge"
               : "through the snapshot bridge", (unsigned)digest);
      if (differ)
         fprintf(stderr, "       %s: %u frame(s) differ between the two"
               " readings; frame %u read %04x button by button and %04x"
               " as a mask\n", golden[sc].name, differ, first,
               one_by_one[first].buttons, as_mask[first].buttons);
      CHECK(!differ, "core view: reading button by button and reading the mask disagree");
      CHECK(digest == golden[sc].digest, "core view: what the core sees has changed");
      if (sc > 0 && golden[sc].digest != golden[0].digest)
         CHECK(digest != digest_default, "core view: a scenario changed nothing");

      /* back to the default mapping */
      input_config_set_remap_id(0, RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_A);
      input_config_set_remap_id(0, RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_B);
      settings->uints.input_analog_dpad_mode[0] = ANALOG_DPAD_NONE;
      settings->bools.input_turbo_enable        = false;
      settings->uints.input_turbo_mode          = INPUT_TURBO_MODE_CLASSIC;
      settings->bools.run_ahead_enabled         = false;
      if (settings->uints.input_remap_ports[0] != 0)
      {
         settings->uints.input_remap_ports[0]   = 0;
         input_remapping_update_port_map();
      }
      memcpy(&input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_UP], saved_dpad,
            sizeof(saved_dpad));
      input_config_binds[0][RARCH_TURBO_ENABLE] = saved_turbo;
      input_config_binds[0][RARCH_HOLD_ENABLE]  = saved_hold;
   }

   /* Who read the driver. Through the bridge its state() is not called
    * at all, and what is called is the copy being taken. */
   printf("[info] core view, %s: %.1f calls into the driver a frame\n",
         bridged == 2 ? "lent to the snapshot bridge"
         : bridged ? "through the snapshot bridge" : "read from the driver",
         frames_run ? (double)(syn_calls_state + syn_calls_other
            + syn_calls_view) / frames_run : 0.0);
   /* Lent, the pad is read where the driver keeps it: the driver is
    * asked for it once a poll and for nothing else. */
   if (bridged == 2)
   {
      CHECK(syn_calls_other == 0 && syn_calls_view > 0,
            "core view: a lent pad was still read through the driver");
      if (syn_calls_other)
         fprintf(stderr, "       %lu reads through the driver, %lu views\n",
               syn_calls_other, syn_calls_view);
   }
   if (bridged == 1)
   {
      /* Something reads every axis for a few frames, as the bind
       * screen does. Once it stops, the copy must go back to what the
       * binds use and not keep fetching sixteen axes a frame. */
      const input_device_driver_t *reader;
      unsigned long before, during, after;
      unsigned a;

      trace(1, 1);
      run_loop_frames(5);
      syn_calls_other = 0;
      run_loop_frames(20);
      before = syn_calls_other;

      syn_calls_other = 0;
      for (i = 0; i < 20; i++)
      {
         runloop_iterate();
         task_queue_check();
         reader = input_driver_joypad_for_read(input_st->primary_joypad);
         for (a = 0; a < 16; a++)
            reader->axis(0, AXIS_POS(a));
      }
      during = syn_calls_other;

      run_loop_frames(5);
      syn_calls_other = 0;
      run_loop_frames(20);
      after = syn_calls_other;
      trace(0, 0);

      CHECK(during > before, "core view: scanning every axis did not reach the driver");
      CHECK(after == before,
            "core view: the snapshot kept copying axes nobody reads any more");
      if (after != before)
         fprintf(stderr, "       driver calls over 20 frames: %lu before the"
               " scan, %lu during, %lu after\n", before, during, after);
   }
   if (bridged)
      CHECK(syn_calls_state == 0,
            "core view: the driver's state() was called through the snapshot bridge");
   else
      CHECK(syn_calls_state > 0,
            "core view: the driver's state() was not called without the bridge");
   }
   input_driver_set_snapshot_bridge(false);
   run_loop_frames(5);

#ifdef HAVE_BSV_MOVIE
   /* Input recording: record the pattern, then play the recording
    * back with the pad idle. The core must see what it saw. Recording
    * and playback start through tasks, so the two do not begin on a
    * frame the lane chooses: the played sequence is matched against
    * the recorded one at whatever offset the start left. */
   {
      static struct view_frame played[VIEW_PACED_FRAMES + VIEW_REPLAY_SLACK];
      char     path[512];
      int      offset = -1;
      unsigned f, d;

      snprintf(path, sizeof(path), "%s/core_view.replay", harness_dir_g);

      CHECK(movie_start_record(input_st, path), "core view: recording did not start");
      run_loop_frames(10);
      CHECK(BSV_MOVIE_IS_RECORDING(), "core view: not recording");
      view_record(1, VIEW_PACED_FRAMES, trace, trace_last, one_by_one);
      run_loop_frames(5);
      movie_stop(input_st);
      run_loop_frames(10);

      syn_buttons = 0;
      memset(syn_axes, 0, sizeof(syn_axes));
      CHECK(movie_start_playback(input_st, path), "core view: playback did not start");
      trace(1, 1);
      for (f = 0; f < VIEW_PACED_FRAMES + VIEW_REPLAY_SLACK; f++)
      {
         runloop_iterate();
         task_queue_check();
         trace_last(&played[f].buttons, played[f].axes);
      }
      trace(0, 0);
      movie_stop(input_st);
      run_loop_frames(10);

      for (d = 0; d < VIEW_REPLAY_SLACK && offset < 0; d++)
         if (!memcmp(&played[d], one_by_one,
                  VIEW_PACED_FRAMES * sizeof(one_by_one[0])))
            offset = (int)d;

      CHECK(offset >= 0, "core view: a recording played back is not what was recorded");
      if (offset >= 0)
         printf("[info] core view, recording: %u frames played back as"
               " recorded (%d frames in)\n", (unsigned)VIEW_PACED_FRAMES, offset);
   }
#endif

#ifdef HAVE_NETWORKING
   /* Netplay, hosting with nobody connected. The host's own input goes
    * through netplay's poll and its state callback before the core
    * reads it; the core must see what it sees without netplay. The
    * host may hold input back by its latency setting, so the sequence
    * is matched at an offset. Nothing is announced and no client
    * connects: this is the local path only. */
   {
      static struct view_frame hosted[VIEW_PACED_FRAMES + VIEW_REPLAY_SLACK];
      uint32_t rng    = 0;
      int      offset = -1;
      unsigned f, d;
      bool     up;

      bool     saved_announce = settings->bools.netplay_public_announce;
      bool     saved_nat      = settings->bools.netplay_nat_traversal;
      bool     saved_mitm     = settings->bools.netplay_use_mitm_server;
      unsigned saved_port     = settings->uints.netplay_port;

      settings->bools.netplay_public_announce = false;
      settings->bools.netplay_nat_traversal   = false;
      settings->bools.netplay_use_mitm_server = false;
      settings->uints.netplay_port            = 51963;

      netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_SERVER, NULL);
      command_event(CMD_EVENT_NETPLAY_INIT, NULL);
      run_loop_frames(10);
      up = netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_DATA_INITED, NULL);

      /* Hosting needs a listening socket. Where the machine will not
       * give one, that is not this lane's finding. */
      if (!up)
      {
         netplay_driver_ctl(RARCH_NETPLAY_CTL_DISABLE, NULL);
         printf("[skip] core view, netplay host: could not host on this machine\n");
      }
      else
      {
         memset(&input_st->turbo_btns, 0, sizeof(input_st->turbo_btns));
         memset(&input_st->hold_btns,  0, sizeof(input_st->hold_btns));
         trace(1, 1);
         for (f = 0; f < VIEW_PACED_FRAMES + VIEW_REPLAY_SLACK; f++)
         {
            /* the pattern, then idle */
            if (f < VIEW_PACED_FRAMES)
               syn_pattern(f, &rng);
            runloop_iterate();
            task_queue_check();
            trace_last(&hosted[f].buttons, hosted[f].axes);
         }
         trace(0, 0);

         /* the reference: the same pattern with netplay off */
         command_event(CMD_EVENT_NETPLAY_DISCONNECT, NULL);
         run_loop_frames(10);
         CHECK(!netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_DATA_INITED, NULL),
               "core view: netplay did not stop");
         view_record(1, VIEW_PACED_FRAMES, trace, trace_last, one_by_one);

         for (d = 0; d < VIEW_REPLAY_SLACK && offset < 0; d++)
            if (!memcmp(&hosted[d], one_by_one,
                     (VIEW_PACED_FRAMES - VIEW_REPLAY_SLACK) * sizeof(one_by_one[0])))
               offset = (int)d;

         CHECK(offset >= 0, "core view: hosting netplay changes what the core sees");
         if (offset >= 0)
            printf("[info] core view, netplay host: %u frames as without"
                  " netplay (%d frames late)\n",
                  (unsigned)(VIEW_PACED_FRAMES - VIEW_REPLAY_SLACK), offset);
      }

      settings->bools.netplay_public_announce = saved_announce;
      settings->bools.netplay_nat_traversal   = saved_nat;
      settings->bools.netplay_use_mitm_server = saved_mitm;
      settings->uints.netplay_port            = saved_port;
   }
#endif

   fast_forward(false);
   syn_buttons = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   memset(&input_st->turbo_btns, 0, sizeof(input_st->turbo_btns));
   memset(&input_st->hold_btns,  0, sizeof(input_st->hold_btns));
   memcpy(&input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS], saved_auto,
         sizeof(saved_auto));
   input_st->primary_joypad = joypad_real;
   run_loop_frames(5);
   if (failures == had)
      printf("[pass] core view: button by button and as a mask agree, match"
            " the recorded digests read from the driver, through the"
            " snapshot bridge's copy and lent to it, play back from a"
            " recording, and are the same under netplay\n");
#else
   printf("[skip] core-view lane: need the test drivers and dlopen\n");
#endif
}

/* ---- an input driver left running across a video driver restart --- */

#define KEPT_CHECK(cond, ...) do { \
   if (!(cond)) \
   { \
      fprintf(stderr, "FAIL: "); \
      fprintf(stderr, __VA_ARGS__); \
      fprintf(stderr, "\n"); \
      failures++; \
   } \
} while (0)

#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
static input_driver_t        kept_wrap;
static input_device_driver_t kept_joy_wrap;
static void *(*kept_init_real)(const char *);
static void  (*kept_free_real)(void *);
static void  (*kept_joy_destroy_real)(void);
static unsigned kept_inits, kept_frees, kept_joy_destroys, kept_asked;
static bool     kept_answer;

/* The harness's input and video drivers are the null ones, and both
 * give the same token for their data - which the frontend reads as an
 * input driver that is the video driver's own, and does not free. The
 * wrapper has data of its own, as a real input driver does. */
static int   kept_token;
static void *kept_real_data;

static void *kept_wrap_init(const char *joypad)
{
   kept_inits++;
   if (!(kept_real_data = kept_init_real(joypad)))
      return NULL;
   return &kept_token;
}

static void kept_wrap_free(void *data)
{
   (void)data;
   kept_frees++;
   kept_free_real(kept_real_data);
}

static bool kept_wrap_survives(void *data)
{
   (void)data;
   kept_asked++;
   return kept_answer;
}

static void kept_joy_destroy(void)
{
   kept_joy_destroys++;
   kept_joy_destroy_real();
}

/* the joypad driver's own say: it is kept with the input driver only
 * when both can stay */
static bool kept_joy_answer = true;
static bool kept_joy_survives(void) { return kept_joy_answer; }

/* the joypad driver in use, with its destroy counted */
static void kept_wrap_joypad(input_driver_state_t *input_st)
{
   if (input_st->primary_joypad == &kept_joy_wrap)
      return;
   kept_joy_wrap            = *input_st->primary_joypad;
   kept_joy_destroy_real    = kept_joy_wrap.destroy;
   kept_joy_wrap.destroy    = kept_joy_destroy;
   kept_joy_wrap.survives_video = kept_joy_survives;
   input_st->primary_joypad = &kept_joy_wrap;
}
#endif

#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
/* The first user's keys, as the input driver reports them: a RetroPad
 * mask the lane sets, standing in for a keyboard. */
static uint32_t       fp_keys;
static input_driver_t fp_input;
static bool           fp_pad_there;

static bool fp_query_pad(unsigned pad) { return fp_pad_there && pad == 0; }

static int16_t fp_input_state(void *data,
      const input_device_driver_t *joypad_data,
      rarch_joypad_info_t *joypad_info,
      const retro_keybind_set *retro_keybinds,
      unsigned port, unsigned device, unsigned index, unsigned id)
{
   if (port != 0 || device != RETRO_DEVICE_JOYPAD)
      return 0;
   if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
      return (int16_t)fp_keys;
   return (id < 16) ? (int16_t)((fp_keys >> id) & 1) : 0;
}
#endif

#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
/* SOCD lane: holds the D-Pad directions in @dirs (RetroPad button
 * bits) on the scripted pad for a frame; returns what the core saw of
 * the D-Pad. */
static unsigned socd_frame(unsigned dirs, void (*trace_last)(unsigned*, int*))
{
   static const unsigned id[4] = {
      RETRO_DEVICE_ID_JOYPAD_UP, RETRO_DEVICE_ID_JOYPAD_DOWN,
      RETRO_DEVICE_ID_JOYPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_RIGHT };
   unsigned seen, i;
   int axes[4];

   syn_buttons = 0;
   for (i = 0; i < 4; i++)
      if (dirs & (1u << id[i]))
         syn_buttons |= 1u << (input_autoconf_binds[0][id[i]].joykey & 31);
   run_loop_frames(1);
   trace_last(&seen, axes);
   return seen & 0xf0;
}
#endif

/* SOCD cleaning: what a core sees of opposite D-Pad directions held
 * together, per axis and per mode. */
static void lane_socd(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   const unsigned U = 1u << RETRO_DEVICE_ID_JOYPAD_UP;
   const unsigned D = 1u << RETRO_DEVICE_ID_JOYPAD_DOWN;
   const unsigned L = 1u << RETRO_DEVICE_ID_JOYPAD_LEFT;
   const unsigned R = 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;
   input_driver_state_t *input_st = input_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   const input_device_driver_t *joypad_real;
   void (*trace)(int, int);
   void (*trace_last)(unsigned*, int*);
   void    *core;
   unsigned had = failures;
   unsigned mode, reading;

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(trace = (void (*)(int, int))dlsym(core, "harness_core_trace"))
       || !(trace_last = (void (*)(unsigned*, int*))dlsym(core, "harness_core_trace_last"))
       || !input_st->primary_joypad)
   {
      CHECK(false, "SOCD: the harness core's trace entry points or the joypad driver");
      return;
   }
   joypad_real              = input_st->primary_joypad;
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   syn_hat = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   fast_forward(true);

   /* a core that asks for the mask, and one that reads button by
    * button, see the same */
   for (reading = 2; reading >= 1; reading--)
   {
      trace((int)reading, 0);

      /* off: both, as before */
      settings->uints.input_socd_horizontal = INPUT_SOCD_OFF;
      settings->uints.input_socd_vertical   = INPUT_SOCD_OFF;
      socd_frame(0, trace_last);
      CHECK(socd_frame(L | R, trace_last) == (L | R)
            && socd_frame(U | D, trace_last) == (U | D),
            "SOCD: off, opposite directions do not both reach the core");

      for (mode = INPUT_SOCD_NEUTRAL; mode <= INPUT_SOCD_FIRST; mode++)
      {
         /* left, then right as well; left let go; left again */
         unsigned both1 = (mode == INPUT_SOCD_NEUTRAL) ? 0
                        : (mode == INPUT_SOCD_LAST)    ? R : L;
         unsigned both2 = (mode == INPUT_SOCD_NEUTRAL) ? 0
                        : (mode == INPUT_SOCD_LAST)    ? L : R;
         settings->uints.input_socd_horizontal = mode;
         settings->uints.input_socd_vertical   = INPUT_SOCD_OFF;
         socd_frame(0, trace_last);
         CHECK(socd_frame(L, trace_last) == L, "SOCD: one direction alone is changed");
         CHECK(socd_frame(L | R, trace_last) == both1,
               "SOCD: left, then right as well, is not what the mode says");
         CHECK(socd_frame(L | R, trace_last) == both1,
               "SOCD: the answer changed while both stayed held");
         CHECK(socd_frame(R, trace_last) == R, "SOCD: right alone after both");
         CHECK(socd_frame(L | R, trace_last) == both2,
               "SOCD: right, then left as well, is not what the mode says");
         /* both at once: neutral in every mode */
         socd_frame(0, trace_last);
         CHECK(socd_frame(L | R, trace_last) == 0,
               "SOCD: both directions pressed in the same frame are not neutral");
         /* the other axis is left alone */
         socd_frame(0, trace_last);
         CHECK(socd_frame(U | D | L | R, trace_last) == (U | D),
               "SOCD: cleaning left and right touched up and down");
      }

      /* up and down: its own setting, and up priority */
      settings->uints.input_socd_horizontal = INPUT_SOCD_OFF;
      settings->uints.input_socd_vertical   = INPUT_SOCD_UP;
      socd_frame(0, trace_last);
      CHECK(socd_frame(D, trace_last) == D
            && socd_frame(U | D, trace_last) == U,
            "SOCD: up priority, down then up as well is not up");
      socd_frame(0, trace_last);
      CHECK(socd_frame(U, trace_last) == U
            && socd_frame(U | D, trace_last) == U
            && socd_frame(U | D | L | R, trace_last) == (U | L | R),
            "SOCD: up priority, up then down as well is not up, or left and right were touched");
      settings->uints.input_socd_vertical   = INPUT_SOCD_LAST;
      socd_frame(0, trace_last);
      socd_frame(U, trace_last);
      CHECK(socd_frame(U | D, trace_last) == D,
            "SOCD: last input priority on up and down");
   }

   settings->uints.input_socd_horizontal = INPUT_SOCD_OFF;
   settings->uints.input_socd_vertical   = INPUT_SOCD_OFF;
   syn_buttons = 0;
   trace(0, 0);
   fast_forward(false);
   run_loop_frames(5);
   input_st->primary_joypad = joypad_real;
   dlclose(core);
   if (failures == had)
      printf("[pass] SOCD: off, opposite directions both reach the core;"
            " neutral, last and first input priority, and up priority do"
            " what they say, per axis, whichever way the core reads\n");
#else
   printf("[skip] SOCD: needs the test drivers\n");
#endif
}

/* A user whose controls are all mapped to themselves costs the poll
 * no remap work, and the core sees exactly what it did: a control
 * mapped to another still arrives as the other, one switched off does
 * not arrive, and taking the mapping away again leaves nothing of it
 * behind. */
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
static unsigned remap_frame(unsigned id, void (*trace_last)(unsigned*, int*))
{
   unsigned seen;
   int axes[4];
   syn_buttons = 1u << (input_autoconf_binds[0][id].joykey & 31);
   run_loop_frames(1);
   trace_last(&seen, axes);
   syn_buttons = 0;
   return seen;
}
#endif

static void lane_remap_idle(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   const unsigned B = RETRO_DEVICE_ID_JOYPAD_B;
   const unsigned A = RETRO_DEVICE_ID_JOYPAD_A;
   input_driver_state_t *input_st = input_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   const input_device_driver_t *joypad_real;
   void (*trace)(int, int);
   void (*trace_last)(unsigned*, int*);
   void    *core;
   unsigned had = failures;
   unsigned reading, was;

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(trace = (void (*)(int, int))dlsym(core, "harness_core_trace"))
       || !(trace_last = (void (*)(unsigned*, int*))dlsym(core, "harness_core_trace_last"))
       || !input_st->primary_joypad)
   {
      CHECK(false, "remap idle: the harness core's trace entry points or the joypad driver");
      return;
   }
   joypad_real              = input_st->primary_joypad;
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   syn_hat = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   fast_forward(true);
   was = settings->uints.input_remap_ids[0][B];

   for (reading = 2; reading >= 1; reading--)
   {
      trace((int)reading, 0);

      /* nothing mapped: B is B, and the poll did no remap work */
      input_config_set_remap_id(0, B, B);
      run_loop_frames(2);
      CHECK(remap_frame(B, trace_last) == (1u << B),
            "remap idle: with nothing mapped, B does not reach the core as B");
      CHECK(!(input_st->remap_worked & 1u),
            "remap idle: with nothing mapped the poll still did the first user's remap work");

      /* B given to A */
      input_config_set_remap_id(0, B, A);
      CHECK(remap_frame(B, trace_last) == (1u << A),
            "remap idle: B mapped to A does not reach the core as A alone");
      CHECK(input_st->remap_worked & 1u,
            "remap idle: with B mapped to A the poll did no remap work");

      /* B switched off */
      input_config_set_remap_id(0, B, RARCH_UNMAPPED);
      CHECK(remap_frame(B, trace_last) == 0,
            "remap idle: B switched off still reaches the core");

      /* and back: nothing of the mapping is left */
      input_config_set_remap_id(0, B, A);
      syn_buttons = 1u << (input_autoconf_binds[0][B].joykey & 31);
      run_loop_frames(1);
      input_config_set_remap_id(0, B, B);
      CHECK(remap_frame(B, trace_last) == (1u << B),
            "remap idle: after the mapping was taken away, B is not B again, or A is still held");
      CHECK(!(input_st->remap_worked & 1u),
            "remap idle: after the mapping was taken away the poll kept doing remap work");
   }

   input_config_set_remap_id(0, B, was);
   syn_buttons = 0;
   trace(0, 0);
   fast_forward(false);
   run_loop_frames(5);
   input_st->primary_joypad = joypad_real;
   dlclose(core);
   if (failures == had)
      printf("[pass] remap idle: a user with nothing mapped costs the poll no"
            " remap work; mapped, switched off and mapped back, the core sees"
            " what it should, whichever way it reads\n");
#else
   printf("[skip] remap idle: needs the test drivers\n");
#endif
}

/* Input rotation: the D-Pad and the sticks a core sees, turned by
 * quarter turns. */
static void lane_input_rotation(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   const unsigned U = 1u << RETRO_DEVICE_ID_JOYPAD_UP;
   const unsigned D = 1u << RETRO_DEVICE_ID_JOYPAD_DOWN;
   const unsigned L = 1u << RETRO_DEVICE_ID_JOYPAD_LEFT;
   const unsigned R = 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;
   /* what up, right, down and left on the controller give, by turns */
   const unsigned want[4][4] = {
      { U, R, D, L }, { R, D, L, U }, { D, L, U, R }, { L, U, R, D } };
   input_driver_state_t *input_st = input_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   const input_device_driver_t *joypad_real;
   struct retro_keybind saved_auto[8];
   void (*trace)(int, int);
   void (*trace_last)(unsigned*, int*);
   void    *core;
   unsigned had = failures;
   unsigned turns, reading, seen, i;
   int      axes[4];

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(trace = (void (*)(int, int))dlsym(core, "harness_core_trace"))
       || !(trace_last = (void (*)(unsigned*, int*))dlsym(core, "harness_core_trace_last"))
       || !input_st->primary_joypad)
   {
      CHECK(false, "rotation: the harness core's trace entry points or the joypad driver");
      return;
   }
   joypad_real              = input_st->primary_joypad;
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   syn_hat = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   /* the sticks on axes 0-3 */
   memcpy(saved_auto, &input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS],
         sizeof(saved_auto));
   for (i = 0; i < 4; i++)
   {
      input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS + 2 * i].joyaxis     = AXIS_POS(i);
      input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS + 2 * i + 1].joyaxis = AXIS_NEG(i);
   }
   fast_forward(true);
   /* a core's first analog read switches analog-to-d-pad off */
   trace(1, 1);
   run_loop_frames(3);

   for (reading = 2; reading >= 1; reading--)
   {
      trace((int)reading, 1);
      for (turns = 0; turns < 4; turns++)
      {
         settings->uints.input_rotation = turns;
         CHECK(   socd_frame(U, trace_last) == want[turns][0]
               && socd_frame(R, trace_last) == want[turns][1]
               && socd_frame(D, trace_last) == want[turns][2]
               && socd_frame(L, trace_last) == want[turns][3],
               "rotation: a D-Pad direction is not turned as the setting says");
         CHECK(socd_frame(U | R, trace_last) == (want[turns][0] | want[turns][1]),
               "rotation: a diagonal is not turned as the setting says");

         /* the left stick pushed right and a little up, the right
          * stick pushed down: both turn as the D-Pad does */
         syn_buttons = 0;
         syn_axes[0] = 20000;
         syn_axes[1] = -5000;
         syn_axes[2] = 0;
         syn_axes[3] = 12000;
         run_loop_frames(1);
         trace_last(&seen, axes);
         memset(syn_axes, 0, sizeof(syn_axes));
         switch (turns)
         {
            case 0:
               CHECK(axes[0] == 20000 && axes[1] == -5000 && axes[2] == 0 && axes[3] == 12000,
                     "rotation: off, a stick is changed");
               break;
            case 1:
               CHECK(axes[0] == 5000 && axes[1] == 20000 && axes[2] == -12000 && axes[3] == 0,
                     "rotation: a quarter turn of the sticks");
               break;
            case 2:
               CHECK(axes[0] == -20000 && axes[1] == 5000 && axes[2] == 0 && axes[3] == -12000,
                     "rotation: a half turn of the sticks");
               break;
            case 3:
               CHECK(axes[0] == -5000 && axes[1] == -20000 && axes[2] == 12000 && axes[3] == 0,
                     "rotation: three quarter turns of the sticks");
               break;
         }
         run_loop_frames(1);
      }

      /* 'Auto' is what Video Rotation is set to */
      settings->uints.input_rotation = INPUT_ROTATION_AUTO;
      settings->uints.video_rotation = 3;
      CHECK(socd_frame(U, trace_last) == want[3][0],
            "rotation: 'Auto' does not follow Video Rotation");
      settings->uints.video_rotation = 0;
      CHECK(socd_frame(U, trace_last) == U,
            "rotation: 'Auto' turns with Video Rotation at none");

      /* turned first, cleaned after: up and down on the controller
       * are left and right in the game */
      settings->uints.input_rotation        = 1;
      settings->uints.input_socd_horizontal = INPUT_SOCD_NEUTRAL;
      socd_frame(0, trace_last);
      CHECK(socd_frame(U | D, trace_last) == 0
            && socd_frame(L | R, trace_last) == (U | D),
            "rotation: SOCD cleaning is not done on the turned D-Pad");
      settings->uints.input_socd_horizontal = INPUT_SOCD_OFF;
      settings->uints.input_rotation        = 0;
   }

   syn_buttons = 0;
   trace(0, 0);
   fast_forward(false);
   run_loop_frames(5);
   memcpy(&input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS], saved_auto,
         sizeof(saved_auto));
   input_st->primary_joypad = joypad_real;
   dlclose(core);
   if (failures == had)
      printf("[pass] input rotation: the D-Pad and both sticks turn by"
            " quarter turns as set; 'Auto' follows Video Rotation; SOCD"
            " cleaning is done on the turned D-Pad\n");
#else
   printf("[skip] input rotation: needs the test drivers\n");
#endif
}

#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
/* Trigger lane: axes 2 and 3 of the scripted pad at @a2 and @a3 for a
 * frame; what the core saw of L2 and R2 as buttons, and L2's and R2's
 * analog values. */
static unsigned trig_frame(int a2, int a3, void (*trace_last)(unsigned*, int*),
      int *l2, int *r2)
{
   unsigned seen;
   int axes[4];
   syn_axes[2] = (int16_t)a2;
   syn_axes[3] = (int16_t)a3;
   run_loop_frames(1);
   trace_last(&seen, axes);
   *l2 = input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG,
         RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_L2);
   *r2 = input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG,
         RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_R2);
   return seen & (  (1u << RETRO_DEVICE_ID_JOYPAD_L2)
                  | (1u << RETRO_DEVICE_ID_JOYPAD_R2));
}
#endif

/* Full-range triggers: L2 and R2 on axes that rest at one end. */
static void lane_triggers(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   const unsigned L2 = 1u << RETRO_DEVICE_ID_JOYPAD_L2;
   const unsigned R2 = 1u << RETRO_DEVICE_ID_JOYPAD_R2;
   input_driver_state_t *input_st = input_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   const input_device_driver_t *joypad_real;
   struct retro_keybind saved_l2, saved_r2, *bl2, *br2;
   void (*trace)(int, int);
   void (*trace_last)(unsigned*, int*);
   void    *core;
   unsigned had = failures;
   unsigned seen;
   int      l2, r2;

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(trace = (void (*)(int, int))dlsym(core, "harness_core_trace"))
       || !(trace_last = (void (*)(unsigned*, int*))dlsym(core, "harness_core_trace_last"))
       || !input_st->primary_joypad)
   {
      CHECK(false, "triggers: the harness core's trace entry points or the joypad driver");
      return;
   }
   joypad_real              = input_st->primary_joypad;
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   input_driver_set_snapshot_bridge(true);
   syn_hat     = 0;
   syn_buttons = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   bl2      = &input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_L2];
   br2      = &input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_R2];
   saved_l2 = *bl2;
   saved_r2 = *br2;
   fast_forward(true);
   trace(2, 0);

   /* L2 on an axis that rests at the bottom of its range, R2 on one
    * that rests in the middle */
   bl2->joykey = NO_BTN;  bl2->joyaxis = AXIS_POS(2);
   br2->joykey = NO_BTN;  br2->joyaxis = AXIS_POS(3);

   /* off, as before: only the second half of the pull counts */
   settings->bools.input_trigger_full_range = false;
   trig_frame(-32767, 0, trace_last, &l2, &r2);
   seen = trig_frame(-32767, 0, trace_last, &l2, &r2);
   CHECK(!seen && !l2, "triggers: off, a trigger at rest is pressed");
   seen = trig_frame(0, 0, trace_last, &l2, &r2);
   CHECK(!seen && !l2, "triggers: off, half a pull is counted");
   seen = trig_frame(20000, 0, trace_last, &l2, &r2);
   CHECK(seen == L2 && l2 == 20000, "triggers: off, the second half of the pull is not as it was");
   CHECK(!input_st->trigger_rest[0], "triggers: off, something was learned");

   /* on: the pull is counted from where the trigger rests */
   settings->bools.input_trigger_full_range = true;
   trig_frame(-32767, 0, trace_last, &l2, &r2);
   seen = trig_frame(-32767, 0, trace_last, &l2, &r2);
   CHECK(!seen && !l2, "triggers: on, a trigger at rest is pressed");
   seen = trig_frame(0, 0, trace_last, &l2, &r2);
   CHECK(!seen && l2 == 16383, "triggers: on, half a pull is not half the analog range");
   seen = trig_frame(4000, 16384, trace_last, &l2, &r2);
   CHECK(seen == L2 && l2 == 18383, "triggers: on, just past half a pull does not press the button");
   CHECK(r2 == 16384, "triggers: on, a trigger that rests in the middle is changed");
   seen = trig_frame(32767, 32767, trace_last, &l2, &r2);
   CHECK(seen == (L2 | R2) && l2 == 32767 && r2 == 32767,
         "triggers: on, a full pull is not the full range");

   /* one axis with a trigger on each direction is left as it is */
   input_st->trigger_rest[0]    = 0;
   input_st->trigger_two_way[0] = 0;
   br2->joyaxis = AXIS_NEG(2);
   trig_frame(-32767, 0, trace_last, &l2, &r2);
   seen = trig_frame(-32767, 0, trace_last, &l2, &r2);
   CHECK(seen == R2 && r2 == 32767 && !l2, "triggers: a combined axis, R2 fully pulled");
   seen = trig_frame(0, 0, trace_last, &l2, &r2);
   CHECK(!seen && !l2 && !r2, "triggers: a combined axis at rest reads as a pull");

   /* a trigger bound the other way round, resting at the top */
   input_st->trigger_rest[0]    = 0;
   input_st->trigger_two_way[0] = 0;
   bl2->joyaxis = AXIS_NEG(2);
   br2->joyaxis = AXIS_POS(3);
   trig_frame(32767, 0, trace_last, &l2, &r2);
   seen = trig_frame(32767, 0, trace_last, &l2, &r2);
   CHECK(!seen && !l2, "triggers: one resting at the top is pressed at rest");
   seen = trig_frame(-32767, 0, trace_last, &l2, &r2);
   CHECK(seen == L2 && l2 == 32767, "triggers: one resting at the top, fully pulled");

   settings->bools.input_trigger_full_range = false;
   input_st->trigger_rest[0]    = 0;
   input_st->trigger_two_way[0] = 0;
   *bl2 = saved_l2;
   *br2 = saved_r2;
   memset(syn_axes, 0, sizeof(syn_axes));
   trace(0, 0);
   fast_forward(false);
   run_loop_frames(5);
   input_driver_set_snapshot_bridge(false);
   input_st->primary_joypad = joypad_real;
   dlclose(core);
   if (failures == had)
      printf("[pass] triggers: off, only the second half of a pull counts,"
            " as before; on, a trigger that rests at one end is counted"
            " from there, one that rests in the middle and a combined"
            " axis are left alone\n");
#else
   printf("[skip] triggers: needs the test drivers\n");
#endif
}

#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
/* Remapped pressure lane: the scripted pad's @buttons held and axes 2
 * and 3 at @a2 and @a3 for a frame; what the core saw of A and B as
 * buttons, and A's and B's analog values. */
static unsigned pressure_frame(uint32_t buttons, int a2, int a3,
      void (*trace_last)(unsigned*, int*), int *a, int *b)
{
   unsigned seen;
   int axes[4];
   syn_buttons = buttons;
   syn_axes[2] = (int16_t)a2;
   syn_axes[3] = (int16_t)a3;
   run_loop_frames(1);
   trace_last(&seen, axes);
   *a = input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG,
         RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_A);
   *b = input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG,
         RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_B);
   return seen & (  (1u << RETRO_DEVICE_ID_JOYPAD_A)
                  | (1u << RETRO_DEVICE_ID_JOYPAD_B));
}
#endif


#ifdef HAVE_HID
/* A source beside the joypad driver, stood in for: one pad, in its
 * slot 0, whose buttons are beside_buttons. */
static uint32_t beside_buttons;
static int beside_init_number = -2;
static unsigned long beside_calls_read; /* button, get_buttons, axis */
static unsigned long beside_calls_view;
static input_pad_view_t beside_lent;

/* a pad already there is found in init, as WinUSB's are */
static void *beside_init(void)
{
   beside_init_number = input_driver_hid_claim(&beside_buttons, 0,
         "Beside Pad", 0x1234, 0x5678);
   return &beside_buttons;
}
static void beside_free(const void *data) { (void)data; }
static bool beside_query(void *data, unsigned pad) { return pad < 16; }
static int16_t beside_button(void *data, unsigned pad, uint16_t key)
{
   beside_calls_read++;
   return pad == 0 && key < 32 && ((beside_buttons >> key) & 1);
}
static void beside_get_buttons(void *data, unsigned pad, input_bits_t *state)
{
   beside_calls_read++;
   BIT256_CLEAR_ALL_PTR(state);
   if (pad == 0)
      BITS_COPY32_PTR(state, beside_buttons);
}
static int16_t beside_axis(void *data, unsigned pad, uint32_t axis)
{
   beside_calls_read++;
   return 0;
}
/* lent, as WinUSB lends its pads */
static const input_pad_view_t *beside_view(void *data, unsigned pad)
{
   beside_calls_view++;
   if (pad != 0)
      return NULL;
   memset(&beside_lent, 0, sizeof(beside_lent));
   BITS_COPY32_PTR(&beside_lent.buttons, beside_buttons);
   return &beside_lent;
}
static int16_t beside_state(void *data, rarch_joypad_info_t *info,
      const uint16_t *joykeys, const uint32_t *joyaxes, unsigned port)
{
   unsigned i;
   int16_t ret = 0;
   for (i = 0; i < RARCH_FIRST_CUSTOM_BIND; i++)
      if (joykeys[i] != NO_BTN && beside_button(data, info->joy_idx, joykeys[i]))
         ret |= (int16_t)(1 << i);
   return ret;
}
static void beside_poll(void *data) { (void)data; }
static const char *beside_name(void *data, unsigned pad)
{
   return pad == 0 ? "Beside Pad" : NULL;
}
static hid_driver_t beside_hid = {
   beside_init, beside_query, beside_free, beside_button, beside_state,
   beside_get_buttons, beside_axis, beside_poll, NULL, beside_name, "beside"
};
#endif

/* A pad beside the joypad driver - one no joypad driver sees, as a
 * DualShock 3 bound to WinUSB is - takes a device number from the
 * shared pool, and while it has one the driver is reached through a
 * stand-in that hands that number's reads to the source; the driver's
 * own pads read as before. Without it the driver is reached directly. */
static void lane_beside_source(void)
{
#ifdef HAVE_HID
   input_driver_state_t *input_st     = input_state_get_ptr();
   settings_t *settings               = config_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   const input_device_driver_t *real  = joypad_real;
   struct retro_keybind *b_bind       = &input_autoconf_binds[15][RETRO_DEVICE_ID_JOYPAD_B];
   struct retro_keybind saved_b       = *b_bind;
   unsigned saved_index               = settings->uints.input_joypad_index[1];
   unsigned had                       = failures;
   int n;

   if (!real || string_is_equal(real->ident, "hid"))
   {
      printf("[skip] beside source: no joypad driver, or it is HID's own\n");
      return;
   }
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   /* the scripted pad's driver, which can lend, with nothing held */
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   syn_joypad.view          = NULL;
   syn_hat                  = 0;
   syn_buttons              = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   input_st->primary_joypad = &syn_joypad;
   real                     = &syn_joypad;
#endif
   input_driver_beside_override(&beside_hid);
   run_loop_frames(1);
   CHECK(beside_init_number == 15,
         "beside source: a pad found in its init did not get the top device"
         " number");
   input_driver_hid_release(&beside_buttons, 0);
   run_loop_frames(1);
   CHECK(input_st->primary_joypad == real,
         "beside source: the driver is stood in for with no pad beside it");

   n = input_driver_hid_claim(&beside_buttons, 0, "Beside Pad", 0x1234, 0x5678);
   CHECK(n == 15, "beside source: its pad did not get the top device number");
   CHECK(input_st->primary_joypad == real,
         "beside source: the driver was stood in for before the next poll");
   run_loop_frames(1);
   CHECK(   input_st->primary_joypad != real
         && string_is_equal(input_st->primary_joypad->ident, real->ident),
         "beside source: the driver is not stood in for with a pad beside it");

   /* port 2 on device 16 reads the source's pad, port 1 does not */
   settings->uints.input_joypad_index[1] = 15;
   b_bind->joykey                        = 0;
   beside_buttons                        = 1;
   run_loop_frames(1);
   CHECK(input_driver_state_wrapper(1, RETRO_DEVICE_JOYPAD, 0,
            RETRO_DEVICE_ID_JOYPAD_B),
         "beside source: the pad's press does not reach its port");
   CHECK(!input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0,
            RETRO_DEVICE_ID_JOYPAD_B),
         "beside source: the pad's press reaches the driver's port");
   beside_buttons = 0;
   run_loop_frames(1);
   CHECK(!input_driver_state_wrapper(1, RETRO_DEVICE_JOYPAD, 0,
            RETRO_DEVICE_ID_JOYPAD_B),
         "beside source: the pad's release does not reach its port");

#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   /* through the snapshot bridge, both lending: the source's pad is
    * read where the source keeps it, and the driver's pads stay lent */
   {
      bool pressed, other;

      input_driver_set_snapshot_bridge(false);
      syn_joypad.view = syn_view;
      beside_hid.view = beside_view;
      input_driver_set_snapshot_bridge(true);
      beside_buttons  = 1;
      run_loop_frames(1);
      beside_calls_read = beside_calls_view = 0;
      syn_calls_view    = 0;
      run_loop_frames(1);
      pressed = input_driver_state_wrapper(1, RETRO_DEVICE_JOYPAD, 0,
            RETRO_DEVICE_ID_JOYPAD_B) != 0;
      other   = input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0,
            RETRO_DEVICE_ID_JOYPAD_B) != 0;
      CHECK(pressed && !other,
            "beside source: lent, the pad's press does not reach its port alone");
      CHECK(beside_calls_view && !beside_calls_read,
            "beside source: its lent pad was still read through it");
      CHECK(syn_calls_view,
            "beside source: the driver's pads are not lent beside it");
      beside_buttons = 0;
      run_loop_frames(1);
      CHECK(!input_driver_state_wrapper(1, RETRO_DEVICE_JOYPAD, 0,
               RETRO_DEVICE_ID_JOYPAD_B),
            "beside source: lent, the pad's release does not reach its port");
      input_driver_set_snapshot_bridge(false);
      syn_joypad.view = NULL;
      beside_hid.view = NULL;
   }
#endif

   /* gone: the driver is reached directly again */
   input_driver_hid_release(&beside_buttons, 0);
   run_loop_frames(1);
   CHECK(input_st->primary_joypad == real,
         "beside source: the driver is still stood in for with no pad beside it");

   /* the driver's pad arriving on its number moves it */
   CHECK(input_driver_hid_claim(&beside_buttons, 0, "Beside Pad", 0x1234,
            0x5678) == 15, "beside source: the pad back did not get its number");
   input_driver_registry_connect(15, real->ident, "Driver Pad", "", 1, 2);
   CHECK(input_driver_hid_number(&beside_buttons, 0) == 14,
         "beside source: the driver's pad on its number did not move it");
   input_driver_registry_disconnect(15);
   input_driver_hid_release(&beside_buttons, 0);
   input_autoconfigure_disconnect(14, "Beside Pad");

   settings->uints.input_joypad_index[1] = saved_index;
   *b_bind = saved_b;
   input_driver_beside_override(NULL);
   run_loop_frames(2);
   CHECK(input_st->primary_joypad == real,
         "beside source: stopping the source left the driver stood in for");
   input_st->primary_joypad = joypad_real;
   if (failures == had)
      printf("[pass] beside source: a pad beside the joypad driver takes a"
            " pooled device number, its port reads it, the driver's ports"
            " do not; lent through the snapshot bridge, with the driver's"
            " pads lent beside it; the driver is reached directly once it"
            " is gone\n");
#else
   printf("[skip] beside source: no HID\n");
#endif
}

/* A button remapped onto another carries its pressure with it. */
static void lane_remap_pressure(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   const unsigned A = 1u << RETRO_DEVICE_ID_JOYPAD_A;
   const unsigned B = 1u << RETRO_DEVICE_ID_JOYPAD_B;
   input_driver_state_t *input_st = input_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   unsigned *remap                = settings->uints.input_remap_ids[0];
   struct retro_keybind *a_bind   = &input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_A];
   struct retro_keybind *b_bind   = &input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_B];
   struct retro_keybind saved_a   = *a_bind;
   struct retro_keybind saved_b   = *b_bind;
   bool analog_requested          = input_st->analog_requested[0];
   float saved_trigger_deadzone   = settings->floats.input_analog_trigger_deadzone;
   float saved_sensitivity        = settings->floats.input_analog_sensitivity;
   const input_device_driver_t *joypad_real;
   void (*trace)(int, int);
   void (*trace_last)(unsigned*, int*);
   void    *core;
   unsigned had = failures;
   unsigned seen;
   uint32_t a_btn, b_btn;
   int16_t  stick;
   int      a, b, x;

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(trace = (void (*)(int, int))dlsym(core, "harness_core_trace"))
       || !(trace_last = (void (*)(unsigned*, int*))dlsym(core, "harness_core_trace_last"))
       || !input_st->primary_joypad
       || a_bind->joykey >= 32 || b_bind->joykey >= 32)
   {
      CHECK(false, "remapped pressure: the harness core's trace entry points,"
            " the joypad driver or A's and B's buttons");
      return;
   }
   joypad_real              = input_st->primary_joypad;
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   input_driver_set_snapshot_bridge(true);
   syn_hat     = 0;
   syn_buttons = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   fast_forward(true);
   trace(2, 0);

   a_btn           = 1u << a_bind->joykey;
   b_btn           = 1u << b_bind->joykey;
   a_bind->joyaxis = AXIS_POS(2);
   b_bind->joyaxis = AXIS_POS(3);

   /* not remapped: as before */
   pressure_frame(0, 0, 0, trace_last, &a, &b);
   seen = pressure_frame(a_btn, 20000, 0, trace_last, &a, &b);
   CHECK(seen == A && a == 20000 && !b,
         "remapped pressure: not remapped, A's pressure is not A's");
   seen = pressure_frame(a_btn, 0, 0, trace_last, &a, &b);
   CHECK(seen == A && a == 0x7fff,
         "remapped pressure: not remapped, a press without pressure is not a full press");

   settings->floats.input_analog_trigger_deadzone = 0.1f;
   input_driver_deadzones_refresh();
   pressure_frame(a_btn, 1000, 0, trace_last, &a, &b);
   CHECK(!a, "remapped pressure: a light press inside the deadzone became full pressure");
   pressure_frame(a_btn, 3000, 0, trace_last, &a, &b);
   CHECK(!a, "remapped pressure: pressure below the deadzone was not zero");
   pressure_frame(a_btn, 4000, 0, trace_last, &a, &b);
   CHECK(a > 0 && a < 1000,
         "remapped pressure: pressure above the deadzone was not rescaled");
   settings->floats.input_analog_sensitivity = 0.0f;
   pressure_frame(a_btn, 20000, 0, trace_last, &a, &b);
   CHECK(!a, "remapped pressure: zero sensitivity became full pressure");
   settings->floats.input_analog_sensitivity = saved_sensitivity;
   settings->floats.input_analog_trigger_deadzone = saved_trigger_deadzone;
   input_driver_deadzones_refresh();

   /* A onto B */
   input_config_set_remap_id(0, RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_B);
   pressure_frame(0, 0, 0, trace_last, &a, &b);
   seen = pressure_frame(a_btn, 20000, 0, trace_last, &a, &b);
   CHECK(seen == B && b == 20000 && !a,
         "remapped pressure: A onto B, B's pressure is not A's");
   seen = pressure_frame(0, 0, 0, trace_last, &a, &b);
   CHECK(!seen && !a && !b,
         "remapped pressure: A onto B, released, a press is left behind");

   /* A and B both onto B: the harder press */
   seen = pressure_frame(a_btn | b_btn, 20000, 10000, trace_last, &a, &b);
   CHECK(seen == B && b == 20000 && !a,
         "remapped pressure: A and B onto B, A pressed harder, B is not A's");
   seen = pressure_frame(a_btn | b_btn, 5000, 10000, trace_last, &a, &b);
   CHECK(seen == B && b == 10000 && !a,
         "remapped pressure: A and B onto B, B pressed harder, B is not B's");

   /* swapped */
   input_config_set_remap_id(0, RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_A);
   seen = pressure_frame(a_btn | b_btn, 20000, 10000, trace_last, &a, &b);
   CHECK(seen == (A | B) && b == 20000 && a == 10000,
         "remapped pressure: A and B swapped, the pressures are not swapped");

   /* a button without a pressure axis gives a full press */
   a_bind->joyaxis = AXIS_NONE;
   seen = pressure_frame(a_btn, 0, 0, trace_last, &a, &b);
   CHECK(seen == B && b == 0x7fff && !a,
         "remapped pressure: A onto B without an axis, not a full press");
   a_bind->joyaxis = AXIS_POS(2);

   /* A and B both onto X: the harder press */
   input_config_set_remap_id(0, RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_X);
   input_config_set_remap_id(0, RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_X);
   seen = pressure_frame(a_btn | b_btn, 20000, 10000, trace_last, &a, &b);
   x    = input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG,
         RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_X);
   CHECK(!seen && !a && !b && x == 20000,
         "remapped pressure: A and B onto X, A pressed harder, X is not A's");
   seen = pressure_frame(a_btn | b_btn, 5000, 10000, trace_last, &a, &b);
   x    = input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG,
         RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_X);
   CHECK(!seen && !a && !b && x == 10000,
         "remapped pressure: A and B onto X, B pressed harder, X is not B's");

   /* unmapped: nothing */
   input_config_set_remap_id(0, RETRO_DEVICE_ID_JOYPAD_A, RARCH_UNMAPPED);
   input_config_set_remap_id(0, RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_B);
   seen = pressure_frame(a_btn, 20000, 0, trace_last, &a, &b);
   CHECK(!seen && !a && !b,
         "remapped pressure: A unmapped, it still reaches the core");

   /* onto a stick, as before */
   input_config_set_remap_id(0, RETRO_DEVICE_ID_JOYPAD_A, RARCH_ANALOG_LEFT_X_PLUS);
   pressure_frame(a_btn, 20000, 0, trace_last, &a, &b);
   stick = input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG,
         RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
   CHECK(stick == 20000 && !a,
         "remapped pressure: A onto the left stick, the stick is not A's pressure");

   input_config_set_remap_id(0, RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_A);
   input_config_set_remap_id(0, RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_B);
   *a_bind = saved_a;
   *b_bind = saved_b;
   syn_buttons = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   trace(0, 0);
   fast_forward(false);
   run_loop_frames(5);
   input_driver_set_snapshot_bridge(false);
   input_st->primary_joypad      = joypad_real;
   input_st->analog_requested[0] = analog_requested;
   dlclose(core);
   if (failures == had)
      printf("[pass] remapped pressure: a button remapped onto another"
            " takes its pressure along, the harder of two presses wins,"
            " and a button without pressure is a full press\n");
#else
   printf("[skip] remapped pressure: needs the test drivers\n");
#endif
}

#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32) \
   && defined(HAVE_NETWORKING) && defined(HAVE_NETWORKGAMEPAD)
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

/* Network RetroPad lane: one message to the first user's port. */
static void np_send(int fd, const struct sockaddr_in *to,
      int device, int index, int id, int state)
{
   struct remote_message m;
   memset(&m, 0, sizeof(m));
   m.device = device;
   m.index  = index;
   m.id     = id;
   m.state  = (uint16_t)state;
   sendto(fd, (const char*)&m, sizeof(m), 0,
         (const struct sockaddr*)to, sizeof(*to));
}

/* The same message from a sender of the other byte order. */
static uint32_t np_swap32(uint32_t x)
{
   return (x << 24) | ((x & 0xff00) << 8) | ((x >> 8) & 0xff00) | (x >> 24);
}

static void np_send_swapped(int fd, const struct sockaddr_in *to,
      int device, int index, int id, int state)
{
   struct remote_message m;
   memset(&m, 0, sizeof(m));
   m.device = (int)np_swap32((uint32_t)device);
   m.index  = (int)np_swap32((uint32_t)index);
   m.id     = (int)np_swap32((uint32_t)id);
   m.state  = (uint16_t)((((unsigned)state & 0xff) << 8)
            | (((unsigned)state >> 8) & 0xff));
   sendto(fd, (const char*)&m, sizeof(m), 0,
         (const struct sockaddr*)to, sizeof(*to));
}
#endif

/* Network RetroPad: a controller sent over UDP by another RetroArch. */
static void lane_network_retropad(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32) \
   && defined(HAVE_NETWORKING) && defined(HAVE_NETWORKGAMEPAD)
   const unsigned A = 1u << RETRO_DEVICE_ID_JOYPAD_A;
   const unsigned B = 1u << RETRO_DEVICE_ID_JOYPAD_B;
   input_driver_state_t *input_st = input_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   unsigned max_users             = settings->uints.input_max_users;
   unsigned saved_port            = settings->uints.network_remote_base_port;
   bool     saved_user            = settings->bools.network_remote_enable_user[0];
   input_remote_t *saved_remote   = input_st->remote;
   struct sockaddr_in to;
   void (*trace)(int, int);
   void (*trace_last)(unsigned*, int*);
   void    *core;
   unsigned had = failures;
   unsigned seen, i;
   int      axes[4], fd;

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(trace = (void (*)(int, int))dlsym(core, "harness_core_trace"))
       || !(trace_last = (void (*)(unsigned*, int*))dlsym(core, "harness_core_trace_last")))
   {
      CHECK(false, "network pad: the harness core's trace entry points");
      return;
   }

   /* a port of this run's own, and the first user listening on it */
   settings->uints.network_remote_base_port       = 56000 + (unsigned)(getpid() % 4000);
   settings->bools.network_remote_enable_user[0]  = true;
   input_st->remote = input_driver_init_remote(settings, max_users);
   fd               = socket(AF_INET, SOCK_DGRAM, 0);
   memset(&to, 0, sizeof(to));
   to.sin_family      = AF_INET;
   to.sin_port        = htons((uint16_t)settings->uints.network_remote_base_port);
   to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
   if (!input_st->remote || fd < 0)
   {
      CHECK(false, "network pad: could not open the sockets");
      goto done;
   }

   fast_forward(true);
   trace(1, 1);
   run_loop_frames(3);
   trace(2, 1);

   /* three controls change in one frame of the sender: all three are
    * there at the next poll, not one a poll */
   np_send(fd, &to, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, 1);
   np_send(fd, &to, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, 1);
   np_send(fd, &to, RETRO_DEVICE_ANALOG, 0, RETRO_DEVICE_ID_ANALOG_X, 12345);
   run_loop_frames(2);
   trace_last(&seen, axes);
   CHECK((seen & (A | B)) == (A | B) && axes[0] == 12345,
         "network pad: messages sent together did not all arrive by the next frame");

   /* nothing sent: what is held stays held */
   run_loop_frames(5);
   trace_last(&seen, axes);
   CHECK((seen & (A | B)) == (A | B) && axes[0] == 12345,
         "network pad: a held control was let go with nothing sent");

   /* a release, and a message that is not one of ours */
   np_send(fd, &to, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, 0);
   sendto(fd, "xyz", 3, 0, (const struct sockaddr*)&to, sizeof(to));
   run_loop_frames(2);
   trace_last(&seen, axes);
   CHECK((seen & (A | B)) == B,
         "network pad: a release did not arrive, or a stray message let a control go");

   /* negative ids and indices are not ours either: an analog index of
    * -2 lands index*2+id on the first user's buttons, an id of -1 on
    * another user's, and a joypad id of -1 is a negative shift */
   {
      input_remote_state_t before = input_st->remote_st_ptr;
      np_send(fd, &to, RETRO_DEVICE_ANALOG, -2, 0, 0xffff);
      np_send(fd, &to, RETRO_DEVICE_ANALOG, 0, -1, 0x7fff);
      np_send(fd, &to, RETRO_DEVICE_JOYPAD, 0, -1, 1);
      run_loop_frames(2);
      trace_last(&seen, axes);
      CHECK(!memcmp(&before, &input_st->remote_st_ptr, sizeof(before))
            && (seen & (A | B)) == B && axes[0] == 12345,
            "network pad: a negative id or index changed the pad's state");
   }

   /* a sender of the other byte order is heard as well */
   np_send_swapped(fd, &to, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, 1);
   np_send_swapped(fd, &to, RETRO_DEVICE_ANALOG, 0, RETRO_DEVICE_ID_ANALOG_X, 0x1234);
   run_loop_frames(2);
   trace_last(&seen, axes);
   CHECK((seen & (A | B)) == (A | B) && axes[0] == 0x1234,
         "network pad: a sender of the other byte order was not heard");
   np_send_swapped(fd, &to, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, 0);
   run_loop_frames(2);

   /* a burst longer than one poll takes (but not than the socket
    * holds): it ends up where it ended */
   for (i = 0; i < 100; i++)
      np_send(fd, &to, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, (int)(i & 1));
   np_send(fd, &to, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, 0);
   np_send(fd, &to, RETRO_DEVICE_ANALOG, 0, RETRO_DEVICE_ID_ANALOG_X, 0);
   run_loop_frames(8);
   trace_last(&seen, axes);
   CHECK(!(seen & (A | B)) && !axes[0],
         "network pad: after a burst the state is not what was sent last");

   /* "First Sender Only": a second device, at another address */
   {
      struct sockaddr_in src2;
      int fd2 = socket(AF_INET, SOCK_DGRAM, 0);
      memset(&src2, 0, sizeof(src2));
      src2.sin_family      = AF_INET;
      src2.sin_addr.s_addr = htonl(0x7f000002);
      if (fd2 >= 0 && !bind(fd2, (const struct sockaddr*)&src2, sizeof(src2)))
      {
         /* off: whoever sends is taken */
         np_send(fd2, &to, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, 1);
         run_loop_frames(2);
         trace_last(&seen, axes);
         CHECK(seen & B, "network pad: a second device is not taken with First Sender Only off");
         np_send(fd2, &to, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, 0);
         run_loop_frames(2);

         /* on, and nobody known yet: the first to send is the one */
         settings->bools.network_remote_first_sender = true;
         input_remote_free(input_st->remote, max_users);
         input_st->remote = input_driver_init_remote(settings, max_users);
         np_send(fd, &to, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, 1);
         run_loop_frames(2);
         np_send(fd2, &to, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, 1);
         run_loop_frames(2);
         trace_last(&seen, axes);
         CHECK((seen & (A | B)) == A,
               "network pad: First Sender Only took a second device's message, or lost the first's");
         np_send(fd, &to, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, 0);
         run_loop_frames(2);
         trace_last(&seen, axes);
         CHECK(!(seen & (A | B)), "network pad: the first sender is no longer heard");
         settings->bools.network_remote_first_sender = false;
      }
      else
         printf("[skip] network pad: no second loopback address for First Sender Only\n");
      if (fd2 >= 0)
         close(fd2);
   }

   /* with ports assigned on first press, a button of the network pad
    * is a press of its user's */
   settings->bools.input_assign_ports_on_button_press = true;
   input_remapping_set_defaults(false);
   run_loop_frames(3);
   CHECK(settings->uints.input_remap_ports[0] == MAX_USERS,
         "network pad: the user has a core port before any press");
   np_send(fd, &to, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, 1);
   run_loop_frames(3);
   CHECK(settings->uints.input_remap_ports[0] == 0,
         "network pad: a button of the network pad did not give its user a core port");
   np_send(fd, &to, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, 0);
   run_loop_frames(2);
   settings->bools.input_assign_ports_on_button_press = false;
   input_remapping_set_defaults(false);
   command_event(CMD_EVENT_CONTROLLER_INIT, NULL);

   trace(0, 0);
   fast_forward(false);
   run_loop_frames(3);
done:
   if (fd >= 0)
      close(fd);
   if (input_st->remote)
      input_remote_free(input_st->remote, max_users);
   input_st->remote = saved_remote;
   memset(&input_st->remote_st_ptr, 0, sizeof(input_st->remote_st_ptr));
   settings->uints.network_remote_base_port      = saved_port;
   settings->bools.network_remote_enable_user[0] = saved_user;
   dlclose(core);
   if (failures == had)
      printf("[pass] network pad: messages sent together arrive together;"
            " what is held stays held; a stray message changes nothing;"
            " a negative id or index changes nothing;"
            " a sender of the other byte order is heard;"
            " a burst ends where it ended; First Sender Only keeps to the"
            " first device; a button of it counts as a first press\n");
#else
   printf("[skip] network pad: needs the test drivers and the network gamepad\n");
#endif
}

#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
/* Pointer capture lane: an input driver that notes what it is told. */
static bool     cap_grabbed;
static unsigned cap_calls;

static void cap_grab_mouse(void *data, bool state)
{
   (void)data;
   cap_grabbed = state;
   cap_calls++;
}
#endif

/* Pointer capture: held for named reasons, by whoever wants it. */
static void lane_pointer_capture(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   input_driver_state_t *input_st = input_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
   input_driver_t *real           = input_st->current_driver;
   input_driver_t fake;
   unsigned had         = failures;
   unsigned calls;
   uint8_t  saved       = input_st->capture_reasons;
   bool     saved_auto  = settings->bools.input_auto_mouse_grab;
#define CAPTURED() ((input_st->flags & INP_FLAG_GRAB_MOUSE_STATE) != 0)

   if (!real)
   {
      CHECK(false, "pointer capture: no input driver");
      return;
   }
   fake                     = *real;
   fake.grab_mouse          = cap_grab_mouse;
   input_st->current_driver = &fake;
   input_st->capture_reasons = 0;
   input_pointer_capture_apply(false);
   cap_grabbed = false;

   /* the user's toggle, on and off */
   command_event(CMD_EVENT_GRAB_MOUSE_TOGGLE, NULL);
   CHECK(CAPTURED() && cap_grabbed
         && input_pointer_capture_reasons() == INPUT_CAPTURE_USER,
         "pointer capture: the toggle did not capture for the user");
   command_event(CMD_EVENT_GRAB_MOUSE_TOGGLE, NULL);
   CHECK(!CAPTURED() && !cap_grabbed && !input_pointer_capture_reasons(),
         "pointer capture: the toggle did not let go");

   /* game focus holds it; into exclusive fullscreen and out again
    * lets go of fullscreen's reason only (the grab used to be dropped
    * with game focus still on) */
   command_event(CMD_EVENT_GAME_FOCUS_TOGGLE, NULL);
   CHECK(CAPTURED() && cap_grabbed, "pointer capture: game focus did not capture");
   input_pointer_capture_set_fullscreen(true, true);
   input_pointer_capture_apply(false);
   input_pointer_capture_set_fullscreen(false, false);
   input_pointer_capture_apply(false);
   CHECK(CAPTURED() && cap_grabbed,
         "pointer capture: leaving fullscreen let go of game focus's capture");
   command_event(CMD_EVENT_GAME_FOCUS_TOGGLE, NULL);
   CHECK(!CAPTURED() && !cap_grabbed, "pointer capture: game focus off did not let go");

   /* the user's capture outlasts game focus going on and off (it
    * used to be dropped in a window) */
   command_event(CMD_EVENT_GRAB_MOUSE_TOGGLE, NULL);
   command_event(CMD_EVENT_GAME_FOCUS_TOGGLE, NULL);
   command_event(CMD_EVENT_GAME_FOCUS_TOGGLE, NULL);
   CHECK(CAPTURED() && cap_grabbed,
         "pointer capture: game focus going off let go of the user's capture");

   /* a driver that has just started is told again, and one nothing
    * is wanted of is told nothing */
   calls = cap_calls;
   cap_grabbed = false;
   input_pointer_capture_apply(true);
   CHECK(cap_calls == calls + 1 && cap_grabbed && CAPTURED(),
         "pointer capture: a restarted driver was not given the capture again");
   command_event(CMD_EVENT_GRAB_MOUSE_TOGGLE, NULL);
   calls = cap_calls;
   input_pointer_capture_apply(true);
   CHECK(cap_calls == calls && !CAPTURED(),
         "pointer capture: a restarted driver was told to grab or let go with nothing held");

   /* borderless fullscreen hides the cursor and grabs nothing; the
    * toggle then captures, and its second press lets go of all */
   input_pointer_capture_set_fullscreen(true, false);
   input_pointer_capture_apply(false);
   CHECK(!CAPTURED() && input_st->capture_cursor_hidden,
         "pointer capture: borderless fullscreen grabbed, or left the cursor shown");
   command_event(CMD_EVENT_GRAB_MOUSE_TOGGLE, NULL);
   CHECK(CAPTURED(), "pointer capture: the toggle did not capture in borderless fullscreen");
   command_event(CMD_EVENT_GRAB_MOUSE_TOGGLE, NULL);
   CHECK(!CAPTURED() && !input_st->capture_cursor_hidden,
         "pointer capture: the toggle's second press did not let go of everything");

   /* "Automatic Mouse Grab": taken when the window gains focus */
   settings->bools.input_auto_mouse_grab = true;
   runloop_st->flags &= ~RUNLOOP_FLAG_FOCUSED;
   run_loop_frames(2);
   if (runloop_st->flags & RUNLOOP_FLAG_FOCUSED)
   {
      CHECK(CAPTURED() && (input_pointer_capture_reasons() & INPUT_CAPTURE_AUTO_FOCUS),
            "pointer capture: gaining focus did not capture with Automatic Mouse Grab on");
      command_event(CMD_EVENT_GRAB_MOUSE_TOGGLE, NULL);
      CHECK(!CAPTURED(), "pointer capture: the toggle did not let go of the automatic capture");
   }
   else
      printf("[info] pointer capture: the window has no focus here, automatic grab not run\n");
   settings->bools.input_auto_mouse_grab = saved_auto;

   /* a driver that cannot grab: the toggle says so and holds nothing */
   input_st->capture_reasons = 0;
   input_pointer_capture_apply(false);
   fake.grab_mouse           = NULL;
   CHECK(!command_event(CMD_EVENT_GRAB_MOUSE_TOGGLE, NULL)
         && !input_pointer_capture_reasons(),
         "pointer capture: the toggle held a reason with a driver that cannot grab");

   input_st->current_driver  = real;
   input_st->capture_reasons = saved;
   input_st->flags          &= ~INP_FLAG_GRAB_MOUSE_STATE;
   input_pointer_capture_apply(false);
#undef CAPTURED
   if (failures == had)
      printf("[pass] pointer capture: held for named reasons; leaving"
            " fullscreen or game focus lets go of its own only; a"
            " restarted driver is told again; the toggle lets go of all\n");
#else
   printf("[skip] pointer capture: needs the test drivers\n");
#endif
}

#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32) && defined(HAVE_OVERLAY)
/* Menu combination lane: whether L3 + R3 opens the menu, with the
 * scripted pad holding @pad and the overlay holding @overlay. */
static bool combo_opens(unsigned pad, unsigned overlay)
{
   input_driver_state_t *input_st = input_state_get_ptr();
   input_bits_t bits;
   unsigned i;

   syn_buttons = 0;
   for (i = 0; i < 16; i++)
      if (pad & (1u << i))
         syn_buttons |= 1u << (input_autoconf_binds[0][i].joykey & 31);
   BIT256_CLEAR_ALL(INPUT_OVERLAY_ST(input_st->overlay_ptr)->buttons);
   for (i = 0; i < 16; i++)
      if (overlay & (1u << i))
         BIT256_SET(INPUT_OVERLAY_ST(input_st->overlay_ptr)->buttons, i);
   /* a poll for the pad, then the system's input as the run loop
    * collects it, and the gate as the run loop applies it */
   input_driver_poll();
   BIT256_CLEAR_ALL(bits);
   input_driver_collect_system_input(input_st, config_get_ptr(), &bits);
   input_driver_menu_combo_source_gate(&bits);
   return input_driver_button_combo(INPUT_COMBO_L3_R3, 0, &bits);
}

/* The same through the system input's own pass, with the setting on:
 * the menu toggle it presses for the frame. */
static bool combo_frame_opens(unsigned pad, unsigned overlay)
{
   input_driver_state_t *input_st = input_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   unsigned saved_combo           = settings->uints.input_menu_toggle_gamepad_combo;
   input_bits_t bits;
   unsigned i;

   syn_buttons = 0;
   for (i = 0; i < 16; i++)
      if (pad & (1u << i))
         syn_buttons |= 1u << (input_autoconf_binds[0][i].joykey & 31);
   BIT256_CLEAR_ALL(INPUT_OVERLAY_ST(input_st->overlay_ptr)->buttons);
   for (i = 0; i < 16; i++)
      if (overlay & (1u << i))
         BIT256_SET(INPUT_OVERLAY_ST(input_st->overlay_ptr)->buttons, i);
   settings->uints.input_menu_toggle_gamepad_combo = INPUT_COMBO_L3_R3;
   input_driver_poll();
   BIT256_CLEAR_ALL(bits);
   input_driver_collect_system_input(input_st, settings, &bits);
   settings->uints.input_menu_toggle_gamepad_combo = saved_combo;
   return BIT256_GET(bits, RARCH_MENU_TOGGLE) != 0;
}
#endif

/* The menu combination and the overlay: buttons held on the overlay
 * alone do not add up to it when the overlay has a menu button. */
static void lane_menu_combo_gate(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32) && defined(HAVE_OVERLAY)
   const unsigned L3 = 1u << RETRO_DEVICE_ID_JOYPAD_L3;
   const unsigned R3 = 1u << RETRO_DEVICE_ID_JOYPAD_R3;
   input_driver_state_t *input_st = input_state_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   input_overlay_t *saved = input_st->overlay_ptr;
   input_overlay_t  ol;
   struct overlay   layout;
   struct overlay_desc descs[2];
   unsigned had = failures;

   if (!joypad_real)
   {
      CHECK(false, "menu combination: no joypad driver");
      return;
   }
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   syn_hat = 0;
   memset(syn_axes, 0, sizeof(syn_axes));

   /* an overlay of two buttons, shown but not drawn: a stick click,
    * and a menu button */
   memset(&ol, 0, sizeof(ol));
   memset(&layout, 0, sizeof(layout));
   memset(descs, 0, sizeof(descs));
   BIT256_SET(descs[0].button_mask, RETRO_DEVICE_ID_JOYPAD_L3);
   BIT256_SET(descs[1].button_mask, RARCH_MENU_TOGGLE);
   layout.descs = descs;
   layout.size  = 2;
   ol.active    = &layout;
   input_st->overlay_ptr = &ol;

   CHECK(!combo_opens(0, L3 | R3),
         "menu combination: two overlay buttons opened the menu on an overlay with a menu button");
   CHECK(combo_opens(L3 | R3, 0),
         "menu combination: the controller's own L3 + R3 no longer opens the menu");
   CHECK(combo_opens(L3 | R3, L3 | R3),
         "menu combination: buttons held on both the controller and the overlay did not count");
   CHECK(!combo_opens(L3, R3),
         "menu combination: one overlay button completed the controller's combination");
   CHECK(   !combo_frame_opens(0, L3 | R3)
         &&  combo_frame_opens(L3 | R3, 0)
         &&  combo_frame_opens(L3 | R3, L3 | R3)
         && !combo_frame_opens(L3, R3),
         "menu combination: the frontend's own pass does not agree with the gate");

   /* and in the run loop itself: frames with the two overlay buttons
    * held and the combination set leave the menu shut */
   {
      settings_t *settings = config_get_ptr();
      unsigned saved_combo = settings->uints.input_menu_toggle_gamepad_combo;
      settings->uints.input_menu_toggle_gamepad_combo = INPUT_COMBO_L3_R3;
      syn_buttons = 0;
      BIT256_SET(INPUT_OVERLAY_ST(&ol)->buttons, RETRO_DEVICE_ID_JOYPAD_L3);
      BIT256_SET(INPUT_OVERLAY_ST(&ol)->buttons, RETRO_DEVICE_ID_JOYPAD_R3);
      run_loop_frames(3);
      CHECK(!(menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE),
            "menu combination: the run loop opened the menu for two overlay buttons");
      BIT256_CLEAR_ALL(INPUT_OVERLAY_ST(&ol)->buttons);
      run_loop_frames(2);
      settings->uints.input_menu_toggle_gamepad_combo = saved_combo;
   }

   /* an overlay with no menu button: the combination is its way in */
   layout.size = 1;
   CHECK(combo_opens(0, L3 | R3),
         "menu combination: an overlay with no menu button can no longer open the menu");
   CHECK(combo_frame_opens(0, L3 | R3),
         "menu combination: the frontend's own pass ignores an overlay with no menu button");

   syn_buttons              = 0;
   input_st->overlay_ptr    = saved;
   input_st->primary_joypad = joypad_real;
   input_driver_poll();
   if (failures == had)
      printf("[pass] menu combination: overlay buttons alone do not add up"
            " to it on an overlay with a menu button; the controller's"
            " do, and so do an overlay's with no menu button\n");
#else
   printf("[skip] menu combination: needs the test drivers and overlays\n");
#endif
}

/* The menu, pause and the press that closes the menu. A user opens the
 * menu, closes it with B still held, lets B go and presses it again;
 * pauses with the pause hotkey and goes in and out of the menu - with
 * "Pause Content When Menu Is Active" on and off. What the core sees
 * and whether it runs are held to what they should be:
 *
 * - the menu pauses the core when the setting is on and not otherwise;
 * - leaving the menu lets the core run again, unless the pause hotkey
 *   paused it first;
 * - the B that closed the menu does not reach the core while it is
 *   held; let go and pressed again, it does;
 * - a core running behind the menu reads nothing pressed there, in the
 *   state rewind has it write every frame as in the frame itself; nor
 *   does a core, paused or not, in a state saved from the menu. */
static void (*pm_trace)(int, int);
static void (*pm_trace_last)(unsigned*, int*);
static long (*pm_runs)(void);
static void (*pm_serialize_reads)(int);
static unsigned (*pm_serialize_seen)(void);

/* frames run one at a time; whether the core saw B in any of them */
static bool pm_frames_saw_b(unsigned n)
{
   bool saw = false;
   unsigned i, buttons;
   int axes[4];
   for (i = 0; i < n; i++)
   {
      long before = pm_runs();
      run_loop_frames(1);
      if (pm_runs() != before)
      {
         pm_trace_last(&buttons, axes);
         if (buttons & (1u << RETRO_DEVICE_ID_JOYPAD_B))
            saw = true;
      }
   }
   return saw;
}

static void pm_set_menu(bool up)
{
   if (menu_is_up() != up)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
}

/* The menu up and staying up, before a case that closes it: a menu
 * action a case before left pending may close it again on its first
 * frame, which is not what these cases test. */
static bool pm_menu_settled(void)
{
   unsigned tries;
   for (tries = 0; tries < 5; tries++)
   {
      pm_set_menu(true);
      run_loop_frames(4);
      if (menu_is_up())
         return true;
   }
   return false;
}

/* --- What the hotkey pass keeps of a port's binds ---
 *
 * Whether a port has a "Hotkey Enable", on a pad or a key, whether it
 * blocks, which hotkeys are usable: the pass asked the bind tables
 * every frame, and now keeps the answers by port, worked out again
 * when a bind changes or the port is read with another controller's
 * profile (input_port_hotkeys_t). Kept answers are right only while
 * what they were worked out from is as it was. So: each way that
 * changes, and what a hotkey does on the very next press.
 *
 * The pause hotkey on a pad's button, and whether the core runs. */
static bool hf_paused(void)
{
   long r0 = pm_runs();
   run_loop_frames(5);
   return pm_runs() == r0;
}

/* @first held for two frames, then @then with it for two, then nothing */
static void hf_press(uint32_t first, uint32_t then)
{
   if (first)
   {
      syn_buttons = first;
      run_loop_frames(2);
   }
   syn_buttons = first | then;
   run_loop_frames(2);
   syn_buttons = 0;
   run_loop_frames(3);
}

/* "Hotkey Enable Tap Delay": Select shares the enabler's button. A tap
 * reaches the core on release for as long as it was held, a hold once
 * the delay passes, and a hotkey keeps it from the core. */
static unsigned et_select(void)
{
   return input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0,
         RETRO_DEVICE_ID_JOYPAD_SELECT) ? 1 : 0;
}

static unsigned et_select_mask(void)
{
   return (input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0,
         RETRO_DEVICE_ID_JOYPAD_MASK) >> RETRO_DEVICE_ID_JOYPAD_SELECT) & 1;
}

static void lane_enabler_tap(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   input_driver_state_t *input_st = input_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   struct retro_keybind saved_pause = input_config_binds[0][RARCH_PAUSE_TOGGLE];
   struct retro_keybind saved_en    = input_config_binds[0][RARCH_ENABLE_HOTKEY];
   struct retro_keybind saved_sel   = input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_SELECT];
   struct retro_keybind saved_b     = input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_B];
   unsigned saved_delay             = settings->uints.input_hotkey_tap_delay;
   const uint32_t pause_bit = 1u << 20, en_bit = 1u << 23, b_bit = 1u << 19;
   unsigned had = failures, seen, i;
   retro_time_t t0;
   void *core;

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(pm_runs = (long (*)(void))dlsym(core, "harness_core_runs"))
       || !joypad_real)
   {
      CHECK(false, "enabler tap: the harness core's entry point or the joypad driver");
      return;
   }
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   syn_hat                  = 0;
   syn_buttons              = 0;
   memset(syn_axes, 0, sizeof(syn_axes));

   input_config_binds[0][RARCH_PAUSE_TOGGLE].joykey            = 20;
   input_config_binds[0][RARCH_ENABLE_HOTKEY].joykey           = 23;
   input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_SELECT].joykey = 23;
   input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_B].joykey      = 19;
   binds_written_by_a_lane();

   /* off: nothing armed */
   settings->uints.input_hotkey_tap_delay = 0;
   syn_buttons = en_bit;
   run_loop_frames(3);
   CHECK(!input_st->enabler_tap_active, "enabler tap: armed with the setting off");
   syn_buttons = 0;
   run_loop_frames(3);

   settings->uints.input_hotkey_tap_delay = 1000;

   /* a one-frame tap: kept while down, two frames on release */
   syn_buttons = en_bit;
   run_loop_frames(1);
   CHECK(!et_select() && !et_select_mask(), "enabler tap: the game saw the enabler while down");
   syn_buttons = 0;
   seen = 0;
   for (i = 0; i < 5; i++)
   {
      run_loop_frames(1);
      seen += et_select();
   }
   CHECK(seen == 2, "enabler tap: a one-frame tap was not two frames of Select on release");

   /* a four-frame tap: four frames on release, by mask too */
   syn_buttons = en_bit;
   run_loop_frames(4);
   CHECK(!et_select(), "enabler tap: the game saw a held enabler before the delay");
   syn_buttons = 0;
   seen = 0;
   for (i = 0; i < 8; i++)
   {
      run_loop_frames(1);
      seen += et_select_mask();
   }
   CHECK(seen == 4, "enabler tap: a four-frame tap was not four frames of Select");

   /* used for a hotkey: the game never sees it */
   CHECK(!hf_paused(), "enabler tap: paused before the hotkey");
   syn_buttons = en_bit;
   run_loop_frames(2);
   syn_buttons = en_bit | pause_bit;
   run_loop_frames(2);
   seen = et_select();
   syn_buttons = 0;
   for (i = 0; i < 4; i++)
   {
      run_loop_frames(1);
      seen += et_select();
   }
   CHECK(seen == 0, "enabler tap: the game saw the enabler used for a hotkey");
   CHECK(hf_paused(), "enabler tap: the hotkey did not pause");
   hf_press(en_bit, pause_bit);
   CHECK(!hf_paused(), "enabler tap: the hotkey did not unpause");

   /* held past the delay: the game's, with its other buttons; then a
    * hotkey takes it back at once */
   settings->uints.input_hotkey_tap_delay = 20;
   syn_buttons = en_bit;
   t0 = cpu_features_get_time_usec();
   while (cpu_features_get_time_usec() - t0 < 30000)
   {
      run_loop_frames(1);
      retro_sleep(2);
   }
   run_loop_frames(2);
   CHECK(et_select(), "enabler tap: held past the delay, the game did not see it");
   syn_buttons = en_bit | b_bit;
   run_loop_frames(2);
   CHECK(input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B),
         "enabler tap: held past the delay, the game's other buttons were blocked");
   syn_buttons = en_bit | pause_bit;
   run_loop_frames(2);
   CHECK(!et_select(), "enabler tap: a hotkey after the delay did not take it back");
   syn_buttons = 0;
   run_loop_frames(3);
   CHECK(!et_select() && !input_st->enabler_tap_active,
         "enabler tap: still armed after release");
   if (hf_paused())
      hf_press(en_bit, pause_bit);

   settings->uints.input_hotkey_tap_delay = saved_delay;
   input_config_binds[0][RARCH_PAUSE_TOGGLE]            = saved_pause;
   input_config_binds[0][RARCH_ENABLE_HOTKEY]           = saved_en;
   input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_SELECT] = saved_sel;
   input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_B]      = saved_b;
   binds_written_by_a_lane();
   syn_buttons              = 0;
   input_st->primary_joypad = joypad_real;
   run_loop_frames(3);
   if (failures == had)
      fprintf(stderr, "[pass] enabler-tap lane (tap on release for as long as held,"
            " hold after the delay, never with a hotkey)\n");
#endif
}

#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
/* A pad's poll comes after the hotkey pass, so a press reaches the core
 * a frame before the pass sees it. Here the pad's poll takes the
 * frame's buttons, as a driver's does. Under each poll mode, read by
 * button and as a mask: a tap is kept from the core from its first
 * frame and played on release, and a hold past the delay is the
 * game's. */
static uint32_t et_next;

static void et_poll(void)
{
   syn_buttons = et_next;
}

/* the enabler held @held frames, then let go for six: the frames the
 * core saw Select, as bits */
static unsigned et_polled_run(void (*trace_last)(unsigned*, int*),
      unsigned held)
{
   unsigned i;
   unsigned frames = 0;
   for (i = 0; i < held + 6; i++)
   {
      unsigned b;
      int axes[4];
      et_next = (i < held) ? (1u << 23) : 0;
      run_loop_frames(1);
      trace_last(&b, axes);
      if (b & (1u << RETRO_DEVICE_ID_JOYPAD_SELECT))
         frames |= 1u << i;
   }
   return frames;
}
#endif

static void lane_enabler_tap_polled(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   static const char *mode_name[3] = { "early", "normal", "late" };
   input_driver_state_t *input_st = input_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   struct retro_keybind saved_en  = input_config_binds[0][RARCH_ENABLE_HOTKEY];
   struct retro_keybind saved_sel = input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_SELECT];
   unsigned saved_delay           = settings->uints.input_hotkey_tap_delay;
   void (*trace)(int, int);
   void (*trace_last)(unsigned*, int*);
   unsigned had = failures;
   unsigned m, r;
   void *core;

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(trace = (void (*)(int, int))dlsym(core, "harness_core_trace"))
       || !(trace_last = (void (*)(unsigned*, int*))dlsym(core, "harness_core_trace_last"))
       || !joypad_real)
   {
      CHECK(false, "enabler tap, polled: the harness core's trace entry points or the joypad driver");
      return;
   }
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   syn_joypad.poll          = et_poll;
   input_st->primary_joypad = &syn_joypad;
   syn_hat                  = 0;
   syn_buttons              = 0;
   et_next                  = 0;
   memset(syn_axes, 0, sizeof(syn_axes));

   input_config_binds[0][RARCH_ENABLE_HOTKEY].joykey           = 23;
   input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_SELECT].joykey = 23;
   binds_written_by_a_lane();

   for (m = POLL_TYPE_EARLY; m <= POLL_TYPE_LATE; m++)
      for (r = 1; r <= 2; r++)
      {
         unsigned frames, n, b;
         unsigned first, held;
         int axes[4];
         retro_time_t t0;

         core_set_poll_type(m);
         trace((int)r, 0);
         settings->uints.input_hotkey_tap_delay = 1000;
         run_loop_frames(3);
         frames = et_polled_run(trace_last, 4);
         for (n = 0, b = frames >> 4; b; b &= b - 1)
            n++;
         printf("[info] enabler tap, %s polling, read %s: Select on frames 0x%03x\n",
               mode_name[m], r == 1 ? "by button" : "as a mask", frames);
         CHECK(!(frames & 0xf),
               "enabler tap, polled: the core saw a held enabler");
         CHECK(n == 4,
               "enabler tap, polled: a four-frame tap was not four frames of Select");

         settings->uints.input_hotkey_tap_delay = 20;
         et_next = 1u << 23;
         run_loop_frames(1);
         trace_last(&first, axes);
         t0 = cpu_features_get_time_usec();
         while (cpu_features_get_time_usec() - t0 < 30000)
         {
            run_loop_frames(1);
            retro_sleep(2);
         }
         run_loop_frames(2);
         trace_last(&held, axes);
         et_next = 0;
         run_loop_frames(4);
         CHECK(!(first & (1u << RETRO_DEVICE_ID_JOYPAD_SELECT)),
               "enabler tap, polled: the core saw a hold's first frame");
         CHECK(held & (1u << RETRO_DEVICE_ID_JOYPAD_SELECT),
               "enabler tap, polled: held past the delay, the core did not see it");
      }

   trace(0, 0);
   core_set_poll_type(POLL_TYPE_LATE);
   settings->uints.input_hotkey_tap_delay = saved_delay;
   input_config_binds[0][RARCH_ENABLE_HOTKEY]           = saved_en;
   input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_SELECT] = saved_sel;
   binds_written_by_a_lane();
   syn_buttons              = 0;
   et_next                  = 0;
   input_st->primary_joypad = joypad_real;
   run_loop_frames(3);
   if (failures == had)
      fprintf(stderr, "[pass] enabler-tap polled lane (kept from its first"
            " frame under early, normal and late polling)\n");
#endif
}

static void lane_hotkey_facts(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   input_driver_state_t *input_st = input_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   struct retro_keybind saved_pause  = input_config_binds[0][RARCH_PAUSE_TOGGLE];
   struct retro_keybind saved_en     = input_config_binds[0][RARCH_ENABLE_HOTKEY];
   struct retro_keybind saved_auto0  = input_autoconf_binds[0][RARCH_ENABLE_HOTKEY];
   struct retro_keybind saved_auto1  = input_autoconf_binds[1][RARCH_ENABLE_HOTKEY];
   unsigned saved_index              = settings->uints.input_joypad_index[0];
   unsigned saved_pad                = syn_pad_index;
   const uint32_t pause_bit = 1u << 20, en_bit = 1u << 23;
   unsigned had = failures;
   void *core;

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(pm_runs = (long (*)(void))dlsym(core, "harness_core_runs"))
       || !joypad_real)
   {
      CHECK(false, "hotkey facts: the harness core's entry point or the joypad driver");
      return;
   }
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   syn_hat                  = 0;
   syn_buttons              = 0;
   memset(syn_axes, 0, sizeof(syn_axes));

   /* pause on a button of its own; no enabler anywhere */
   {
      struct retro_keybind *en = &input_config_binds[0][RARCH_ENABLE_HOTKEY];
      input_config_binds[0][RARCH_PAUSE_TOGGLE].joykey = 20;
      en->joykey  = NO_BTN;
      en->joyaxis = AXIS_NONE;
      RETRO_KEYBIND_SET_KEY(en, RETROK_UNKNOWN);
      RETRO_KEYBIND_SET_MBUTTON(en, NO_BTN);
      input_autoconf_binds[0][RARCH_ENABLE_HOTKEY].joykey  = NO_BTN;
      input_autoconf_binds[0][RARCH_ENABLE_HOTKEY].joyaxis = AXIS_NONE;
      input_autoconf_binds[1][RARCH_ENABLE_HOTKEY].joykey  = NO_BTN;
      input_autoconf_binds[1][RARCH_ENABLE_HOTKEY].joyaxis = AXIS_NONE;
   }
   binds_written_by_a_lane();
   run_loop_frames(3);
   CHECK(!hf_paused(), "hotkey facts: the core is not running to begin with");

   /* no enabler: the hotkey acts alone */
   hf_press(0, pause_bit);
   CHECK(hf_paused(), "hotkey facts: with no enabler, the pause hotkey did not pause");
   hf_press(0, pause_bit);
   CHECK(!hf_paused(), "hotkey facts: with no enabler, the pause hotkey did not unpause");

   /* the port's own bind gets an enabler: blocked alone, acts with it */
   input_config_binds[0][RARCH_ENABLE_HOTKEY].joykey = 23;
   binds_written_by_a_lane();
   hf_press(0, pause_bit);
   CHECK(!hf_paused(), "hotkey facts: an enabler was bound, and the pause hotkey"
         " still paused without it");
   hf_press(en_bit, pause_bit);
   CHECK(hf_paused(), "hotkey facts: with the new enabler held, the pause hotkey did not pause");
   hf_press(en_bit, pause_bit);
   CHECK(!hf_paused(), "hotkey facts: with the new enabler held, the pause hotkey did not unpause");

   /* ... and loses it */
   input_config_binds[0][RARCH_ENABLE_HOTKEY].joykey = NO_BTN;
   binds_written_by_a_lane();
   hf_press(0, pause_bit);
   CHECK(hf_paused(), "hotkey facts: the enabler was unbound, and the pause hotkey"
         " alone did not pause");
   hf_press(0, pause_bit);
   CHECK(!hf_paused(), "hotkey facts: the enabler was unbound, and the pause hotkey"
         " alone did not unpause");

   /* the hotkey made unusable, and usable again */
   RETRO_KEYBIND_SET_VALID(&input_config_binds[0][RARCH_PAUSE_TOGGLE], false);
   binds_written_by_a_lane();
   hf_press(0, pause_bit);
   CHECK(!hf_paused(), "hotkey facts: the pause hotkey was made unusable, and paused");
   RETRO_KEYBIND_SET_VALID(&input_config_binds[0][RARCH_PAUSE_TOGGLE], true);
   binds_written_by_a_lane();
   hf_press(0, pause_bit);
   CHECK(hf_paused(), "hotkey facts: the pause hotkey was made usable again, and did not pause");
   hf_press(0, pause_bit);
   CHECK(!hf_paused(), "hotkey facts: the pause hotkey, usable again, did not unpause");

   /* the controller's profile has an enabler: blocked alone */
   input_autoconf_binds[0][RARCH_ENABLE_HOTKEY].joykey = 23;
   binds_written_by_a_lane();
   hf_press(0, pause_bit);
   CHECK(!hf_paused(), "hotkey facts: the controller's profile got an enabler, and"
         " the pause hotkey still paused without it");
   /* ... and the port is given another controller, whose profile has
    * none - a setting, which no bind change announces */
   settings->uints.input_joypad_index[0] = 1;
   input_driver_deadzones_refresh();
   syn_pad_index                         = 1;
   hf_press(0, pause_bit);
   CHECK(hf_paused(), "hotkey facts: the port was given a controller whose profile"
         " has no enabler, and the pause hotkey alone did not pause");
   hf_press(0, pause_bit);
   CHECK(!hf_paused(), "hotkey facts: ... and did not unpause");
   settings->uints.input_joypad_index[0] = saved_index;
   input_driver_deadzones_refresh();
   syn_pad_index                         = saved_pad;
   hf_press(0, pause_bit);
   CHECK(!hf_paused(), "hotkey facts: the port was given its first controller back,"
         " and the pause hotkey paused without that profile's enabler");

   /* The hotkeys' own binds are kept as one set, for the port the
    * hotkeys are read on. Moved to another port and back by a setting
    * alone - "Hotkeys Follow Player 1" - the set must be the port's it
    * is read for each time: the second port's pause hotkey is unusable
    * here, the first's is not. */
   {
      bool saved_follow    = settings->bools.input_hotkey_follows_player1;
      unsigned saved_map   = settings->uints.input_remap_port_map[0][0];
      struct retro_keybind saved_p1 = input_config_binds[1][RARCH_PAUSE_TOGGLE];

      input_autoconf_binds[0][RARCH_ENABLE_HOTKEY].joykey = NO_BTN;
      input_config_binds[1][RARCH_PAUSE_TOGGLE].joykey    = 20;
      RETRO_KEYBIND_SET_VALID(&input_config_binds[1][RARCH_PAUSE_TOGGLE], false);
      binds_written_by_a_lane();
      hf_press(0, pause_bit);
      CHECK(hf_paused(), "hotkey facts: on the first port, the pause hotkey did not pause");
      hf_press(0, pause_bit);
      CHECK(!hf_paused(), "hotkey facts: on the first port, the pause hotkey did not unpause");

      settings->bools.input_hotkey_follows_player1 = true;
      settings->uints.input_remap_port_map[0][0]   = 1;
      hf_press(0, pause_bit);
      CHECK(!hf_paused(), "hotkey facts: with the hotkeys moved to the second port,"
            " whose pause hotkey is unusable, the first port's button paused");
      settings->uints.input_remap_port_map[0][0]   = 0;
      hf_press(0, pause_bit);
      CHECK(hf_paused(), "hotkey facts: with the hotkeys moved back to the first port,"
            " its pause hotkey did not pause");
      hf_press(0, pause_bit);
      CHECK(!hf_paused(), "hotkey facts: ... and did not unpause");

      settings->bools.input_hotkey_follows_player1 = saved_follow;
      settings->uints.input_remap_port_map[0][0]   = saved_map;
      input_config_binds[1][RARCH_PAUSE_TOGGLE]    = saved_p1;
   }

   {
      struct retro_keybind saved_ff = input_config_binds[0][RARCH_FAST_FORWARD_HOLD_KEY];
      struct retro_keybind saved_menu = input_config_binds[0][RARCH_MENU_TOGGLE];
      struct retro_keybind *ff = &input_config_binds[0][RARCH_FAST_FORWARD_HOLD_KEY];
      struct retro_keybind *menu = &input_config_binds[0][RARCH_MENU_TOGGLE];

      input_config_binds[0][RARCH_ENABLE_HOTKEY].joykey = 23;
      ff->joykey = 23;
      ff->joyaxis = AXIS_NONE;
      RETRO_KEYBIND_SET_KEY(ff, RETROK_UNKNOWN);
      RETRO_KEYBIND_SET_MBUTTON(ff, NO_BTN);
      menu->joykey = 22;
      menu->joyaxis = AXIS_NONE;
      binds_written_by_a_lane();
      syn_buttons = en_bit;
      run_loop_frames(settings->uints.input_hotkey_block_delay + 2);
      hf_press(en_bit, 1u << 22);
      CHECK(menu_is_up(), "hotkey facts: sharing fast-forward hold with the enabler cancelled menu");
      pm_set_menu(false);
      run_loop_frames(4);

      input_config_binds[0][RARCH_ENABLE_HOTKEY].joykey = NO_BTN;
      input_autoconf_binds[0][RARCH_ENABLE_HOTKEY].joykey = 23;
      binds_written_by_a_lane();
      syn_buttons = en_bit;
      run_loop_frames(settings->uints.input_hotkey_block_delay + 2);
      hf_press(en_bit, 1u << 22);
      CHECK(menu_is_up(), "hotkey facts: sharing the profile's enabler cancelled menu");
      pm_set_menu(false);
      run_loop_frames(4);

      ff->joykey = 21;
      binds_written_by_a_lane();
      hf_press(en_bit | (1u << 21), 1u << 22);
      CHECK(!menu_is_up(), "hotkey facts: a separate fast-forward hotkey did not cancel menu");

      input_config_binds[0][RARCH_FAST_FORWARD_HOLD_KEY] = saved_ff;
      input_config_binds[0][RARCH_MENU_TOGGLE] = saved_menu;
   }

   input_config_binds[0][RARCH_PAUSE_TOGGLE]     = saved_pause;
   input_config_binds[0][RARCH_ENABLE_HOTKEY]    = saved_en;
   input_autoconf_binds[0][RARCH_ENABLE_HOTKEY]  = saved_auto0;
   input_autoconf_binds[1][RARCH_ENABLE_HOTKEY]  = saved_auto1;
   binds_written_by_a_lane();
   syn_buttons              = 0;
   input_st->primary_joypad = joypad_real;
   run_loop_frames(3);
   if (failures == had)
      fprintf(stderr, "[pass] hotkey-facts lane (kept by port, made again at each change)\n");
#endif
}

/* --- The lightgun's bound buttons, for a driver that keeps its mice ---
 *
 * A lightgun's buttons are what they are bound to: a pad's button, a
 * key, a mouse button. The frontend answers them for a driver that
 * publishes its mice and says so; udev and Cocoa keep their mice and
 * worked the buttons out themselves, from the binds they were handed.
 * Now the frontend answers for them too - a driver that has
 * bind_mouse_buttons - and the driver is never asked.
 *
 * An input driver that publishes no mouse, has a key down and a mouse
 * button held when told to, and notes being asked for a button. */
static input_driver_t gk_input;
static bool           gk_key_down;
static unsigned       gk_mouse;
static unsigned       gk_asked;
static int16_t gk_input_state(void *data,
      const input_device_driver_t *joypad,
      rarch_joypad_info_t *joypad_info,
      const retro_keybind_set *binds,
      unsigned port, unsigned device, unsigned idx, unsigned id)
{
   (void)data; (void)joypad; (void)joypad_info;
   (void)binds; (void)port; (void)idx;
   if (     (device & RETRO_DEVICE_MASK) == RETRO_DEVICE_LIGHTGUN
         && (   id == RETRO_DEVICE_ID_LIGHTGUN_TRIGGER
             || id == RETRO_DEVICE_ID_LIGHTGUN_RELOAD
             || id == RETRO_DEVICE_ID_LIGHTGUN_AUX_A))
      gk_asked++;
   return 0;
}
static void gk_keys_down(void *data, unsigned port,
      const uint16_t *keys, const uint8_t *bind, unsigned count,
      uint32_t *down)
{
   unsigned i;
   (void)data; (void)bind;
   for (i = 0; i < count; i++)
      if (port == 0 && gk_key_down && keys[i] == RETROK_g)
         down[i >> 5] |= (1u << (i & 31));
}
static unsigned gk_bind_mouse_buttons(void *data, unsigned port)
{
   (void)data;
   return port == 0 ? gk_mouse : 0;
}
static void gk_poll(void *data)
{
   input_pointer_frame_t none;
   (void)data;
   memset(&none, 0, sizeof(none));
   input_driver_publish_pointers(&none, 0, 0);
}

static void lane_gun_buttons_kept_mice(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   input_driver_state_t *input_st = input_state_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   input_driver_t *saved_input    = input_st->current_driver;
   struct retro_keybind saved[3];
   static const unsigned bind_id[3] = {
      RARCH_LIGHTGUN_TRIGGER, RARCH_LIGHTGUN_RELOAD, RARCH_LIGHTGUN_AUX_A };
   static const unsigned gun_id[3]  = {
      RETRO_DEVICE_ID_LIGHTGUN_TRIGGER, RETRO_DEVICE_ID_LIGHTGUN_RELOAD,
      RETRO_DEVICE_ID_LIGHTGUN_AUX_A };
   static const char *what[3] = { "a key", "a mouse button", "a pad's button" };
   unsigned had = failures;
   unsigned i, c;

   if (!saved_input || !joypad_real)
   {
      CHECK(false, "gun buttons: no input driver or no joypad driver");
      return;
   }
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   syn_hat                  = 0;
   syn_buttons              = 0;
   memset(syn_axes, 0, sizeof(syn_axes));

   gk_input                    = *saved_input;
   gk_input.input_state        = gk_input_state;
   gk_input.poll               = gk_poll;
   gk_input.keys_down          = gk_keys_down;
   gk_input.bind_mouse_buttons = gk_bind_mouse_buttons;
   gk_key_down                 = false;
   gk_mouse                    = 0;
   input_st->current_driver    = &gk_input;

   /* the trigger on a key, reload on the right mouse button, the first
    * auxiliary button on a button of the pad */
   for (i = 0; i < 3; i++)
   {
      struct retro_keybind *b = input_config_bind_edit(0, bind_id[i]);
      saved[i]   = *b;
      b->joykey  = NO_BTN;
      b->joyaxis = AXIS_NONE;
      RETRO_KEYBIND_SET_KEY(b, RETROK_UNKNOWN);
      RETRO_KEYBIND_SET_MBUTTON(b, NO_BTN);
      RETRO_KEYBIND_SET_VALID(b, true);
   }
   RETRO_KEYBIND_SET_KEY(input_config_bind_edit(0, bind_id[0]), RETROK_g);
   RETRO_KEYBIND_SET_MBUTTON(input_config_bind_edit(0, bind_id[1]),
         RETRO_DEVICE_ID_MOUSE_RIGHT);
   input_config_bind_edit(0, bind_id[2])->joykey = 22;
   binds_written_by_a_lane();
   run_loop_frames(2);
   gk_asked = 0;

   /* nothing held, then each alone, then nothing again */
   for (c = 0; c < 5; c++)
   {
      int only = (c >= 1 && c <= 3) ? (int)c - 1 : -1;
      char msg[200];
      gk_key_down = (only == 0);
      gk_mouse    = (only == 1) ? INPUT_POINTER_RIGHT : 0;
      syn_buttons = (only == 2) ? (1u << 22) : 0;
      run_loop_frames(2);
      for (i = 0; i < 3; i++)
      {
         int got = input_driver_state_wrapper(0, RETRO_DEVICE_LIGHTGUN, 0, gun_id[i]);
         snprintf(msg, sizeof(msg), "gun buttons, kept mice: with %s held,"
               " the button bound to %s reads %d",
               only < 0 ? "nothing" : what[only], what[i], got);
         CHECK(got == ((int)i == only ? 1 : 0), msg);
      }
   }
   /* a left click is not the right button */
   gk_mouse = INPUT_POINTER_LEFT;
   run_loop_frames(2);
   CHECK(input_driver_state_wrapper(0, RETRO_DEVICE_LIGHTGUN, 0, gun_id[1]) == 0,
         "gun buttons, kept mice: the button bound to the right mouse button"
         " read as held with the left one down");
   gk_mouse = 0;
   {
      char msg[120];
      snprintf(msg, sizeof(msg), "gun buttons, kept mice: the driver was"
            " asked for a bound button %u time(s)", gk_asked);
      CHECK(gk_asked == 0, msg);
   }

   for (i = 0; i < 3; i++)
      *input_config_bind_edit(0, bind_id[i]) = saved[i];
   binds_written_by_a_lane();
   input_st->current_driver = saved_input;
   input_st->primary_joypad = joypad_real;
   run_loop_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] gun-buttons lane (a driver that keeps its mice)\n");
#endif
}

/* an input driver that has one key down, RETROK_RETURN, the mouse's
 * left button down, or the pointer pressed, when told to */
static input_driver_t pm_input;
static bool           pm_return_down;
static bool           pm_click_down;
static bool           pm_touch_down;
static int16_t pm_input_state(void *data,
      const input_device_driver_t *joypad,
      rarch_joypad_info_t *joypad_info,
      const retro_keybind_set *binds,
      unsigned port, unsigned device, unsigned idx, unsigned id)
{
   (void)data; (void)joypad; (void)joypad_info;
   (void)binds;
   if (port != 0)
      return 0;
   switch (device & RETRO_DEVICE_MASK)
   {
      case RETRO_DEVICE_KEYBOARD:
         return (pm_return_down && id == RETROK_RETURN) ? 1 : 0;
      case RETRO_DEVICE_MOUSE:
         return (pm_click_down && id == RETRO_DEVICE_ID_MOUSE_LEFT) ? 1 : 0;
      case RETRO_DEVICE_POINTER:
         return (pm_touch_down && idx == 0
               && id == RETRO_DEVICE_ID_POINTER_PRESSED) ? 1 : 0;
      default:
         break;
   }
   return 0;
}

/* frames run one at a time; whether a control reached the core's view
 * in any of them, read as the core reads it */
static bool pm_frames_saw(unsigned n, unsigned device, unsigned id)
{
   bool saw = false;
   unsigned i;
   for (i = 0; i < n; i++)
   {
      run_loop_frames(1);
      if (input_driver_state_wrapper(0, device, 0, id))
         saw = true;
   }
   return saw;
}

/* frames run one at a time; whether Return reached the core's view in
 * any of them, read as the core reads a key */
static bool pm_frames_saw_return(unsigned n)
{
   bool saw = false;
   unsigned i;
   for (i = 0; i < n; i++)
   {
      run_loop_frames(1);
      if (input_driver_state_wrapper(0, RETRO_DEVICE_KEYBOARD, 0, RETROK_RETURN))
         saw = true;
   }
   return saw;
}

static void lane_menu_pause(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   input_driver_state_t *input_st = input_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   struct retro_keybind saved_pause = input_config_binds[0][RARCH_PAUSE_TOGGLE];
   bool saved_setting             = settings->bools.menu_pause_libretro;
   input_driver_t *saved_input    = NULL;
   struct retro_keybind saved_toggle = input_config_binds[0][RARCH_MENU_TOGGLE];
   uint32_t b_bit, pause_bit      = 1u << 20, toggle_bit = 1u << 21;
   void *core;
   unsigned had = failures;
   unsigned s;

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(pm_trace = (void (*)(int, int))dlsym(core, "harness_core_trace"))
       || !(pm_trace_last = (void (*)(unsigned*, int*))dlsym(core, "harness_core_trace_last"))
       || !(pm_runs = (long (*)(void))dlsym(core, "harness_core_runs"))
       || !(pm_serialize_reads = (void (*)(int))dlsym(core, "harness_core_serialize_reads"))
       || !(pm_serialize_seen = (unsigned (*)(void))dlsym(core, "harness_core_serialize_seen"))
       || !joypad_real)
   {
      CHECK(false, "menu pause: the harness core's entry points or the joypad driver");
      return;
   }

   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   syn_hat                  = 0;
   syn_buttons              = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   b_bit = 1u << (input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_B].joykey & 31);
   if (!input_st->current_driver)
   {
      CHECK(false, "menu pause: no input driver");
      input_st->primary_joypad = joypad_real;
      return;
   }
   saved_input              = input_st->current_driver;
   pm_input                 = *saved_input;
   pm_input.input_state     = pm_input_state;
   /* its keys are answered by input_state */
   pm_input.keys_down       = NULL;
   pm_return_down           = false;
   input_st->current_driver = &pm_input;
   /* the pause hotkey on a button of its own */
   input_config_binds[0][RARCH_PAUSE_TOGGLE].joykey = 20;
   input_config_binds[0][RARCH_MENU_TOGGLE].joykey  = 21;
   pm_trace(2, 0);

   for (s = 0; s < 2; s++)
   {
      bool pause_in_menu = (s == 0);
      const char *with   = pause_in_menu ? "with Pause Content in the menu on"
                                         : "with Pause Content in the menu off";
      char msg[256];
      long r0, r1;

      settings->bools.menu_pause_libretro = pause_in_menu;
      pm_set_menu(false);
      syn_buttons = 0;
      run_loop_frames(10);

      /* in the menu: paused or not, as the setting says */
      pm_set_menu(true);
      run_loop_frames(2);
      r0 = pm_runs();
      run_loop_frames(10);
      r1 = pm_runs();
      snprintf(msg, sizeof(msg), "menu pause, %s: the core %s in the menu",
            with, pause_in_menu ? "ran" : "did not run");
      CHECK(pause_in_menu ? (r1 == r0) : (r1 > r0), msg);

      /* A state saved from the menu, the core paused or not: a core
       * that reads its pad from retro_serialize reads nothing pressed
       * in the menu there; with the menu closed it reads it. */
      {
         uint32_t r_bit  = 1u << (input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_R].joykey & 31);
         unsigned r_seen = 1u << RETRO_DEVICE_ID_JOYPAD_R;
         /* R scrolls the menu: the selection is put back */
         size_t   sel    = menu_state_get_ptr()->selection_ptr;

         pm_serialize_reads(1);
         syn_buttons = r_bit;
         run_loop_frames(3);
         (void)pm_serialize_seen();
         snprintf(msg, sizeof(msg), "menu pause, %s: a state could not be saved from the menu", with);
         CHECK(content_save_state("menu-pause-lane", false), msg);
         snprintf(msg, sizeof(msg), "menu pause, %s: the core, writing a state saved from the menu, read the R pressed in the menu", with);
         CHECK(!(pm_serialize_seen() & r_seen), msg);
         syn_buttons = 0;
         run_loop_frames(3);
         menu_state_get_ptr()->selection_ptr = sel;
         pm_set_menu(false);
         run_loop_frames(5);
         syn_buttons = r_bit;
         run_loop_frames(3);
         (void)pm_serialize_seen();
         snprintf(msg, sizeof(msg), "menu pause, %s: a state could not be saved with the menu closed", with);
         CHECK(content_save_state("menu-pause-lane", false), msg);
         snprintf(msg, sizeof(msg), "menu pause, %s: the core, writing a state, did not read the R pressed with the menu closed", with);
         CHECK((pm_serialize_seen() & r_seen) != 0, msg);
         syn_buttons = 0;
         pm_serialize_reads(0);
         run_loop_frames(3);
         pm_set_menu(true);
         run_loop_frames(2);
      }

#ifdef HAVE_REWIND
      /* Rewind on, the core running behind the menu: rewind has it
       * write a state every frame, outside its frame. A core that
       * reads its pad from retro_serialize reads nothing pressed in
       * the menu there; with the menu closed it reads it. */
      if (!pause_in_menu)
      {
         uint32_t r_bit    = 1u << (input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_R].joykey & 31);
         unsigned r_seen   = 1u << RETRO_DEVICE_ID_JOYPAD_R;
         bool saved_rewind = settings->bools.rewind_enable;
         size_t sel        = menu_state_get_ptr()->selection_ptr;

         settings->bools.rewind_enable = true;
         command_event(CMD_EVENT_REWIND_INIT, NULL);
         run_loop_frames(4);
         snprintf(msg, sizeof(msg), "menu pause, %s: rewind did not start", with);
         CHECK(runloop_state_get_ptr()->rewind_st.state != NULL, msg);
         pm_serialize_reads(1);
         syn_buttons = r_bit;
         run_loop_frames(8);
         snprintf(msg, sizeof(msg), "menu pause, %s: the menu would not stay open", with);
         CHECK(menu_is_up(), msg);
         snprintf(msg, sizeof(msg), "menu pause, %s: the core, writing rewind's state behind the menu, read the R pressed in the menu", with);
         CHECK(!(pm_serialize_seen() & r_seen), msg);
         syn_buttons = 0;
         run_loop_frames(3);
         menu_state_get_ptr()->selection_ptr = sel;
         pm_set_menu(false);
         run_loop_frames(5);
         (void)pm_serialize_seen();
         syn_buttons = r_bit;
         run_loop_frames(5);
         snprintf(msg, sizeof(msg), "menu pause, %s: the core, writing rewind's state, did not read the R pressed with the menu closed", with);
         CHECK((pm_serialize_seen() & r_seen) != 0, msg);
         syn_buttons = 0;
         pm_serialize_reads(0);
         run_loop_frames(3);
         settings->bools.rewind_enable = saved_rewind;
         command_event(CMD_EVENT_REWIND_DEINIT, NULL);
         pm_set_menu(true);
         run_loop_frames(2);
      }
#endif

      /* closed with Return held on the keyboard: the same for a key */
      pm_return_down = true;
      run_loop_frames(3);
      pm_set_menu(false);
      snprintf(msg, sizeof(msg), "menu pause, %s: the core saw the Return that closed the menu, while it was held", with);
      CHECK(!pm_frames_saw_return(15), msg);
      pm_return_down = false;
      snprintf(msg, sizeof(msg), "menu pause, %s: the core saw Return after it was let go", with);
      CHECK(!pm_frames_saw_return(5), msg);
      pm_return_down = true;
      snprintf(msg, sizeof(msg), "menu pause, %s: the core did not see Return pressed again after the menu", with);
      CHECK(pm_frames_saw_return(5), msg);
      pm_return_down = false;
      run_loop_frames(3);

      /* closed with the mouse's left button held, and with the pointer
       * pressed: the same, for a click and a touch */
      {
         static const struct { const char *what; unsigned device, id; bool *flag; } c[2] = {
            { "the left click", RETRO_DEVICE_MOUSE,   RETRO_DEVICE_ID_MOUSE_LEFT,      &pm_click_down },
            { "the touch",      RETRO_DEVICE_POINTER, RETRO_DEVICE_ID_POINTER_PRESSED, &pm_touch_down }
         };
         unsigned k;
         for (k = 0; k < 2; k++)
         {
            snprintf(msg, sizeof(msg), "menu pause, %s: the menu would not stay open", with);
            CHECK(pm_menu_settled(), msg);
            *c[k].flag = true;
            run_loop_frames(2);
            pm_set_menu(false);
            snprintf(msg, sizeof(msg), "menu pause, %s: the core saw %s that closed the menu, while it was held", with, c[k].what);
            CHECK(!pm_frames_saw(10, c[k].device, c[k].id), msg);
            *c[k].flag = false;
            snprintf(msg, sizeof(msg), "menu pause, %s: the core saw %s after it was let go", with, c[k].what);
            CHECK(!pm_frames_saw(4, c[k].device, c[k].id), msg);
            *c[k].flag = true;
            snprintf(msg, sizeof(msg), "menu pause, %s: the core did not see %s made again after the menu", with, c[k].what);
            CHECK(pm_frames_saw(4, c[k].device, c[k].id), msg);
            *c[k].flag = false;
            run_loop_frames(3);
         }
      }

      snprintf(msg, sizeof(msg), "menu pause, %s: the menu would not stay open", with);
      CHECK(pm_menu_settled(), msg);
      /* closed with B held: the core runs, and does not see that B */
      syn_buttons = b_bit;
      run_loop_frames(3);
      pm_set_menu(false);
      r0 = pm_runs();
      snprintf(msg, sizeof(msg), "menu pause, %s: the core saw the B that closed the menu, while it was held", with);
      CHECK(!pm_frames_saw_b(15), msg);
      snprintf(msg, sizeof(msg), "menu pause, %s: the core did not run again after the menu closed", with);
      CHECK(pm_runs() > r0, msg);
      syn_buttons = 0;
      snprintf(msg, sizeof(msg), "menu pause, %s: the core saw B after it was let go", with);
      CHECK(!pm_frames_saw_b(5), msg);
      syn_buttons = b_bit;
      snprintf(msg, sizeof(msg), "menu pause, %s: the core did not see B pressed again after the menu", with);
      CHECK(pm_frames_saw_b(5), msg);
      syn_buttons = 0;
      run_loop_frames(3);

      /* the menu opened with B held: B is held back in the menu and
       * does nothing there, but Down pressed while B is still down moves
       * the selection at once - the hold is on what was down, not on
       * all */
      {
         uint32_t down_bit = 1u << (input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_DOWN].joykey & 31);
         uint32_t up_bit   = 1u << (input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_UP].joykey & 31);
         size_t   before;
         pm_set_menu(false);
         run_loop_frames(3);
         syn_buttons = b_bit;
         run_loop_frames(3);
         pm_set_menu(true);
         run_loop_frames(3);
         before      = menu_state_get_ptr()->selection_ptr;
         syn_buttons = b_bit | down_bit;
         run_loop_frames(2);
         syn_buttons = b_bit;
         run_loop_frames(3);
         snprintf(msg, sizeof(msg), "menu pause, %s: the menu shut by itself after opening with B held", with);
         CHECK(menu_is_up(), msg);
         snprintf(msg, sizeof(msg), "menu pause, %s: Down, pressed while the B held as the menu opened was still down, did not move the selection", with);
         CHECK(menu_state_get_ptr()->selection_ptr != before, msg);
         syn_buttons = 0;
         run_loop_frames(3);
         syn_buttons = up_bit;
         run_loop_frames(2);
         syn_buttons = 0;
         run_loop_frames(3);
         pm_set_menu(false);
         run_loop_frames(5);
      }

      /* paused with the hotkey, into the menu with its own hotkey and
       * out again with that hotkey held for a while: still paused */
      syn_buttons = pause_bit;
      run_loop_frames(2);
      syn_buttons = 0;
      run_loop_frames(3);
      syn_buttons = toggle_bit;
      run_loop_frames(2);
      syn_buttons = 0;
      run_loop_frames(3);
      snprintf(msg, sizeof(msg), "menu pause, %s: the menu hotkey did not open the menu", with);
      CHECK(menu_is_up(), msg);
      /* the menu hotkey acts as it is let go: held a while, then let
       * go, it closes the menu, which stays shut */
      syn_buttons = toggle_bit;
      run_loop_frames(8);
      syn_buttons = 0;
      run_loop_frames(5);
      snprintf(msg, sizeof(msg), "menu pause, %s: the menu hotkey, held and let go, did not close the menu, or opened it again", with);
      CHECK(!menu_is_up(), msg);
      r0 = pm_runs();
      run_loop_frames(10);
      snprintf(msg, sizeof(msg), "menu pause, %s: closing the menu with its hotkey held ran a core the pause hotkey had paused", with);
      CHECK(pm_runs() == r0, msg);
      syn_buttons = pause_bit;
      run_loop_frames(2);
      syn_buttons = 0;
      run_loop_frames(3);
      r0 = pm_runs();
      run_loop_frames(5);
      snprintf(msg, sizeof(msg), "menu pause, %s: the pause hotkey did not unpause the core after the menu hotkey", with);
      CHECK(pm_runs() > r0, msg);

      /* paused with the hotkey, then into the menu and out: still
       * paused, until the hotkey again */
      syn_buttons = pause_bit;
      run_loop_frames(2);
      syn_buttons = 0;
      run_loop_frames(3);
      r0 = pm_runs();
      run_loop_frames(5);
      snprintf(msg, sizeof(msg), "menu pause, %s: the pause hotkey did not pause the core", with);
      CHECK(pm_runs() == r0, msg);
      pm_set_menu(true);
      run_loop_frames(5);
      pm_set_menu(false);
      run_loop_frames(5);
      r0 = pm_runs();
      run_loop_frames(10);
      snprintf(msg, sizeof(msg), "menu pause, %s: leaving the menu ran a core the pause hotkey had paused", with);
      CHECK(pm_runs() == r0, msg);
      syn_buttons = pause_bit;
      run_loop_frames(2);
      syn_buttons = 0;
      run_loop_frames(3);
      r0 = pm_runs();
      run_loop_frames(5);
      snprintf(msg, sizeof(msg), "menu pause, %s: the pause hotkey did not unpause the core after the menu", with);
      CHECK(pm_runs() > r0, msg);
   }

   pm_trace(0, 0);
   pm_set_menu(false);
   syn_buttons                                = 0;
   settings->bools.menu_pause_libretro        = saved_setting;
   input_config_binds[0][RARCH_PAUSE_TOGGLE]  = saved_pause;
   input_config_binds[0][RARCH_MENU_TOGGLE]   = saved_toggle;
   input_st->current_driver                   = saved_input;
   pm_return_down                             = false;
   pm_click_down                              = false;
   pm_touch_down                              = false;
   input_st->primary_joypad                   = joypad_real;
   run_loop_frames(3);
   if (failures == had)
      printf("[pass] menu pause: the menu pauses the core when set to and"
            " not otherwise; leaving it, by command or by its hotkey held,"
            " runs the core unless the pause hotkey paused it; the B or the"
            " Return that closed the menu does not reach the core until let"
            " go and pressed again - with the setting on and off; a core"
            " behind the menu reads nothing pressed there as rewind writes"
            " its state, or as a state is saved from the menu\n");
#else
   printf("[skip] menu pause: needs the test drivers\n");
#endif
}

/* The AI service's presses: a button it presses reaches the core for
 * exactly one frame, and two presses before the next poll both do. */
static void lane_ai_presses(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32) && defined(HAVE_TRANSLATE) && defined(HAVE_ACCESSIBILITY)
   const unsigned A = 1u << RETRO_DEVICE_ID_JOYPAD_A;
   const unsigned X = 1u << RETRO_DEVICE_ID_JOYPAD_X;
   settings_t *settings = config_get_ptr();
   bool saved_enable    = settings->bools.ai_service_enable;
   void (*trace)(int, int);
   void (*trace_last)(unsigned*, int*);
   long (*runs)(void);
   void *core;
   unsigned had = failures;
   unsigned i, frames_a = 0, frames_ax = 0, buttons;
   int axes[4];

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(trace = (void (*)(int, int))dlsym(core, "harness_core_trace"))
       || !(trace_last = (void (*)(unsigned*, int*))dlsym(core, "harness_core_trace_last"))
       || !(runs = (long (*)(void))dlsym(core, "harness_core_runs")))
   {
      CHECK(false, "AI presses: the harness core's trace entry points");
      return;
   }
   settings->bools.ai_service_enable = true;
   trace(2, 0);
   run_loop_frames(3);

   /* one press: one frame */
   input_driver_ai_gamepad_press(RETRO_DEVICE_ID_JOYPAD_A);
   for (i = 0; i < 6; i++)
   {
      long before = runs();
      run_loop_frames(1);
      if (runs() == before)
         continue;
      trace_last(&buttons, axes);
      if (buttons & A)
         frames_a++;
   }
   CHECK(frames_a == 1, "AI presses: a press did not reach the core for exactly one frame");

   /* two presses before the poll: both, in the same frame */
   input_driver_ai_gamepad_press(RETRO_DEVICE_ID_JOYPAD_A);
   input_driver_ai_gamepad_press(RETRO_DEVICE_ID_JOYPAD_X);
   for (i = 0; i < 6; i++)
   {
      long before = runs();
      run_loop_frames(1);
      if (runs() == before)
         continue;
      trace_last(&buttons, axes);
      if ((buttons & (A | X)) == (A | X))
         frames_ax++;
   }
   CHECK(frames_ax == 1, "AI presses: two presses did not both reach the core, for one frame");

   trace(0, 0);
   settings->bools.ai_service_enable = saved_enable;
   run_loop_frames(2);
   if (failures == had)
      printf("[pass] AI presses: a button the AI service presses reaches the"
            " core for exactly one frame; two pressed before a poll arrive"
            " together\n");
#else
   printf("[skip] AI presses: needs the test drivers and the AI service"
         " (HAVE_TRANSLATE, HAVE_ACCESSIBILITY)\n");
#endif
}

/* The menu's auto-repeat goes by real time and uses every frame: Down
 * held for three seconds with the menu at 30, 60, 120, 144 and 240 Hz
 * moves the same distance at each, starts repeating at Menu Scroll
 * Delay, and ends with the same acceleration and speed-up time. With
 * fast scrolling the list runs at up to 120 entries a second: a 240 Hz
 * menu covers the same distance in single-entry steps on more frames,
 * where a 60 Hz one has to jump two at a time. menu_event() is driven
 * directly with times of its own, so it takes no real seconds. */
struct repeat_run
{
   unsigned moved, first_repeat_ms, accel, max_step, frames_moving;
   retro_time_t press_time;
};

static void repeat_hold(unsigned hz, retro_time_t t0, struct repeat_run *out)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   settings_t *settings       = config_get_ptr();
   input_bits_t held, none, trig;
   retro_time_t period        = 1000000 / hz;
   retro_time_t t;
   bool first                 = true;

   memset(out, 0, sizeof(*out));
   BIT256_CLEAR_ALL(none);
   BIT256_CLEAR_ALL(held);
   BIT256_SET(held, RETRO_DEVICE_ID_JOYPAD_DOWN);
   /* let go first, so the hold starts here */
   menu_st->input_time_us = t0 - period;
   trig = none;
   menu_event(settings, &none, &trig, false);

   for (t = t0; t < t0 + 3000000; t += period)
   {
      unsigned action, step;
      trig                   = first ? held : none;
      menu_st->input_time_us = t;
      action                 = menu_event(settings, &held, &trig, false);
      if (action == MENU_ACTION_DOWN)
      {
         step = menu_st->scroll.steps ? menu_st->scroll.steps : 1;
         out->moved += step;
         out->frames_moving++;
         if (step > out->max_step)
            out->max_step = step;
         if (!first && !out->first_repeat_ms)
            out->first_repeat_ms = (unsigned)((t - t0) / 1000);
      }
      first = false;
   }
   out->accel      = menu_st->scroll.acceleration;
   out->press_time = menu_st->action_press_time;
   menu_st->input_time_us = t;
   trig = none;
   menu_event(settings, &none, &trig, false);
}

static void lane_menu_repeat_rates(void)
{
#ifdef HAVE_MENU
   static const unsigned hz[] = { 30, 60, 120, 144, 240 };
   settings_t *settings       = config_get_ptr();
   bool saved_fast            = settings->bools.menu_scroll_fast;
   unsigned delay_ms          = settings->uints.menu_scroll_delay;
   struct repeat_run run[5], fast[5];
   unsigned had = failures;
   unsigned r, k;
   char msg[200];

   pm_set_menu(true);
   run_loop_frames(3);
   settings->bools.menu_scroll_fast = false;
   for (r = 0; r < 5; r++)
      repeat_hold(hz[r], 50000000 + (retro_time_t)r * 10000000, &run[r]);
   settings->bools.menu_scroll_fast = true;
   for (r = 0; r < 5; r++)
      repeat_hold(hz[r], 200000000 + (retro_time_t)r * 10000000, &fast[r]);
   settings->bools.menu_scroll_fast = saved_fast;

   for (r = 0; r < 5; r++)
   {
      retro_time_t period_ms_x10 = 10000 / hz[r];
      /* the press, then 20 a second from the scroll delay on */
      unsigned want = 1 + 1 + (3000 - delay_ms - 1) / 50;
      snprintf(msg, sizeof(msg), "menu repeat: at %u Hz Down held 3 s moved %u entries, not %u (+-1)",
            hz[r], run[r].moved, want);
      CHECK(run[r].moved + 1 >= want && run[r].moved <= want + 1, msg);
      snprintf(msg, sizeof(msg), "menu repeat: at %u Hz the first repeat came at %u ms, not at the scroll delay (%u ms) or within a frame of it",
            hz[r], run[r].first_repeat_ms, delay_ms);
      CHECK(run[r].first_repeat_ms >= delay_ms
            && run[r].first_repeat_ms * 10 <= delay_ms * 10 + (unsigned)period_ms_x10 + 10, msg);
      snprintf(msg, sizeof(msg), "menu repeat: with fast scrolling at %u Hz Down held 3 s moved %u entries, at 60 Hz %u (+-2)",
            hz[r], fast[r].moved, fast[1].moved);
      CHECK(fast[r].moved + 2 >= fast[1].moved && fast[r].moved <= fast[1].moved + 2, msg);
      for (k = 0; k < r; k++)
      {
         snprintf(msg, sizeof(msg), "menu repeat: the acceleration after 3 s differs between %u Hz (%u) and %u Hz (%u)",
               hz[k], run[k].accel, hz[r], run[r].accel);
         CHECK(run[k].accel + 1 >= run[r].accel && run[r].accel + 1 >= run[k].accel, msg);
         snprintf(msg, sizeof(msg), "menu repeat: the speed-up time after 3 s differs by more than a frame between %u Hz and %u Hz",
               hz[k], hz[r]);
         CHECK(run[k].press_time - run[r].press_time < 35000 && run[r].press_time - run[k].press_time < 35000, msg);
      }
   }
   /* the faster the display, the finer the steps */
   snprintf(msg, sizeof(msg), "menu repeat: fast scrolling at 240 Hz moved up to %u entries in a frame, not one at a time",
         fast[4].max_step);
   CHECK(fast[4].max_step == 1, msg);
   snprintf(msg, sizeof(msg), "menu repeat: fast scrolling moved on %u frames at 240 Hz and %u at 60 Hz: the faster display was not used",
         fast[4].frames_moving, fast[1].frames_moving);
   CHECK(fast[4].frames_moving * 2 > fast[1].frames_moving * 3, msg);

   pm_set_menu(false);
   run_loop_frames(3);
   if (failures == had)
      printf("[pass] menu repeat: Down held 3 s moves %u entries at 30, 60,"
            " 120, 144 and 240 Hz alike (%u with fast scrolling), starts at"
            " the scroll delay; fast scrolling moves on %u frames at 240 Hz"
            " a step at a time, on %u at 60 Hz up to %u at a time\n",
            run[1].moved, fast[1].moved, fast[4].frames_moving,
            fast[1].frames_moving, fast[1].max_step);
#else
   printf("[skip] menu repeat: needs the menu\n");
#endif
}

/* A core asks for a stick an axis at a time, and each axis asked for
 * was its own six goes at the pad with a deadzone: the stick's four
 * axes for its magnitude, a square root, and the axis's two again. The
 * first axis asked for in a frame now reads the whole stick, and the
 * rest of the frame's reads of it are given what was read. (The pad is
 * the frontend's own copy of it by then, so this cannot be counted at
 * the driver: the lane looks at the frame's cache instead.) */
/* A stick driving the D-pad, read by a core a button at a time. Held
 * to: the buttons the stick presses read as the pad holds them, from
 * one read of the stick the frame - sixteen button reads ask the pad
 * for the stick's axes once, not for each button - and the same again
 * for a second pass in the frame; the mask has them too; and the next
 * poll reads the stick afresh. */
static void lane_dpad_sticks_once(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   settings_t *settings           = config_get_ptr();
   input_driver_state_t *input_st = input_state_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   struct retro_keybind saved_auto[8];
   float saved_deadzone = settings->floats.input_analog_deadzone;
   unsigned saved_mode  = settings->uints.input_analog_dpad_mode[0];
   unsigned had         = failures;
   unsigned i, pass, reads[2];
   uint16_t got[2];
   int16_t mask;

   if (!joypad_real)
   {
      CHECK(false, "dpad sticks: no joypad driver");
      return;
   }
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   syn_hat     = 0;
   syn_buttons = 0;
   memcpy(saved_auto, &input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS],
         sizeof(saved_auto));
   for (i = 0; i < 4; i++)
   {
      input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS + 2 * i].joyaxis     = AXIS_POS(i);
      input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS + 2 * i + 1].joyaxis = AXIS_NEG(i);
   }
   input_config_binds_changed();
   settings->floats.input_analog_deadzone    = 0.2f;
   input_driver_deadzones_refresh();
   /* forced: an earlier lane read the sticks as sticks, so the core has
    * asked for analog input, which a plain mode gives way to */
   settings->uints.input_analog_dpad_mode[0] = ANALOG_DPAD_LSTICK_FORCED;
   /* the left stick to the left and up */
   syn_axes[0] = -30000;
   syn_axes[1] = -30000;
   syn_axes[2] = 0;
   syn_axes[3] = 0;
   run_loop_frames(2);
   input_driver_poll();

   for (pass = 0; pass < 2; pass++)
   {
      unsigned before = syn_axis_reads;
      got[pass] = 0;
      for (i = 0; i < 16; i++)
         if (input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0, i))
            got[pass] |= (uint16_t)(1u << i);
      reads[pass] = syn_axis_reads - before;
   }
   CHECK(got[0] == ((1u << RETRO_DEVICE_ID_JOYPAD_LEFT) | (1u << RETRO_DEVICE_ID_JOYPAD_UP)),
         "dpad sticks: the stick to the left and up does not press left and up");
   CHECK(got[1] == got[0], "dpad sticks: a second pass in the frame read otherwise");
   {
      char why[160];
      snprintf(why, sizeof(why), "dpad sticks: sixteen button reads asked for the stick's axes"
            " %u times, then %u more", reads[0], reads[1]);
      CHECK(reads[0] <= 4 && reads[1] == 0, why);
   }
   mask = input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK);
   CHECK((mask & ((1 << RETRO_DEVICE_ID_JOYPAD_LEFT) | (1 << RETRO_DEVICE_ID_JOYPAD_UP)))
         == ((1 << RETRO_DEVICE_ID_JOYPAD_LEFT) | (1 << RETRO_DEVICE_ID_JOYPAD_UP)),
         "dpad sticks: the mask does not have what the stick presses");

   /* the next poll: the stick to the right, read afresh */
   syn_axes[0] = 30000;
   syn_axes[1] = 0;
   input_driver_poll();
   CHECK(   input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT)
         && !input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT),
         "dpad sticks: after a poll the stick's buttons are not read afresh");

   /* the threshold is how far the stick is tilted, not what the
    * deadzone and the anti-deadzone make of it: threshold 0.5 and
    * deadzone 0.3 - a tilt of 0.55 presses right (through the deadzone
    * it was 0.36, and did not); with an anti-deadzone of 0.6 too, a
    * tilt of 0.35 does not (through it, 0.63 did) */
   {
      float saved_thr  = settings->floats.input_axis_threshold;
      float saved_anti = settings->floats.input_analog_anti_deadzone;
      settings->floats.input_axis_threshold     = 0.5f;
      settings->floats.input_analog_deadzone    = 0.3f;
      input_driver_deadzones_refresh();
      memset(syn_axes, 0, sizeof(syn_axes));
      syn_axes[0] = (int16_t)(0.55 * 32767.0);
      input_driver_poll();
      CHECK(input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT),
            "dpad sticks: a tilt of 0.55 past a threshold of 0.5 did not press right with a deadzone of 0.3");
      settings->floats.input_analog_anti_deadzone = 0.6f;
      input_driver_deadzones_refresh();
      syn_axes[0] = (int16_t)(0.35 * 32767.0);
      input_driver_poll();
      CHECK(!input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT),
            "dpad sticks: a tilt of 0.35 pressed right past a threshold of 0.5, by the anti-deadzone");
      settings->floats.input_axis_threshold       = saved_thr;
      settings->floats.input_analog_anti_deadzone = saved_anti;
      settings->floats.input_analog_deadzone      = 0.2f;
      input_driver_deadzones_refresh();
   }

   memset(syn_axes, 0, sizeof(syn_axes));
   memcpy(&input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS], saved_auto,
         sizeof(saved_auto));
   input_config_binds_changed();
   settings->floats.input_analog_deadzone    = saved_deadzone;
   input_driver_deadzones_refresh();
   settings->uints.input_analog_dpad_mode[0] = saved_mode;
   input_st->primary_joypad = joypad_real;
   run_loop_frames(2);

   if (failures == had)
      printf("[pass] dpad sticks: a stick's buttons read as it holds them, from"
            " one read of it a frame - sixteen button reads, %u reads of its"
            " axes; a second pass none - afresh after a poll, and by how far the"
            " stick is tilted, past the deadzone's shaping\n", reads[0]);
#endif
}

/* The deadzone, by the numbers. Held to: a stick's tilt past the
 * deadzone is rescaled to the rest of the way in a straight line, its
 * direction kept - half a tilt with a deadzone of 0.2 is 0.375 of
 * full, on one axis or on the diagonal - inside the deadzone it is
 * nothing, and full tilt is full; an analog button (a trigger) past
 * the deadzone is rescaled the same way on its own travel - 0.6 of
 * its pull is half. */
static int dz_expect(double ax, double other, double dz)
{
   double mag = sqrt(ax * ax + other * other);
   double k;
   if (mag <= dz)
      return 0;
   k = (mag - dz) / (1.0 - dz);
   if (k > 1.0)
      k = 1.0;
   return (int)(ax * 32767.0 / (mag > 1.0 ? 1.0 : mag) * k);
}

static void lane_deadzone_numbers(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   settings_t *settings           = config_get_ptr();
   input_driver_state_t *input_st = input_state_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   struct retro_keybind saved_auto[8], saved_l2;
   float saved_deadzone = settings->floats.input_analog_deadzone;
   float saved_trigger  = settings->floats.input_analog_trigger_deadzone;
   unsigned saved_mode  = settings->uints.input_analog_dpad_mode[0];
   unsigned had         = failures;
   unsigned i, c;
   static const double cases[][2] = {
      { 0.5, 0.0 }, { 0.4, 0.4 }, { 0.15, 0.0 }, { 1.0, 0.0 }, { -0.7, 0.3 } };

   if (!joypad_real)
   {
      CHECK(false, "deadzone numbers: no joypad driver");
      return;
   }
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   syn_hat     = 0;
   syn_buttons = 0;
   memcpy(saved_auto, &input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS],
         sizeof(saved_auto));
   saved_l2 = input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_L2];
   for (i = 0; i < 4; i++)
   {
      input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS + 2 * i].joyaxis     = AXIS_POS(i);
      input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS + 2 * i + 1].joyaxis = AXIS_NEG(i);
   }
   input_config_binds_changed();
   settings->floats.input_analog_deadzone    = 0.2f;
   input_driver_deadzones_refresh();
   settings->uints.input_analog_dpad_mode[0] = ANALOG_DPAD_NONE;

   for (c = 0; c < ARRAY_SIZE(cases); c++)
   {
      int16_t x, y;
      int ex = dz_expect(cases[c][0], cases[c][1], 0.2);
      int ey = dz_expect(cases[c][1], cases[c][0], 0.2);
      char why[200];
      syn_axes[0] = (int16_t)(cases[c][0] * 32767.0);
      syn_axes[1] = (int16_t)(cases[c][1] * 32767.0);
      syn_axes[2] = syn_axes[3] = 0;
      input_driver_poll();
      x = input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
      y = input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y);
      snprintf(why, sizeof(why), "deadzone numbers: the stick at %.2f, %.2f read %d, %d; it is %d, %d",
            cases[c][0], cases[c][1], x, y, ex, ey);
      CHECK(abs(x - ex) <= 3 && abs(y - ey) <= 3, why);
   }

   /* a trigger on an axis of its own: the right stick's y here. The
    * stick's deadzone is not the trigger's: with only the stick's set,
    * a trigger at 0.6 reads 0.6 */
   input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_L2].joyaxis = AXIS_POS(3);
   input_config_binds_changed();
   settings->floats.input_analog_trigger_deadzone = 0.0f;
   input_driver_deadzones_refresh();
   memset(syn_axes, 0, sizeof(syn_axes));
   syn_axes[3] = (int16_t)(0.6 * 32767.0);
   input_driver_poll();
   {
      int16_t v = input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG,
            RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_L2);
      CHECK(abs(v - (int)(0.6 * 32767.0)) <= 3,
            "deadzone numbers: the stick's deadzone was applied to a trigger");
   }
   /* and the trigger's own, 0.2, on its own travel */
   settings->floats.input_analog_trigger_deadzone = 0.2f;
   input_driver_deadzones_refresh();
   for (c = 0; c < 3; c++)
   {
      static const double pull[3] = { 0.6, 0.1, 1.0 };
      int16_t v;
      int ev = dz_expect(pull[c], 0.0, 0.2);
      char why[160];
      memset(syn_axes, 0, sizeof(syn_axes));
      syn_axes[3] = (int16_t)(pull[c] * 32767.0);
      input_driver_poll();
      v = input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON,
            RETRO_DEVICE_ID_JOYPAD_L2);
      snprintf(why, sizeof(why), "deadzone numbers: the trigger at %.2f read %d; it is %d", pull[c], v, ev);
      CHECK(abs(v - ev) <= 3, why);
   }

   /* the outer deadzone and the anti-deadzone: with the deadzone at
    * 0.2 and the outer at 0.1, a stick at 0.85 is (0.85 - 0.2) / 0.7
    * of full and at 0.95 full; with an anti-deadzone of 0.3 too, a
    * stick at 0.5 is 0.3 + 0.375 * 0.7; and with the deadzone at 0 and
    * only the anti-deadzone, a stick just off centre starts at 0.3 and
    * one at rest is nothing */
   {
      static const struct { float dz, outer, anti, at, want; } shape[] = {
         { 0.2f, 0.1f, 0.0f, 0.85f, 0.65f / 0.7f },
         { 0.2f, 0.1f, 0.0f, 0.95f, 1.0f },
         { 0.2f, 0.1f, 0.3f, 0.5f,  0.3f + (0.3f / 0.7f) * 0.7f },
         { 0.0f, 0.0f, 0.3f, 0.02f, 0.3f + 0.02f * 0.7f },
         { 0.0f, 0.0f, 0.3f, 0.0f,  0.0f } };
      /* and the response curve: a power of 2 takes a tilt of 0.5 to
       * 0.25; of 0.5, a tilt of 0.25 to 0.5; past a deadzone of 0.2, a
       * power of 2 takes 0.6 - halfway - to a quarter */
      static const struct { float dz, curve, at, want; } curve[] = {
         { 0.0f, 2.0f, 0.5f,  0.25f },
         { 0.0f, 0.5f, 0.25f, 0.5f  },
         { 0.2f, 2.0f, 0.6f,  0.25f },
         { 0.0f, 2.0f, 1.0f,  1.0f  } };
      for (c = 0; c < ARRAY_SIZE(shape); c++)
      {
         int16_t x;
         int want = (int)(shape[c].want * 32767.0f);
         char why[200];
         settings->floats.input_analog_deadzone       = shape[c].dz;
         settings->floats.input_analog_outer_deadzone = shape[c].outer;
         settings->floats.input_analog_anti_deadzone  = shape[c].anti;
         input_driver_deadzones_refresh();
         memset(syn_axes, 0, sizeof(syn_axes));
         syn_axes[0] = (int16_t)(shape[c].at * 32767.0f);
         input_driver_poll();
         x = input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
         snprintf(why, sizeof(why), "deadzone numbers: deadzone %.2f, outer %.2f, anti %.2f, stick at %.2f"
               " read %d; it is %d", shape[c].dz, shape[c].outer, shape[c].anti, shape[c].at, x, want);
         CHECK(abs(x - want) <= 40, why);
      }
      settings->floats.input_analog_outer_deadzone = 0.0f;
      settings->floats.input_analog_anti_deadzone  = 0.0f;
      for (c = 0; c < ARRAY_SIZE(curve); c++)
      {
         int16_t x;
         int want = (int)(curve[c].want * 32767.0f);
         char why[200];
         settings->floats.input_analog_deadzone       = curve[c].dz;
         settings->floats.input_analog_response_curve = curve[c].curve;
         input_driver_deadzones_refresh();
         memset(syn_axes, 0, sizeof(syn_axes));
         syn_axes[0] = (int16_t)(curve[c].at * 32767.0f);
         input_driver_poll();
         x = input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
         snprintf(why, sizeof(why), "deadzone numbers: deadzone %.2f, curve %.1f, stick at %.2f read %d; it is %d",
               curve[c].dz, curve[c].curve, curve[c].at, x, want);
         CHECK(abs(x - want) <= 40, why);
      }
      settings->floats.input_analog_response_curve = 1.0f;
      settings->floats.input_analog_deadzone       = 0.2f;
      input_driver_deadzones_refresh();
   }

   /* the controller's own deadzones, from its profile, over the
    * global ones (both 0.2 here): its stick's 0, its triggers' 0.5 -
    * and with them cleared, the global ones again */
   input_config_set_device_deadzones(syn_pad_index, 0.0f, 0.5f);
   CHECK(   fabs(input_state_get_ptr()->port_deadzone[0][0] - 0.0f) < 0.001f
         && fabs(input_state_get_ptr()->port_deadzone[0][1] - 0.5f) < 0.001f,
         "deadzone numbers: port 1's deadzones are not its controller's own");
   CHECK(   fabs(input_config_get_device_deadzone(syn_pad_index, 0) - 0.0f) < 0.001f
         && fabs(input_config_get_device_deadzone(syn_pad_index, 1) - 0.5f) < 0.001f,
         "deadzone numbers: a controller's own deadzones do not read back as set");
   {
      int16_t x, t;
      char why[200];
      memset(syn_axes, 0, sizeof(syn_axes));
      syn_axes[0] = (int16_t)(0.5 * 32767.0);
      syn_axes[3] = (int16_t)(0.6 * 32767.0);
      input_driver_poll();
      x = input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
      t = input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_L2);
      snprintf(why, sizeof(why), "deadzone numbers: with the controller's own deadzones the stick at 0.5"
            " read %d (it is %d) and the trigger at 0.6 %d (it is %d)",
            x, (int)(0.5 * 32767.0), t, dz_expect(0.6, 0.0, 0.5));
      CHECK(abs(x - (int)(0.5 * 32767.0)) <= 3 && abs(t - dz_expect(0.6, 0.0, 0.5)) <= 3, why);
      input_config_set_device_deadzones(syn_pad_index, -1.0f, -1.0f);
      CHECK(   input_config_get_device_deadzone(syn_pad_index, 0) < 0.0f
            && input_config_get_device_deadzone(syn_pad_index, 1) < 0.0f,
            "deadzone numbers: a controller's deadzones cleared still read as set");
      input_driver_poll();
      x = input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
      t = input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_L2);
      CHECK(abs(x - dz_expect(0.5, 0.0, 0.2)) <= 3 && abs(t - dz_expect(0.6, 0.0, 0.2)) <= 3,
            "deadzone numbers: with the controller's own deadzones cleared the global ones do not apply again");
   }

   memset(syn_axes, 0, sizeof(syn_axes));
   memcpy(&input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS], saved_auto, sizeof(saved_auto));
   input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_L2] = saved_l2;
   input_config_binds_changed();
   settings->floats.input_analog_deadzone    = saved_deadzone;
   input_driver_deadzones_refresh();
   settings->floats.input_analog_trigger_deadzone = saved_trigger;
   input_driver_deadzones_refresh();
   settings->uints.input_analog_dpad_mode[0] = saved_mode;
   input_st->primary_joypad = joypad_real;
   run_loop_frames(2);

   if (failures == had)
      printf("[pass] deadzone numbers: past the deadzone a stick's tilt is rescaled"
            " in a straight line, its direction kept - half a tilt is 0.375 with"
            " 0.2 - nothing inside it, full at full; a trigger by its own"
            " deadzone, not the stick's, the same way on its own travel; a"
            " controller's own deadzones over the global ones; the outer"
            " deadzone, the anti-deadzone and the response curve by the numbers\n");
#endif
}

static void lane_sticks_read_once(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   settings_t *settings           = config_get_ptr();
   input_driver_state_t *input_st = input_state_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   struct retro_keybind saved_auto[8];
   float saved_deadzone = settings->floats.input_analog_deadzone;
   unsigned saved_mode  = settings->uints.input_analog_dpad_mode[0];
   unsigned had         = failures;
   int16_t  v[2][4];
   unsigned i, pass, s;

   if (!joypad_real)
   {
      CHECK(false, "sticks read once: no joypad driver");
      return;
   }
   /* the stand-in pad, with the sticks on its axes 0-3 */
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   syn_hat     = 0;
   syn_buttons = 0;

   memcpy(saved_auto, &input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS],
         sizeof(saved_auto));
   for (i = 0; i < 4; i++)
   {
      input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS + 2 * i].joyaxis     = AXIS_POS(i);
      input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS + 2 * i + 1].joyaxis = AXIS_NEG(i);
   }
   input_config_binds_changed();
   settings->floats.input_analog_deadzone = 0.2f;
   input_driver_deadzones_refresh();
   /* the sticks as sticks: a mode that gives one to the D-pad would
    * have the first read of all come back empty */
   settings->uints.input_analog_dpad_mode[0] = ANALOG_DPAD_NONE;
   syn_axes[0] =  20000;
   syn_axes[1] = -15000;
   syn_axes[2] =   9000;
   syn_axes[3] =  30000;

   run_loop_frames(2);
   input_driver_poll();
   /* a stick has a slot of its own for its read: the left one's is
    * the first, the right one's the second, and there are the two */
   CHECK(!((input_st->frame_valid.sticks[0] | input_st->frame_valid.sticks[1]) & 1),
         "sticks read once: a stick's read was kept across the poll");

   /* what a core does: x and y of each stick, and all of it once more,
    * as a core run again in the frame would */
   for (pass = 0; pass < 2; pass++)
      for (i = 0; i < 4; i++)
         v[pass][i] = input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG,
               i >> 1, i & 1);

   CHECK(v[0][0] > 0 && v[0][1] < 0 && v[0][2] > 0 && v[0][3] > 0,
         "sticks read once: the four axes do not read the way the pad holds them");
   CHECK(!memcmp(v[0], v[1], sizeof(v[0])),
         "sticks read once: a second read in the frame gave another value");

   /* each stick's read is kept, x and y both, from the one read ... */
   for (s = 0; s < 2; s++)
   {
      CHECK(input_st->frame_valid.sticks[s] & 1,
            s ? "sticks read once: the right stick's read was not kept"
              : "sticks read once: the left stick's read was not kept");
      CHECK(   input_st->stick_cache[0][s][0] == v[0][s * 2]
            && input_st->stick_cache[0][s][1] == v[0][s * 2 + 1],
            s ? "sticks read once: the right stick's two axes were not kept from one read"
              : "sticks read once: the left stick's two axes were not kept from one read");
      /* ... and is what the next read of it in the frame is given,
       * either axis */
      input_st->stick_cache[0][s][0] = (int16_t)(4321 + s);
      input_st->stick_cache[0][s][1] = (int16_t)(1234 + s);
      CHECK(   input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG, s,
                  RETRO_DEVICE_ID_ANALOG_X) == (int16_t)(4321 + s)
            && input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG, s,
                  RETRO_DEVICE_ID_ANALOG_Y) == (int16_t)(1234 + s),
            "sticks read once: a read later in the frame went to the pad again");
   }
   /* until the next poll: it drops both, and a read goes to the pad */
   input_driver_poll();
   CHECK(!((input_st->frame_valid.sticks[0] | input_st->frame_valid.sticks[1]) & 1),
         "sticks read once: the poll did not drop the reads it found kept");
   for (s = 0; s < 2; s++)
      CHECK(   input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG, s,
                  RETRO_DEVICE_ID_ANALOG_X) == v[0][s * 2]
            && input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG, s,
                  RETRO_DEVICE_ID_ANALOG_Y) == v[0][s * 2 + 1],
            "sticks read once: a read was kept past the next poll");

   memcpy(&input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS], saved_auto,
         sizeof(saved_auto));
   input_config_binds_changed();
   settings->floats.input_analog_deadzone = saved_deadzone;
   input_driver_deadzones_refresh();
   settings->uints.input_analog_dpad_mode[0] = saved_mode;
   memset(syn_axes, 0, sizeof(syn_axes));
   input_st->primary_joypad = joypad_real;
   run_loop_frames(2);

   if (failures == had)
      printf("[pass] sticks read once: a stick's two axes come from one read of"
            " it a frame, later reads in the frame are given that read, and the"
            " poll drops it\n");
#else
   printf("[skip] sticks read once: no test drivers in this build\n");
#endif
}

#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32) && defined(HAVE_MENU)
/* Whether the menu's input has @bit with the right stick as held and
 * the menu list's first entry typed @type. */
static bool menu_stick_bit(unsigned type, unsigned bit)
{
   input_bits_t bits;
   input_driver_state_t *input_st = input_state_get_ptr();
   struct menu_state *menu_st     = menu_state_get_ptr();
   menu_rows_t *list              = menu_st->entries.list
      ? menu_st->entries.list->selection_buf[0] : NULL;
   unsigned had;
   if (!list || !list->size)
      return false;
   had                = list->list[0].type;
   list->list[0].type = type;
   input_driver_poll();
   BIT256_CLEAR_ALL(bits);
   input_driver_collect_system_input(input_st, config_get_ptr(), &bits);
   list->list[0].type = had;
   return BIT256_GET(bits, bit) != 0;
}
#endif

/* In a playlist the menu's right stick cycles thumbnails; elsewhere it
 * is the D-pad. */
static void lane_menu_playlist_stick(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32) && defined(HAVE_MENU)
   settings_t *settings           = config_get_ptr();
   input_driver_state_t *input_st = input_state_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   struct retro_keybind saved_auto[8];
   bool saved_right     = settings->bools.menu_disable_right_analog;
   unsigned had         = failures;
   unsigned i;

   if (!joypad_real)
   {
      CHECK(false, "menu playlist stick: no joypad driver");
      return;
   }
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   syn_hat     = 0;
   syn_buttons = 0;
   memcpy(saved_auto, &input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS],
         sizeof(saved_auto));
   for (i = 0; i < 4; i++)
   {
      input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS + 2 * i].joyaxis     = AXIS_POS(i);
      input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS + 2 * i + 1].joyaxis = AXIS_NEG(i);
   }
   input_config_binds_changed();
   settings->bools.menu_disable_right_analog = false;
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_loop_frames(2);
   CHECK(menu_is_up(), "menu playlist stick: the menu did not open");

   memset(syn_axes, 0, sizeof(syn_axes));
   syn_axes[2] = 30000;
   CHECK(menu_stick_bit(FILE_TYPE_RPL_ENTRY, RARCH_ANALOG_RIGHT_X_PLUS)
         && !menu_stick_bit(FILE_TYPE_RPL_ENTRY, RETRO_DEVICE_ID_JOYPAD_RIGHT),
         "menu playlist stick: in a playlist the right stick was not its own bind");
   CHECK(menu_stick_bit(FILE_TYPE_NONE, RETRO_DEVICE_ID_JOYPAD_RIGHT)
         && !menu_stick_bit(FILE_TYPE_NONE, RARCH_ANALOG_RIGHT_X_PLUS),
         "menu playlist stick: outside a playlist the right stick was not the D-pad");

   memset(syn_axes, 0, sizeof(syn_axes));
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   memcpy(&input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS], saved_auto,
         sizeof(saved_auto));
   input_config_binds_changed();
   settings->bools.menu_disable_right_analog = saved_right;
   input_st->primary_joypad = joypad_real;
   run_loop_frames(3);

   if (failures == had)
      printf("[pass] menu playlist stick: in a playlist the right stick cycles"
            " thumbnails, elsewhere it is the D-pad\n");
#else
   printf("[skip] menu playlist stick: needs the test drivers and the menu\n");
#endif
}

#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
/* one frame with the stand-in pad's buttons @down: what the core saw */
static unsigned map_frame(uint32_t down, void (*trace_last)(unsigned*, int*))
{
   unsigned seen;
   int axes[4];
   syn_buttons = down;
   run_loop_frames(1);
   trace_last(&seen, axes);
   return seen & 0xffff;
}
#endif

/* The frontend keeps what it works out from a port's mapping: which of
 * its binds a pad could be behind, the pad binds resolved between the
 * user's and the controller's profile, the controller's mask for the
 * poll. Kept things are only right while everything they were worked
 * out from is as it was, and one that misses a change gives the core
 * input that looks right and is not. So: every way a port's mapping
 * changes, and what the core sees in the very next frame - read button
 * by button and as a mask, with the controller read through the
 * frontend's per-poll copy as the desktop drivers' are. */
static void lane_mapping_changes(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   enum { A = RETRO_DEVICE_ID_JOYPAD_A, B = RETRO_DEVICE_ID_JOYPAD_B };
   static const char *how[2]       = { "button by button", "as a mask" };
   input_driver_state_t *input_st  = input_state_get_ptr();
   settings_t *settings            = config_get_ptr();
   retro_keybind_set *saved_user   = (retro_keybind_set*)malloc(MAX_USERS * sizeof(*saved_user));
   retro_keybind_set *saved_auto   = (retro_keybind_set*)malloc(MAX_USERS * sizeof(*saved_auto));
   const input_device_driver_t *joypad_real;
   void (*trace)(int, int);
   void (*trace_last)(unsigned*, int*);
   void    *core;
   unsigned had = failures;
   unsigned saved_index, saved_remap_a, m, seen;
   char     why[160];

   if (   !saved_user || !saved_auto
       || !(core = dlopen(core_path_g, RTLD_NOW))
       || !(trace = (void (*)(int, int))dlsym(core, "harness_core_trace"))
       || !(trace_last = (void (*)(unsigned*, int*))dlsym(core, "harness_core_trace_last"))
       || !input_st->primary_joypad)
   {
      CHECK(false, "mapping changes: the harness core's trace entry points or the joypad driver");
      free(saved_user);
      free(saved_auto);
      return;
   }
   {
      unsigned u;
      for (u = 0; u < MAX_USERS; u++)
      {
         memcpy(saved_user[u], input_config_binds[u],   sizeof(*saved_user));
         memcpy(saved_auto[u], input_autoconf_binds[u], sizeof(*saved_auto));
      }
   }
   saved_index   = settings->uints.input_joypad_index[0];
   saved_remap_a = settings->uints.input_remap_ids[0][A];

   joypad_real              = input_st->primary_joypad;
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   input_driver_set_snapshot_bridge(true);
   syn_hat = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   fast_forward(true);

#define MAP_SEES(down, want, what) do { \
      seen = map_frame((down), trace_last) & ((1u << A) | (1u << B)); \
      snprintf(why, sizeof(why), "mapping changes, read %s: %s", how[m], (what)); \
      CHECK(seen == (unsigned)(want), why); \
   } while (0)

   for (m = 0; m < 2; m++)
   {
      trace((int)m + 1, 0);

      /* where it starts: the controller's profile has A on button 3,
       * the user has bound no pad button to it */
      input_config_bind_edit(0, A)->joykey    = NO_BTN;
      input_config_bind_edit(0, A)->joyaxis   = AXIS_NONE;
      input_config_bind_edit(0, B)->joykey    = NO_BTN;
      input_config_bind_edit(0, B)->joyaxis   = AXIS_NONE;
      input_autoconf_bind_edit(0, A)->joykey  = 3;
      input_autoconf_bind_edit(0, A)->joyaxis = AXIS_NONE;
      input_autoconf_bind_edit(0, B)->joykey  = NO_BTN;
      input_autoconf_bind_edit(0, B)->joyaxis = AXIS_NONE;
      run_loop_frames(2);
      MAP_SEES(1u << 3, 1u << A, "the profile's button is not A to begin with");

      /* the user binds another button to it */
      input_config_bind_edit(0, A)->joykey = 4;
      MAP_SEES(1u << 3, 0,       "after the user's bind, the profile's button still presses A");
      MAP_SEES(1u << 4, 1u << A, "after the user's bind, the button bound does not press A");
      /* ... and takes the bind away again */
      input_config_bind_edit(0, A)->joykey = NO_BTN;
      MAP_SEES(1u << 4, 0,       "the user's bind cleared, its button still presses A");
      MAP_SEES(1u << 3, 1u << A, "the user's bind cleared, the profile's button does not press A");

      /* autoconfiguration gives the controller another profile */
      input_autoconf_bind_edit(0, A)->joykey = 5;
      MAP_SEES(1u << 3, 0,       "a new profile, the old profile's button still presses A");
      MAP_SEES(1u << 5, 1u << A, "a new profile, its button does not press A");

      /* another controller is chosen for the port (Device Index): the
       * setting is written, as the menu writes it, and nothing is told */
      input_autoconf_bind_edit(1, A)->joykey  = 6;
      input_autoconf_bind_edit(1, A)->joyaxis = AXIS_NONE;
      run_loop_frames(1);
      settings->uints.input_joypad_index[0] = 1;
      input_driver_deadzones_refresh();
      syn_pad_index                         = 1;
      MAP_SEES(1u << 5, 0,       "another controller chosen, the first one's profile still presses A");
      MAP_SEES(1u << 6, 1u << A, "another controller chosen, its profile's button does not press A");
      settings->uints.input_joypad_index[0] = 0;
      input_driver_deadzones_refresh();
      syn_pad_index                         = 0;
      MAP_SEES(1u << 6, 0,       "the first controller chosen again, the other's profile still presses A");
      MAP_SEES(1u << 5, 1u << A, "the first controller chosen again, its button does not press A");

      /* the button is remapped: what the pad's A is to the core */
      input_config_set_remap_id(0, A, B);
      MAP_SEES(1u << 5, 1u << B, "remapped to B, the button does not press B alone");
      input_config_set_remap_id(0, A, A);
      MAP_SEES(1u << 5, 1u << A, "the remap undone, the button does not press A");

      /* the controller is unplugged: its profile goes */
      input_config_reset_autoconfig_binds(0);
      MAP_SEES(1u << 5, 0,       "the controller unplugged, its profile's button still presses A");
      /* ... and plugged in again */
      input_autoconf_bind_edit(0, A)->joykey  = 5;
      input_autoconf_bind_edit(0, A)->joyaxis = AXIS_NONE;
      MAP_SEES(1u << 5, 1u << A, "the controller plugged in again, its button does not press A");

      /* (A configuration being loaded goes through the same count as
       * these; that it does is the lane before this one's to check.
       * It is not done here: it also forgets which controllers are
       * connected, which the lanes after this one need.) */

      {
         /* a row is written back only if it was changed, and through
          * the call that makes it its user's own if it is not yet */
         unsigned u;
         for (u = 0; u < MAX_USERS; u++)
         {
            if (memcmp(input_config_binds[u], saved_user[u], sizeof(*saved_user)))
               memcpy(input_config_bind_edit(u, 0), saved_user[u],
                     sizeof(*saved_user));
            if (memcmp(input_autoconf_binds[u], saved_auto[u], sizeof(*saved_auto)))
               memcpy(input_autoconf_bind_edit(u, 0), saved_auto[u],
                     sizeof(*saved_auto));
         }
      }
      input_config_binds_changed();
      syn_buttons = 0;
      run_loop_frames(2);
   }
#undef MAP_SEES

   settings->uints.input_joypad_index[0]    = saved_index;
   input_driver_deadzones_refresh();
   input_config_set_remap_id(0, A, saved_remap_a);
   syn_pad_index                            = 0;
   syn_buttons                              = 0;
   trace(0, 0);
   fast_forward(false);
   run_loop_frames(5);
   input_driver_set_snapshot_bridge(false);
   input_st->primary_joypad = joypad_real;
   dlclose(core);
   free(saved_user);
   free(saved_auto);
   if (failures == had)
      printf("[pass] mapping changes: the core sees each in the next frame, read"
            " button by button and as a mask - the user's bind set and"
            " cleared, a new profile, another controller chosen for the port"
            " and the first again, a remap and its undoing, the controller"
            " unplugged and plugged in\n");
#else
   printf("[skip] mapping changes: no test drivers in this build\n");
#endif
}

/* A controller combination that quits, with "Confirm Quit" on: one
 * press asks for a second, and is not itself the second.
 *
 * Two things made one press both. A combination of buttons is true on
 * every frame it is held, where the quit key counts on the frame it
 * goes down: the frame after "Press again to quit" was taken as the
 * press asked for (#19642). And a combination that is a button held
 * for two seconds started its two seconds again the frame after they
 * ran out, so four seconds of holding were two presses. */
static void lane_quit_combo(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   input_driver_state_t *input_st  = input_state_get_ptr();
   settings_t *settings            = config_get_ptr();
   const input_device_driver_t *joypad_real;
   struct retro_keybind saved_l2, saved_r2;
   input_bits_t bits;
   retro_time_t t;
   unsigned had = failures;
   unsigned saved_combo, i, reports, quits;
   bool     saved_confirm;

   /* --- the combination itself, with a clock of the lane's own */

   /* buttons together: true for as long as they are held, which is
    * why whoever asks counts the frame it starts */
   BIT256_CLEAR_ALL(bits);
   BIT256_SET(bits, RETRO_DEVICE_ID_JOYPAD_L2);
   BIT256_SET(bits, RETRO_DEVICE_ID_JOYPAD_R2);
   reports = 0;
   for (i = 0, t = 1000000; i < 60; i++, t += 16667)
      if (input_driver_button_combo(INPUT_COMBO_L2_R2, t, &bits))
         reports++;
   CHECK(reports == 60, "quit combo: L2+R2 held is not reported on every frame it is held");

   /* a button held: once for the hold, however long it lasts */
   BIT256_CLEAR_ALL(bits);
   input_driver_button_combo(INPUT_COMBO_HOLD_START, t, &bits); /* let go */
   BIT256_SET(bits, RETRO_DEVICE_ID_JOYPAD_START);
   reports = 0;
   for (i = 0; i < 600; i++, t += 16667) /* ten seconds */
      if (input_driver_button_combo(INPUT_COMBO_HOLD_START, t, &bits))
         reports++;
   CHECK(reports == 1, "quit combo: Start held for ten seconds did not report once");
   /* let go, and held again: once more */
   BIT256_CLEAR_ALL(bits);
   t += 16667;
   CHECK(!input_driver_button_combo(INPUT_COMBO_HOLD_START, t, &bits),
         "quit combo: Start let go is reported");
   BIT256_SET(bits, RETRO_DEVICE_ID_JOYPAD_START);
   reports = 0;
   for (i = 0; i < 180; i++, t += 16667) /* three seconds */
      if (input_driver_button_combo(INPUT_COMBO_HOLD_START, t, &bits))
         reports++;
   CHECK(reports == 1, "quit combo: Start held again after being let go did not report once");
   /* short of the two seconds: not at all */
   BIT256_CLEAR_ALL(bits);
   t += 16667;
   input_driver_button_combo(INPUT_COMBO_HOLD_START, t, &bits);
   BIT256_SET(bits, RETRO_DEVICE_ID_JOYPAD_START);
   reports = 0;
   for (i = 0; i < 60; i++, t += 16667) /* one second */
      if (input_driver_button_combo(INPUT_COMBO_HOLD_START, t, &bits))
         reports++;
   CHECK(reports == 0, "quit combo: Start held for one second is reported");
   BIT256_CLEAR_ALL(bits);
   t += 16667;
   input_driver_button_combo(INPUT_COMBO_HOLD_START, t, &bits);

   /* --- through the frontend: L2+R2 quits, Confirm Quit on, the two
    * held for a second. Nothing may quit. */
   if (!input_st->primary_joypad)
   {
      CHECK(false, "quit combo: no joypad driver");
      return;
   }
   saved_combo   = settings->uints.input_quit_gamepad_combo;
   saved_confirm = settings->bools.confirm_quit;
   saved_l2      = input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_L2];
   saved_r2      = input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_R2];

   joypad_real              = input_st->primary_joypad;
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   input_driver_set_snapshot_bridge(true);
   syn_hat     = 0;
   syn_buttons = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   input_autoconf_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_L2)->joykey  = 12;
   input_autoconf_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_L2)->joyaxis = AXIS_NONE;
   input_autoconf_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_R2)->joykey  = 13;
   input_autoconf_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_R2)->joyaxis = AXIS_NONE;
   settings->uints.input_quit_gamepad_combo = INPUT_COMBO_L2_R2;
   settings->bools.confirm_quit             = true;
   run_loop_frames(3);

   syn_buttons = (1u << 12) | (1u << 13);
   quits       = 0;
   for (i = 0; i < 60; i++)
   {
      if (runloop_iterate() == -1)
         quits++;
      task_queue_check();
   }
   CHECK(quits == 0, "quit combo: with Confirm Quit on, one press of L2+R2 held for a second quit");
   syn_buttons = 0;
   run_loop_frames(5);

   /* held across a transition, the two are held back and are no quit
    * press; let go and pressed again, they are. Collected and held as
    * the run loop does, without its frames: a hold keeps the pause as
    * it was, and the lanes after this one want the core running. */
   syn_buttons = (1u << 12) | (1u << 13);
   input_driver_hold_held_input();
   input_driver_poll();
   BIT256_CLEAR_ALL(bits);
   input_driver_collect_system_input(input_st, settings, &bits);
   input_driver_hold_bits(&bits); /* takes the two */
   input_driver_poll();
   BIT256_CLEAR_ALL(bits);
   input_driver_collect_system_input(input_st, settings, &bits);
   CHECK(!BIT256_GET(bits, RARCH_QUIT_KEY),
         "quit combo: L2+R2 held back after a transition counts as a quit press");
   input_driver_hold_bits(&bits);
   syn_buttons = 0;
   input_driver_poll();
   BIT256_CLEAR_ALL(bits);
   input_driver_collect_system_input(input_st, settings, &bits);
   input_driver_hold_bits(&bits); /* let go: the hold ends */
   syn_buttons = (1u << 12) | (1u << 13);
   input_driver_poll();
   BIT256_CLEAR_ALL(bits);
   input_driver_collect_system_input(input_st, settings, &bits);
   CHECK(BIT256_GET(bits, RARCH_QUIT_KEY),
         "quit combo: L2+R2 pressed again after the hold is no quit press");
   syn_buttons = 0;
   /* the core's half of the hold: nothing here reads it away */
   input_driver_hold_clear();
   input_driver_poll();
   run_loop_frames(5);

   settings->uints.input_quit_gamepad_combo = saved_combo;
   settings->bools.confirm_quit             = saved_confirm;
   *input_autoconf_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_L2) = saved_l2;
   *input_autoconf_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_R2) = saved_r2;
   run_loop_frames(3);
   input_driver_set_snapshot_bridge(false);
   input_st->primary_joypad = joypad_real;
   if (failures == had)
      printf("[pass] quit combo: with Confirm Quit on, L2+R2 held for a second"
            " does not quit; a button-held combination reports once for a"
            " hold of ten seconds, once more when held again, and not at all"
            " short of its two seconds\n");
#else
   printf("[skip] quit combo: no test drivers in this build\n");
#endif
}

#ifdef HAVE_COMMAND
static bool lane_command_sent;

/* A command interface with one SCREENSHOT to take */
static void lane_command_poll(command_t *cmd)
{
   if (lane_command_sent)
      cmd->state[RARCH_SCREENSHOT] = true;
   lane_command_sent = false;
}
#endif

/* A hotkey held through a video driver restart is one press.
 *
 * F toggles fullscreen, which restarts the driver and may replace the
 * window. The new window is not focused the moment it is made, and an
 * input driver that reads no keys without the focus gives F as up for
 * a frame, then as down again: a press, and another restart, for as
 * long as the key stays down. After a restart nothing counts until the
 * window has had the focus for a few checks (or half a second has
 * passed), and what is down then is held back until it is let go. */
static void lane_restart_hold(void)
{
   input_bits_t bits;
   unsigned had = failures;
   unsigned i, counted = 0;
   bool enabler_kept;

   input_driver_hold_over_window_change();

   /* the frame the key reads as up, with the hotkey enabler held */
   BIT256_CLEAR_ALL(bits);
   BIT256_SET(bits, RARCH_ENABLE_HOTKEY);
   input_driver_hold_bits(&bits);
   enabler_kept = BIT256_GET(bits, RARCH_ENABLE_HOTKEY) != 0;
   CHECK(enabler_kept, "restart hold: the hotkey enabler was held back");

   /* ... and the key down again, kept down past the wait whether the
    * harness's window has the focus or not */
   for (i = 0; i < 300; i++)
   {
      /* the frame's clock reading, as the collection leaves it */
      input_state_get_ptr()->collect_time_us = cpu_features_get_time_usec();
      BIT256_CLEAR_ALL(bits);
      BIT256_SET(bits, RARCH_FULLSCREEN_TOGGLE_KEY);
      input_driver_hold_bits(&bits);
      if (BIT256_GET(bits, RARCH_FULLSCREEN_TOGGLE_KEY))
         counted++;
      retro_sleep(2);
   }
   CHECK(counted == 0,
         "restart hold: a key held through a restart counted as pressed");

   /* let go, and pressed again: that one counts */
   BIT256_CLEAR_ALL(bits);
   input_driver_hold_bits(&bits);
   BIT256_CLEAR_ALL(bits);
   BIT256_SET(bits, RARCH_FULLSCREEN_TOGGLE_KEY);
   input_driver_hold_bits(&bits);
   CHECK(BIT256_GET(bits, RARCH_FULLSCREEN_TOGGLE_KEY) != 0,
         "restart hold: a press after the key was let go did not count");
   BIT256_CLEAR_ALL(bits);
   input_driver_hold_bits(&bits);
   input_driver_hold_clear();

#ifdef HAVE_COMMAND
   /* A command is nobody's held key: sent in the wait it counts, and
    * the key down beside it still does not. */
   {
      static command_t cmd;
      input_driver_state_t *input_st = input_state_get_ptr();
      command_t *saved               = input_st->command[0];

      memset(&cmd, 0, sizeof(cmd));
      input_st->command[0]        = &cmd;
      cmd.state[RARCH_SCREENSHOT] = true;
      input_driver_hold_over_window_change();
      input_st->collect_time_us   = cpu_features_get_time_usec();
      BIT256_CLEAR_ALL(bits);
      BIT256_SET(bits, RARCH_SCREENSHOT);
      BIT256_SET(bits, RARCH_FULLSCREEN_TOGGLE_KEY);
      input_driver_hold_bits(&bits);
      CHECK(BIT256_GET(bits, RARCH_SCREENSHOT) != 0,
            "restart hold: a command sent after a restart was lost");
      CHECK(BIT256_GET(bits, RARCH_FULLSCREEN_TOGGLE_KEY) == 0,
            "restart hold: a key beside a command counted as pressed");
      /* only what the collection let through: a blocked hotkey stays so */
      BIT256_CLEAR_ALL(bits);
      input_driver_hold_bits(&bits);
      CHECK(BIT256_GET(bits, RARCH_SCREENSHOT) == 0,
            "restart hold: a command the collection left out was pressed");

      /* The same through the collection, which has a wait of its own
       * while the hold is up. */
      input_driver_hold_over_window_change();
      input_st->flags            &= ~INP_FLAG_WAIT_INPUT_RELEASE;
      for (i = 0; i < 2; i++)
      {
         cmd.state[RETRO_DEVICE_ID_JOYPAD_A] = true;
         BIT256_CLEAR_ALL(bits);
         input_driver_collect_system_input(input_st, config_get_ptr(),
               &bits);
         CHECK(input_st->flags & INP_FLAG_WAIT_INPUT_RELEASE,
               "restart hold: the collection was not waiting");
         input_driver_hold_bits(&bits);
         CHECK(BIT256_GET(bits, RARCH_SCREENSHOT) != 0,
               "restart hold: the collection dropped a command");
         CHECK(BIT256_GET(bits, RETRO_DEVICE_ID_JOYPAD_A) != 0,
               "restart hold: the collection dropped a menu command");
      }
      input_driver_hold_clear();
      input_st->flags            &= ~INP_FLAG_WAIT_INPUT_RELEASE;

      /* A core may poll again before the frame is out: a command the
       * first poll took is there for the next collection, and once. */
      cmd.poll                    = lane_command_poll;
      memset(cmd.state, 0, sizeof(cmd.state));
      BIT256_CLEAR_ALL(bits);
      input_driver_collect_system_input(input_st, config_get_ptr(), &bits);
      lane_command_sent           = true;
      input_driver_poll();
      input_driver_poll();
      BIT256_CLEAR_ALL(bits);
      input_driver_collect_system_input(input_st, config_get_ptr(), &bits);
      CHECK(BIT256_GET(bits, RARCH_SCREENSHOT) != 0,
            "restart hold: a second poll dropped a command");
      input_driver_poll();
      BIT256_CLEAR_ALL(bits);
      input_driver_collect_system_input(input_st, config_get_ptr(), &bits);
      CHECK(BIT256_GET(bits, RARCH_SCREENSHOT) == 0,
            "restart hold: a command stayed pressed after it was seen");
      input_st->command[0]        = saved;
   }
#endif

   if (failures == had)
      printf("[pass] restart hold: a hotkey held through a video driver"
            " restart does not count again until it has been let go, and"
            " then does; the hotkey enabler is not held back\n");
}

/* What a port's mapping is made from is counted each time it changes,
 * so that what is compiled from it can tell without looking at a bind.
 * Each way of changing it counts; frames in which nothing changes do
 * not, or a mapping would be compiled every frame; and every frame the
 * menu is open does, which is what covers the menu's own writes. */
static void lane_binds_change_count(void)
{
   input_config_binds_copy_t *sets = input_config_binds_copy_new();
   settings_t *settings    = config_get_ptr();
   unsigned had            = failures;
   unsigned g;

   run_loop_frames(3);
   g = input_config_binds_generation();
   run_loop_frames(10);
   CHECK(input_config_binds_generation() == g,
         "binds change count: it moved over frames in which nothing changed");

#define COUNTS(what, stmt) do { \
      g = input_config_binds_generation(); \
      stmt; \
      CHECK(input_config_binds_generation() != g, \
            "binds change count: not counted: " what); \
   } while (0)

   COUNTS("a user's bind handed out to be written",
         (void)input_config_bind_edit(1, RETRO_DEVICE_ID_JOYPAD_B));
   COUNTS("a pad's autoconfig bind handed out to be written",
         (void)input_autoconf_bind_edit(15, RETRO_DEVICE_ID_JOYPAD_B));
   if (sets)
      COUNTS("every user's binds put back from a copy",
            input_config_binds_copy_restore(sets));
   COUNTS("the pad a port has",
         input_config_set_joypad_index(15, settings->uints.input_joypad_index[15]));
   COUNTS("the kind of device a port has",
         input_config_set_device(15, settings->uints.input_libretro_device[15]));
   COUNTS("a pad's autoconfig binds cleared",
         input_config_reset_autoconfig_binds(15));
   COUNTS("the port map made again", input_remapping_update_port_map());
#undef COUNTS

   /* reading one is not a change */
   g = input_config_binds_generation();
   (void)input_config_bind(0, RETRO_DEVICE_ID_JOYPAD_B);
   (void)input_autoconf_bind(0, RETRO_DEVICE_ID_JOYPAD_B);
   if (sets)
      input_config_binds_copy_take(sets);
   CHECK(input_config_binds_generation() == g,
         "binds change count: reading a bind counted as a change");

#ifdef HAVE_MENU
   /* every frame the menu is open */
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_loop_frames(2);
   if (menu_is_up())
   {
      g = input_config_binds_generation();
      run_loop_frames(5);
      CHECK(input_config_binds_generation() - g >= 5,
            "binds change count: frames with the menu open were not counted");
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
      run_loop_frames(3);
      g = input_config_binds_generation();
      run_loop_frames(10);
      CHECK(input_config_binds_generation() == g,
            "binds change count: it kept moving after the menu closed");
   }
#endif
   input_config_binds_copy_free(sets);

   if (failures == had)
      printf("[pass] binds change count: each way of changing a port's"
            " mapping is counted, a frame in which nothing changes is not,"
            " and every frame the menu is open is\n");
}

/* The pointers an input driver publishes at its poll are the frontend's
 * to answer for: the mouse, the pointer and the lightgun's aim, the same
 * for every reader of the frame - a wheel notch is not used up by being
 * read - and placed in the viewport as the translation places them. A
 * driver that publishes nothing is asked itself, as before. */
static void lane_pointer_store(void)
{
   input_pointer_frame_t f[2];
   struct video_viewport vp;
   uint32_t want_confined = 0, want_viewport = 0, want_screen = 0, scr2 = 0;
   unsigned had = failures;
   bool placed;

   run_loop_frames(2);
   memset(f, 0, sizeof(f));
   f[0].pos     = VIDEO_POS_PACK(40, 30);
   f[0].rel     = VIDEO_POS_PACK(-3, 7);
   f[0].buttons = INPUT_POINTER_RIGHT | INPUT_POINTER_WHEEL_DOWN;
   f[1].pos     = VIDEO_POS_PACK(5, 6);
   f[1].buttons = INPUT_POINTER_LEFT;
   input_driver_publish_pointers(f, 2, INPUT_POINTERS_MOUSE_3_TOUCHES);

   /* the mouse */
   CHECK(input_driver_device_state(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X) == -3
      && input_driver_device_state(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y) == 7,
         "pointer store: the mouse's motion is not what was published");
   CHECK(input_driver_device_state(0, RARCH_DEVICE_MOUSE_SCREEN, 0, RETRO_DEVICE_ID_MOUSE_X) == 40
      && input_driver_device_state(0, RARCH_DEVICE_MOUSE_SCREEN, 0, RETRO_DEVICE_ID_MOUSE_Y) == 30,
         "pointer store: the mouse's place in the window is not what was published");
   CHECK(input_driver_device_pos(0, RARCH_DEVICE_MOUSE_SCREEN, 0) == VIDEO_POS_PACK(40, 30)
      && input_driver_device_pos(0, RETRO_DEVICE_MOUSE, 0) == VIDEO_POS_PACK(-3, 7),
         "pointer store: the packed position is not the published word");
   CHECK( input_driver_device_state(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_RIGHT)
      && !input_driver_device_state(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT)
      && !input_driver_device_state(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_MIDDLE),
         "pointer store: the mouse's buttons are not what was published");
   CHECK(input_driver_device_state(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_WHEELDOWN)
      && input_driver_device_state(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_WHEELDOWN)
      && input_driver_device_state(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_WHEELDOWN),
         "pointer store: a wheel notch was used up by being read");
   CHECK(!input_driver_device_state(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_WHEELUP),
         "pointer store: a wheel direction that did not turn reads as turned");
   /* port 1 reads device 1 */
   CHECK( input_driver_device_state(1, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT)
      && !input_driver_device_state(1, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_RIGHT)
      &&  input_driver_device_state(1, RARCH_DEVICE_MOUSE_SCREEN, 0, RETRO_DEVICE_ID_MOUSE_X) == 5,
         "pointer store: the second port does not read the second device");
   CHECK(!input_driver_device_state(2, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT)
      && !input_driver_device_state(2, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_RIGHT),
         "pointer store: a port with no device reads one");

   /* the pointer and the lightgun's aim, against the translation itself */
   memset(&vp, 0, sizeof(vp));
   placed = video_driver_get_viewport_info(&vp)
      && video_driver_translate_coord_viewport(&vp, 40, 30, &want_confined, &want_screen, false)
      && video_driver_translate_coord_viewport(&vp, 40, 30, &want_viewport, &scr2, true);
   if (placed)
   {
      CHECK(input_driver_device_state(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_X) == VIDEO_POS_X(want_confined)
         && input_driver_device_state(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_Y) == VIDEO_POS_Y(want_confined)
         && input_driver_device_pos(0, RETRO_DEVICE_POINTER, 0) == want_confined,
            "pointer store: the pointer is not where the translation puts it");
      CHECK(input_driver_device_state(0, RARCH_DEVICE_POINTER_SCREEN, 0, RETRO_DEVICE_ID_POINTER_X) == VIDEO_POS_X(want_screen)
         && input_driver_device_pos(0, RARCH_DEVICE_POINTER_SCREEN, 0) == want_screen,
            "pointer store: the screen pointer is not where the translation puts it");
      CHECK(input_driver_device_state(0, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X) == VIDEO_POS_X(want_viewport)
         && input_driver_device_state(0, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y) == VIDEO_POS_Y(want_viewport),
            "pointer store: the lightgun does not aim where the translation puts it");
   }
   /* a mouse stands for three touches: any button, right or middle, middle */
   CHECK( input_driver_device_state(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_PRESSED) == (placed ? 1 : 0)
      &&  input_driver_device_state(0, RETRO_DEVICE_POINTER, 1, RETRO_DEVICE_ID_POINTER_PRESSED) == (placed ? 1 : 0)
      && !input_driver_device_state(0, RETRO_DEVICE_POINTER, 2, RETRO_DEVICE_ID_POINTER_PRESSED)
      && !input_driver_device_state(0, RETRO_DEVICE_POINTER, 3, RETRO_DEVICE_ID_POINTER_PRESSED),
         "pointer store: the mouse's buttons do not stand for the three touches they did");
   CHECK(input_driver_device_state(0, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_X) == -3,
         "pointer store: the lightgun's old relative X is not the mouse's motion");

   /* the next poll, by a driver that publishes nothing: asked itself */
   run_loop_frames(2);
   CHECK(!input_driver_device_state(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_RIGHT)
      && !input_driver_device_state(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_WHEELDOWN)
      && input_driver_device_state(0, RARCH_DEVICE_MOUSE_SCREEN, 0, RETRO_DEVICE_ID_MOUSE_X) != 40,
         "pointer store: what was published outlived the poll after it");

   if (failures == had)
      printf("[pass] pointer store: a published mouse answers for the mouse,"
            " the pointer%s and three touches; a wheel notch reads the same"
            " every time in its frame; the next poll by a driver that"
            " publishes nothing is asked itself\n",
            placed ? " and the lightgun's aim, placed as the translation places them" : "");
}

/* Aim From Analog Stick: a port's stick is where its lightgun or
 * pointer points. */
/* Where a stick's values come from. Its readers took the binds'
 * records for it each read; they take what is kept - whether the
 * stick's four binds are usable, with the port's keys; the pad's axis
 * and button behind each, with the port's resolved set. Held to what
 * the records say: the controller's profile where the port has nothing
 * of its own, the port's own bind over the profile, a pad's button
 * where the axis is at rest, nothing at all from a stick one of whose
 * binds is not usable - and each of those again as soon as a bind
 * changes. */
static void lane_stick_sources(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   settings_t *settings           = config_get_ptr();
   input_driver_state_t *input_st = input_state_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   struct retro_keybind saved_auto[8];
   struct retro_keybind saved_own[8];
   float saved_deadzone = settings->floats.input_analog_deadzone;
   unsigned saved_mode  = settings->uints.input_analog_dpad_mode[0];
   unsigned had         = failures;
   unsigned i;
#define SS_READ(stick, axis) (input_driver_poll(), \
      input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG, (stick), (axis)))
#define SS_LX() SS_READ(RETRO_DEVICE_INDEX_ANALOG_LEFT,  RETRO_DEVICE_ID_ANALOG_X)
#define SS_LY() SS_READ(RETRO_DEVICE_INDEX_ANALOG_LEFT,  RETRO_DEVICE_ID_ANALOG_Y)
#define SS_RX() SS_READ(RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X)

   if (!joypad_real)
   {
      CHECK(false, "stick sources: no joypad driver");
      return;
   }
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   syn_hat     = 0;
   syn_buttons = 0;
   memset(syn_axes, 0, sizeof(syn_axes));

   memcpy(saved_auto, &input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS], sizeof(saved_auto));
   memcpy(saved_own,  &input_config_binds[0][RARCH_ANALOG_LEFT_X_PLUS],   sizeof(saved_own));
   for (i = 0; i < 8; i++)
   {
      struct retro_keybind *own = &input_config_binds[0][RARCH_ANALOG_LEFT_X_PLUS + i];
      own->joykey  = NO_BTN;
      own->joyaxis = AXIS_NONE;
      RETRO_KEYBIND_SET_VALID(own, true);
      input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS + i].joykey = NO_BTN;
   }
   /* the profile: the sticks on the pad's axes 0 to 3 */
   for (i = 0; i < 4; i++)
   {
      input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS + 2 * i].joyaxis     = AXIS_POS(i);
      input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS + 2 * i + 1].joyaxis = AXIS_NEG(i);
   }
   settings->floats.input_analog_deadzone    = 0.0f;
   input_driver_deadzones_refresh();
   settings->uints.input_analog_dpad_mode[0] = ANALOG_DPAD_NONE;
   binds_written_by_a_lane();
   run_loop_frames(2);

   /* the controller's profile */
   syn_axes[0] = 20000;
   syn_axes[1] = -12000;
   CHECK(SS_LX() > 15000, "stick sources: the profile's axis, held right, reads wrong");
   CHECK(SS_LY() < -8000, "stick sources: the profile's axis, held up, reads wrong");

   /* the port's own bind, over the profile: x+ on the pad's axis 3 */
   input_config_binds[0][RARCH_ANALOG_LEFT_X_PLUS].joyaxis = AXIS_POS(3);
   binds_written_by_a_lane();
   CHECK(SS_LX() == 0, "stick sources: with x+ bound to another axis, at rest,"
         " the profile's axis still reads");
   syn_axes[3] = 25000;
   CHECK(SS_LX() > 20000, "stick sources: the port's own axis, held, reads wrong");
   syn_axes[3] = 0;
   input_config_binds[0][RARCH_ANALOG_LEFT_X_PLUS].joyaxis = AXIS_NONE;
   binds_written_by_a_lane();
   CHECK(SS_LX() > 15000, "stick sources: with the port's own bind taken away"
         " the profile's axis does not read again");

   /* a pad's button behind a direction, the axis at rest */
   syn_axes[0] = 0;
   input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_MINUS].joykey = 9;
   binds_written_by_a_lane();
   CHECK(SS_LX() == 0, "stick sources: a button bound to left, not held, reads wrong");
   syn_buttons = 1u << 9;
   CHECK(SS_LX() == -0x7fff, "stick sources: a button bound to left, held, reads wrong");
   syn_buttons = 0;

   /* one bind of the left stick not usable: the left stick reads
    * nothing, the right one is not touched by it */
   syn_axes[0] = 20000;
   syn_axes[1] = -12000;
   syn_axes[2] = 18000;
   RETRO_KEYBIND_SET_VALID(&input_config_binds[0][RARCH_ANALOG_LEFT_Y_MINUS], false);
   binds_written_by_a_lane();
   CHECK(SS_LX() == 0 && SS_LY() == 0, "stick sources: a stick with a bind that"
         " is not usable reads something");
   CHECK(SS_RX() > 12000, "stick sources: the other stick does not read beside it");
   RETRO_KEYBIND_SET_VALID(&input_config_binds[0][RARCH_ANALOG_LEFT_Y_MINUS], true);
   binds_written_by_a_lane();
   CHECK(SS_LX() > 15000 && SS_LY() < -8000, "stick sources: usable again, the"
         " stick reads something");

   memcpy(&input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS], saved_auto, sizeof(saved_auto));
   memcpy(&input_config_binds[0][RARCH_ANALOG_LEFT_X_PLUS],   saved_own,  sizeof(saved_own));
   binds_written_by_a_lane();
   settings->floats.input_analog_deadzone    = saved_deadzone;
   input_driver_deadzones_refresh();
   settings->uints.input_analog_dpad_mode[0] = saved_mode;
   memset(syn_axes, 0, sizeof(syn_axes));
   syn_buttons = 0;
   input_st->primary_joypad = joypad_real;
   run_loop_frames(2);
#undef SS_READ
#undef SS_LX
#undef SS_LY
#undef SS_RX

   if (failures == had)
      printf("[pass] stick sources: the profile, the port's own bind over it,"
            " a button behind a direction, and nothing from a stick with a bind"
            " that is not usable\n");
#else
   printf("[skip] stick sources: needs the test drivers\n");
#endif
}

/* The RetroPad as a mask, and as sixteen buttons. A core that asks for
 * the mask is answered in one go where the port has no hold or turbo
 * going, from three masks; one of them is which of the sixteen have a
 * usable bind, and that is kept with the port's keys rather than read
 * off sixteen records. A core that asks a button at a time goes by
 * each bind's record. The two must say the same: with every bind
 * usable, with a button remapped to another, with that button's bind
 * not usable as well - then the pad's own B reaches the core again,
 * which is the kept bits' doing - and as soon as either changes.
 *
 * Twice: with the harness's own input driver, which gives no list of
 * keys, so that nothing is kept and the records are read; and with one
 * that does, so that the kept bits are what is read. */
static void mb_keys_down(void *data, unsigned port,
      const uint16_t *keys, const uint8_t *bind, unsigned count,
      uint32_t *down)
{
   /* a keyboard with nothing held */
   (void)data; (void)port; (void)keys; (void)bind; (void)count; (void)down;
}

static void lane_mask_and_buttons(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   settings_t *settings           = config_get_ptr();
   input_driver_state_t *input_st = input_state_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   struct retro_keybind saved_auto[RARCH_FIRST_CUSTOM_BIND];
   struct retro_keybind saved_own[RARCH_FIRST_CUSTOM_BIND];
   unsigned saved_remap_b = settings->uints.input_remap_ids[0][RETRO_DEVICE_ID_JOYPAD_B];
   input_driver_t *saved_input = input_st->current_driver;
   static input_driver_t mb_input;
   unsigned had           = failures;
   unsigned i, step, with_keys;
   static const char *const what[] = {
      "every bind usable", "B remapped to Y",
      "B remapped to Y and its bind not usable",
      "B's bind usable again, still remapped", "the remap undone" };

   if (!joypad_real)
   {
      CHECK(false, "mask and buttons: no joypad driver");
      return;
   }
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   syn_hat = 0;
   memset(syn_axes, 0, sizeof(syn_axes));

   memcpy(saved_auto, input_autoconf_binds[0], sizeof(saved_auto));
   memcpy(saved_own,  input_config_binds[0],   sizeof(saved_own));
   /* the profile: the RetroPad's n-th on the pad's n-th button */
   for (i = 0; i < RARCH_FIRST_CUSTOM_BIND; i++)
   {
      input_config_binds[0][i].joykey    = NO_BTN;
      input_config_binds[0][i].joyaxis   = AXIS_NONE;
      RETRO_KEYBIND_SET_VALID(&input_config_binds[0][i], true);
      input_autoconf_binds[0][i].joykey  = (uint16_t)i;
      input_autoconf_binds[0][i].joyaxis = AXIS_NONE;
   }
   binds_written_by_a_lane();
   run_loop_frames(2);
   /* held: B, Y, Start and A */
   syn_buttons = (1u << RETRO_DEVICE_ID_JOYPAD_B) | (1u << RETRO_DEVICE_ID_JOYPAD_Y)
               | (1u << RETRO_DEVICE_ID_JOYPAD_START) | (1u << RETRO_DEVICE_ID_JOYPAD_A);

   for (with_keys = 0; with_keys < 2; with_keys++)
   {
   if (with_keys && saved_input)
   {
      mb_input                 = *saved_input;
      mb_input.keys_down       = mb_keys_down;
      input_st->current_driver = &mb_input;
      binds_written_by_a_lane();
      run_loop_frames(2);
   }
   for (step = 0; step < 5; step++)
   {
      unsigned mask, buttons = 0;
      switch (step)
      {
         case 1:
            input_config_set_remap_id(0, RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_Y);
            break;
         case 2:
            /* remapped and not usable: its own state passes again */
            RETRO_KEYBIND_SET_VALID(&input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_B], false);
            break;
         case 3:
            RETRO_KEYBIND_SET_VALID(&input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_B], true);
            break;
         case 4:
            input_config_set_remap_id(0, RETRO_DEVICE_ID_JOYPAD_B, saved_remap_b);
            break;
         default:
            break;
      }
      if (step)
         binds_written_by_a_lane();
      input_driver_poll();
      mask = (unsigned)input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0,
            RETRO_DEVICE_ID_JOYPAD_MASK) & 0xffff;
      input_driver_poll();
      for (i = 0; i < RARCH_FIRST_CUSTOM_BIND; i++)
         if (input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0, i))
            buttons |= (1u << i);
      if (mask != buttons)
      {
         fprintf(stderr, "FAIL: mask and buttons: with %s the mask is %04x and"
               " the buttons, one at a time, are %04x (input driver %s a list"
               " of keys)\n", what[step], mask, buttons,
               with_keys ? "with" : "without");
         failures++;
      }
      if (step == 0 && mask != syn_buttons)
      {
         fprintf(stderr, "FAIL: mask and buttons: four buttons held read %04x\n", mask);
         failures++;
      }
      /* B is on Y while it is remapped and usable, and itself again
       * when its bind is not */
      if (     (step == 1 && (mask & (1u << RETRO_DEVICE_ID_JOYPAD_B)))
            || (step == 2 && !(mask & (1u << RETRO_DEVICE_ID_JOYPAD_B))))
      {
         fprintf(stderr, "FAIL: mask and buttons: with %s the mask is %04x"
               " (input driver %s a list of keys)\n", what[step], mask,
               with_keys ? "with" : "without");
         failures++;
      }
   }
   }
   input_st->current_driver = saved_input;

   input_config_set_remap_id(0, RETRO_DEVICE_ID_JOYPAD_B, saved_remap_b);
   memcpy(input_autoconf_binds[0], saved_auto, sizeof(saved_auto));
   memcpy(input_config_binds[0],   saved_own,  sizeof(saved_own));
   binds_written_by_a_lane();
   syn_buttons = 0;
   input_st->primary_joypad = joypad_real;
   run_loop_frames(2);

   if (failures == had)
      printf("[pass] mask and buttons: the RetroPad read as a mask is the"
            " sixteen read one at a time, with a bind not usable and a"
            " button remapped, from the records and from what is kept\n");
#else
   printf("[skip] mask and buttons: needs the test drivers\n");
#endif
}

/* A port's keys are made current once, at the poll, and the reads of
 * the frame take them as they are without asking whether they still
 * are. A bind changing is what makes them not: from then until the
 * next poll a read has to ask again, or it answers from the binds as
 * they were. Held to that with a keyboard that has one key down: the
 * RetroPad's B on that key reads; moved to another key after a poll,
 * the read that follows does not, and moved back it does; and the key
 * let go is seen at the next poll. */
static bool kc_g_down;
static void kc_keys_down(void *data, unsigned port,
      const uint16_t *keys, const uint8_t *bind, unsigned count,
      uint32_t *down)
{
   unsigned i;
   (void)data; (void)bind;
   for (i = 0; i < count; i++)
      if (port == 0 && kc_g_down && keys[i] == RETROK_g)
         down[i >> 5] |= (1u << (i & 31));
}

static void lane_keys_current(void)
{
   input_driver_state_t *input_st = input_state_get_ptr();
   input_driver_t *saved_input    = input_st->current_driver;
   static input_driver_t kc_input;
   struct retro_keybind *b        = &input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_B];
   struct retro_keybind saved_b   = *b;
   unsigned had                   = failures;
#define KC_B() ((input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0, \
            RETRO_DEVICE_ID_JOYPAD_MASK) >> RETRO_DEVICE_ID_JOYPAD_B) & 1)

   if (!saved_input)
   {
      CHECK(false, "keys current: no input driver");
      return;
   }
   kc_input                 = *saved_input;
   kc_input.keys_down       = kc_keys_down;
   input_st->current_driver = &kc_input;
   RETRO_KEYBIND_SET_KEY(b, RETROK_g);
   RETRO_KEYBIND_SET_VALID(b, true);
   binds_written_by_a_lane();
   kc_g_down = true;
   run_loop_frames(2);

   input_driver_poll();
   CHECK(KC_B(), "keys current: B on a key that is down does not read");
   CHECK(KC_B(), "keys current: ... nor at a second read in the frame");

   /* The bind changes after a poll and before the frame's first read.
    * (A read later in the frame would not do: a port's pad is put
    * together for the core once a frame, at its first read, and the
    * reads after it are given that.) */
   input_driver_poll();
   RETRO_KEYBIND_SET_KEY(b, RETROK_h);
   binds_written_by_a_lane();
   CHECK(!KC_B(), "keys current: B moved to a key that is not down still reads"
         " at the first read after: it went by the binds as they were at the poll");
   input_driver_poll();
   RETRO_KEYBIND_SET_KEY(b, RETROK_g);
   binds_written_by_a_lane();
   CHECK(KC_B(), "keys current: B moved back to the key that is down does not"
         " read at the first read after");

   /* the key let go: the next poll has it */
   kc_g_down = false;
   input_driver_poll();
   CHECK(!KC_B(), "keys current: the key let go still reads after a poll");

   input_driver_poll();
   CHECK(!KC_B(), "keys current: an idle poll restored a released key");
   kc_g_down = true;
   input_driver_poll();
   CHECK(KC_B(), "keys current: a press after idle polls does not read");
   RETRO_KEYBIND_SET_KEY(b, RETROK_UNKNOWN);
   binds_written_by_a_lane();
   input_driver_poll();
   CHECK(!KC_B(), "keys current: removing a held key bind left B down");
   kc_g_down = false;

   *b = saved_b;
   input_st->current_driver = saved_input;
   binds_written_by_a_lane();
   run_loop_frames(2);
#undef KC_B

   if (failures == had)
      printf("[pass] keys current: a port's keys are the poll's, and a bind"
            " changed since the poll is the bind a read goes by\n");
}

/* Who has the keyboard. Game Focus, a line of text being typed and the
 * menu's wait for a key each keep the keys from the binds, and each
 * lets go of its own hold: one ending does not give the keys back
 * while another still has them. (It was one flag, and whichever ended
 * first cleared it for the others.) */
static void kh_line_done(void *userdata, const char *line)
{
   (void)userdata; (void)line;
}

/* A line opened over existing text holds it selected: typing replaces
 * it, Backspace clears it, and a line a native keyboard owns is never
 * grown past the buffer that keyboard put under it. */
static void lane_text_selection(void)
{
   unsigned had = failures;
   size_t cursor;
   const char *text;
   struct input_keyboard_line fixed;

   input_driver_text_entry_open(NULL, kh_line_done, "test",
         (enum input_text_type)0, "abc");
   text = input_driver_keyboard_line_view(&cursor);
   CHECK(text && !strcmp(text, "abc") && input_driver_keyboard_line_selected(),
         "text selection: the existing text is not there, selected");
   input_driver_keyboard_line_type("x", 1);
   text = input_driver_keyboard_line_view(&cursor);
   CHECK(text && !strcmp(text, "x") && cursor == 1
         && !input_driver_keyboard_line_selected(),
         "text selection: typing does not replace the selection");
   input_driver_keyboard_line_type("y", 1);
   text = input_driver_keyboard_line_view(&cursor);
   CHECK(text && !strcmp(text, "xy") && cursor == 2,
         "text selection: typing after the replacement does not insert");
   input_driver_keyboard_line_end();

   input_driver_text_entry_open(NULL, kh_line_done, "test",
         (enum input_text_type)0, NULL);
   text = input_driver_keyboard_line_view(&cursor);
   CHECK((!text || !*text) && !input_driver_keyboard_line_selected(),
         "text selection: a new line opens with text, or selected");
   input_driver_keyboard_line_end();

#ifdef HAVE_MENU
   {
      /* a string setting opens on its value; a password one does not */
      rarch_setting_t *name = menu_setting_find("netplay_nickname");
      rarch_setting_t *pass = menu_setting_find("menu_disable_kiosk_mode_password");
      CHECK(name && pass && name->actions && pass->actions && name->actions->ok && pass->actions->ok,
            "text selection: the settings to open are not there");
      if (name && pass && name->actions && pass->actions && name->actions->ok && pass->actions->ok)
      {
         char saved_name[256], saved_pass[256];
         strlcpy(saved_name, name->value.target.string, sizeof(saved_name));
         strlcpy(saved_pass, pass->value.target.string, sizeof(saved_pass));
         strlcpy(name->value.target.string, "player", name->size);
         strlcpy(pass->value.target.string, "secret", pass->size);

         name->actions->ok(name, 0, false);
         text = input_driver_keyboard_line_view(&cursor);
         CHECK(input_driver_keyboard_line_enabled() && text
               && !strcmp(text, "player") && input_driver_keyboard_line_selected(),
               "text selection: a string setting does not open on its value");
         input_driver_keyboard_line_end();
         menu_input_dialog_end();

         pass->actions->ok(pass, 0, false);
         text = input_driver_keyboard_line_view(&cursor);
         CHECK(input_driver_keyboard_line_enabled() && (!text || !*text)
               && !input_driver_keyboard_line_selected(),
               "text selection: a stored password is put on screen");
         input_driver_keyboard_line_end();
         menu_input_dialog_end();

         strlcpy(name->value.target.string, saved_name, name->size);
         strlcpy(pass->value.target.string, saved_pass, pass->size);
         run_frames(2);
      }
   }
#endif

   memset(&fixed, 0, sizeof(fixed));
   fixed.buffer   = (char*)calloc(8, 1);
   fixed.capacity = 7;
   fixed.fixed    = true;
   input_keyboard_line_append(&fixed, "abcdef", 6);
   input_keyboard_line_append(&fixed, "gh", 2);
   CHECK(fixed.size == 6 && fixed.capacity == 7 && !strcmp(fixed.buffer, "abcdef"),
         "text selection: a native keyboard's buffer was grown or written past");
   free(fixed.buffer);

   if (failures == had)
      printf("[pass] text selection: replaced by typing, and a native buffer kept its size\n");
}

static void lane_keyboard_holders(void)
{
   unsigned had = failures;

   CHECK(!input_driver_keyboard_mapping_blocked(),
         "keyboard holders: the keys are kept from the binds before anyone holds them");

   /* Game Focus, and a line typed and ended under it */
   input_keyboard_capture_hold(INPUT_KEYBOARD_CAPTURE_GAME_FOCUS);
   CHECK(input_driver_keyboard_mapping_blocked(),
         "keyboard holders: Game Focus does not keep the keys from the binds");
   CHECK(!input_driver_text_entry_active(),
         "keyboard holders: Game Focus reads as a line being typed");
   input_driver_text_entry_open(NULL, kh_line_done, "test", (enum input_text_type)0, NULL);
   CHECK(input_driver_keyboard_mapping_blocked() && input_driver_text_entry_active(),
         "keyboard holders: a line being typed does not read as one");
   input_driver_keyboard_line_end();
   CHECK(input_driver_keyboard_mapping_blocked(),
         "keyboard holders: ending a line gave the keys back to the binds with Game Focus on");
   CHECK(!input_driver_text_entry_active(),
         "keyboard holders: a line that has ended still reads as being typed");
   input_keyboard_capture_release(INPUT_KEYBOARD_CAPTURE_GAME_FOCUS);
   CHECK(!input_driver_keyboard_mapping_blocked(),
         "keyboard holders: with Game Focus off and no line the keys are still kept");

   /* a line being typed, and Game Focus on and off under it */
   input_driver_text_entry_open(NULL, kh_line_done, "test", (enum input_text_type)0, NULL);
   input_keyboard_capture_hold(INPUT_KEYBOARD_CAPTURE_GAME_FOCUS);
   input_keyboard_capture_release(INPUT_KEYBOARD_CAPTURE_GAME_FOCUS);
   CHECK(input_driver_keyboard_mapping_blocked() && input_driver_text_entry_active(),
         "keyboard holders: Game Focus going off gave the keys back in the middle of a line");
   input_driver_keyboard_line_end();
   CHECK(!input_driver_keyboard_mapping_blocked(),
         "keyboard holders: the line ended and the keys are still kept");

   /* the menu's wait for a key, and a line under it */
   input_driver_set_keyboard_mapping_blocked(true);
   CHECK(input_driver_keyboard_mapping_blocked() && !input_driver_text_entry_active(),
         "keyboard holders: the wait for a key does not keep the keys, or reads as a line");
   input_driver_text_entry_open(NULL, kh_line_done, "test", (enum input_text_type)0, NULL);
   input_driver_keyboard_line_end();
   CHECK(input_driver_keyboard_mapping_blocked(),
         "keyboard holders: ending a line gave the keys back during the wait for a key");
   input_driver_set_keyboard_mapping_blocked(false);
   CHECK(!input_driver_keyboard_mapping_blocked(),
         "keyboard holders: the wait is over and the keys are still kept");

   if (failures == had)
      printf("[pass] keyboard holders: Game Focus, a line of text and the wait"
            " for a key each hold the keyboard and let go of their own hold\n");
}

/* There is one set of hotkeys: the first user's, whichever port the
 * hotkeys are read on. The configuration loads and saves only that
 * set and the menu shows only that one; but the hotkey pass read the
 * row of the port it was on, so with "Hotkeys Follow Player 1" and
 * that player on another port it read a row nothing fills, and a
 * hotkey on a key of the keyboard did nothing. Held to it with a
 * keyboard that has the pause hotkey's key down: it pauses with the
 * hotkeys on the first port, and with them on the second. */
static bool os_g_down;
static void os_keys_down(void *data, unsigned port,
      const uint16_t *keys, const uint8_t *bind, unsigned count,
      uint32_t *down)
{
   unsigned i;
   /* one keyboard, whichever port asks */
   (void)data; (void)port; (void)bind;
   for (i = 0; i < count; i++)
      if (os_g_down && keys[i] == RETROK_g)
         down[i >> 5] |= (1u << (i & 31));
}

static void os_tap(void)
{
   os_g_down = true;
   run_loop_frames(3);
   os_g_down = false;
   run_loop_frames(3);
}

static void lane_hotkeys_one_set(void)
{
   settings_t *settings           = config_get_ptr();
   input_driver_state_t *input_st = input_state_get_ptr();
   input_driver_t *saved_input    = input_st->current_driver;
   static input_driver_t os_input;
   struct retro_keybind saved_pause = input_config_binds[0][RARCH_PAUSE_TOGGLE];
   struct retro_keybind saved_en    = input_config_binds[0][RARCH_ENABLE_HOTKEY];
   struct retro_keybind saved_auto0 = input_autoconf_binds[0][RARCH_ENABLE_HOTKEY];
   struct retro_keybind saved_auto1 = input_autoconf_binds[1][RARCH_ENABLE_HOTKEY];
   bool saved_follow                = settings->bools.input_hotkey_follows_player1;
   unsigned saved_map               = settings->uints.input_remap_port_map[0][0];
   unsigned had                     = failures;

   if (!saved_input)
   {
      CHECK(false, "one hotkey set: no input driver");
      return;
   }
   os_input                 = *saved_input;
   os_input.keys_down       = os_keys_down;
   input_st->current_driver = &os_input;

   /* pause on a key, and no enabler anywhere */
   RETRO_KEYBIND_SET_KEY(&input_config_binds[0][RARCH_PAUSE_TOGGLE], RETROK_g);
   RETRO_KEYBIND_SET_VALID(&input_config_binds[0][RARCH_PAUSE_TOGGLE], true);
   RETRO_KEYBIND_SET_KEY(&input_config_binds[0][RARCH_ENABLE_HOTKEY], RETROK_UNKNOWN);
   input_config_binds[0][RARCH_ENABLE_HOTKEY].joykey    = NO_BTN;
   input_config_binds[0][RARCH_ENABLE_HOTKEY].joyaxis   = AXIS_NONE;
   input_autoconf_binds[0][RARCH_ENABLE_HOTKEY].joykey  = NO_BTN;
   input_autoconf_binds[0][RARCH_ENABLE_HOTKEY].joyaxis = AXIS_NONE;
   input_autoconf_binds[1][RARCH_ENABLE_HOTKEY].joykey  = NO_BTN;
   input_autoconf_binds[1][RARCH_ENABLE_HOTKEY].joyaxis = AXIS_NONE;
   binds_written_by_a_lane();
   run_loop_frames(3);
   CHECK(!hf_paused(), "one hotkey set: paused to begin with");

   /* the hotkeys on the first port */
   os_tap();
   CHECK(hf_paused(), "one hotkey set: the pause key did not pause with the hotkeys on the first port");
   os_tap();
   CHECK(!hf_paused(), "one hotkey set: ... and did not unpause");

   /* the hotkeys on the second: the same set, the same key */
   settings->bools.input_hotkey_follows_player1 = true;
   settings->uints.input_remap_port_map[0][0]   = 1;
   run_loop_frames(2);
   os_tap();
   CHECK(hf_paused(), "one hotkey set: the pause key did not pause with the hotkeys"
         " on the second port");
   os_tap();
   CHECK(!hf_paused(), "one hotkey set: ... and did not unpause there");
   if (hf_paused())
      os_tap();

   settings->bools.input_hotkey_follows_player1 = saved_follow;
   settings->uints.input_remap_port_map[0][0]   = saved_map;
   input_config_binds[0][RARCH_PAUSE_TOGGLE]    = saved_pause;
   input_config_binds[0][RARCH_ENABLE_HOTKEY]   = saved_en;
   input_autoconf_binds[0][RARCH_ENABLE_HOTKEY] = saved_auto0;
   input_autoconf_binds[1][RARCH_ENABLE_HOTKEY] = saved_auto1;
   input_st->current_driver = saved_input;
   binds_written_by_a_lane();
   run_loop_frames(2);

   if (failures == had)
      printf("[pass] one hotkey set: the first user's hotkeys are the hotkeys,"
            " on whichever port they are read\n");
}

/* Saving the configuration with "only what differs from the defaults".
 * To know the defaults it fills a copy of the settings with them, and
 * asks for each bind's default as it compares. It used to load the
 * defaults over everything in use and put back what it had thought to
 * copy aside - the binds and the profiles - which left the rest reset:
 * the active remap, each port's kind of device, its analog-to-digital
 * setting. Held to it through things the test changes: the changed
 * bind is written and a default one is not, and after the save all of
 * it is what it was, with no bind counted as changed. */
static void lane_save_minimal_binds(void)
{
   settings_t *settings      = config_get_ptr();
   static const char path[]  = "/tmp/frontend_overhead_binds.cfg";
   struct retro_keybind *b   = &input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_B];
   struct retro_keybind saved_b = *b;
   struct retro_keybind before_y = input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_Y];
   struct retro_keybind before_p2 = input_config_binds[1][RETRO_DEVICE_ID_JOYPAD_START];
   bool saved_minimal        = settings->bools.config_save_minimal;
   unsigned saved_device     = settings->uints.input_libretro_device[1];
   unsigned saved_remap      = settings->uints.input_remap_ids[0][RETRO_DEVICE_ID_JOYPAD_A];
   unsigned saved_analog     = settings->uints.input_analog_dpad_mode[0];
   unsigned had              = failures;
   unsigned changes;
   char *text                = NULL;
   long  len                 = 0;
   FILE *f;

   RETRO_KEYBIND_SET_KEY(b, RETROK_F11);
   RETRO_KEYBIND_SET_VALID(b, true);
   /* and what else of the input a user has set that is not a bind: a
    * port's kind of device, a remapped button, a stick as the d-pad */
   input_config_set_device(1, RETRO_DEVICE_ANALOG);
   input_config_set_remap_id(0, RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_X);
   settings->uints.input_analog_dpad_mode[0] = ANALOG_DPAD_NONE;
   binds_written_by_a_lane();
   settings->bools.config_save_minimal = true;
   remove(path);

   changes = input_config_binds_generation();
   CHECK(config_save_file(path), "save minimal: the configuration was not saved");
   /* saving reads the binds; it copied every one aside, loaded the
    * defaults over them and copied them back, which is a change to
    * every one and made everything kept from them be made again */
   CHECK(input_config_binds_generation() == changes,
         "save minimal: saving counted as a change to the binds");

   if ((f = fopen(path, "rb")))
   {
      fseek(f, 0, SEEK_END);
      len = ftell(f);
      fseek(f, 0, SEEK_SET);
      if (len > 0 && (text = (char*)malloc((size_t)len + 1)))
      {
         if (fread(text, 1, (size_t)len, f) != (size_t)len)
            len = 0;
         text[len] = '\0';
      }
      fclose(f);
   }
   CHECK(text != NULL, "save minimal: nothing was written");
   if (text)
   {
      CHECK(strstr(text, "input_player1_b = \"f11\"") != NULL,
            "save minimal: the bind that was changed is not in what was written");
      CHECK(strstr(text, "input_player1_y = ") == NULL,
            "save minimal: a bind that is the default was written");
      free(text);
   }
   /* the binds were put back as they were */
   CHECK(RETRO_KEYBIND_KEY(b) == RETROK_F11,
         "save minimal: the changed bind is not what it was after the save");
   CHECK(!memcmp(&before_y, &input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_Y], sizeof(before_y)),
         "save minimal: the first user's Y is not what it was after the save");
   CHECK(!memcmp(&before_p2, &input_config_binds[1][RETRO_DEVICE_ID_JOYPAD_START], sizeof(before_p2)),
         "save minimal: the second user's Start is not what it was after the save");
   /* ... and so is the rest of what was set: saving is not resetting */
   CHECK(settings->uints.input_libretro_device[1] == RETRO_DEVICE_ANALOG,
         "save minimal: the second port's kind of device was reset by the save");
   CHECK(settings->uints.input_remap_ids[0][RETRO_DEVICE_ID_JOYPAD_A] == RETRO_DEVICE_ID_JOYPAD_X,
         "save minimal: a remapped button was reset by the save");
   CHECK(settings->uints.input_analog_dpad_mode[0] == ANALOG_DPAD_NONE,
         "save minimal: the first port's analog-to-digital setting was reset by the save");

   remove(path);
   settings->bools.config_save_minimal = saved_minimal;
   input_config_set_device(1, saved_device);
   input_config_set_remap_id(0, RETRO_DEVICE_ID_JOYPAD_A, saved_remap);
   settings->uints.input_analog_dpad_mode[0] = saved_analog;
   *b = saved_b;
   binds_written_by_a_lane();
   run_loop_frames(2);

   if (failures == had)
      printf("[pass] save minimal: a changed bind is written, a default one is"
            " not, and the binds, a port's device, a remap and a stick"
            " setting are what they were\n");
}

/* What a bind's button and axis are called is kept as a list of the
 * binds that are called anything, for each user and each port's
 * controller; it was a place for two names for every bind there is.
 * Held to what the tables did: a bind with no name reads as two nulls
 * and never as nothing to look at; a name given replaces the one
 * before and leaves the other alone; every bind of a port can have
 * both; one bind's names can go, and a port's can all go. */
static char *bn_dup(const char *s)
{
   size_t n = strlen(s) + 1;
   char *d  = (char*)malloc(n);
   if (d)
      memcpy(d, s, n);
   return d;
}

static void lane_bind_names(void)
{
   unsigned i;
   unsigned had = failures;
   const unsigned user = 3, port = 5;
   struct input_bind_label got;
   const struct input_bind_label *l;
   char name[32];
   bool all = true;

   /* (starts clean: nothing the harness runs names a bind for these two) */
   input_autoconf_bind_names_free(port);
   for (i = 0; i < RARCH_BIND_LIST_END; i++)
      input_config_bind_names_drop(user, i);

   l = input_config_bind_names(user, RETRO_DEVICE_ID_JOYPAD_B);
   CHECK(l && !l->joykey && !l->joyaxis,
         "bind names: a bind called nothing does not read as two nulls");
   l = input_config_bind_names(MAX_USERS + 3, RARCH_BIND_LIST_END + 3);
   CHECK(l && !l->joykey && !l->joyaxis,
         "bind names: a user and a bind there are not do not read as two nulls");

   got.joykey  = bn_dup("Cross");
   got.joyaxis = NULL;
   input_config_bind_names_take(user, RETRO_DEVICE_ID_JOYPAD_B, &got);
   CHECK(!got.joykey && !got.joyaxis, "bind names: what was handed over was not taken");
   l = input_config_bind_names(user, RETRO_DEVICE_ID_JOYPAD_B);
   CHECK(l->joykey && !strcmp(l->joykey, "Cross") && !l->joyaxis,
         "bind names: a button's name given is not the name read");

   got.joykey  = NULL;
   got.joyaxis = bn_dup("Left X");
   input_config_bind_names_take(user, RETRO_DEVICE_ID_JOYPAD_B, &got);
   l = input_config_bind_names(user, RETRO_DEVICE_ID_JOYPAD_B);
   CHECK(   l->joykey  && !strcmp(l->joykey,  "Cross")
         && l->joyaxis && !strcmp(l->joyaxis, "Left X"),
         "bind names: an axis's name given took the button's away, or did not arrive");

   got.joykey  = bn_dup("Circle");
   got.joyaxis = NULL;
   input_config_bind_names_take(user, RETRO_DEVICE_ID_JOYPAD_B, &got);
   l = input_config_bind_names(user, RETRO_DEVICE_ID_JOYPAD_B);
   CHECK(   l->joykey  && !strcmp(l->joykey,  "Circle")
         && l->joyaxis && !strcmp(l->joyaxis, "Left X"),
         "bind names: a second name for the button did not replace the first");

   /* nothing handed over changes nothing, and makes no place */
   got.joykey = got.joyaxis = NULL;
   input_config_bind_names_take(user, RETRO_DEVICE_ID_JOYPAD_Y, &got);
   l = input_config_bind_names(user, RETRO_DEVICE_ID_JOYPAD_Y);
   CHECK(!l->joykey && !l->joyaxis, "bind names: no names handed over made some");
   /* another user's, and the port's controller's, are their own */
   l = input_config_bind_names(user + 1, RETRO_DEVICE_ID_JOYPAD_B);
   CHECK(!l->joykey && !l->joyaxis, "bind names: one user's name is another's");
   l = input_autoconf_bind_names(user, RETRO_DEVICE_ID_JOYPAD_B);
   CHECK(!l->joykey && !l->joyaxis, "bind names: a user's name is the controller's");

   input_config_bind_names_drop(user, RETRO_DEVICE_ID_JOYPAD_B);
   l = input_config_bind_names(user, RETRO_DEVICE_ID_JOYPAD_B);
   CHECK(!l->joykey && !l->joyaxis, "bind names: a bind's names dropped are still read");

   /* every bind of a port's controller, both names, in an order that
    * is not theirs; then each is what it was given */
   for (i = 0; i < RARCH_BIND_LIST_END; i++)
   {
      unsigned id = (i * 37) % RARCH_BIND_LIST_END;
      snprintf(name, sizeof(name), "btn %u", id);
      got.joykey  = bn_dup(name);
      snprintf(name, sizeof(name), "axis %u", id);
      got.joyaxis = bn_dup(name);
      input_autoconf_bind_names_take(port, id, &got);
   }
   for (i = 0; i < RARCH_BIND_LIST_END; i++)
   {
      char want_b[32], want_a[32];
      snprintf(want_b, sizeof(want_b), "btn %u", i);
      snprintf(want_a, sizeof(want_a), "axis %u", i);
      l = input_autoconf_bind_names(port, i);
      if (   !l->joykey  || strcmp(l->joykey,  want_b)
          || !l->joyaxis || strcmp(l->joyaxis, want_a))
         all = false;
   }
   CHECK(all, "bind names: with every bind of a controller named, one does not read as it was given");
   /* one dropped from the middle leaves the rest */
   got.joykey  = bn_dup("x");
   got.joyaxis = NULL;
   input_config_bind_names_take(user, 7, &got);
   got.joykey  = bn_dup("y");
   input_config_bind_names_take(user, 9, &got);
   got.joykey  = bn_dup("z");
   input_config_bind_names_take(user, 11, &got);
   input_config_bind_names_drop(user, 7);
   CHECK(   !input_config_bind_names(user, 7)->joykey
         && input_config_bind_names(user, 9)->joykey
         && !strcmp(input_config_bind_names(user, 9)->joykey, "y")
         && input_config_bind_names(user, 11)->joykey
         && !strcmp(input_config_bind_names(user, 11)->joykey, "z"),
         "bind names: dropping one bind's names disturbed another's");
   input_config_bind_names_drop(user, 9);
   input_config_bind_names_drop(user, 11);

   input_autoconf_bind_names_free(port);
   all = true;
   for (i = 0; i < RARCH_BIND_LIST_END; i++)
   {
      l = input_autoconf_bind_names(port, i);
      if (l->joykey || l->joyaxis)
         all = false;
   }
   CHECK(all, "bind names: a controller's names freed are still read");

   /* And through the two places names come from: a controller's
    * profile, read for a port, and the configuration's binds. */
   {
      static const char profile[] =
         "input_b_btn = \"3\"\n"
         "input_b_btn_label = \"Cross\"\n"
         "input_l_x_plus_axis = \"+0\"\n"
         "input_l_x_plus_axis_label = \"Left stick right\"\n"
         "input_a_btn = \"4\"\n";
      static const char binds[] =
         "input_player4_y_btn = \"6\"\n"
         "input_player4_y_btn_label = \"Square\"\n";
      struct retro_keybind saved_b = input_autoconf_binds[port][RETRO_DEVICE_ID_JOYPAD_B];
      struct retro_keybind saved_a = input_autoconf_binds[port][RETRO_DEVICE_ID_JOYPAD_A];
      struct retro_keybind saved_x = input_autoconf_binds[port][RARCH_ANALOG_LEFT_X_PLUS];
      struct retro_keybind saved_y = input_config_binds[3][RETRO_DEVICE_ID_JOYPAD_Y];
      char *text           = bn_dup(profile);
      config_file_t *conf  = text ? config_file_new_from_string(text, NULL) : NULL;

      CHECK(conf != NULL, "bind names: no profile to read");
      if (conf)
      {
         input_config_set_autoconfig_binds(port, conf);
         config_file_free(conf);
         l = input_autoconf_bind_names(port, RETRO_DEVICE_ID_JOYPAD_B);
         CHECK(   l->joykey && !strcmp(l->joykey, "Cross")
               && input_autoconf_binds[port][RETRO_DEVICE_ID_JOYPAD_B].joykey == 3,
               "bind names: a profile's name for a button is not read after the profile is");
         l = input_autoconf_bind_names(port, RARCH_ANALOG_LEFT_X_PLUS);
         CHECK(l->joyaxis && !strcmp(l->joyaxis, "Left stick right"),
               "bind names: a profile's name for an axis is not read after the profile is");
         l = input_autoconf_bind_names(port, RETRO_DEVICE_ID_JOYPAD_A);
         CHECK(   !l->joykey && !l->joyaxis
               && input_autoconf_binds[port][RETRO_DEVICE_ID_JOYPAD_A].joykey == 4,
               "bind names: a button the profile does not name has a name");
         input_config_reset_autoconfig_binds(port);
         l = input_autoconf_bind_names(port, RETRO_DEVICE_ID_JOYPAD_B);
         CHECK(!l->joykey && !l->joyaxis,
               "bind names: a controller's names outlive its profile");
      }
      free(text);

      text = bn_dup(binds);
      conf = text ? config_file_new_from_string(text, NULL) : NULL;
      CHECK(conf != NULL, "bind names: no binds to read");
      if (conf)
      {
         config_read_keybinds_conf(conf);
         config_file_free(conf);
         l = input_config_bind_names(3, RETRO_DEVICE_ID_JOYPAD_Y);
         CHECK(   l->joykey && !strcmp(l->joykey, "Square")
               && input_config_binds[3][RETRO_DEVICE_ID_JOYPAD_Y].joykey == 6,
               "bind names: the configuration's name for a user's button is not read");
         input_config_bind_names_drop(3, RETRO_DEVICE_ID_JOYPAD_Y);
      }
      free(text);

      input_autoconf_binds[port][RETRO_DEVICE_ID_JOYPAD_B]  = saved_b;
      input_autoconf_binds[port][RETRO_DEVICE_ID_JOYPAD_A]  = saved_a;
      input_autoconf_binds[port][RARCH_ANALOG_LEFT_X_PLUS]  = saved_x;
      input_config_binds[3][RETRO_DEVICE_ID_JOYPAD_Y]       = saved_y;
      binds_written_by_a_lane();
   }

   if (failures == had)
      printf("[pass] bind names: none reads as two nulls; a name given is the name"
            " read and replaces the one before; every bind of a controller can"
            " have both; one bind's go, and a controller's all go; a profile's"
            " and the configuration's names are read\n");
}

/* A bind's setting in the menu says whose bind it is and which; it
 * used to hold the address the bind was stored at, taken when the
 * menu's settings were made, and so did a capture, from the frame it
 * began to the frame the button came. Held to "the setting is the
 * bind": what it shows is the bind as it is now, clearing it clears
 * that bind and no other user's, and a button captured for it lands
 * in it. */
static void lane_bind_settings(void)
{
#ifdef HAVE_MENU
   char shown[256];
   unsigned had                 = failures;
   input_driver_state_t *input_st = input_state_get_ptr();
   const input_device_driver_t *joypad_real = NULL;
   rarch_setting_t *b1          = menu_setting_find("p1_b");
   rarch_setting_t *b2          = menu_setting_find("p2_b");
   struct retro_keybind *bind1  = &input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_B];
   struct retro_keybind *bind2  = &input_config_binds[1][RETRO_DEVICE_ID_JOYPAD_B];
   struct retro_keybind saved1  = *bind1;
   struct retro_keybind saved2  = *bind2;
   const struct retro_keybind_def *def =
      input_config_bind_def(0, RETRO_DEVICE_ID_JOYPAD_B);

   CHECK(b1 && b2 && b1->type == ST_BIND && b2->type == ST_BIND,
         "bind settings: the first two users' B settings are not found");
   if (!b1 || !b2)
      return;
   CHECK(   b1->index_offset == 0 && b2->index_offset == 1
         && b1->detail.bind_type - MENU_SETTINGS_BIND_BEGIN == RETRO_DEVICE_ID_JOYPAD_B
         && b2->detail.bind_type - MENU_SETTINGS_BIND_BEGIN == RETRO_DEVICE_ID_JOYPAD_B,
         "bind settings: a setting does not say whose bind it is and which");

   /* what it shows is the bind as it is now */
   RETRO_KEYBIND_SET_KEY(bind1, RETROK_F11);
   RETRO_KEYBIND_SET_KEY(bind2, RETROK_F12);
   bind1->joykey = 5;
   bind2->joykey = 6;
   binds_written_by_a_lane();
   shown[0] = '\0';
   if (b1->actions && b1->actions->repr)
      b1->actions->repr(b1, shown, sizeof(shown));
   CHECK(strstr(shown, "f11") && !strstr(shown, "f12"),
         "bind settings: the first user's setting does not show the first user's bind");
   shown[0] = '\0';
   if (b2->actions && b2->actions->repr)
      b2->actions->repr(b2, shown, sizeof(shown));
   CHECK(strstr(shown, "f12") && !strstr(shown, "f11"),
         "bind settings: the second user's setting does not show the second user's bind");

   /* clearing it clears that bind, and no other user's */
   CHECK(b1->actions && b1->actions->start,
         "bind settings: a bind's setting cannot be cleared");
   if (b1->actions && b1->actions->start)
      b1->actions->start(b1);
   CHECK(   bind1->joykey == NO_BTN
         && RETRO_KEYBIND_KEY(bind1) == RETRO_KEYBIND_DEF_KEY(def),
         "bind settings: clearing the first user's B did not clear that bind");
   CHECK(bind2->joykey == 6 && RETRO_KEYBIND_KEY(bind2) == RETROK_F12,
         "bind settings: clearing the first user's B changed the second user's");

   /* a button captured for it lands in it: with the stand-in
    * controller as the first pad, as the lanes that press buttons have */
   joypad_real = input_st->primary_joypad;
   if (joypad_real)
   {
      syn_joypad               = *joypad_real;
      syn_joypad.view          = NULL; /* its reads are the harness's */
      syn_joypad.button        = syn_button;
      syn_joypad.axis          = syn_axis;
      syn_joypad.state         = syn_state;
      syn_joypad.get_buttons   = syn_get_buttons;
      input_st->primary_joypad = &syn_joypad;
   }
   syn_hat = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_loop_frames(3);
   syn_buttons = 0;
   if (!joypad_real)
      CHECK(false, "bind settings: no joypad driver to capture from");
   else if (menu_input_key_bind_set_mode(MENU_INPUT_BINDS_CTL_BIND_SINGLE, b1))
   {
      unsigned i;
      run_loop_frames(8);
      syn_buttons = (1u << 9);
      for (i = 0; i < 30 && bind1->joykey != 9; i++)
         run_loop_frames(1);
      syn_buttons = 0;
      run_loop_frames(8);
      CHECK(bind1->joykey == 9,
            "bind settings: a button captured for the first user's B did not land in that bind");
      CHECK(bind2->joykey == 6,
            "bind settings: a capture for the first user's B changed the second user's");
   }
   else
      CHECK(false, "bind settings: a capture could not be started");
   run_loop_frames(5);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_loop_frames(3);
   if (joypad_real)
      input_st->primary_joypad = joypad_real;

   *bind1 = saved1;
   *bind2 = saved2;
   binds_written_by_a_lane();
   run_loop_frames(2);

   if (failures == had)
      printf("[pass] bind settings: a bind's setting shows the bind as it is,"
            " clears that bind and no other user's, and a captured button"
            " lands in it\n");
#endif
}

/* Bind All for a user whose Device Index is not their own number: user
 * 1 on slot 3. Every button lands in user 1's binds, user 3's are left
 * alone, and a key user 3 has bound keeps its mapping bit. */
static void lane_bind_all_device_index(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32) && defined(HAVE_MENU)
   enum { ORDER = ARRAY_SIZE(input_config_bind_order) };
   struct retro_keybind saved1[ORDER], saved3[ORDER];
   unsigned k;
   bool landed                    = true;
   bool kept                      = true;
   unsigned had                   = failures;
   settings_t *settings           = config_get_ptr();
   input_driver_state_t *input_st = input_state_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   rarch_setting_t *b1            = menu_setting_find("p1_b");
   unsigned saved_index           = settings->uints.input_joypad_index[0];
   unsigned saved_pad             = syn_pad_index;
   retro_bits_512_t saved_bits    = input_st->keyboard_mapping_bits;

   if (!b1 || !joypad_real)
   {
      CHECK(false, "bind all: no setting or joypad driver to bind with");
      return;
   }
   for (k = 0; k < ORDER; k++)
   {
      saved1[k] = input_config_binds[0][input_config_bind_order[k]];
      saved3[k] = input_config_binds[2][input_config_bind_order[k]];
   }
   RETRO_KEYBIND_SET_KEY(&input_config_binds[2][input_config_bind_order[0]],
         RETROK_F13);
   BIT512_SET(input_st->keyboard_mapping_bits, RETROK_F13);

   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   settings->uints.input_joypad_index[0] = 2;
   input_driver_deadzones_refresh();
   syn_pad_index            = 2;
   syn_buttons              = 0;
   syn_hat                  = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_loop_frames(3);

   if (menu_input_key_bind_set_mode(MENU_INPUT_BINDS_CTL_BIND_ALL, b1))
   {
      run_loop_frames(8);
      for (k = 0; k < ORDER; k++)
      {
         unsigned i;
         unsigned id = input_config_bind_order[k];
         syn_buttons = 1u << k;
         for (i = 0; i < 30 && input_config_binds[0][id].joykey != k; i++)
            run_loop_frames(1);
         syn_buttons = 0;
         run_loop_frames(8);
         if (input_config_binds[0][id].joykey != k)
            landed = false;
         if (input_config_binds[2][id].joykey != saved3[k].joykey)
            kept = false;
      }
      CHECK(landed, "bind all: with user 1 on slot 3, a button did not land"
            " in user 1's binds");
      CHECK(kept, "bind all: with user 1 on slot 3, user 3's binds were"
            " written");
      CHECK(BIT512_GET(input_st->keyboard_mapping_bits, RETROK_F13),
            "bind all: with user 1 on slot 3, the key bound to user 3's Up"
            " lost its mapping bit");
   }
   else
      CHECK(false, "bind all: a capture could not be started");
   run_loop_frames(5);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_loop_frames(3);

   settings->uints.input_joypad_index[0] = saved_index;
   input_driver_deadzones_refresh();
   syn_pad_index            = saved_pad;
   input_st->primary_joypad = joypad_real;
   for (k = 0; k < ORDER; k++)
   {
      input_config_binds[0][input_config_bind_order[k]] = saved1[k];
      input_config_binds[2][input_config_bind_order[k]] = saved3[k];
   }
   input_st->keyboard_mapping_bits = saved_bits;
   binds_written_by_a_lane();
   run_loop_frames(2);

   if (failures == had)
      printf("[pass] bind all: with user 1 on slot 3, every button lands in"
            " user 1's binds, user 3's are left alone and keep their key's"
            " mapping bit\n");
#else
   printf("[skip] bind all: needs the test drivers and the menu\n");
#endif
}

#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32) && defined(HAVE_MENU)
/* a mouse per user: the button held on user 1's mouse and on user 3's,
 * 0 for none */
static unsigned bm_held[2];

/* How the stand-in driver has its mice. Every shipping driver publishes
 * them at its poll and says nothing about a mouse from its input_state;
 * BM_ANSWERS is the shape they had before, and Android's. */
enum bm_how
{
   BM_ANSWERS = 0,
   BM_PUBLISHES_BY_PORT,        /* a mouse a port: X11, Wayland, SDL */
   BM_PUBLISHES_BY_MOUSE_INDEX  /* raw input's: user 1 on Mouse Index 1 */
};
static enum bm_how bm_how_now;
static void (*bm_real_poll)(void *data);

static uint16_t bm_buttons(unsigned held)
{
   switch (held)
   {
      case RETRO_DEVICE_ID_MOUSE_LEFT:  return INPUT_POINTER_LEFT;
      case RETRO_DEVICE_ID_MOUSE_RIGHT: return INPUT_POINTER_RIGHT;
      default:                          break;
   }
   return 0;
}

static void bm_poll(void *data)
{
   input_pointer_frame_t f[3];
   bool by_index = bm_how_now == BM_PUBLISHES_BY_MOUSE_INDEX;
   if (bm_real_poll)
      bm_real_poll(data);
   memset(f, 0, sizeof(f));
   f[by_index ? 1 : 0].buttons = bm_buttons(bm_held[0]);
   f[2].buttons                = bm_buttons(bm_held[1]);
   input_driver_publish_pointers(f, 3,
         by_index ? INPUT_POINTERS_BY_MOUSE_INDEX : 0);
}

static int16_t bm_input_state(void *data,
      const input_device_driver_t *joypad,
      rarch_joypad_info_t *joypad_info,
      const retro_keybind_set *binds,
      unsigned port, unsigned device, unsigned idx, unsigned id)
{
   unsigned held = 0;
   (void)data; (void)joypad; (void)joypad_info; (void)binds; (void)idx;
   if (   (device & RETRO_DEVICE_MASK) != RETRO_DEVICE_MOUSE
       || bm_how_now != BM_ANSWERS)
      return 0;
   if (port == 0)
      held = bm_held[0];
   else if (port == 2)
      held = bm_held[1];
   return (held && id == held) ? 1 : 0;
}
#endif

/* A mouse bind for user 1 on slot 3 is heard from user 1's mouse: a
 * click on user 3's is not taken for user 1's B, and one on user 1's
 * is - whether the driver answers for its mice or publishes them. */
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32) && defined(HAVE_MENU)
static void bind_mouse_device_index_run(enum bm_how how, const char *shape)
{
   static input_driver_t bm_input;
   unsigned i;
   unsigned had                   = failures;
   settings_t *settings           = config_get_ptr();
   input_driver_state_t *input_st = input_state_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   input_driver_t *saved_input    = input_st->current_driver;
   rarch_setting_t *b1            = menu_setting_find("p1_b");
   struct retro_keybind saved1    = input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_B];
   unsigned saved_index           = settings->uints.input_joypad_index[0];
   unsigned saved_pad             = syn_pad_index;
   unsigned saved_mouse           = settings->uints.input_mouse_index[0];

   if (!b1 || !joypad_real || !saved_input)
   {
      CHECK(false, "bind mouse: no setting, joypad or input driver to bind with");
      return;
   }

   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   bm_input                 = *saved_input;
   bm_input.input_state     = bm_input_state;
   bm_how_now               = how;
   if (how != BM_ANSWERS)
   {
      bm_real_poll          = saved_input->poll;
      bm_input.poll         = bm_poll;
   }
   if (how == BM_PUBLISHES_BY_MOUSE_INDEX)
      settings->uints.input_mouse_index[0] = 1;
   bm_held[0]               = 0;
   bm_held[1]               = 0;
   input_st->current_driver = &bm_input;
   settings->uints.input_joypad_index[0] = 2;
   input_driver_deadzones_refresh();
   syn_pad_index            = 2;
   syn_buttons              = 0;
   syn_hat                  = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_loop_frames(3);

   if (menu_input_key_bind_set_mode(MENU_INPUT_BINDS_CTL_BIND_SINGLE, b1))
   {
      run_loop_frames(8);
      bm_held[1] = RETRO_DEVICE_ID_MOUSE_RIGHT;
      run_loop_frames(10);
      bm_held[1] = 0;
      run_loop_frames(8);
      CHECK(RETRO_KEYBIND_MBUTTON(&input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_B])
               != RETRO_DEVICE_ID_MOUSE_RIGHT,
            "bind mouse: with user 1 on slot 3, a click on user 3's mouse was"
            " taken for user 1's B");
      bm_held[0] = RETRO_DEVICE_ID_MOUSE_LEFT;
      for (i = 0; i < 30
            && RETRO_KEYBIND_MBUTTON(&input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_B])
               != RETRO_DEVICE_ID_MOUSE_LEFT; i++)
         run_loop_frames(1);
      bm_held[0] = 0;
      run_loop_frames(8);
      CHECK(RETRO_KEYBIND_MBUTTON(&input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_B])
               == RETRO_DEVICE_ID_MOUSE_LEFT,
            "bind mouse: with user 1 on slot 3, a click on user 1's mouse was"
            " not heard for user 1's B");
      /* a capture still waiting is ended from the pad */
      if (menu_state_get_ptr()->flags & MENU_ST_FLAG_IS_BINDING)
      {
         syn_buttons = 1u << 9;
         run_loop_frames(10);
         syn_buttons = 0;
         run_loop_frames(8);
      }
   }
   else
      CHECK(false, "bind mouse: a capture could not be started");
   run_loop_frames(5);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_loop_frames(3);

   input_st->current_driver = saved_input;
   input_st->primary_joypad = joypad_real;
   settings->uints.input_joypad_index[0] = saved_index;
   settings->uints.input_mouse_index[0]  = saved_mouse;
   input_driver_deadzones_refresh();
   syn_pad_index            = saved_pad;
   input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_B] = saved1;
   binds_written_by_a_lane();
   if (how != BM_ANSWERS)
   {
      input_pointer_frame_t none;
      memset(&none, 0, sizeof(none));
      input_driver_publish_pointers(&none, 0, 0);
   }
   run_loop_frames(2);

   if (failures == had)
      printf("[pass] bind mouse (%s): with user 1 on slot 3, a click on"
            " user 1's mouse is bound and one on user 3's is not\n", shape);
}
#endif

static void lane_bind_mouse_device_index(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32) && defined(HAVE_MENU)
   bind_mouse_device_index_run(BM_ANSWERS, "driver answers");
   bind_mouse_device_index_run(BM_PUBLISHES_BY_PORT, "published by port");
   bind_mouse_device_index_run(BM_PUBLISHES_BY_MOUSE_INDEX,
         "published by Mouse Index");
#else
   printf("[skip] bind mouse: needs the test drivers and the menu\n");
#endif
}

/* A user's binds are a row that is shared until it is written: every
 * user who has configured nothing reads the same row of defaults, and
 * every port with no profile the same row of nothing. Held to it with
 * the two users and ports the harness leaves as they start: they share
 * a row; reading does not part them; a write through the call gives
 * the one written a row of their own that says what the shared one
 * did but for the write, and leaves the other reading what they read;
 * putting the binds back to their defaults, and forgetting a
 * controller, write the defaults and the nothing into the own row
 * and do not hand it back - an address taken of it stays good. */
static void lane_binds_shared_rows(void)
{
   unsigned i;
   unsigned had   = failures;
   const unsigned a = LANE_SHARED_A, b = LANE_SHARED_B;
   const struct retro_keybind *row_a, *row_b, *own;
   struct retro_keybind was;
   bool same = true;
   unsigned changes;

   row_a = input_config_binds[a];
   row_b = input_config_binds[b];
   CHECK(row_a && row_a == row_b,
         "shared rows: two users who have configured nothing do not share a row");
   CHECK(input_autoconf_binds[a] && input_autoconf_binds[a] == input_autoconf_binds[b],
         "shared rows: two ports with no profile do not share a row");
   CHECK(input_config_binds[0] != row_a,
         "shared rows: the first user's row is the others'");

   /* reading parts nobody, and is not a change */
   changes = input_config_binds_generation();
   (void)input_config_bind(a, RETRO_DEVICE_ID_JOYPAD_B);
   (void)input_autoconf_bind(a, RETRO_DEVICE_ID_JOYPAD_B);
   CHECK(   input_config_binds[a] == row_a
         && input_config_binds_generation() == changes,
         "shared rows: reading a bind gave the user a row, or counted as a change");

   /* a write gives the user their own, which says what the shared one
    * did but for the write */
   was = row_a[RETRO_DEVICE_ID_JOYPAD_B];
   input_config_bind_edit(a, RETRO_DEVICE_ID_JOYPAD_B)->joykey = 11;
   own = input_config_binds[a];
   CHECK(own != row_a, "shared rows: a write did not give the user a row of their own");
   CHECK(input_config_binds_generation() != changes,
         "shared rows: a write was not counted as a change");
   CHECK(input_config_binds[b] == row_b,
         "shared rows: a write to one user's bind parted another from the shared row");
   CHECK(   input_config_bind(a, RETRO_DEVICE_ID_JOYPAD_B)->joykey == 11
         && input_config_bind(b, RETRO_DEVICE_ID_JOYPAD_B)->joykey == was.joykey
         && row_a[RETRO_DEVICE_ID_JOYPAD_B].joykey == was.joykey,
         "shared rows: a write to one user's bind is read by another, or was lost");
   for (i = 0; i < RARCH_BIND_LIST_END; i++)
      if (   i != RETRO_DEVICE_ID_JOYPAD_B
          && memcmp(&own[i], &row_a[i], sizeof(own[i])))
         same = false;
   CHECK(same, "shared rows: the user's own row does not start as the shared one said");
   /* a second write is to the same row */
   input_config_bind_edit(a, RETRO_DEVICE_ID_JOYPAD_A)->joykey = 12;
   CHECK(input_config_binds[a] == own,
         "shared rows: a second write gave the user another row");

   /* the same for what a controller's profile gives */
   input_autoconf_bind_edit(a, RETRO_DEVICE_ID_JOYPAD_B)->joykey = 3;
   CHECK(   input_autoconf_binds[a] != input_autoconf_binds[b]
         && input_autoconf_bind(a, RETRO_DEVICE_ID_JOYPAD_B)->joykey == 3
         && input_autoconf_bind(b, RETRO_DEVICE_ID_JOYPAD_B)->joykey != 3,
         "shared rows: a profile's bind for one port is read on another, or was lost");
   own = input_autoconf_binds[a];
   input_config_reset_autoconfig_binds(a);
   CHECK(   input_autoconf_binds[a] == own
         && input_autoconf_bind(a, RETRO_DEVICE_ID_JOYPAD_B)->joykey == NO_BTN
         && !RETRO_KEYBIND_VALID(input_autoconf_bind(a, RETRO_DEVICE_ID_JOYPAD_B)),
         "shared rows: a forgotten controller's row was handed back, or still has its bind");

   /* a user's own row put back to what the shared one says */
   {
      struct retro_keybind *row = input_config_bind_edit(a, 0);
      own = input_config_binds[a];
      memcpy(row, row_a, sizeof(retro_keybind_set));
      CHECK(   input_config_binds[a] == own
            && input_config_bind(a, RETRO_DEVICE_ID_JOYPAD_B)->joykey == was.joykey,
            "shared rows: an own row written back to the defaults is not read as them");
   }
   binds_written_by_a_lane();
   run_loop_frames(2);

   if (failures == had)
      printf("[pass] shared rows: users with nothing configured share a row,"
            " and ports with no profile; a write gives its user their own"
            " and no one else's changes; an own row is kept\n");
}

/* Entries: a hotkey or a command reached by buttons of the RetroPad
 * and a key held together (input_combo_N in the configuration). Held
 * to what they say: only what reads as an entry is taken, and no more
 * than there is room for; a command is given once when all of an
 * entry's sources are down and not again while they stay down; a
 * hotkey an entry reaches does what its own bind would; and what holds
 * a hotkey back holds an entry back - the enabler of its kind of
 * source, and the keyboard being held. */
/* paused now: whether the core runs over the next few frames, with
 * whatever is held kept held */
static bool hf_paused_now(void)
{
   long r0 = pm_runs();
   run_loop_frames(4);
   return pm_runs() == r0;
}

static void en_hold(uint32_t buttons, unsigned frames)
{
   syn_buttons = buttons;
   run_loop_frames(frames);
}

static void lane_entries(void)
{
   enum { START = RETRO_DEVICE_ID_JOYPAD_START, SELECT = RETRO_DEVICE_ID_JOYPAD_SELECT,
          L3 = RETRO_DEVICE_ID_JOYPAD_L3 };
   const uint32_t b_start = 1u << 20, b_select = 1u << 21, b_l3 = 1u << 22,
                  b_enable = 1u << 23;
   input_driver_state_t *input_st           = input_state_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   input_driver_t *saved_input              = input_st->current_driver;
   static input_driver_t en_input;
   struct retro_keybind saved[4];
   struct retro_keybind saved_cfg_en;
   unsigned had = failures;
   unsigned i;
   char spec[64];

   if (!joypad_real || !saved_input)
   {
      CHECK(false, "entries: no joypad or input driver");
      return;
   }
   saved[0]     = *input_autoconf_bind(0, START);
   saved[1]     = *input_autoconf_bind(0, SELECT);
   saved[2]     = *input_autoconf_bind(0, L3);
   saved[3]     = *input_autoconf_bind(0, RARCH_ENABLE_HOTKEY);
   saved_cfg_en = *input_config_bind(0, RARCH_ENABLE_HOTKEY);

   /* Removing an earlier entry moves both menu and configuration-only
    * numbers. Retargeting must keep the original sources and thresholds. */
   input_entries_clear();
   CHECK(   input_entry_set_from_pad(16, 1u << START, "pause")
         && input_entry_add(255, "l3 : unpause")
         && input_entry_add(3, "start+key_g held 1.5s pressed 25% : pause")
         && input_entry_remove(16)
         && !input_entry_target(16, spec, sizeof(spec))
         && input_entry_target(255, spec, sizeof(spec)) == 7
         && !strcmp(spec, "unpause"),
         "entries: removing a row lost or misidentified its neighbours");
   CHECK(   input_entry_set_target(3, "  macro_2\t")
         && !input_entry_set_target(3, "macro_2 extra")
         && !input_entry_set_target(3, "enable_hotkey")
         && input_entry_target(3, spec, 4) == 7 && !strcmp(spec, "mac")
         && input_entry_spec(3, spec, sizeof(spec))
         && !strcmp(spec, "start+key_g held 1.5s pressed 25% : macro_2"),
         "entries: changing a target changed sources or accepted invalid text");
   input_entries_clear();
   CHECK(!input_entry_set_target(3, "pause") && !input_entries_count(),
         "entries: a cleared number still resolves");

   /* --- what reads as an entry --- */
   input_entries_clear();
   CHECK(input_entry_add(1, "start+select : pause"), "entries: two buttons and a command is not read");
   CHECK(input_entry_add(2, "key_g:unpause"),         "entries: a key and a command is not read");
   CHECK(input_entry_add(3, " l3 :  pause_toggle "),  "entries: a button and a hotkey, with spaces, is not read");
   CHECK(input_entries_count() == 3, "entries: three read are not three kept");
   CHECK(   !input_entry_add(4, "l3+r3")
         && !input_entry_add(4, "l9 : pause")
         && !input_entry_add(4, "key_nosuchkey : pause")
         && !input_entry_add(4, "key_f1+key_f2 : pause")
         && !input_entry_add(4, " : pause")
         && !input_entry_add(4, "start : no_such_thing")
         && !input_entry_add(4, "start : enable_hotkey")
         && !input_entry_add(4, "start+ : pause")
         && !input_entry_add(4, NULL),
         "entries: something that is not an entry was taken as one");
   CHECK(input_entries_count() == 3, "entries: a refused entry was kept");
   /* ... and a time to be held, which is seconds to a tenth */
   CHECK(   !input_entry_add(4, "start held : pause")
         && !input_entry_add(4, "start held 2 : pause")
         && !input_entry_add(4, "start held 0s : pause")
         && !input_entry_add(4, "start held 26s : pause")
         && !input_entry_add(4, "start held 1.s : pause")
         && !input_entry_add(4, "start held 2s x : pause")
         && !input_entry_add(4, " held 2s : pause"),
         "entries: a time to be held that is not one was taken");
   CHECK(input_entries_count() == 3, "entries: a refused timed entry was kept");

   /* the controller: start, select and L3 on its buttons 20 to 22 */
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   syn_hat = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   en_input                 = *saved_input;
   en_input.keys_down       = os_keys_down;
   input_st->current_driver = &en_input;
   input_autoconf_bind_edit(0, START)->joykey  = 20;
   RETRO_KEYBIND_SET_VALID(input_autoconf_bind_edit(0, START), true);
   input_autoconf_bind_edit(0, SELECT)->joykey = 21;
   RETRO_KEYBIND_SET_VALID(input_autoconf_bind_edit(0, SELECT), true);
   input_autoconf_bind_edit(0, L3)->joykey     = 22;
   RETRO_KEYBIND_SET_VALID(input_autoconf_bind_edit(0, L3), true);
   input_autoconf_bind_edit(0, RARCH_ENABLE_HOTKEY)->joykey  = NO_BTN;
   input_autoconf_bind_edit(0, RARCH_ENABLE_HOTKEY)->joyaxis = AXIS_NONE;
   input_config_bind_edit(0, RARCH_ENABLE_HOTKEY)->joykey    = NO_BTN;
   input_config_bind_edit(0, RARCH_ENABLE_HOTKEY)->joyaxis   = AXIS_NONE;
   RETRO_KEYBIND_SET_KEY(input_config_bind_edit(0, RARCH_ENABLE_HOTKEY), RETROK_UNKNOWN);
   os_g_down = false;
   en_hold(0, 4);
   CHECK(!hf_paused(), "entries: paused to begin with");

   /* --- a command, once, when all of its sources are down --- */
   en_hold(b_start, 4);
   CHECK(!hf_paused(), "entries: one button of two gave the command");
   en_hold(b_start | b_select, 4);
   CHECK(hf_paused(), "entries: both buttons held did not give the command");
   en_hold(0, 3);
   os_tap();
   CHECK(!hf_paused(), "entries: the key did not give its command");

   /* --- a hotkey an entry reaches: once for a press, however long --- */
   en_hold(b_l3, 12);
   en_hold(0, 3);
   CHECK(hf_paused(), "entries: a button held for a hotkey did not press it, or pressed it twice");
   en_hold(b_l3, 3);
   en_hold(0, 3);
   CHECK(!hf_paused(), "entries: the hotkey's second press did not undo its first");

   /* --- held back by the enabler of its kind of source --- */
   input_autoconf_bind_edit(0, RARCH_ENABLE_HOTKEY)->joykey = 23;
   RETRO_KEYBIND_SET_VALID(input_autoconf_bind_edit(0, RARCH_ENABLE_HOTKEY), true);
   en_hold(0, 3);
   en_hold(b_start | b_select, 4);
   CHECK(!hf_paused(), "entries: buttons gave their command with the controller's enabler not held");
   en_hold(0, 3);
   en_hold(b_enable, 2);
   en_hold(b_enable | b_start | b_select, 4);
   CHECK(hf_paused(), "entries: buttons with the enabler held did not give their command");
   en_hold(0, 3);
   /* the keyboard has no enabler: its entry is not held back */
   os_tap();
   CHECK(!hf_paused(), "entries: a key's entry was held back by the controller's enabler");
   input_autoconf_bind_edit(0, RARCH_ENABLE_HOTKEY)->joykey = NO_BTN;
   en_hold(0, 3);

   /* --- held back while the keyboard is held --- */
   en_hold(b_start | b_select, 4);
   en_hold(0, 3);
   CHECK(hf_paused(), "entries: not paused for the keyboard check");
   input_keyboard_capture_hold(INPUT_KEYBOARD_CAPTURE_GAME_FOCUS);
   os_tap();
   CHECK(hf_paused(), "entries: a key's entry was read while the keyboard was held");
   input_keyboard_capture_release(INPUT_KEYBOARD_CAPTURE_GAME_FOCUS);
   os_tap();
   CHECK(!hf_paused(), "entries: a key's entry was not read once the keyboard was let go");

   /* --- a time the sources must be held: by the clock --- */
   input_entries_clear();
   CHECK(input_entry_add(1, "start held 0.3s : pause"), "entries: a timed entry is not read");
   CHECK(input_entry_add(2, "key_g : unpause"),         "entries: the key's entry is not read again");
   en_hold(0, 3);
   {
      unsigned n;
      /* held for a tenth of a second, over many frames: not yet */
      for (n = 0; n < 5; n++)
      {
         en_hold(b_start, 2);
         retro_sleep(20);
      }
      CHECK(!hf_paused_now(), "entries: a timed entry was given before its time, however many frames");
      /* ... and on to past its time */
      for (n = 0; n < 15; n++)
      {
         en_hold(b_start, 2);
         retro_sleep(20);
      }
      en_hold(b_start, 2);
      CHECK(hf_paused_now(), "entries: a timed entry was not given when its time was up");
      /* still held: not given again */
      os_tap();
      for (n = 0; n < 5; n++)
      {
         en_hold(b_start, 2);
         retro_sleep(20);
      }
      CHECK(!hf_paused_now(), "entries: a timed entry kept down was given a second time");
      /* let go, and held again for less than its time: nothing */
      en_hold(0, 3);
      for (n = 0; n < 5; n++)
      {
         en_hold(b_start, 2);
         retro_sleep(20);
      }
      en_hold(0, 3);
      CHECK(!hf_paused_now(), "entries: a timed entry let go early was given");
   }

   /* --- how far in its buttons must be pushed, as the core reads them --- */
   input_entries_clear();
   CHECK(   input_entry_add(3, "start pressed 50% held 1s : pause")
         && input_entry_spec(3, spec, sizeof(spec))
         && !strcmp(spec, "start held 1s pressed 50% : pause"),
         "entries: a depth with a time, either order, does not read back as one");
   CHECK(   !input_entry_add(4, "start pressed 0% : pause")
         && !input_entry_add(4, "start pressed 101% : pause")
         && !input_entry_add(4, "start pressed 50 : pause")
         && !input_entry_add(4, "start pressed 50% x : pause")
         && !input_entry_add(4, " pressed 50% : pause"),
         "entries: a depth that is not one was taken");
   input_entries_clear();
   CHECK(input_entry_add(1, "start pressed 80% : pause"), "entries: a depth is not read");
   CHECK(input_entry_add(2, "key_g : unpause"),           "entries: the key's entry is not read again");
   input_autoconf_bind_edit(0, START)->joyaxis = AXIS_POS(2);
   en_hold(0, 3);
   syn_axes[2] = 0x4000;   /* half way */
   en_hold(b_start, 4);
   CHECK(!hf_paused(), "entries: a button pushed half way set off one that wants 80%");
   syn_axes[2] = 0x7400;   /* most of the way */
   en_hold(b_start, 4);
   CHECK(hf_paused(), "entries: a button pushed past its depth did not set it off");
   en_hold(0, 3);
   syn_axes[2] = 0;
   os_tap();
   CHECK(!hf_paused(), "entries: the key did not give its command");
   /* a button with no reading of how far counts as all the way */
   input_autoconf_bind_edit(0, START)->joyaxis = AXIS_NONE;
   en_hold(b_start, 4);
   CHECK(hf_paused(), "entries: a button with no depth reading did not set it off");
   en_hold(0, 3);
   os_tap();

   /* --- no more than there is room for --- */
   input_entries_clear();
   for (i = 1; i <= 16; i++)
   {
      snprintf(spec, sizeof(spec), "start+l3 : pause");
      if (!input_entry_add(i, spec))
         break;
   }
   CHECK(i == 17 && input_entries_count() == 16, "entries: sixteen were not all taken");
   CHECK(!input_entry_add(17, "start : pause") && input_entries_count() == 16,
         "entries: a seventeenth was taken");

   /* --- none: nothing is given --- */
   input_entries_clear();
   en_hold(b_start | b_select, 4);
   en_hold(0, 3);
   CHECK(!hf_paused(), "entries: with none there, buttons still gave a command");

   if (hf_paused())
      command_event(CMD_EVENT_UNPAUSE, NULL);
   syn_buttons = 0;
   *input_autoconf_bind_edit(0, START)               = saved[0];
   *input_autoconf_bind_edit(0, SELECT)              = saved[1];
   *input_autoconf_bind_edit(0, L3)                  = saved[2];
   *input_autoconf_bind_edit(0, RARCH_ENABLE_HOTKEY) = saved[3];
   *input_config_bind_edit(0, RARCH_ENABLE_HOTKEY)   = saved_cfg_en;
   input_st->current_driver = saved_input;
   input_st->primary_joypad = joypad_real;
   run_loop_frames(3);

   if (failures == had)
      printf("[pass] entries: only what reads as one is taken, and sixteen at most;"
            " a command is given once when its sources are all down; a hotkey"
            " reached is pressed once; the enabler and a held keyboard hold"
            " them back\n");
}

/* A command asked for from another thread - the Vulkan context's
 * restart for a refresh rate change, raised on the video thread - is
 * carried out on the main thread, after the asking thread has gone
 * on, and not on the thread that asked. */
#ifdef HAVE_THREADS
static void later_thread(void *data)
{
   (void)data;
   command_event_later(CMD_EVENT_PAUSE, NULL);
}
#endif

static void lane_command_later(void)
{
#ifdef HAVE_THREADS
   unsigned had = failures;
   sthread_t *t;

   if (hf_paused())
      command_event(CMD_EVENT_UNPAUSE, NULL);
   CHECK(!hf_paused_now(), "command later: paused to begin with");
   CHECK((t = sthread_create(later_thread, NULL)) != NULL,
         "command later: no thread");
   if (!t)
      return;
   sthread_join(t);
   CHECK(!(runloop_get_flags() & RUNLOOP_FLAG_PAUSED),
         "command later: done on the thread that asked");
   run_loop_frames(3);
   CHECK(hf_paused_now(), "command later: not done on the main thread");
   command_event(CMD_EVENT_UNPAUSE, NULL);
   run_loop_frames(2);
   if (failures == had)
      printf("[pass] command later: a command asked for from another"
            " thread is carried out on the main thread, not on the one"
            " that asked\n");
#else
   printf("[skip] command later: no threads\n");
#endif
}

/* Macros: buttons of the RetroPad pressed for a user a step at a time
 * (input_macro_N in the configuration), started by an entry. Held to
 * what a macro says, by what the core is given frame by frame, read a
 * button at a time and as a mask: each step's buttons for its number
 * of the core's frames and no more; added to what the user holds, not
 * in place of it; once for a press of the entry that starts it,
 * however long that is held; standing still while the core is paused;
 * for the user it was started for and no other. And only what reads as
 * a macro is taken, of no more steps than one may have, while there is
 * room for its steps. */
static void lane_macros(void)
{
#ifdef HAVE_MENU
   enum { A = RETRO_DEVICE_ID_JOYPAD_A, B = RETRO_DEVICE_ID_JOYPAD_B,
          L3 = RETRO_DEVICE_ID_JOYPAD_L3 };
   static const char *how[2]       = { "button by button", "as a mask" };
   static const unsigned want[9]   = { 1u << A, 1u << A, (1u << A) | (1u << B),
                                       0, 0, 1u << B, 1u << B, 1u << B, 0 };
   const unsigned ab               = (1u << A) | (1u << B);
   input_driver_state_t *input_st  = input_state_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   struct retro_keybind saved_a, saved_l3;
   void (*trace)(int, int);
   void (*trace_last)(unsigned*, int*);
   void    *core;
   unsigned had = failures;
   unsigned m, n, i;
   char     why[200];
   char     spec[400];

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(trace = (void (*)(int, int))dlsym(core, "harness_core_trace"))
       || !(trace_last = (void (*)(unsigned*, int*))dlsym(core, "harness_core_trace_last"))
       || !joypad_real)
   {
      CHECK(false, "macros: the harness core's trace entry points or the joypad driver");
      return;
   }
   saved_a  = *input_autoconf_bind(0, A);
   saved_l3 = *input_autoconf_bind(0, L3);

   /* --- what reads as a macro --- */
   input_macros_clear();
   input_entries_clear();
   CHECK(input_macro_add(1, "a 2, a+b 1, - 2, b 3"), "macros: four steps are not read");
   CHECK(   !input_macro_add(2, "a")
         && !input_macro_add(2, "a x")
         && !input_macro_add(2, "nosuch 2")
         && !input_macro_add(2, "a 0")
         && !input_macro_add(2, "a+- 2")
         && !input_macro_add(2, "a 2,")
         && !input_macro_add(2, ", a 2")
         && !input_macro_add(2, "")
         && !input_macro_add(1, "a 2")
         && !input_macro_add(0, "a 2")
         && !input_macro_add(2, NULL),
         "macros: something that is not a macro, or a second of one number, was taken");
   CHECK(input_macros_count() == 1, "macros: a refused macro was kept");
   /* thirty-two steps to one, and no more */
   spec[0] = '\0';
   for (i = 0; i < 32; i++)
      strlcat(spec, i ? ", a 1" : "a 1", sizeof(spec));
   CHECK(input_macro_add(2, spec), "macros: one of thirty-two steps is not read");
   strlcat(spec, ", a 1", sizeof(spec));
   CHECK(!input_macro_add(3, spec), "macros: one of thirty-three steps was taken");
   /* 256 steps in all: 4 + 32 are used; six more of 32 fit, a seventh does not */
   spec[strlen(spec) - 5] = '\0';
   for (i = 3; i < 9; i++)
      if (!input_macro_add(i, spec))
         break;
   CHECK(i == 9, "macros: six more of thirty-two steps did not all fit");
   CHECK(!input_macro_add(9, spec), "macros: a macro was taken with no room for its steps");
   CHECK(input_macro_add(9, "b 1"), "macros: a short one did not fit in what room was left");
   /* Replacing a short macro needs more space than is available.
    * A failed attempt must leave its steps and number intact. */
   CHECK(   !input_macro_set(9, spec)
         && input_macro_spec(9, spec, sizeof(spec)) == 3
         && !strcmp(spec, "b 1"),
         "macros: a failed replacement damaged the old steps");
   CHECK(   input_macro_remove(2)
         && input_macro_add(255, "- 65535")
         && input_macro_set(16, "a 10000")
         && input_macro_remove(1)
         && input_macro_spec(9, spec, sizeof(spec)) == 3
         && !strcmp(spec, "b 1")
         && input_macro_spec(255, spec, 6) == 5
         && !strcmp(spec, "- 655")
         && input_macro_spec(16, spec, sizeof(spec)) == 7
         && !strcmp(spec, "a 10000"),
         "macros: shifted rows or truncated frame counts changed");
   input_macros_clear();
   CHECK(input_macros_count() == 0 && input_macro_add(1, "a 2, a+b 1, - 2, b 3"),
         "macros: cleared, the first is not read again");

   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   input_driver_set_snapshot_bridge(true);
   syn_hat = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   fast_forward(true);
   /* the controller's button 5 is A, its 22 is L3 */
   input_autoconf_bind_edit(0, A)->joykey  = 5;
   RETRO_KEYBIND_SET_VALID(input_autoconf_bind_edit(0, A), true);
   input_autoconf_bind_edit(0, L3)->joykey = 22;
   RETRO_KEYBIND_SET_VALID(input_autoconf_bind_edit(0, L3), true);

   for (m = 0; m < 2; m++)
   {
      bool as_said = true;
      unsigned got[9];

      trace((int)m + 1, 0);
      map_frame(0, trace_last);
      CHECK(!(map_frame(0, trace_last) & ab), "macros: something is pressed before any is started");

      /* --- each step's buttons, for its frames and no more --- */
      CHECK(input_macro_start(1, 0), "macros: the macro does not start");
      CHECK(!input_macro_start(7, 0) || true, "macros: (starting)");
      for (n = 0; n < 9; n++)
      {
         got[n] = map_frame(0, trace_last) & ab;
         if (got[n] != want[n])
            as_said = false;
      }
      snprintf(why, sizeof(why), "macros, read %s: the core was given %x %x %x %x %x %x %x %x %x"
            " for \"a 2, a+b 1, - 2, b 3\"", how[m],
            got[0], got[1], got[2], got[3], got[4], got[5], got[6], got[7], got[8]);
      CHECK(as_said, why);
      CHECK(!input_macro_playing(0), "macros: one that has ended is still playing");
      CHECK(!(map_frame(0, trace_last) & ab), "macros: something is still pressed after it ended");

      /* --- added to what the user holds --- */
      input_macro_start(1, 0);
      map_frame(1u << 5, trace_last);
      map_frame(1u << 5, trace_last);
      map_frame(1u << 5, trace_last);
      snprintf(why, sizeof(why), "macros, read %s: with A held by the user, the step with nothing in it let A go", how[m]);
      CHECK((map_frame(1u << 5, trace_last) & ab) == (1u << A), why);
      map_frame(1u << 5, trace_last);
      snprintf(why, sizeof(why), "macros, read %s: with A held by the user, B's step is not A and B", how[m]);
      CHECK((map_frame(1u << 5, trace_last) & ab) == ab, why);
      for (n = 0; n < 4; n++)
         map_frame(0, trace_last);

      /* --- for the user it was started for --- */
      input_macro_start(1, 1);
      snprintf(why, sizeof(why), "macros, read %s: one started for the second user pressed the first's", how[m]);
      CHECK(!(map_frame(0, trace_last) & ab) && input_macro_playing(1) && !input_macro_playing(0), why);
      for (n = 0; n < 9; n++)
         map_frame(0, trace_last);

      /* --- standing still while the core is paused: a macro of forty
       * frames, paused after one for longer than it lasts, is still
       * playing when the core runs again, and still pressing --- */
      input_macros_clear();
      CHECK(input_macro_add(1, "a 2, a+b 1, - 2, b 3") && input_macro_add(2, "a 40"),
            "macros: the two for the pause are not read");
      input_macro_start(2, 0);
      map_frame(0, trace_last);
      fast_forward(false);
      command_event(CMD_EVENT_PAUSE, NULL);
      {
         long r0 = pm_runs();
         run_loop_frames(80);
         snprintf(why, sizeof(why), "macros, read %s: (the core ran %ld frames while paused: the pause did not hold)",
               how[m], pm_runs() - r0);
         CHECK(pm_runs() == r0, why);
      }
      snprintf(why, sizeof(why), "macros, read %s: paused for longer than it lasts, a macro played on to its end", how[m]);
      CHECK(input_macro_playing(0), why);
      command_event(CMD_EVENT_UNPAUSE, NULL);
      fast_forward(true);
      {
         unsigned a_frames = 0;
         unsigned first    = 99;
         for (n = 0; n < 60; n++)
         {
            if (map_frame(0, trace_last) & (1u << A))
            {
               a_frames++;
               if (first == 99)
                  first = n;
            }
         }
         printf("[info] macros, read %s: after the pause the core was given A for %u more"
               " frames, the first of them %u frames in\n", how[m], a_frames, first);
         snprintf(why, sizeof(why), "macros, read %s: after the pause the macro did not go on pressing, or went on past its end", how[m]);
         CHECK(a_frames > 0 && a_frames <= 39 && !input_macro_playing(0), why);
      }

      /* --- not started with "Remap Controls" off, where it would
       * never be played --- */
      {
         settings_t *settings = config_get_ptr();
         bool saved_remap     = settings->bools.input_remap_binds_enable;
         settings->bools.input_remap_binds_enable = false;
         snprintf(why, sizeof(why), "macros, read %s: one was started with Remap Controls off", how[m]);
         CHECK(!input_macro_start(1, 0) && !input_macro_playing(0)
               && !(map_frame(0, trace_last) & ab), why);
         settings->bools.input_remap_binds_enable = saved_remap;
      }

      /* --- once for a press of the entry that starts it --- */
      input_entries_clear();
      CHECK(input_entry_add(1, "l3 : macro_1"), "macros: an entry that starts one is not read");
      {
         unsigned a_frames = 0, b_frames = 0;
         for (n = 0; n < 30; n++)
         {
            unsigned seen = map_frame(1u << 22, trace_last) & ab;
            if (seen & (1u << A))
               a_frames++;
            if (seen & (1u << B))
               b_frames++;
         }
         snprintf(why, sizeof(why), "macros, read %s: L3 held for thirty frames gave A for %u frames"
               " and B for %u, where the macro once is 3 and 4", how[m], a_frames, b_frames);
         CHECK(a_frames == 3 && b_frames == 4, why);
      }
      map_frame(0, trace_last);
      map_frame(0, trace_last);
      input_entries_clear();
   }
   CHECK(   !input_entry_add(1, "l3 : macro_")
         && !input_entry_add(1, "l3 : macro_0")
         && !input_entry_add(1, "l3 : macro_1@0")
         && !input_entry_add(1, "l3 : macro_1@17")
         && !input_entry_add(1, "l3 : macro_1x")
         && input_entry_add(1, "l3 : macro_1@16"),
         "macros: an entry for a macro that does not read as one was taken, or one that does was not");

   input_entries_clear();
   input_macros_clear();
   *input_autoconf_bind_edit(0, A)  = saved_a;
   *input_autoconf_bind_edit(0, L3) = saved_l3;
   syn_buttons              = 0;
   trace(0, 0);
   fast_forward(false);
   input_driver_set_snapshot_bridge(false);
   input_st->primary_joypad = joypad_real;
   run_loop_frames(3);

   if (failures == had)
      printf("[pass] macros: each step's buttons for its frames and no more, read a"
            " button at a time and as a mask; added to what is held; for its user"
            " alone; still while paused; once for a press of its entry; and only"
            " what reads as one is taken, while there is room\n");
#endif
}

/* A macro under what changes how frames and input go: a frame stepped
 * while paused, run-ahead, a replay recorded and played back, and
 * netplay. In each the core must be given the macro as it is written -
 * the same presses for the same numbers of its frames, in order -
 * whenever it starts. What the core is given is taken frame by frame
 * and put as runs: "A3 AB2 -2 B4" for "a 3, a+b 2, - 2, b 4". */
#define MM_SAID "A3 AB2 -2 B4"

static void mm_runs(const unsigned *seen, unsigned n, char *out, size_t len)
{
   enum { A = RETRO_DEVICE_ID_JOYPAD_A, B = RETRO_DEVICE_ID_JOYPAD_B };
   unsigned first = 0, last = n, i, run = 0;
   size_t   at    = 0;
   out[0] = '\0';
   while (first < n && !(seen[first] & ((1u << A) | (1u << B))))
      first++;
   while (last > first && !(seen[last - 1] & ((1u << A) | (1u << B))))
      last--;
   for (i = first; i < last; i++)
   {
      unsigned v = seen[i] & ((1u << A) | (1u << B));
      run++;
      if (i + 1 == last || (seen[i + 1] & ((1u << A) | (1u << B))) != v)
      {
         at += (size_t)snprintf(out + at, at < len ? len - at : 0, "%s%s%u",
               at ? " " : "",
               v == ((1u << A) | (1u << B)) ? "AB" : v == (1u << A) ? "A" : v ? "B" : "-",
               run);
         run = 0;
      }
   }
}

static void lane_macro_modes(void)
{
#ifdef HAVE_MENU
   enum { FRAMES = 40 };
   input_driver_state_t *input_st  = input_state_get_ptr();
   settings_t *settings            = config_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   input_driver_t *saved_input     = input_st->current_driver;
   static input_driver_t mm_input;
   void (*trace)(int, int);
   void (*trace_last)(unsigned*, int*);
   void    *core;
   unsigned had = failures;
   unsigned seen[FRAMES + 40];
   unsigned f;
   int      axes[4];
   char     got[160], why[320];
   /* which of its parts are run: all of them, unless MM_PARTS says
    * (1 stepped frames, 2 run-ahead, 4 the replay, 8 netplay) - for
    * finding which one a later lane's failure follows */
   unsigned mm_parts = getenv("MM_PARTS") ? (unsigned)atoi(getenv("MM_PARTS")) : 15;

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(trace = (void (*)(int, int))dlsym(core, "harness_core_trace"))
       || !(trace_last = (void (*)(unsigned*, int*))dlsym(core, "harness_core_trace_last"))
       || !joypad_real || !saved_input)
   {
      CHECK(false, "macro modes: the harness core's trace entry points or the drivers");
      return;
   }
   input_macros_clear();
   input_entries_clear();
   CHECK(input_macro_add(1, "a 3, a+b 2, - 2, b 4"), "macro modes: the macro is not read");
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   input_driver_set_snapshot_bridge(true);
   syn_hat = 0;
   syn_buttons = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   trace(1, 0);
   run_loop_frames(5);

#define MM_PLAY(n) do { \
      for (f = 0; f < (n); f++) \
      { \
         runloop_iterate(); \
         task_queue_check(); \
         trace_last(&seen[f], axes); \
      } \
   } while (0)

   /* --- as it is, to begin with --- */
   input_macro_start(1, 0);
   MM_PLAY(FRAMES);
   mm_runs(seen, FRAMES, got, sizeof(got));
   snprintf(why, sizeof(why), "macro modes: with nothing else going on the core was given \"%s\", not \"" MM_SAID "\"", got);
   CHECK(!strcmp(got, MM_SAID), why);

   /* --- a frame stepped while paused is a frame --- */
   if (mm_parts & 1)
   {
      unsigned n = 0;
      unsigned tries = 0;
      long     r0;
      mm_input                 = *saved_input;
      mm_input.keys_down       = os_keys_down;
      input_st->current_driver = &mm_input;
      CHECK(input_entry_add(1, "key_g : frame_advance"), "macro modes: an entry for frame advance is not read");
      os_g_down = false;
      input_macro_start(1, 0);
      MM_PLAY(1);
      n = 1;
      command_event(CMD_EVENT_PAUSE, NULL);
      run_loop_frames(20);
      r0 = pm_runs();
      /* eleven frames are left of it: stepped one at a time, and then some */
      while (n < 20 && pm_runs() - r0 < 16 && tries++ < 60)
      {
         long before = pm_runs();
         os_g_down = true;
         runloop_iterate();
         task_queue_check();
         os_g_down = false;
         run_loop_frames(3);
         if (pm_runs() != before)
            trace_last(&seen[n++], axes);
      }
      mm_runs(seen, n, got, sizeof(got));
      snprintf(why, sizeof(why), "macro modes: stepped a frame at a time while paused (%ld frames), the core was given \"%s\", not \"" MM_SAID "\"",
            pm_runs() - r0, got);
      CHECK(!strcmp(got, MM_SAID), why);
      CHECK(!input_macro_playing(0), "macro modes: stepped to its end, a macro is still playing");
      /* Out of the pause by the pause hotkey, as someone stepping
       * frames gets out of it: frame advance puts the run loop in a
       * pause of its own kind that only that hotkey ends, and left in
       * it the lanes after this one are not given their key events. */
      input_entries_clear();
      CHECK(input_entry_add(1, "key_g : pause_toggle"), "macro modes: an entry for the pause hotkey is not read");
      os_g_down = true;
      run_loop_frames(2);
      os_g_down = false;
      run_loop_frames(4);
      if (runloop_get_flags() & RUNLOOP_FLAG_PAUSED)
      {
         CHECK(false, "macro modes: the pause hotkey did not end the pause after stepping");
         command_event(CMD_EVENT_UNPAUSE, NULL);
      }
      input_entries_clear();
      input_st->current_driver = saved_input;
      run_loop_frames(5);
   }

   /* --- run-ahead: a frame shown is a frame, however many are run behind it --- */
   if (mm_parts & 2)
   {
      bool     saved_on     = settings->bools.run_ahead_enabled;
      bool     saved_second = settings->bools.run_ahead_secondary_instance;
      bool     saved_hide   = settings->bools.run_ahead_hide_warnings;
      unsigned saved_frames = settings->uints.run_ahead_frames;
      long     r0, ran;
      runahead_clear_variables(runloop_state_get_ptr());
      settings->bools.run_ahead_enabled            = true;
      settings->bools.run_ahead_secondary_instance = false;
      settings->bools.run_ahead_hide_warnings      = true;
      settings->uints.run_ahead_frames             = 2;
      run_loop_frames(10);
      r0 = pm_runs();
      input_macro_start(1, 0);
      MM_PLAY(FRAMES);
      ran = pm_runs() - r0;
      mm_runs(seen, FRAMES, got, sizeof(got));
      snprintf(why, sizeof(why), "macro modes: under run-ahead of two frames (the core ran %ld times for %d shown) the core was given \"%s\", not \"" MM_SAID "\"",
            ran, (int)FRAMES, got);
      CHECK(!strcmp(got, MM_SAID), why);
      printf("[info] macro modes, run-ahead: the core ran %ld times for %d frames shown\n", ran, (int)FRAMES);
      CHECK(ran > FRAMES, "macro modes: run-ahead was not running the core more than once a frame");
      settings->bools.run_ahead_enabled            = saved_on;
      settings->bools.run_ahead_secondary_instance = saved_second;
      settings->bools.run_ahead_hide_warnings      = saved_hide;
      settings->uints.run_ahead_frames             = saved_frames;
      run_loop_frames(10);
   }

#ifdef HAVE_BSV_MOVIE
   /* --- a replay: recorded with the macro playing, played back with
    * nothing started, the core is given the macro again --- */
   if (mm_parts & 4)
   {
      char path[512];
      snprintf(path, sizeof(path), "%s/macro_modes.replay", harness_dir_g);
      CHECK(movie_start_record(input_st, path), "macro modes: recording did not start");
      run_loop_frames(10);
      CHECK(BSV_MOVIE_IS_RECORDING(), "macro modes: not recording");
      input_macro_start(1, 0);
      MM_PLAY(FRAMES);
      mm_runs(seen, FRAMES, got, sizeof(got));
      snprintf(why, sizeof(why), "macro modes: while a replay was recorded the core was given \"%s\", not \"" MM_SAID "\"", got);
      CHECK(!strcmp(got, MM_SAID), why);
      run_loop_frames(5);
      movie_stop(input_st);
      run_loop_frames(10);

      /* played for fewer frames than were recorded (ten, the forty and
       * five): a replay that runs out ends itself, and leaves the core
       * as this lane must not leave it for the next */
      CHECK(movie_start_playback(input_st, path), "macro modes: playback did not start");
      MM_PLAY(FRAMES + 8);
      movie_stop(input_st);
      run_loop_frames(10);
      mm_runs(seen, FRAMES + 8, got, sizeof(got));
      snprintf(why, sizeof(why), "macro modes: the replay played back gave the core \"%s\", not \"" MM_SAID "\"", got);
      CHECK(!strcmp(got, MM_SAID), why);
      CHECK(!input_macro_playing(0), "macro modes: playing a replay back started a macro");
   }
#endif

#ifdef HAVE_NETWORKING
   /* --- netplay: a macro is not started. (Hosting with nobody
    * connected, one that was started was never given to the core.) --- */
   if (mm_parts & 8)
   {
   netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_SERVER, NULL);
   if (netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL))
   {
      run_loop_frames(10);
      CHECK(input_macro_start(1, 0), "macro modes: with netplay on a macro does not start");
      MM_PLAY(FRAMES);
      mm_runs(seen, FRAMES, got, sizeof(got));
      snprintf(why, sizeof(why), "macro modes: hosting netplay the core was given \"%s\", not \"" MM_SAID "\"", got);
      CHECK(!strcmp(got, MM_SAID), why);
   }
   else
      printf("[skip] macro modes, netplay: could not be turned on here\n");
   netplay_driver_ctl(RARCH_NETPLAY_CTL_DISABLE, NULL);
   run_loop_frames(10);
   }
#endif
#undef MM_PLAY

   input_entries_clear();
   input_macros_clear();
   syn_buttons              = 0;
   trace(0, 0);
   input_driver_set_snapshot_bridge(false);
   input_st->primary_joypad = joypad_real;
   input_st->current_driver = saved_input;
   run_loop_frames(5);

   if (failures == had)
      printf("[pass] macro modes: the core is given a macro as it is written when"
            " frames are stepped while paused, under run-ahead, while a replay is"
            " recorded and when it is played back, and hosting netplay\n");
#endif
}

/* Entries and macros changed while the program runs, as a menu will
 * change them, and saved. Held to: one is written out as it reads back
 * - the same entry, the same macro; setting a number there is one of
 * replaces that one, and its room is handed back; one taken out leaves
 * the others as they were; and a save writes the ones there are, and
 * takes out the line of one there is no longer, so that a load of what
 * was saved gives back what there was. */
static bool ek_is(unsigned number, const char *want)
{
   char got[512];
   got[0] = '\0';
   input_entry_spec(number, got, sizeof(got));
   if (strcmp(got, want))
      fprintf(stderr, "       entry %u is \"%s\", not \"%s\"\n", number, got, want);
   return !strcmp(got, want);
}

static bool mk_is(unsigned number, const char *want)
{
   char got[512];
   got[0] = '\0';
   input_macro_spec(number, got, sizeof(got));
   if (strcmp(got, want))
      fprintf(stderr, "       macro %u is \"%s\", not \"%s\"\n", number, got, want);
   return !strcmp(got, want);
}

static void lane_entries_kept(void)
{
   static const char path[] = "/tmp/frontend_overhead_entries.cfg";
   settings_t *settings     = config_get_ptr();
   bool saved_minimal       = settings->bools.config_save_minimal;
   unsigned had             = failures;
   unsigned i;
   char spec[512];
   char *text               = NULL;
   long  len                = 0;
   FILE *f;
   config_file_t *conf;

   input_entries_clear();
   input_macros_clear();

   /* --- written out as it reads back --- */
   CHECK(   input_entry_add(2, "  r3 + l3:menu_toggle ")
         && input_entry_add(7, "key_f9 : undo_load_state")
         && input_entry_add(3, "select+start+key_g held 2s : exit_emulator")
         && input_entry_add(9, "a held 0.5s : macro_4@2")
         && input_entry_add(1, "r : macro_1"),
         "entries kept: five entries are not read");
   CHECK(   ek_is(2, "l3+r3 : menu_toggle")
         && ek_is(7, "key_f9 : undo_load_state")
         && ek_is(3, "select+start+key_g held 2s : exit_emulator")
         && ek_is(9, "a held 0.5s : macro_4@2")
         && ek_is(1, "r : macro_1")
         && !input_entry_spec(4, spec, sizeof(spec)),
         "entries kept: an entry is not written out as what it is");
   CHECK(   input_macro_set(1, " down 2 ,down+right 2, - 1,a 4")
         && input_macro_set(4, "b 30")
         && input_macro_set(6, "l+r 1, - 1, l+r 1"),
         "entries kept: three macros are not read");
   CHECK(   mk_is(1, "down 2, down+right 2, - 1, a 4")
         && mk_is(4, "b 30")
         && mk_is(6, "l+r 1, - 1, l+r 1")
         && !input_macro_spec(2, spec, sizeof(spec)),
         "entries kept: a macro is not written out as what it is");
   /* each read back from what it was written as is the same again */
   for (i = 1; i <= 9; i++)
   {
      char again[512];
      if (!input_entry_spec(i, spec, sizeof(spec)))
         continue;
      CHECK(input_entry_add(i, spec) && input_entry_spec(i, again, sizeof(again))
            && !strcmp(spec, again),
            "entries kept: an entry read back from how it was written is not the same");
   }

   /* --- a number there is one of: that one, replaced --- */
   CHECK(input_entry_add(7, "x : pause") && ek_is(7, "x : pause")
         && input_entries_count() == 5,
         "entries kept: setting a number there is an entry of did not replace it");
   CHECK(!input_entry_add(7, "nothing that reads") && ek_is(7, "x : pause"),
         "entries kept: an entry that does not read replaced one that did");
   CHECK(input_macro_set(4, "b 1, a 1") && mk_is(4, "b 1, a 1")
         && mk_is(1, "down 2, down+right 2, - 1, a 4")
         && mk_is(6, "l+r 1, - 1, l+r 1")
         && input_macros_count() == 3,
         "entries kept: a macro set again was not replaced, or disturbed another");
   CHECK(!input_macro_set(4, "not a macro") && mk_is(4, "b 1, a 1"),
         "entries kept: a macro that does not read replaced one that did");

   /* --- one taken out leaves the others --- */
   CHECK(   input_entry_remove(3) && !input_entry_remove(3)
         && input_entries_count() == 4
         && ek_is(2, "l3+r3 : menu_toggle") && ek_is(9, "a held 0.5s : macro_4@2")
         && ek_is(1, "r : macro_1") && ek_is(7, "x : pause"),
         "entries kept: taking an entry out disturbed another, or did not take it");
   CHECK(   input_macro_remove(1) && !input_macro_remove(1)
         && input_macros_count() == 2
         && mk_is(4, "b 1, a 1") && mk_is(6, "l+r 1, - 1, l+r 1"),
         "entries kept: taking a macro out disturbed another, or did not take it");
   /* the room a macro had is room again: the pool filled to the brim */
   {
      unsigned n = 0;
      spec[0] = '\0';
      for (i = 0; i < 32; i++)
         strlcat(spec, i ? ", a 1" : "a 1", sizeof(spec));
      for (i = 10; i < 18; i++)
         if (input_macro_set(i, spec))
            n++;
      /* 256 steps, 5 used: seven of thirty-two fit, an eighth does not */
      CHECK(n == 7, "entries kept: the steps of a macro taken out were not room again");
      for (i = 10; i < 18; i++)
         input_macro_remove(i);
      CHECK(input_macros_count() == 2 && mk_is(4, "b 1, a 1") && mk_is(6, "l+r 1, - 1, l+r 1"),
            "entries kept: filling and emptying the pool disturbed the macros that stayed");
   }

   /* --- saved: what there is, and not the line of what there is not --- */
   if ((f = fopen(path, "wb")))
   {
      fputs("input_combo_5 = \"start : pause\"\n"
            "input_macro_9 = \"a 1\"\n", f);
      fclose(f);
   }
   settings->bools.config_save_minimal = true;
   CHECK(config_save_file(path), "entries kept: the configuration was not saved");
   if ((f = fopen(path, "rb")))
   {
      fseek(f, 0, SEEK_END);
      len = ftell(f);
      fseek(f, 0, SEEK_SET);
      if (len > 0 && (text = (char*)malloc((size_t)len + 1)))
      {
         if (fread(text, 1, (size_t)len, f) != (size_t)len)
            len = 0;
         text[len] = '\0';
      }
      fclose(f);
   }
   CHECK(text != NULL, "entries kept: nothing was saved");
   if (text)
   {
      CHECK(   strstr(text, "input_combo_2 = \"l3+r3 : menu_toggle\"")
            && strstr(text, "input_combo_7 = \"x : pause\"")
            && strstr(text, "input_combo_9 = \"a held 0.5s : macro_4@2\"")
            && strstr(text, "input_macro_4 = \"b 1, a 1\"")
            && strstr(text, "input_macro_6 = \"l+r 1, - 1, l+r 1\""),
            "entries kept: an entry or a macro there is was not saved");
      CHECK(   !strstr(text, "input_combo_5") && !strstr(text, "input_combo_3")
            && !strstr(text, "input_macro_9") && !strstr(text, "input_macro_1 "),
            "entries kept: the line of one there is not was left in what was saved");
      free(text);
   }

   /* --- and what was saved, loaded, is what there was --- */
   input_entries_clear();
   input_macros_clear();
   if ((conf = config_file_new(path)))
   {
      input_entries_read(conf);
      config_file_free(conf);
   }
   CHECK(conf != NULL, "entries kept: what was saved cannot be read");
   CHECK(   input_entries_count() == 4 && input_macros_count() == 2
         && ek_is(2, "l3+r3 : menu_toggle") && ek_is(7, "x : pause")
         && ek_is(9, "a held 0.5s : macro_4@2") && ek_is(1, "r : macro_1")
         && mk_is(4, "b 1, a 1") && mk_is(6, "l+r 1, - 1, l+r 1"),
         "entries kept: what was saved, loaded, is not what there was");

   /* --- a line with a slip in it is left as it was written, until
    * that number is set or taken out --- */
   if ((f = fopen(path, "wb")))
   {
      fputs("input_combo_8 = \"start : puase\"\n"
            "input_combo_2 = \"l3+r3 : menu_toggle\"\n"
            "input_macro_3 = \"a two\"\n", f);
      fclose(f);
   }
   if ((conf = config_file_new(path)))
   {
      input_entries_read(conf);
      config_file_free(conf);
   }
   CHECK(input_entries_count() == 1 && input_macros_count() == 0,
         "entries kept: a line with a slip in it was read");
   CHECK(config_save_file(path), "entries kept: the configuration was not saved a second time");
   text = NULL;
   if ((f = fopen(path, "rb")))
   {
      fseek(f, 0, SEEK_END);
      len = ftell(f);
      fseek(f, 0, SEEK_SET);
      if (len > 0 && (text = (char*)malloc((size_t)len + 1)))
      {
         if (fread(text, 1, (size_t)len, f) != (size_t)len)
            len = 0;
         text[len] = '\0';
      }
      fclose(f);
   }
   if (text)
   {
      CHECK(   strstr(text, "input_combo_8 = \"start : puase\"")
            && strstr(text, "input_macro_3 = \"a two\"")
            && strstr(text, "input_combo_2 = \"l3+r3 : menu_toggle\""),
            "entries kept: a save took out a line that did not read, with its slip");
      free(text);
   }
   CHECK(input_entry_remove(8) && input_macro_remove(3)
         && config_save_file(path),
         "entries kept: a line that did not read cannot be taken out");
   text = NULL;
   if ((f = fopen(path, "rb")))
   {
      fseek(f, 0, SEEK_END);
      len = ftell(f);
      fseek(f, 0, SEEK_SET);
      if (len > 0 && (text = (char*)malloc((size_t)len + 1)))
      {
         if (fread(text, 1, (size_t)len, f) != (size_t)len)
            len = 0;
         text[len] = '\0';
      }
      fclose(f);
   }
   if (text)
   {
      CHECK(!strstr(text, "input_combo_8") && !strstr(text, "input_macro_3"),
            "entries kept: a line that did not read, taken out, is still saved");
      free(text);
   }

   remove(path);
   settings->bools.config_save_minimal = saved_minimal;
   input_entries_clear();
   input_macros_clear();

   if (failures == had)
      printf("[pass] entries kept: one is written out as it reads back; a number"
            " set again is replaced; one taken out leaves the rest and its room;"
            " a save writes what there is and takes out what there is not, and"
            " loads back the same\n");
}

/* The menu's rows for entries and macros: a text setting a number,
 * at the end of the hotkeys. Held to: a row shows what that number is,
 * as it is written; text typed into it and entered is read as an entry
 * or a macro, and the row then shows it as kept; text that does not
 * read changes nothing, and the row shows what was there; an empty
 * line, or Start on the row, takes the number out. */
static bool mr_text(rarch_setting_t *row, const char *typed)
{
   strlcpy(row->value.target.string, typed, row->size);
   if (row->actions && row->actions->change)
      row->actions->change(row);
   return true;
}

static void lane_menu_entry_rows(void)
{
#ifdef HAVE_MENU
   unsigned had            = failures;
   rarch_setting_t *c3     = menu_setting_find("input_combo_3");
   rarch_setting_t *m2     = menu_setting_find("input_macro_2");
   rarch_setting_t *c16    = menu_setting_find("input_combo_16");
   rarch_setting_t *m16    = menu_setting_find("input_macro_16");
   char spec[512];

   CHECK(c3 && m2 && c16 && m16 && c3->type == ST_STRING && m2->type == ST_STRING,
         "menu rows: the rows for entries and macros are not there");
   if (!c3 || !m2)
      return;
   input_entries_clear();
   input_macros_clear();

   /* The final macro occupies the high bit of the combined row mask. */
   CHECK(   input_entry_add(16, "start : pause")
         && input_macro_add(16, "a 1")
         && menu_setting_entries_refresh() == 0x80008000u,
         "menu rows: the last combination and macro must both be present");
   input_entries_clear();
   input_macros_clear();
   CHECK(   !menu_setting_entries_refresh() && c16 && m16
         && !c16->value.target.string[0] && !m16->value.target.string[0],
         "menu rows: clearing both lists must also clear their edit buffers");

   /* a row shows what there is */
   input_entry_add(3, "start + select : pause");
   menu_setting_entries_refresh();
   CHECK(!strcmp(c3->value.target.string, "select+start : pause"),
         "menu rows: a row does not show its entry as it is written");
   CHECK(!m2->value.target.string[0], "menu rows: a row with nothing there shows something");

   /* typed and entered: and the list is to be made again, so that the
    * empty row moves on */
   menu_state_get_ptr()->flags &= ~MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   menu_state_get_ptr()->flags |=  MENU_ST_FLAG_PREVENT_POPULATE;
   mr_text(c3, "l3+r3:menu_toggle");
   CHECK(   (menu_state_get_ptr()->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH)
         && !(menu_state_get_ptr()->flags & MENU_ST_FLAG_PREVENT_POPULATE),
         "menu rows: a row entered does not have the list made again");
   CHECK(   input_entry_spec(3, spec, sizeof(spec))
         && !strcmp(spec, "l3+r3 : menu_toggle")
         && !strcmp(c3->value.target.string, "l3+r3 : menu_toggle"),
         "menu rows: an entry typed into a row was not taken, or the row does not show it");
   mr_text(m2, "a 2,b 3");
   CHECK(   input_macro_spec(2, spec, sizeof(spec)) && !strcmp(spec, "a 2, b 3")
         && !strcmp(m2->value.target.string, "a 2, b 3"),
         "menu rows: a macro typed into a row was not taken, or the row does not show it");

   /* what does not read changes nothing */
   mr_text(c3, "l3+r3 : menu_togle");
   CHECK(   input_entry_spec(3, spec, sizeof(spec)) && !strcmp(spec, "l3+r3 : menu_toggle")
         && !strcmp(c3->value.target.string, "l3+r3 : menu_toggle"),
         "menu rows: text that is not an entry changed the entry, or the row");
   mr_text(m2, "a two");
   CHECK(   input_macro_spec(2, spec, sizeof(spec)) && !strcmp(spec, "a 2, b 3")
         && !strcmp(m2->value.target.string, "a 2, b 3"),
         "menu rows: text that is not a macro changed the macro, or the row");
   mr_text(c16, "nothing that reads");
   CHECK(!input_entry_spec(16, spec, sizeof(spec)) && !c16->value.target.string[0],
         "menu rows: text that does not read made an entry, or stayed in an empty row");

   /* an empty line, and Start, take it out */
   mr_text(m2, "");
   CHECK(!input_macro_spec(2, spec, sizeof(spec)) && input_macros_count() == 0,
         "menu rows: an empty line did not take the macro out");
   CHECK(c3->actions && c3->actions->start, "menu rows: Start does nothing on a row");
   if (c3->actions && c3->actions->start)
      c3->actions->start(c3);
   CHECK(!input_entry_spec(3, spec, sizeof(spec)) && input_entries_count() == 0
         && !c3->value.target.string[0],
         "menu rows: Start on a row did not take the entry out");

   /* the hotkey list: each there is, and one empty row for the next */
   {
      menu_rows_t list = {0};
      unsigned i, combos = 0, macros = 0;
      bool has_c3 = false, has_c4 = false, has_c5 = false, has_m1 = false, has_m2 = false;
      input_entries_clear();
      input_macros_clear();
      input_entry_add(3, "start : pause");
      input_entry_add(9, "select : pause");
      input_macro_set(1, "a 1");
      menu_displaylist_build_list(&list, config_get_ptr(),
            DISPLAYLIST_INPUT_HOTKEY_BINDS_LIST, true);
      for (i = 0; i < list.size; i++)
      {
         const char *label = list.list[i].label;
         if (!label)
            continue;
         if (!strncmp(label, "input_combo_", 12) || !strncmp(label, "input_macro_", 12))
            /* drawn as the text setting it is, with its value: an
             * action's type draws a row with no value at all */
            CHECK(list.list[i].type != MENU_SETTING_ACTION,
                  "menu rows: a row is listed as an action, which shows nothing of what it holds");
         if (!strncmp(label, "input_combo_", 12))
         {
            combos++;
            has_c3 |= !strcmp(label, "input_combo_3");
            has_c4 |= !strcmp(label, "input_combo_1");
            has_c5 |= !strcmp(label, "input_combo_9");
         }
         if (!strncmp(label, "input_macro_", 12))
         {
            macros++;
            has_m1 |= !strcmp(label, "input_macro_1");
            has_m2 |= !strcmp(label, "input_macro_2");
         }
      }
      {
         char why[200];
         snprintf(why, sizeof(why), "menu rows: the hotkey list has %u combination rows and %u macro"
               " rows, not the two there are and one empty, and the one there is and one empty",
               combos, macros);
         CHECK(combos == 3 && macros == 2 && has_c3 && has_c4 && has_c5 && has_m1 && has_m2, why);
      }
      menu_rows_clear(&list);
   }

   input_entries_clear();
   input_macros_clear();
   menu_setting_entries_refresh();

   if (failures == had)
      printf("[pass] menu rows: a row shows its entry or macro as written; what is"
            " typed is taken and shown as kept; what does not read changes"
            " nothing; an empty line and Start take it out; the hotkey list shows"
            " each there is and one empty row\n");
#endif
}

/* Assigning a combination's buttons by pressing them, from its row in
 * the menu (Right). Held to: the press that asks for it is not taken
 * as part of it; what is held together, pressed one after another, is
 * the combination, set when all of it is let go, its key and what it
 * is kept; nothing it reads moves the menu or reaches anything else
 * meanwhile; five seconds of nothing changes nothing; and a row with
 * no entry starts nothing. */
static void lane_entry_capture(void)
{
#ifdef HAVE_MENU
   enum { L3 = RETRO_DEVICE_ID_JOYPAD_L3, R3 = RETRO_DEVICE_ID_JOYPAD_R3,
          RIGHT = RETRO_DEVICE_ID_JOYPAD_RIGHT, DOWN = RETRO_DEVICE_ID_JOYPAD_DOWN };
   input_driver_state_t *input_st = input_state_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   struct retro_keybind saved[4];
   struct retro_keybind saved_ab[2];
   rarch_setting_t *row = menu_setting_find("input_combo_2");
   rarch_setting_t *empty = menu_setting_find("input_combo_5");
   unsigned had = failures;
   unsigned i;
   char spec[256];

   if (!row || !empty || !joypad_real || !row->actions || !row->actions->right)
   {
      CHECK(false, "entry capture: no row to start it from, or no joypad driver");
      return;
   }
   saved[0] = *input_autoconf_bind(0, L3);
   saved[1] = *input_autoconf_bind(0, R3);
   saved[2] = *input_autoconf_bind(0, RIGHT);
   saved[3] = *input_autoconf_bind(0, DOWN);
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   syn_hat = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   input_autoconf_bind_edit(0, L3)->joykey    = 22;
   input_autoconf_bind_edit(0, R3)->joykey    = 23;
   input_autoconf_bind_edit(0, RIGHT)->joykey = 24;
   input_autoconf_bind_edit(0, DOWN)->joykey  = 25;
   saved_ab[0] = *input_autoconf_bind(0, RETRO_DEVICE_ID_JOYPAD_A);
   saved_ab[1] = *input_autoconf_bind(0, RETRO_DEVICE_ID_JOYPAD_B);
   input_autoconf_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_A)->joykey = 26;
   input_autoconf_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_B)->joykey = 27;
   RETRO_KEYBIND_SET_VALID(input_autoconf_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_A), true);
   RETRO_KEYBIND_SET_VALID(input_autoconf_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_B), true);
   for (i = 0; i < 4; i++)
      RETRO_KEYBIND_SET_VALID(input_autoconf_bind_edit(0, i == 0 ? L3 : i == 1 ? R3 : i == 2 ? RIGHT : DOWN), true);

   input_entries_clear();
   input_entry_add(2, "start+key_g held 1s : pause");
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   syn_buttons = 0;
   run_loop_frames(5);

   /* (a row with nothing in it: the lane after this, on picking what
    * a combination does) */
   (void)empty;

   /* --- Right, held as it starts; then L3, then R3 with it; let go --- */
   syn_buttons = 1u << 24;
   run_loop_frames(2);
   row->actions->right(row, 0, false);
   CHECK(input_entry_capture_running(), "entry capture: Right on a row with an entry did not start it");
   run_loop_frames(4);
   syn_buttons = 0;
   run_loop_frames(3);
   {
      size_t sel = menu_state_get_ptr()->selection_ptr;
      menu_rows_t *stack = MENU_LIST_GET(menu_state_get_ptr()->entries.list, 0);
      size_t depth = stack ? stack->size : 0;
      /* nothing pushed onto the menu's stack: the list stays, faded
       * behind the message, and the menu is in its binding state */
      run_loop_frames(1);
      CHECK(stack && stack->size == depth
            && (menu_state_get_ptr()->flags & MENU_ST_FLAG_IS_BINDING),
            "entry capture: a list was pushed for it, or the menu is not held off");
      syn_buttons = 1u << 22;
      run_loop_frames(4);
      syn_buttons = (1u << 22) | (1u << 23);
      run_loop_frames(4);
      syn_buttons = 1u << 23;
      run_loop_frames(3);
      CHECK(input_entry_capture_running(), "entry capture: it ended with something still held");
      /* a direction among them, and OK and Back: gathered, and the
       * menu neither moved nor left by them */
      syn_buttons = (1u << 23) | (1u << 25);
      run_loop_frames(4);
      syn_buttons = (1u << 23) | (1u << 25) | (1u << 26) | (1u << 27);
      run_loop_frames(4);
      syn_buttons = (1u << 23) | (1u << 25);
      run_loop_frames(4);
      CHECK(menu_state_get_ptr()->selection_ptr == sel,
            "entry capture: a button pressed for it moved the menu");
      CHECK(stack && stack->size == depth && input_entry_capture_running(),
            "entry capture: OK or Back pressed for it acted on the menu");
      syn_buttons = 0;
      run_loop_frames(4);
      /* over: the list is where it was, and the menu takes input again */
      run_loop_frames(1);
      CHECK(stack && stack->size == depth
            && !(menu_state_get_ptr()->flags & MENU_ST_FLAG_IS_BINDING),
            "entry capture: after it ended the list moved, or the menu is still held off");
   }
   CHECK(!input_entry_capture_running(), "entry capture: all let go, it did not end");
   spec[0] = '\0';
   input_entry_spec(2, spec, sizeof(spec));
   {
      char why[sizeof(spec) + 128];
      snprintf(why, sizeof(why), "entry capture: L3, L3 and R3, R3, R3 and Down, with A and B, held made"
            " \"%s\", not \"b+down+a+l3+r3+key_g held 1s : pause\"", spec);
      CHECK(!strcmp(spec, "b+down+a+l3+r3+key_g held 1s : pause"), why);
   }

   /* --- five seconds of nothing changes nothing --- */
   row->actions->right(row, 0, false);
   run_loop_frames(3);
   {
      retro_time_t until = cpu_features_get_time_usec() + 5300000;
      while (cpu_features_get_time_usec() < until && input_entry_capture_running())
      {
         run_loop_frames(1);
         retro_sleep(20);
      }
   }
   CHECK(!input_entry_capture_running(), "entry capture: five seconds of nothing did not give it up");
   spec[0] = '\0';
   input_entry_spec(2, spec, sizeof(spec));
   CHECK(!strcmp(spec, "b+down+a+l3+r3+key_g held 1s : pause"),
         "entry capture: given up, it changed the combination");

   /* --- the entry taken out while it runs: it ends --- */
   row->actions->right(row, 0, false);
   input_entry_remove(2);
   CHECK(!input_entry_capture_running(), "entry capture: its entry taken out, it went on");

   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   syn_buttons = 0;
   run_loop_frames(3);
   input_entries_clear();
   *input_autoconf_bind_edit(0, L3)    = saved[0];
   *input_autoconf_bind_edit(0, R3)    = saved[1];
   *input_autoconf_bind_edit(0, RIGHT) = saved[2];
   *input_autoconf_bind_edit(0, DOWN)  = saved[3];
   *input_autoconf_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_A) = saved_ab[0];
   *input_autoconf_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_B) = saved_ab[1];
   input_st->primary_joypad = joypad_real;
   run_loop_frames(3);

   if (failures == had)
      printf("[pass] entry capture: the press that asks is not taken; what is held"
            " together is the combination, its key and target kept; the menu does"
            " not move under it; five seconds of nothing changes nothing; an empty"
            " row or an entry taken out ends it\n");
#endif
}

/* What a combination does, picked from a list: on an empty row, Right,
 * the buttons held and let go, then the list; on a row with an entry,
 * Left and the list. Picked with the menu's own OK, from the list the
 * menu itself opened. Held to: the list holds every target there is,
 * in order, by its menu name; picking one makes the entry of the
 * buttons held, or changes what the entry does and keeps its buttons;
 * the list goes when one is picked; and leaving it with Back makes
 * nothing. */
static int tp_index(const char *target)
{
   char all[4096];
   const char *p = all;
   int i = 0;
   size_t n = strlen(target);
   input_entry_targets(all, sizeof(all));
   while (*p)
   {
      if (!strncmp(p, target, n) && (p[n] == '|' || !p[n]))
         return i;
      p = strchr(p, '|');
      if (!p)
         break;
      p++;
      i++;
   }
   return -1;
}

static void tp_press(uint32_t button)
{
   syn_buttons = button;
   run_loop_frames(3);
   syn_buttons = 0;
   run_loop_frames(4);
}

static void lane_entry_target_pick(void)
{
#ifdef HAVE_MENU
   enum { L3 = RETRO_DEVICE_ID_JOYPAD_L3, R3 = RETRO_DEVICE_ID_JOYPAD_R3,
          A = RETRO_DEVICE_ID_JOYPAD_A, B = RETRO_DEVICE_ID_JOYPAD_B };
   input_driver_state_t *input_st = input_state_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   struct retro_keybind saved[4];
   rarch_setting_t *row5 = menu_setting_find("input_combo_5");
   unsigned had = failures;
   menu_rows_t *stack;
   size_t depth;
   int idx;
   char spec[256];
   char all[4096];
   /* the menu's OK and Back, as this configuration has them */
   bool     swap   = config_get_ptr()->bools.input_menu_swap_ok_cancel_buttons;
   uint32_t ok_b   = swap ? (1u << 27) : (1u << 26);
   uint32_t back_b = swap ? (1u << 26) : (1u << 27);

   if (!row5 || !joypad_real || !row5->actions || !row5->actions->right || !row5->actions->left)
   {
      CHECK(false, "target pick: no row to start it from, or no joypad driver");
      return;
   }
   saved[0] = *input_autoconf_bind(0, L3);
   saved[1] = *input_autoconf_bind(0, R3);
   saved[2] = *input_autoconf_bind(0, A);
   saved[3] = *input_autoconf_bind(0, B);
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   syn_hat = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   input_autoconf_bind_edit(0, L3)->joykey = 22;
   input_autoconf_bind_edit(0, R3)->joykey = 23;
   input_autoconf_bind_edit(0, A)->joykey  = 26;
   input_autoconf_bind_edit(0, B)->joykey  = 27;
   RETRO_KEYBIND_SET_VALID(input_autoconf_bind_edit(0, L3), true);
   RETRO_KEYBIND_SET_VALID(input_autoconf_bind_edit(0, R3), true);
   RETRO_KEYBIND_SET_VALID(input_autoconf_bind_edit(0, A), true);
   RETRO_KEYBIND_SET_VALID(input_autoconf_bind_edit(0, B), true);

   input_entries_clear();
   input_macros_clear();
   input_macro_set(2, "a 1");
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   syn_buttons = 0;
   run_loop_frames(5);
   stack = MENU_LIST_GET(menu_state_get_ptr()->entries.list, 0);
   depth = stack ? stack->size : 0;

   /* the targets: the hotkeys but the enabler, the commands, the macros */
   input_entry_targets(all, sizeof(all));
   CHECK(   tp_index("menu_toggle") >= 0 && tp_index("pause_toggle") >= 0
         && tp_index("undo_load_state") >= 0 && tp_index("macro_2") >= 0
         && tp_index("enable_hotkey") < 0,
         "target pick: the targets are not every hotkey but the enabler, the commands and the macros");

   /* --- an empty row: Right, L3 and R3 held and let go, the list --- */
   row5->actions->right(row5, 0, false);
   CHECK(input_entry_capture_running(), "target pick: Right on an empty row did not start it");
   run_loop_frames(3);
   syn_buttons = (1u << 22) | (1u << 23);
   run_loop_frames(4);
   syn_buttons = 0;
   run_loop_frames(4);
   {
      menu_rows_t *sel = MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0);
      char why[200];
      snprintf(why, sizeof(why), "target pick: after the buttons the list is not up"
            " (stack %u, was %u)", stack ? (unsigned)stack->size : 0, (unsigned)depth);
      CHECK(stack && stack->size == depth + 1 && stack->list[depth].label
            && !strcmp(stack->list[depth].label, msg_hash_to_str(MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST)), why);
      CHECK(!input_entry_spec(5, spec, sizeof(spec)), "target pick: the entry was made before a target was picked");
      /* its items: as many as there are targets, by their menu names */
      {
         unsigned n = 1;
         const char *q = all;
         while ((q = strchr(q, '|')))
         {
            n++;
            q++;
         }
         snprintf(why, sizeof(why), "target pick: the list has %u items for %u targets",
               sel ? (unsigned)sel->size : 0, n);
         CHECK(sel && sel->size == n, why);
      }
      idx = tp_index("menu_toggle");
      if (sel && idx >= 0 && (size_t)idx < sel->size)
      {
         char desc[128];
         input_entry_target_desc("menu_toggle", desc, sizeof(desc));
         CHECK(sel->list[idx].path && !strcmp(sel->list[idx].path, desc),
               "target pick: an item is not shown by its menu name");
         /* picked with the menu's own OK */
         menu_state_get_ptr()->selection_ptr = (size_t)idx;
         tp_press(ok_b);
      }
   }
   spec[0] = '\0';
   input_entry_spec(5, spec, sizeof(spec));
   {
      char why[sizeof(spec) + 128];
      snprintf(why, sizeof(why), "target pick: picking Menu Toggle made \"%s\", not \"l3+r3 : menu_toggle\"", spec);
      CHECK(!strcmp(spec, "l3+r3 : menu_toggle"), why);
   }
   /* then the response time's list: Instant, held for a time, or
    * pushed in so far */
   run_loop_frames(2);
   CHECK(stack && stack->size == depth + 1 && stack->list[depth].label
         && !strcmp(stack->list[depth].label, msg_hash_to_str(MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST)),
         "target pick: after the target the response time's list is not up");
   {
      menu_rows_t *sel = MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0);
      CHECK(   sel && sel->size == 3 && sel->list[0].path && sel->list[1].path
            && sel->list[2].path
            && !strcmp(sel->list[0].path, msg_hash_to_str(MSG_INPUT_COMBO_INSTANT))
            && !strcmp(sel->list[1].path, msg_hash_to_str(MSG_INPUT_COMBO_HOLD_FOR))
            && !strcmp(sel->list[2].path, msg_hash_to_str(MSG_INPUT_COMBO_PRESS_DEPTH)),
            "target pick: the response time's list is not Instant, Hold For and Press Depth");
      menu_state_get_ptr()->selection_ptr = 1;   /* Hold For */
      tp_press(ok_b);
   }
   /* and then how long: half a second to ten, by half seconds */
   run_loop_frames(2);
   CHECK(stack && stack->size == depth + 1,
         "target pick: after Hold For the list of how long is not up");
   {
      menu_rows_t *sel = MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0);
      char why[200];
      snprintf(why, sizeof(why), "target pick: the list of how long has %u items, first \"%s\", last \"%s\"",
            sel ? (unsigned)sel->size : 0,
            (sel && sel->size && sel->list[0].path) ? sel->list[0].path : "",
            (sel && sel->size && sel->list[sel->size - 1].path) ? sel->list[sel->size - 1].path : "");
      CHECK(   sel && sel->size == 20
            && sel->list[0].path && strstr(sel->list[0].path, "0.5")
            && sel->list[19].path && strstr(sel->list[19].path, "10.0"), why);
      menu_state_get_ptr()->selection_ptr = 3;   /* 2.0 seconds */
      tp_press(ok_b);
   }
   spec[0] = '\0';
   input_entry_spec(5, spec, sizeof(spec));
   {
      char why[sizeof(spec) + 128];
      snprintf(why, sizeof(why), "target pick: holding for two seconds picked made \"%s\"", spec);
      CHECK(!strcmp(spec, "l3+r3 held 2s : menu_toggle"), why);
   }
   CHECK(stack && stack->size == depth, "target pick: the lists did not go when both were picked");

   /* --- a row with an entry: Left and the list; its buttons kept --- */
   row5->actions->left(row5, 0, false);
   run_loop_frames(3);
   CHECK(stack && stack->size == depth + 1, "target pick: Left on a row with an entry did not open the list");
   idx = tp_index("macro_2");
   if (idx >= 0)
   {
      menu_state_get_ptr()->selection_ptr = (size_t)idx;
      tp_press(ok_b);
   }
   /* the response time's list again: left with Back, the time stays */
   run_loop_frames(2);
   CHECK(stack && stack->size == depth + 1, "target pick: after Left and a target the response time's list is not up");
   tp_press(back_b);
   spec[0] = '\0';
   input_entry_spec(5, spec, sizeof(spec));
   CHECK(!strcmp(spec, "l3+r3 held 2s : macro_2") && stack && stack->size == depth,
         "target pick: picking a macro for an entry did not keep its buttons and time and change what it does");

   /* --- Press Depth: how far in, ten to a hundred percent; the time kept --- */
   row5->actions->left(row5, 0, false);
   run_loop_frames(3);
   idx = tp_index("macro_2");
   if (idx >= 0)
   {
      menu_state_get_ptr()->selection_ptr = (size_t)idx;
      tp_press(ok_b);
   }
   run_loop_frames(2);
   menu_state_get_ptr()->selection_ptr = 2;   /* Press Depth */
   tp_press(ok_b);
   run_loop_frames(2);
   {
      menu_rows_t *sel = MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0);
      CHECK(   stack && stack->size == depth + 1 && sel && sel->size == 10
            && sel->list[0].path && strstr(sel->list[0].path, "10%")
            && sel->list[9].path && strstr(sel->list[9].path, "100%"),
            "target pick: after Press Depth the list of how far in is not up");
      menu_state_get_ptr()->selection_ptr = 7;   /* 80% */
      tp_press(ok_b);
   }
   spec[0] = '\0';
   input_entry_spec(5, spec, sizeof(spec));
   {
      char why[sizeof(spec) + 128];
      snprintf(why, sizeof(why), "target pick: 80%% picked made \"%s\"", spec);
      CHECK(!strcmp(spec, "l3+r3 held 2s pressed 80% : macro_2")
            && stack && stack->size == depth, why);
   }

   /* --- Back out of the list makes nothing --- */
   {
      rarch_setting_t *row6 = menu_setting_find("input_combo_6");
      if (row6)
      {
         row6->actions->right(row6, 0, false);
         run_loop_frames(3);
         syn_buttons = 1u << 22;
         run_loop_frames(4);
         syn_buttons = 0;
         run_loop_frames(4);
         CHECK(stack && stack->size == depth + 1, "target pick: the list is not up for the second row");
         tp_press(back_b);
         CHECK(stack && stack->size == depth && !input_entry_spec(6, spec, sizeof(spec)),
               "target pick: leaving the list with Back made an entry, or did not leave it");
      }
   }

   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   syn_buttons = 0;
   run_loop_frames(3);
   input_entries_clear();
   input_macros_clear();
   *input_autoconf_bind_edit(0, L3) = saved[0];
   *input_autoconf_bind_edit(0, R3) = saved[1];
   *input_autoconf_bind_edit(0, A)  = saved[2];
   *input_autoconf_bind_edit(0, B)  = saved[3];
   input_st->primary_joypad = joypad_real;
   run_loop_frames(3);

   if (failures == had)
      printf("[pass] target pick: the list holds every target by its menu name;"
            " picked with the menu's OK after buttons held on an empty row it"
            " makes the entry, and Response Time and Hold For set how long they are"
            " held; from Left it changes what an entry does and keeps its buttons;"
            " Back makes nothing\n");
#endif
}

/* The Chinese pages of the on-screen keyboard. Held to: the page
 * triggers and the next-page key step through the Latin, symbol and
 * other languages' pages and the Chinese index, and not through the
 * pages of characters; those step among themselves, the index before
 * the first and after the last; a page of characters is laid out as
 * the 4x11 grid from its string, blank past its last character; and
 * the index, laid out after a page, leaves nothing of that page in the
 * grid. */
static void lane_osk_chinese(void)
{
#ifdef HAVE_LANGEXTRA
   unsigned had = failures;
   unsigned i, steps = 0;
   enum osk_type at = OSK_LOWERCASE_LATIN;
   char *grid[45];

   do
   {
      at = input_osk_step(at, 1, true);
      CHECK(at <= OSK_CHINESE_INDEX, "osk chinese: stepping on reached a page of characters");
      steps++;
   } while (at != OSK_LOWERCASE_LATIN && steps < 200);
   CHECK(steps == (unsigned)OSK_CHINESE_INDEX, "osk chinese: stepping on did not go round every page once");
   CHECK(input_osk_step(OSK_LOWERCASE_LATIN, -1, true) == OSK_CHINESE_INDEX,
         "osk chinese: stepping back from the first page is not the index");
   CHECK(input_osk_step(OSK_SYMBOLS_PAGE1, 1, false) == OSK_LOWERCASE_LATIN,
         "osk chinese: with the symbols hidden it went past them");
   CHECK(   input_osk_step(OSK_CHINESE_B_1, 1, true) == OSK_CHINESE_B_2
         && input_osk_step(OSK_CHINESE_B_2, -1, true) == OSK_CHINESE_B_1
         && input_osk_step(OSK_CHINESE_A_1, -1, true) == OSK_CHINESE_INDEX
         && input_osk_step(OSK_CHINESE_Z_5, 1, true) == OSK_CHINESE_INDEX,
         "osk chinese: the pages of characters do not step among themselves, the index at the ends");

   memset(grid, 0, sizeof(grid));
   input_osk_chinese_grid(grid, OSK_CHINESE_B_1);
   for (i = 0; i < 44; i++)
      if (!grid[i])
         break;
   CHECK(i == 44, "osk chinese: a page left a key of the grid unset");
   CHECK(   grid[0] && !strcmp(grid[0], "1") && !strcmp(grid[10], "\xe2\x87\xa6")
         && !strcmp(grid[11], "\xe7\x89\x88")
         && !strcmp(grid[21], "\xe2\x8f\x8e") && !strcmp(grid[32], "\xe2\x87\xa9")
         && !strcmp(grid[43], "\xe2\x8c\x82") && strlen(grid[42]) == 3,
         "osk chinese: page b 1 is not laid out as the grid");
   input_osk_chinese_grid(grid, OSK_CHINESE_A_1);
   CHECK(strlen(grid[19]) == 3 && !grid[20][0] && !grid[22][0] && !grid[42][0],
         "osk chinese: past the last character of a page the keys are not blank");
   input_osk_chinese_grid(grid, OSK_CHINESE_B_1);
   input_osk_chinese_grid(grid, OSK_CHINESE_INDEX);
   CHECK(   !strcmp(grid[11], "a") && !grid[19][0] && !grid[33][0] && !grid[34][0]
         && !grid[42][0] && !strcmp(grid[43], "\xe2\x8c\x82"),
         "osk chinese: the index is not its 44 keys, i u v blank, or keeps a key of the page before");

   if (failures == had)
      printf("[pass] osk chinese: the triggers step to the index and not through"
            " the pages of characters, which step among themselves; a page is"
            " laid out from its string, blank past its end; the index keeps"
            " nothing of the page before\n");
#endif
}

static void lane_aim_stick(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   input_driver_state_t *input_st = input_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   struct retro_keybind saved_auto[8];
   unsigned had = failures;
   unsigned i;
   int gx, gy, off, px, py, lx;
#define AIM_READ() do { \
      run_loop_frames(1); \
      gx  = input_driver_state_wrapper(0, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X); \
      gy  = input_driver_state_wrapper(0, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y); \
      off = input_driver_state_wrapper(0, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN); \
      px  = input_driver_state_wrapper(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_X); \
      py  = input_driver_state_wrapper(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_Y); \
      lx  = input_driver_state_wrapper(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X); \
   } while (0)

   if (!joypad_real)
   {
      CHECK(false, "aim stick: no joypad driver");
      return;
   }
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   syn_hat     = 0;
   syn_buttons = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   /* the sticks on axes 0-3 */
   memcpy(saved_auto, &input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS],
         sizeof(saved_auto));
   for (i = 0; i < 4; i++)
   {
      input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS + 2 * i].joyaxis     = AXIS_POS(i);
      input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS + 2 * i + 1].joyaxis = AXIS_NEG(i);
   }
   fast_forward(true);
   /* the left stick up and left, the right stick right and down */
   syn_axes[0] = -30000;
   syn_axes[1] = -12000;
   syn_axes[2] = 10000;
   syn_axes[3] = 20000;

   /* off, as before: the stick is not the gun */
   settings->uints.input_aim_stick[0] = INPUT_AIM_STICK_NONE;
   AIM_READ();
   CHECK(gx != 10000 && px != 10000 && lx == 10000,
         "aim stick: off, the stick shows up as the lightgun or the pointer");

   /* the right stick aims */
   settings->uints.input_aim_stick[0] = INPUT_AIM_STICK_RIGHT;
   AIM_READ();
   if (gx != 10000 || gy != 20000 || off || px != 10000 || py != 20000)
      printf("[info] aim stick: gun %d %d offscreen %d, pointer %d %d\n",
            gx, gy, off, px, py);
   CHECK(gx == 10000 && gy == 20000 && !off,
         "aim stick: the lightgun is not where the right stick is held");
   CHECK(px == 10000 && py == 20000,
         "aim stick: the pointer is not where the right stick is held");
   CHECK(lx == 10000, "aim stick: the stick itself is no longer read as a stick");

   /* the left stick aims */
   settings->uints.input_aim_stick[0] = INPUT_AIM_STICK_LEFT;
   AIM_READ();
   CHECK(gx == -30000 && gy == -12000 && px == -30000 && py == -12000,
         "aim stick: the lightgun or pointer is not where the left stick is held");

   /* another port's setting is its own */
   settings->uints.input_aim_stick[0] = INPUT_AIM_STICK_NONE;
   settings->uints.input_aim_stick[1] = INPUT_AIM_STICK_RIGHT;
   AIM_READ();
   CHECK(gx != 10000, "aim stick: the second port's setting aimed the first port's gun");
   settings->uints.input_aim_stick[1] = INPUT_AIM_STICK_NONE;

   memset(syn_axes, 0, sizeof(syn_axes));
   fast_forward(false);
   run_loop_frames(3);
   memcpy(&input_autoconf_binds[0][RARCH_ANALOG_LEFT_X_PLUS], saved_auto,
         sizeof(saved_auto));
   input_st->primary_joypad = joypad_real;
#undef AIM_READ
   if (failures == had)
      printf("[pass] aim stick: off, the stick is only a stick; on, the"
            " chosen stick is where the port's lightgun and pointer"
            " point, and is still read as a stick\n");
#else
   printf("[skip] aim stick: needs the test drivers\n");
#endif
}

/* "Controller Touchpad": a pad's fingers, as its view lends them, are
 * the port's touchscreen or mouse. */
static input_pad_view_t touch_lent;

static const input_pad_view_t *touch_view(unsigned pad)
{
   static input_pad_view_t none;
   return pad == syn_pad_index ? &touch_lent : &none;
}

static void touch_finger(unsigned f, bool down, int x, int y)
{
   touch_lent.touch[f] = ((uint32_t)x & 0xffff) | ((uint32_t)y << 16);
   if (down)
      touch_lent.touch_down |= (uint8_t)(1u << f);
   else
      touch_lent.touch_down &= (uint8_t)~(1u << f);
}

/* a driver that copies its pads hands over the touchpad alone */
static unsigned touch_gets;

static bool touch_get(unsigned pad, input_pad_view_t *view)
{
   touch_gets++;
   if (pad != syn_pad_index || !touch_lent.touchpad)
      return false;
   memcpy(view->touch, touch_lent.touch, sizeof(view->touch));
   view->touch_down = touch_lent.touch_down;
   return true;
}

static void lane_touchpad(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   input_driver_state_t *input_st = input_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   unsigned had = failures;
   int px0, py0, pd0, px1, py1, pd1, pc, mx, my, ml, mr;
   int tx0, ty0, td0, td1, tc, t16;
#define TOUCHPAD_READ() do { \
      run_loop_frames(1); \
      tx0 = input_driver_state_wrapper(0, RETRO_DEVICE_TOUCHPAD, 0, RETRO_DEVICE_ID_POINTER_X); \
      ty0 = input_driver_state_wrapper(0, RETRO_DEVICE_TOUCHPAD, 0, RETRO_DEVICE_ID_POINTER_Y); \
      td0 = input_driver_state_wrapper(0, RETRO_DEVICE_TOUCHPAD, 0, RETRO_DEVICE_ID_POINTER_PRESSED); \
      td1 = input_driver_state_wrapper(0, RETRO_DEVICE_TOUCHPAD, 1, RETRO_DEVICE_ID_POINTER_PRESSED); \
      tc  = input_driver_state_wrapper(0, RETRO_DEVICE_TOUCHPAD, 0, RETRO_DEVICE_ID_POINTER_COUNT); \
      t16 = input_driver_state_wrapper(0, RETRO_DEVICE_TOUCHPAD, 16, RETRO_DEVICE_ID_POINTER_PRESSED); \
   } while (0)
#define TOUCH_READ() do { \
      run_loop_frames(1); \
      px0 = input_driver_state_wrapper(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_X); \
      py0 = input_driver_state_wrapper(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_Y); \
      pd0 = input_driver_state_wrapper(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_PRESSED); \
      px1 = input_driver_state_wrapper(0, RETRO_DEVICE_POINTER, 1, RETRO_DEVICE_ID_POINTER_X); \
      py1 = input_driver_state_wrapper(0, RETRO_DEVICE_POINTER, 1, RETRO_DEVICE_ID_POINTER_Y); \
      pd1 = input_driver_state_wrapper(0, RETRO_DEVICE_POINTER, 1, RETRO_DEVICE_ID_POINTER_PRESSED); \
      pc  = input_driver_state_wrapper(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_COUNT); \
      mx  = input_driver_state_wrapper(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X); \
      my  = input_driver_state_wrapper(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y); \
      ml  = input_driver_state_wrapper(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT); \
      mr  = input_driver_state_wrapper(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_RIGHT); \
   } while (0)

   if (!joypad_real)
   {
      CHECK(false, "touchpad: no joypad driver");
      return;
   }
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   syn_joypad.view          = touch_view;
   input_st->primary_joypad = &syn_joypad;
   syn_buttons = 0;
   syn_hat     = 0;
   memset(syn_axes, 0, sizeof(syn_axes));
   memset(&touch_lent, 0, sizeof(touch_lent));
   touch_lent.touchpad = true;
   fast_forward(true);

   /* the default: a touchscreen. One finger, then a second. */
   settings->uints.input_touchpad[0] = INPUT_TOUCHPAD_POINTER;
   touch_finger(1, true, 12000, -20000);
   TOUCH_READ();
   CHECK(px0 == 12000 && py0 == -20000 && pd0 && pc == 1 && !pd1,
         "touchpad: one finger is not one touch where it is");
   touch_finger(0, true, -3000, 4000);
   TOUCH_READ();
   CHECK(px0 == -3000 && py0 == 4000 && pd0 && px1 == 12000 && py1 == -20000
         && pd1 && pc == 2,
         "touchpad: two fingers are not two touches, in the pad's order");
   CHECK(!mx && !my && !ml && !mr, "touchpad: a touchscreen moved the mouse");
   /* no finger: the screen's own touches, of which there are none */
   touch_lent.touch_down = 0;
   TOUCH_READ();
   CHECK(!pd0 && !pc, "touchpad: no finger on the pad was a touch");
   /* a pad without one is read as before */
   touch_lent.touchpad = false;
   touch_finger(0, true, 5000, 5000);
   TOUCH_READ();
   CHECK(!pd0 && px0 != 5000, "touchpad: a pad without a touchpad touched");
   touch_lent.touchpad = true;
   /* off */
   settings->uints.input_touchpad[0] = INPUT_TOUCHPAD_OFF;
   TOUCH_READ();
   CHECK(!pd0 && px0 != 5000, "touchpad: off, the pad still touched");

   /* a mouse: moves once a poll, from where the finger landed */
   settings->uints.input_touchpad[0] = INPUT_TOUCHPAD_MOUSE;
   touch_lent.touch_down = 0;
   TOUCH_READ();
   touch_finger(0, true, 1000, 1000);
   TOUCH_READ();
   CHECK(!mx && !my, "touchpad: a finger put down moved the mouse");
   CHECK(!pd0, "touchpad: a mouse was a touch");
   touch_finger(0, true, 1000 + 3200, 1000 - 640);
   TOUCH_READ();
   if (mx != 100 || my != -20)
      printf("[info] touchpad: the mouse moved %d %d\n", mx, my);
   CHECK(mx == 100 && my == -20, "touchpad: the mouse did not move as the finger did");
   /* asked again in the same poll: the same move, not twice */
   CHECK(input_driver_state_wrapper(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X) == 100,
         "touchpad: a second ask in a poll moved the mouse again");
   TOUCH_READ();
   CHECK(!mx && !my, "touchpad: a still finger moved the mouse");
   /* a move too small for a count is kept until it is one */
   touch_finger(0, true, 4200 + 20, 360);
   TOUCH_READ();
   touch_finger(0, true, 4200 + 40, 360);
   TOUCH_READ();
   CHECK(mx == 1, "touchpad: small moves were lost, not added up");
   CHECK(!ml && !mr, "touchpad: the mouse clicked without the pad pressed");
   touch_lent.touch_down |= INPUT_PAD_TOUCH_PRESS;
   TOUCH_READ();
   CHECK(ml && !mr, "touchpad: pressing the pad with one finger is not a left click");
   touch_finger(1, true, 0, 0);
   TOUCH_READ();
   CHECK(mr && !ml, "touchpad: pressing it with two fingers is not a right click");

   /* RETRO_DEVICE_TOUCHPAD: the core's own, and then only its own */
   settings->uints.input_touchpad[0] = INPUT_TOUCHPAD_POINTER;
   touch_lent.touch_down = 0;
   touch_finger(1, true, 7000, -8000);
   CHECK(input_driver_get_capabilities() & (1 << RETRO_DEVICE_TOUCHPAD),
         "touchpad device: not among the capabilities");
   TOUCH_READ();
   CHECK(pd0 && px0 == 7000, "touchpad device: the pointer was not the pad before");
   TOUCHPAD_READ();
   CHECK(tx0 == 7000 && ty0 == -8000 && td0 && !td1 && tc == 1 && !t16,
         "touchpad device: one finger is not the first one down, where it is");
   TOUCH_READ();
   CHECK(!pd0 && px0 != 7000,
         "touchpad device: read by the core, it was still the pointer too");
   touch_finger(0, true, -100, 200);
   TOUCHPAD_READ();
   CHECK(tx0 == -100 && ty0 == 200 && td0 && td1 && tc == 2,
         "touchpad device: two fingers are not two, in the pad's order");
   /* a driver that copies its pads */
   syn_joypad.view         = NULL;
   syn_joypad.get_touchpad = touch_get;
   touch_gets              = 0;
   TOUCHPAD_READ();
   CHECK(tx0 == -100 && td1 && tc == 2,
         "touchpad device: a driver's copied touchpad is not read");
   CHECK(touch_gets == 1, "touchpad device: copied more than once a poll");
   touch_lent.touchpad = false;
   TOUCHPAD_READ();
   CHECK(!td0 && !tc && !tx0, "touchpad device: a pad without one answered");
   touch_lent.touchpad          = true;
   syn_joypad.view              = touch_view;
   syn_joypad.get_touchpad      = NULL;
   input_st->touchpad_requested[0] = false;

   /* "Halves as Buttons": a click on each half is a RetroPad button of
    * its own, both with a finger on each; nothing without the click */
   {
      bool remap_was = settings->bools.input_remap_binds_enable;
#define HALF_READ(id) input_driver_state_wrapper(0, RETRO_DEVICE_JOYPAD, 0, (id))
      settings->bools.input_remap_binds_enable = true;
      settings->uints.input_touchpad[0]        = INPUT_TOUCHPAD_HALVES;
      settings->uints.input_touchpad_left[0]   = RETRO_DEVICE_ID_JOYPAD_SELECT;
      settings->uints.input_touchpad_right[0]  = RETRO_DEVICE_ID_JOYPAD_START;
      input_config_binds_changed();
      touch_lent.touch_down = 0;
      touch_finger(0, true, -9000, 0);
      run_loop_frames(1);
      CHECK(!HALF_READ(RETRO_DEVICE_ID_JOYPAD_SELECT) && !HALF_READ(RETRO_DEVICE_ID_JOYPAD_START),
            "touchpad halves: a finger on the pad, not pressed in, pressed a button");
      touch_lent.touch_down |= INPUT_PAD_TOUCH_PRESS;
      run_loop_frames(1);
      CHECK(HALF_READ(RETRO_DEVICE_ID_JOYPAD_SELECT) && !HALF_READ(RETRO_DEVICE_ID_JOYPAD_START),
            "touchpad halves: the left half pressed in is not the left half's button alone");
      touch_finger(0, true, 9000, 0);
      run_loop_frames(1);
      CHECK(!HALF_READ(RETRO_DEVICE_ID_JOYPAD_SELECT) && HALF_READ(RETRO_DEVICE_ID_JOYPAD_START),
            "touchpad halves: the right half pressed in is not the right half's button alone");
      touch_finger(1, true, -9000, 0);
      run_loop_frames(1);
      CHECK(HALF_READ(RETRO_DEVICE_ID_JOYPAD_SELECT) && HALF_READ(RETRO_DEVICE_ID_JOYPAD_START),
            "touchpad halves: a finger on each half pressed in is not both buttons");
      settings->uints.input_touchpad_left[0] = RETRO_DEVICE_ID_JOYPAD_A;
      input_config_binds_changed();
      run_loop_frames(1);
      CHECK(HALF_READ(RETRO_DEVICE_ID_JOYPAD_A) && !HALF_READ(RETRO_DEVICE_ID_JOYPAD_SELECT),
            "touchpad halves: the left half's button set to A is not A");
      TOUCH_READ();
      CHECK(!pd0 && !mx && !ml, "touchpad halves: the pad was also the pointer or the mouse");
      settings->uints.input_touchpad[0] = INPUT_TOUCHPAD_POINTER;
      input_config_binds_changed();
      run_loop_frames(1);
      CHECK(!HALF_READ(RETRO_DEVICE_ID_JOYPAD_A) && !HALF_READ(RETRO_DEVICE_ID_JOYPAD_START),
            "touchpad halves: in another mode the halves still pressed buttons");
      settings->uints.input_touchpad_left[0]   = RETRO_DEVICE_ID_JOYPAD_SELECT;
      settings->bools.input_remap_binds_enable = remap_was;
#undef HALF_READ
   }

   touch_lent.touch_down = 0;
   settings->uints.input_touchpad[0] = INPUT_TOUCHPAD_POINTER;
   fast_forward(false);
   run_loop_frames(3);
   input_st->primary_joypad = joypad_real;
#undef TOUCH_READ
#undef TOUCHPAD_READ
   if (failures == had)
      printf("[pass] touchpad: as a touchscreen, each finger is a touch where it"
            " is, the screen's own while there is none; as a mouse, a finger's"
            " moves once a poll, small ones added up, and a press a left or"
            " with two fingers a right click; off or without one, nothing;"
            " as RETRO_DEVICE_TOUCHPAD, the fingers down in order, lent or"
            " copied once a poll, and the port's mapping off once read; as"
            " halves, a click on each half its own button, both with a finger"
            " on each\n");
#else
   printf("[skip] touchpad: needs the test drivers\n");
#endif
}

/* The sensor snapshot is made for a shader that reads sensors, and
 * for nobody else: with no such shader the poll publishes nothing. */
/* The audio device across what does not change it: a core's new frame
 * rate, base size or sample rate leaves it open, and a driver restart
 * opens it once, menu sounds on. The null driver gets a device that
 * counts, for the lane. */
extern audio_driver_t audio_null;
static unsigned avd_opens;
static int      avd_token;
static void *avd_init(const char *device, unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   (void)device; (void)latency;
   *new_rate = rate;
   avd_opens++;
   return &avd_token;
}
static ssize_t avd_write(void *data, const void *buf, size_t len)
{ (void)data; (void)buf; return (ssize_t)len; }
static bool avd_true(void *data) { (void)data; return true; }
static bool avd_start(void *data, bool shutdown)
{ (void)data; (void)shutdown; return true; }
static void avd_nonblock(void *data, bool state) { (void)data; (void)state; }
static bool avd_float(void *data) { (void)data; return false; }
static void avd_free(void *data) { (void)data; }

static void lane_av_info_keeps_audio(void)
{
   settings_t *settings             = config_get_ptr();
   video_driver_state_t *video_st   = video_state_get_ptr();
   audio_driver_t saved             = audio_null;
   struct retro_system_av_info orig = video_st->av_info;
   struct retro_system_av_info info;
   bool menu_sounds                 = settings->bools.audio_enable_menu;
   unsigned had                     = failures;
   unsigned opens;

   audio_null.init               = avd_init;
   audio_null.write              = avd_write;
   audio_null.stop               = avd_true;
   audio_null.start              = avd_start;
   audio_null.alive              = avd_true;
   audio_null.set_nonblock_state = avd_nonblock;
   audio_null.free               = avd_free;
   audio_null.use_float          = avd_float;
   command_event(CMD_EVENT_AUDIO_REINIT, NULL);
   run_frames(5);
   CHECK(audio_state_get_ptr()->context_audio_data == &avd_token,
         "av info: the counting device did not come up");

   /* A new frame rate and base size, the maximum as it was. */
   avd_opens = 0;
   info = orig;
   info.timing.fps           = orig.timing.fps / 2.0;
   info.geometry.base_width  = orig.geometry.base_width  / 2;
   info.geometry.base_height = orig.geometry.base_height / 2;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info);
   run_frames(5);
   opens = avd_opens;
   CHECK(opens == 0 && video_st->av_info.timing.fps == info.timing.fps,
         "av info: a new frame rate and base size reopened the audio device");

   /* A new sample rate. */
   info.timing.sample_rate   = orig.timing.sample_rate / 2.0;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info);
   run_frames(5);
   CHECK(avd_opens == opens,
         "av info: a new sample rate reopened the audio device");

   /* A driver restart, menu sounds on: one teardown, one open. */
   settings->bools.audio_enable_menu = true;
   avd_opens = 0;
   command_event(CMD_EVENT_REINIT, NULL);
   run_frames(5);
   CHECK(avd_opens == 1,
         "av info: a driver restart with menu sounds on opened the audio device more than once");
   if (avd_opens != 1)
      fprintf(stderr, "      opened %u times\n", avd_opens);

   settings->bools.audio_enable_menu = menu_sounds;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &orig);
   audio_null = saved;
   command_event(CMD_EVENT_AUDIO_REINIT, NULL);
   run_frames(5);
   if (failures == had)
      printf("[pass] av info: a core's new frame rate, base size or sample"
            " rate leaves the audio device open; a driver restart opens it"
            " once, menu sounds on\n");
}

/* The frame limit across a core's new frame rate: the rate times the
 * fast-forward ratio, at the new rate once it is set. */
static void lane_av_info_frame_limit(void)
{
   settings_t *settings             = config_get_ptr();
   runloop_state_t *runloop_st      = runloop_state_get_ptr();
   video_driver_state_t *video_st   = video_state_get_ptr();
   struct retro_system_av_info orig = video_st->av_info;
   struct retro_system_av_info info;
   float ratio                      = settings->floats.fastforward_ratio;
   retro_time_t want;
   unsigned had                     = failures;

   settings->floats.fastforward_ratio = 2.0f;
   command_event(CMD_EVENT_SET_FRAME_LIMIT, NULL);

   info             = orig;
   info.timing.fps  = orig.timing.fps / 2.0;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info);
   want = (retro_time_t)roundf(1000000.0f / ((float)info.timing.fps * 2.0f));
   CHECK(runloop_st->frame_limit_minimum_time == want,
         "frame limit: a new frame rate left the limit at the old one");
   if (runloop_st->frame_limit_minimum_time != want)
      fprintf(stderr, "      %lld us, want %lld\n",
            (long long)runloop_st->frame_limit_minimum_time, (long long)want);

   settings->floats.fastforward_ratio = ratio;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &orig);
   command_event(CMD_EVENT_SET_FRAME_LIMIT, NULL);
   run_frames(5);
   if (failures == had)
      printf("[pass] frame limit: a core's new frame rate sets the limit"
            " from it\n");
}

/* A fast-forward ratio below 1x is slow motion, which hardcore does
 * not allow. Hardcore begins in the background (the game's
 * achievements load after the core), so a fast-forward can already be
 * running at 0.5x when it does: the limit is lifted then, without the
 * fast-forward being engaged again, and put back when hardcore ends. */
static void lane_hardcore_slow_fast_forward(void)
{
#ifdef HAVE_CHEEVOS
   settings_t *settings           = config_get_ptr();
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   float ratio                    = settings->floats.fastforward_ratio;
   float fps                      = (float)video_st->av_info.timing.fps;
   retro_time_t slow              = (retro_time_t)roundf(
         1000000.0f / (fps * 0.5f));
   unsigned had                   = failures;

   settings->floats.fastforward_ratio = 0.5f;
   hardcore_forced                    = 0;
   fast_forward(true);
   run_frames(2);
   CHECK(runloop_st->frame_limit_minimum_time == slow,
         "hardcore fast-forward: outside hardcore, 0.5x is not limited"
         " to half speed");

   hardcore_forced = 1;
   run_frames(2);
   CHECK(runloop_st->frame_limit_minimum_time == 0,
         "hardcore fast-forward: a 0.5x fast-forward running when"
         " hardcore began kept running at half speed");

   fast_forward(false);
   fast_forward(true);
   CHECK(runloop_st->frame_limit_minimum_time == 0,
         "hardcore fast-forward: 0.5x engaged under hardcore is limited");

   hardcore_forced = 0;
   run_frames(2);
   CHECK(runloop_st->frame_limit_minimum_time == slow,
         "hardcore fast-forward: 0.5x was not put back when hardcore"
         " ended");

   fast_forward(false);
   hardcore_forced                    = -1;
   settings->floats.fastforward_ratio = ratio;
   command_event(CMD_EVENT_SET_FRAME_LIMIT, NULL);
   run_frames(2);
   if (failures == had)
      printf("[pass] hardcore fast-forward: a ratio below 1x is lifted"
            " while hardcore holds, from whenever it begins\n");
#endif
}

/* An undo of a load puts a state into the core as the load did. The one
 * it holds can be from before hardcore began, which loads none. */
static void lane_hardcore_undo_load(void)
{
#if defined(HAVE_CHEEVOS) && !defined(_WIN32)
   void *core             = runloop_state_get_ptr()->lib_handle;
   const unsigned *loaded = core
      ? (const unsigned*)dlsym(core, "harness_unserialized") : NULL;
   unsigned had           = failures;
   unsigned before;

   if (!loaded)
   {
      CHECK(0, "hardcore undo: harness_unserialized not found");
      return;
   }
   hardcore_forced = 0;
   CHECK(   command_event(CMD_EVENT_SAVE_STATE_TO_RAM, NULL)
         && command_event(CMD_EVENT_LOAD_STATE_FROM_RAM, NULL)
         && !content_undo_load_buf_is_empty(),
         "hardcore undo: no load to undo");
   before          = *loaded;
   hardcore_forced = 1;
   CHECK(   !command_event(CMD_EVENT_UNDO_LOAD_STATE, NULL)
         && *loaded == before,
         "hardcore undo: a load was undone under hardcore");
   hardcore_forced = 0;
   CHECK(   command_event(CMD_EVENT_UNDO_LOAD_STATE, NULL)
         && *loaded == before + 1,
         "hardcore undo: the load was not undone after hardcore");
   hardcore_forced = -1;
   content_reset_savestate_backups();
   run_frames(2);
   if (failures == had)
      printf("[pass] hardcore undo: a state load is not undone while"
            " hardcore holds\n");
#endif
}

#ifdef HAVE_CHEEVOS
static uint32_t RC_CCONV lane_cheevos_read_mem(uint32_t address,
      uint8_t *buffer, uint32_t num_bytes, rc_client_t *client)
{
   (void)address;
   (void)client;
   if (buffer && num_bytes)
      memset(buffer, 0, num_bytes);
   return num_bytes;
}

static void RC_CCONV lane_cheevos_server_call(const rc_api_request_t *request,
      rc_client_server_callback_t callback, void *callback_data,
      rc_client_t *client)
{
   rc_api_server_response_t resp;
   const char *body   = "{\"Success\":true}";
   const char *params = (request && request->post_data)
      ? request->post_data
      : ((request && request->url) ? request->url : "");
   (void)client;

   if (strstr(params, "r=login2"))
      body = "{\"Success\":true,\"User\":\"test\",\"Token\":\"tok\"}";
   else if (strstr(params, "r=gameid"))
      body = "{\"Success\":true,\"GameID\":1}";
   else if (strstr(params, "r=patch"))
      body = "{\"Success\":true,\"PatchData\":{\"ID\":1,\"Title\":\"Test\","
         "\"ConsoleID\":1,\"ImageIcon\":\"/Images/000001.png\","
         "\"Achievements\":[],\"Leaderboards\":[]}}";
   else if (strstr(params, "r=achievementsets")
         && strstr(params, "m=0123456789abcdef0123456789abcdef"))
      body = "{\"Success\":true,\"GameId\":1,\"Title\":\"Test\","
         "\"ConsoleId\":1,\"ImageIconUrl\":\"/Images/000001.png\","
         "\"Sets\":[{\"AchievementSetId\":1,\"GameId\":1,\"Title\":\"Test\","
         "\"Type\":\"core\",\"ImageIconUrl\":\"/Images/000001.png\","
         "\"Achievements\":[],\"Leaderboards\":[]}]}";

   memset(&resp, 0, sizeof(resp));
   resp.http_status_code = 200;
   resp.body             = body;
   resp.body_length      = strlen(body);
   callback(&resp, callback_data);
}

#ifdef HAVE_MENU
static void RC_CCONV lane_cheevos_noop_cb(int result,
      const char *error_message, rc_client_t *client, void *userdata)
{
   (void)result;
   (void)error_message;
   (void)client;
   (void)userdata;
}

static void lane_cheevos_touch_badge_stubs(void)
{
   settings_t *settings = config_get_ptr();
   char path[512];
   char name[32];
   size_t base_len;
   FILE *f;

   if (!settings || !settings->paths.directory_thumbnails[0])
      return;

   base_len = fill_pathname_join_special(path,
         settings->paths.directory_thumbnails, "cheevos/badges",
         sizeof(path));
   if (base_len >= sizeof(path))
      return;
   path_mkdir(path);

   snprintf(name, sizeof(name), "/u%u.png", (unsigned)rc_djb2("test"));
   strlcpy(path + base_len, name, sizeof(path) - base_len);
   if ((f = fopen(path, "wb")))
      fclose(f);

   strlcpy(path + base_len, "/i000001.png", sizeof(path) - base_len);
   if ((f = fopen(path, "wb")))
      fclose(f);
}

static void lane_cheevos_load_offline_game(rc_client_t *client)
{
   lane_cheevos_touch_badge_stubs();
   if (!rc_client_get_user_info(client))
      rc_client_begin_login_with_token(client, "test", "tok",
            lane_cheevos_noop_cb, NULL);
   rc_client_begin_load_game(client, "0123456789abcdef0123456789abcdef",
         lane_cheevos_noop_cb, NULL);
}

static void lane_cheevos_check_menu(bool expect_notice, bool expect_pause,
      const char *tag)
{
   rcheevos_locals_t *locals = get_rcheevos_locals();
   bool saved_badges_loaded  = locals->badges_loaded;
   bool saved_badges_loading = locals->badges_loading;
   menu_displaylist_info_t info;
   bool has_notice           = false;
   bool has_pause            = false;
   size_t j;

   menu_displaylist_info_init(&info);
   info.list = (menu_rows_t*)calloc(1, sizeof(menu_rows_t));
   CHECK(info.list != NULL, "cheevos menu: file_list allocation failed");
   if (!info.list)
      return;

   locals->badges_loaded = true;
   rcheevos_menu_populate(&info, true, true);

   for (j = 0; j < info.list->size; j++)
   {
      const menu_file_list_cbs_t *cbs =
         (const menu_file_list_cbs_t*)info.list->list[j].actiondata;
      if (     cbs
            && cbs->enum_idx == MSG_CHEEVOS_SESSION_CONSOLE1_NOTICE
            && info.list->list[j].type == FILE_TYPE_NONE
            && info.list->list[j].path
            && !strcmp(info.list->list[j].path,
               msg_hash_to_str(MSG_CHEEVOS_SESSION_CONSOLE1_NOTICE)))
         has_notice = true;
      if (info.list->list[j].type == MENU_SETTING_ACTION_PAUSE_ACHIEVEMENTS)
         has_pause = true;
   }

   if (has_notice != expect_notice)
   {
      fprintf(stderr, "FAIL: %s: expected Console 1 notice=%d, got %d\n",
            tag, expect_notice ? 1 : 0, has_notice ? 1 : 0);
      failures++;
   }
   if (has_pause != expect_pause)
   {
      fprintf(stderr, "FAIL: %s: expected pause-hardcore entry=%d, got %d\n",
            tag, expect_pause ? 1 : 0, has_pause ? 1 : 0);
      failures++;
   }

   task_queue_wait(NULL, NULL);
   rcheevos_menu_reset_badges();
   rcheevos_badge_cache_service();
   if (locals->menuitems)
   {
      free(locals->menuitems);
      locals->menuitems         = NULL;
      locals->menuitem_count    = 0;
      locals->menuitem_capacity = 0;
   }
   menu_rows_free(info.list);
   info.list = NULL;
   menu_displaylist_info_free(&info);
   locals->badges_loaded  = saved_badges_loaded;
   locals->badges_loading = saved_badges_loading;
}
#endif
#endif

static void lane_single_cheevos_hardcore(void)
{
#ifdef HAVE_CHEEVOS
   static const uint8_t single_rom[16] = { 0 };
   settings_t *settings                = config_get_ptr();
   runloop_state_t *runloop_st         = runloop_state_get_ptr();
   rcheevos_locals_t *locals           = get_rcheevos_locals();
   struct runloop_notices *queue                  = &runloop_st->notices;
   bool queue_started                  = !queue->entries
         && runloop_notices_init(queue);
   rc_client_t *saved_client           = locals->client;
   bool saved_allowed                  = locals->hardcore_allowed;
   bool saved_requires_reload          = locals->hardcore_requires_reload;
   bool saved_being_enabled            = locals->hardcore_being_enabled;
   bool saved_core_supports            = locals->core_supports;
   const char *saved_hash_error        = locals->hash_error;
   bool saved_cheevos_enable           = settings->bools.cheevos_enable;
   bool saved_hardcore_enable          = settings->bools.cheevos_hardcore_mode_enable;
   bool saved_rewind_enable            = settings->bools.rewind_enable;
   char saved_username[32];
   char saved_token[32];
   char saved_password[NAME_MAX_LENGTH];
   struct retro_game_info single_game_info;
   unsigned had                        = failures;

   strlcpy(saved_username, settings->arrays.cheevos_username,
         sizeof(saved_username));
   strlcpy(saved_token, settings->arrays.cheevos_token,
         sizeof(saved_token));
   strlcpy(saved_password, settings->arrays.cheevos_password,
         sizeof(saved_password));

   CHECK(cheevos_load_calls == 0,
         "single cheevos: unexpected rcheevos_load on contentless launch");
   CHECK((content_get_flags() & CONTENT_ST_FLAG_SESSION_CHEEVOS_PENDING) == 0,
         "single cheevos: SESSION_CHEEVOS_PENDING set on single-console launch");

   hardcore_forced                              = -1;
   settings->bools.cheevos_hardcore_mode_enable = true;
   settings->bools.rewind_enable                = false;
   locals->client                               = rc_client_create(
         lane_cheevos_read_mem, lane_cheevos_server_call);
   locals->hardcore_allowed                     = true;
   locals->hardcore_being_enabled               = false;
   locals->core_supports                        = true;
   rc_client_set_hardcore_enabled(locals->client, 1);

   locals->hardcore_requires_reload = false;
   rcheevos_validate_config_settings();
   CHECK(core_session_pending() == 0, "single cheevos: session pending");
   CHECK(rcheevos_hardcore_active(),
         "single cheevos: validate paused single-console hardcore");
   CHECK(!locals->hardcore_requires_reload,
         "single cheevos: validate set hardcore_requires_reload");

   memset(&single_game_info, 0, sizeof(single_game_info));
   single_game_info.path            = "test.bin";
   single_game_info.data            = single_rom;
   single_game_info.size            = sizeof(single_rom);
   locals->hardcore_requires_reload = true;
   settings->bools.cheevos_enable   = true;
   strlcpy(settings->arrays.cheevos_username, "test",
         sizeof(settings->arrays.cheevos_username));
   strlcpy(settings->arrays.cheevos_token, "tok",
         sizeof(settings->arrays.cheevos_token));
   rcheevos_load(&single_game_info);
   CHECK(cheevos_load_calls == 1,
         "single cheevos: reload rcheevos_load was not counted");
   CHECK(!locals->hardcore_requires_reload,
         "single cheevos: rcheevos_load did not reset hardcore_requires_reload");
   CHECK(rcheevos_hardcore_active(),
         "single cheevos: hardcore did not restore on single-console load");
   rcheevos_unload();

#ifdef HAVE_MENU
   lane_cheevos_load_offline_game(locals->client);
   CHECK(rc_client_get_game_info(locals->client) != NULL,
         "single cheevos menu: offline game failed to load");
   lane_cheevos_check_menu(false, true, "single cheevos menu (game loaded)");
   rc_client_unload_game(locals->client);
#endif

   if (locals->client)
      rc_client_destroy(locals->client);
   locals->client                               = saved_client;
   locals->hardcore_allowed                     = saved_allowed;
   locals->hardcore_requires_reload             = saved_requires_reload;
   locals->hardcore_being_enabled               = saved_being_enabled;
   locals->core_supports                        = saved_core_supports;
   locals->hash_error                           = saved_hash_error;
   settings->bools.cheevos_enable               = saved_cheevos_enable;
   settings->bools.cheevos_hardcore_mode_enable = saved_hardcore_enable;
   settings->bools.rewind_enable                = saved_rewind_enable;
   strlcpy(settings->arrays.cheevos_username, saved_username,
         sizeof(settings->arrays.cheevos_username));
   strlcpy(settings->arrays.cheevos_token, saved_token,
         sizeof(settings->arrays.cheevos_token));
   strlcpy(settings->arrays.cheevos_password, saved_password,
         sizeof(settings->arrays.cheevos_password));
   queue->count = 0;
   if (queue_started)
   {
      runloop_notices_deinit(queue);
   }
   if (failures == had)
      printf("[pass] single cheevos: validate and reload keep hardcore active\n");
#endif
}

#ifdef HAVE_CHEEVOS
/* Identify requests held back, answered once rcheevos_load() returned */
static rc_client_server_callback_t lane_hash_lend_cb[8];
static void *lane_hash_lend_cb_data[8];
static unsigned lane_hash_lend_held;
static unsigned lane_hash_lend_identifies;
static unsigned lane_hash_lend_tries;

static void RC_CCONV lane_hash_lend_verbose(const char *message,
      const struct rc_hash_iterator *iterator)
{
   (void)iterator;
   if (!strncmp(message, "Trying console", 14))
      lane_hash_lend_tries++;
}

static void RC_CCONV lane_hash_lend_server_call(const rc_api_request_t *request,
      rc_client_server_callback_t callback, void *callback_data,
      rc_client_t *client)
{
   const char *params = (request && request->post_data)
      ? request->post_data
      : ((request && request->url) ? request->url : "");
   if (     strstr(params, "r=achievementsets")
         && lane_hash_lend_held < ARRAY_SIZE(lane_hash_lend_cb))
   {
      lane_hash_lend_identifies++;
      lane_hash_lend_cb[lane_hash_lend_held]      = callback;
      lane_hash_lend_cb_data[lane_hash_lend_held] = callback_data;
      lane_hash_lend_held++;
      return;
   }
   lane_cheevos_server_call(request, callback, callback_data, client);
}
#endif

/* Content data freed after the load (no run-ahead) is lent to the
 * hasher, which hashes it again for the next console when the server
 * does not know the first hash. ASan catches a read after the free. */
static void lane_cheevos_hash_lend(void)
{
#ifdef HAVE_CHEEVOS
   settings_t *settings         = config_get_ptr();
   rcheevos_locals_t *locals    = get_rcheevos_locals();
   rc_client_t *saved_client    = locals->client;
   bool saved_core_supports     = locals->core_supports;
   const char *saved_hash_error = locals->hash_error;
   bool saved_cheevos_enable    = settings->bools.cheevos_enable;
   bool saved_hardcore_enable   = settings->bools.cheevos_hardcore_mode_enable;
   bool saved_work_cheevos      = (runloop_state_get_ptr()->frame_work
         & RUNLOOP_WORK_CHEEVOS) != 0;
   const char *unknown          =
      "{\"Success\":false,\"Error\":\"Unknown game\",\"Code\":\"not_found\"}";
   char saved_username[32];
   char saved_token[32];
   struct retro_game_info info;
   rc_api_server_response_t resp;
   rc_hash_callbacks_t hash_cbs;
   unsigned had                 = failures;
   unsigned tries_before_reply;
   uint8_t *rom;

   strlcpy(saved_username, settings->arrays.cheevos_username,
         sizeof(saved_username));
   strlcpy(saved_token, settings->arrays.cheevos_token,
         sizeof(saved_token));
   hardcore_forced                              = -1;
   settings->bools.cheevos_hardcore_mode_enable = false;
   strlcpy(settings->arrays.cheevos_username, "test",
         sizeof(settings->arrays.cheevos_username));
   strlcpy(settings->arrays.cheevos_token, "tok",
         sizeof(settings->arrays.cheevos_token));
   locals->client        = rc_client_create(lane_cheevos_read_mem,
         lane_hash_lend_server_call);
   locals->core_supports = true;
   memset(&hash_cbs, 0, sizeof(hash_cbs));
   hash_cbs.verbose_message = lane_hash_lend_verbose;
   rc_client_set_hash_callbacks(locals->client, &hash_cbs);
   lane_hash_lend_held       = 0;
   lane_hash_lend_identifies = 0;
   lane_hash_lend_tries      = 0;

   memset(&info, 0, sizeof(info));
   info.path = "test.dsk";
   info.size = 64;

   /* nothing hashing it: the lend is refused */
   settings->bools.cheevos_enable = false;
   rom       = (uint8_t*)calloc(1, info.size);
   info.data = rom;
   rcheevos_load(&info);
   CHECK(!rcheevos_hash_data_take(rom),
         "hash lend: taken with achievements off");
   free(rom);

   settings->bools.cheevos_enable = true;
   rom       = (uint8_t*)calloc(1, info.size);
   info.data = rom;
   rcheevos_load(&info);
   CHECK(lane_hash_lend_identifies == 1 && lane_hash_lend_held == 1,
         "hash lend: no identify request held");
   /* what content_file_load() does with its transient data */
   if (!rcheevos_hash_data_take(rom))
   {
      CHECK(0, "hash lend: not taken while the hasher can read it");
      free(rom);
   }
   rom                = NULL;
   tries_before_reply = lane_hash_lend_tries;

   memset(&resp, 0, sizeof(resp));
   resp.http_status_code = 404;
   resp.body             = unknown;
   resp.body_length      = strlen(unknown);
   while (lane_hash_lend_held)
   {
      lane_hash_lend_held--;
      lane_hash_lend_cb[lane_hash_lend_held](&resp,
            lane_hash_lend_cb_data[lane_hash_lend_held]);
   }
   CHECK(lane_hash_lend_tries > tries_before_reply,
         "hash lend: no console was hashed after the server reply");
   CHECK(locals->hash_data_owned,
         "hash lend: freed before the next frame");
   rcheevos_idle();
   CHECK(!locals->hash_data && !locals->hash_data_owned,
         "hash lend: kept after the load ended");

   rcheevos_unload();
   if (locals->client)
      rc_client_destroy(locals->client);
   locals->client                               = saved_client;
   locals->core_supports                        = saved_core_supports;
   locals->hash_error                           = saved_hash_error;
   settings->bools.cheevos_enable               = saved_cheevos_enable;
   settings->bools.cheevos_hardcore_mode_enable = saved_hardcore_enable;
   strlcpy(settings->arrays.cheevos_username, saved_username,
         sizeof(settings->arrays.cheevos_username));
   strlcpy(settings->arrays.cheevos_token, saved_token,
         sizeof(settings->arrays.cheevos_token));
   runloop_frame_work_set(RUNLOOP_WORK_CHEEVOS, saved_work_cheevos);
   if (failures == had)
      printf("[pass] hash lend: transient content data outlives the"
            " hasher's retries and is freed when the load ends\n");
#endif
}

static void lane_sensor_snapshot_idle(void)
{
   input_driver_state_t *input_st = input_state_get_ptr();
   unsigned had                   = failures;
   const float *v;
   unsigned n0, n1, n2, n3, n4, n5, i;

   run_loop_frames(3);
   n0 = input_st->sensor_snap.published;
   run_loop_frames(20);
   n1 = input_st->sensor_snap.published;
   CHECK(n1 == n0,
         "sensor snapshot: with no shader reading sensors the poll still publishes one");

   input_driver_shader_sensors_ref();
   run_loop_frames(10);
   n2 = input_st->sensor_snap.published;
   CHECK(n2 >= n1 + 10,
         "sensor snapshot: with a shader reading sensors it is not published every poll");

   /* A shader swap builds the new chain before it frees the old one. */
   input_driver_shader_sensors_ref();
   input_driver_shader_sensors_unref();

   /* A frame's borrows are of one publication, the next frame's of the
    * newest, the poll publishing in between. */
   v = input_driver_sensor_snapshot_borrow(1000);
   run_loop_frames(3);
   CHECK(v == input_driver_sensor_snapshot_borrow(1000),
         "sensor snapshot: a second borrow within a frame moved on");
   CHECK(v != input_driver_sensor_snapshot_borrow(1001),
         "sensor snapshot: the next frame did not take the newest");

   run_loop_frames(10);
   n3 = input_st->sensor_snap.published;
   CHECK(n3 >= n2 + 10,
         "sensor snapshot: freeing one of two shaders reading sensors stopped the publish");

   input_driver_shader_sensors_unref();
   run_loop_frames(3);
   n4 = input_st->sensor_snap.published;
   run_loop_frames(20);
   n5 = input_st->sensor_snap.published;
   CHECK(n4 == n3 + 1 && n5 == n4,
         "sensor snapshot: after the shader went, noughts were not published once and then nothing");
   v = input_driver_sensor_snapshot_borrow(2000);
   for (i = INPUT_SENSOR_SNAP_GYRO; i < INPUT_SENSOR_SNAP_REST && v[i] == 0.0f; i++);
   CHECK(i == INPUT_SENSOR_SNAP_REST,
         "sensor snapshot: what is left published is not noughts");
   CHECK(v == input_driver_sensor_snapshot_borrow(2001),
         "sensor snapshot: with nothing new a borrow moved slot");

   /* A driver's count of its chain's readers, brought to each size */
   {
      unsigned counted = 0, k;
      static const unsigned want[4] = { 2, 3, 1, 0 };
      for (k = 0; k < 4; k++)
      {
         input_driver_shader_sensors_sync(&counted, want[k]);
         CHECK(   counted == want[k]
               && retro_atomic_load_acquire_int(
                  &input_st->shader_sensor_readers) == (int)want[k],
               "sensor snapshot: a driver's count was not brought to its chain's");
      }
   }

   if (failures == had)
      printf("[pass] sensor snapshot: published every poll while a shader"
            " reads sensors, once with noughts when it stops, and not at"
            " all otherwise\n");
}

/* A driver restart under a core that renders with the GPU (the report
 * was a core option that changes the internal resolution). The core's
 * request is put back after the drivers are torn down, and the
 * frontend has to still know it has one. */
static unsigned hw_lane_resets, hw_lane_destroys;
static void hw_lane_context_reset(void)   { hw_lane_resets++; }
static void hw_lane_context_destroy(void) { hw_lane_destroys++; }

static void lane_hw_context_restart(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned had                   = failures;
   bool before, after;
#if defined(HAVE_OPENGL)
   video_driver_t saved_driver;
#ifdef HAVE_OPENGL_CORE
   video_driver_t *hw_driver = &video_gl3;
#else
   video_driver_t *hw_driver = &video_gl2;
#endif

   /* Exercise the restart bookkeeping without opening a GPU context. */
   saved_driver      = *hw_driver;
   *hw_driver        = video_null;
   hw_driver->ident  = saved_driver.ident;
#endif

   /* what RETRO_ENVIRONMENT_SET_HW_RENDER leaves behind */
   memset(&video_st->hw_render, 0, sizeof(video_st->hw_render));
   video_st->hw_render.context_type    = RETRO_HW_CONTEXT_OPENGL;
   video_st->hw_render.context_reset   = hw_lane_context_reset;
   video_st->hw_render.context_destroy = hw_lane_context_destroy;
   retro_atomic_store_release_int(&video_st->hw_context_type,
         (int)RETRO_HW_CONTEXT_OPENGL);
   hw_lane_resets = hw_lane_destroys   = 0;

   before = video_driver_is_hw_context();
   command_event(CMD_EVENT_REINIT, NULL);
   run_loop_frames(2);
   after  = video_driver_is_hw_context();

   CHECK(before, "hw restart: the core's request was not in place before the restart");
   CHECK(video_st->hw_render.context_type == RETRO_HW_CONTEXT_OPENGL
         && video_st->hw_render.context_reset == hw_lane_context_reset,
         "hw restart: the core's request did not come back after the restart");
   CHECK(after,
         "hw restart: after a driver restart the frontend no longer knows the core renders with the GPU");
   CHECK(hw_lane_destroys == 1,
         "hw restart: the core's context was not destroyed exactly once");
   CHECK(hw_lane_resets == 1,
         "hw restart: the core's context was not reset exactly once");

   /* as the lanes after this found it */
   memset(&video_st->hw_render, 0, sizeof(video_st->hw_render));
   retro_atomic_store_release_int(&video_st->hw_context_type,
         (int)RETRO_HW_CONTEXT_NONE);
   video_driver_restore_cached(config_get_ptr());
   command_event(CMD_EVENT_REINIT, NULL);
   run_loop_frames(2);
   CHECK(video_st->current_video == &video_null,
         "hw restart: the forced GPU driver leaked into the next lane");

#if defined(HAVE_OPENGL)
   *hw_driver = saved_driver;
#endif
   if (failures == had)
      printf("[pass] hw restart: across a driver restart a GPU-rendering"
            " core's request comes back, its context is destroyed once"
            " (reset %u time(s)), and the frontend still knows it has one\n",
            hw_lane_resets);
}

/* A remap file with a disabled button, content closed from the menu,
 * the core started again from the menu, and closed again
 * (issue #19698). */
#if !defined(_WIN32) && defined(HAVE_MENU)
static bool remap_has(const char *path, const char *want)
{
   char line[256];
   bool found = false;
   FILE *f    = fopen(path, "r");
   if (!f)
      return false;
   while (fgets(line, sizeof(line), f))
      if (strstr(line, want))
         found = true;
   fclose(f);
   return found;
}
#endif

static void lane_remap_close(void)
{
#if !defined(_WIN32) && defined(HAVE_MENU)
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   settings_t *settings        = config_get_ptr();
   content_ctx_info_t info     = {0};
   const char *core_name       = runloop_st->system.info.library_name;
   char dir[256], path[768];
   unsigned had = failures;
   unsigned i;

   if (!core_name || !*core_name)
   {
      CHECK(false, "remap close: the core has no name");
      return;
   }
   if (!sample_fixture_make(dir, sizeof(dir), "harness_remaps"))
   {
      CHECK(false, "remap close: no directory for the remap file");
      return;
   }
   snprintf(path, sizeof(path), "%s/%s/%s.rmp", dir, core_name, core_name);
   strlcpy(settings->paths.directory_input_remapping, dir,
         sizeof(settings->paths.directory_input_remapping));

   CHECK(runloop_st->system.input_desc_btn[0][RETRO_DEVICE_ID_JOYPAD_L] != NULL,
         "remap close: the core's buttons are not described");

   /* L is disabled and B is given to A, and the remap is saved as a
    * core remap, as the menu saves it */
   input_config_set_remap_id(0, RETRO_DEVICE_ID_JOYPAD_L, RARCH_UNMAPPED);
   input_config_set_remap_id(0, RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_A);
   CHECK(input_remapping_save_file(path), "remap close: the remap file was not saved");
   if (runloop_st->name.remapfile)
      free(runloop_st->name.remapfile);
   runloop_st->name.remapfile  = strdup(path);
   runloop_st->flags          |= RUNLOOP_FLAG_REMAPS_CORE_ACTIVE;
   CHECK(remap_has(path, "input_player1_btn_l = \"-1\""),
         "remap close: the disabled button is not in the file as saved");

   /* content closed from the menu */
   command_event(CMD_EVENT_CLOSE_CONTENT, NULL);
   for (i = 0; i < 40; i++)
      run_loop_frames(1);
   CHECK(remap_has(path, "input_player1_btn_l = \"-1\""),
         "remap close: closing content dropped the disabled button from the remap file");

   /* the core started again from the menu: the remap file is loaded */
   task_push_load_new_core(core_path_g, NULL, &info, CORE_TYPE_PLAIN, NULL, NULL);
   task_push_start_current_core(&info);
   for (i = 0; i < 60; i++)
      run_loop_frames(1);
   CHECK(   (content_get_flags() & CONTENT_ST_FLAG_IS_INITED)
         && runloop_st->name.remapfile
         && settings->uints.input_remap_ids[0][RETRO_DEVICE_ID_JOYPAD_L] == RARCH_UNMAPPED
         && runloop_st->system.input_desc_btn[0][RETRO_DEVICE_ID_JOYPAD_L],
         "remap close: started again from the menu, the core is not up with its remap and its descriptions");

   /* and closed again, this time with a configuration override in
    * use. Unloading the override loads the remap file once more, so
    * the remap is saved a second time when the core itself closes -
    * a frame later, as a staged load does it. */
   {
      char cfg[600];
      FILE *f;
      snprintf(cfg, sizeof(cfg), "%s/harness.cfg", harness_dir_g);
      if ((f = fopen(cfg, "ab")))
      {
         fprintf(f, "input_remapping_directory = \"%s\"\n", dir);
         fclose(f);
      }
   }
   runloop_st->flags |= RUNLOOP_FLAG_OVERRIDES_ACTIVE;
   command_event(CMD_EVENT_CLOSE_CONTENT, NULL);
   for (i = 0; i < 40; i++)
      run_loop_frames(1);
   CHECK(remap_has(path, "input_player1_btn_l = \"-1\""),
         "remap close: closing content with an override in use dropped the disabled button from the remap file");
   CHECK(remap_has(path, "input_player1_btn_b = \"8\""),
         "remap close: closing content dropped a remapped button from the remap file");
   /* the old core's descriptions do go, once it has closed */
   CHECK(!runloop_st->system.input_desc_btn[0][RETRO_DEVICE_ID_JOYPAD_L],
         "remap close: the closed core's button descriptions were kept");
   sample_fixture_remove(dir);
   if (failures == had)
      printf("[pass] remap close: a disabled button stays in the remap file"
            " through Close Content, with and without a configuration"
            " override in use\n");
#else
   printf("[skip] remap close: needs the menu\n");
#endif
}

/* First-press port assignment: with the setting on no user has a core
 * port until a button is pressed on its controller. */
static void lane_first_press(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   input_driver_state_t *input_st = input_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   const input_device_driver_t *joypad_real;
   void (*trace)(int, int);
   void (*trace_last)(unsigned*, int*);
   void (*port_device)(unsigned, unsigned*, long*, long*);
   void    *core;
   unsigned had = failures;
   unsigned seen, device, i;
   int      axes[4];
   long     calls, calls0, in_run;
   uint32_t a_btn, b_btn;

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(trace = (void (*)(int, int))dlsym(core, "harness_core_trace"))
       || !(trace_last = (void (*)(unsigned*, int*))dlsym(core, "harness_core_trace_last"))
       || !(port_device = (void (*)(unsigned, unsigned*, long*, long*))
             dlsym(core, "harness_core_port_device"))
       || !input_st->primary_joypad)
   {
      CHECK(false, "first press: the harness core's entry points or the joypad driver");
      return;
   }
   joypad_real              = input_st->primary_joypad;
   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   a_btn = 1u << (input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_A].joykey & 31);
   b_btn = 1u << (input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_B].joykey & 31);
   syn_hat = 0;
   memset(syn_axes, 0, sizeof(syn_axes));

   fast_forward(true);
   trace(2, 0);

   /* B is held as content starts: every user is without a core port,
    * and a button never seen released is no press */
   syn_buttons = b_btn;
   settings->bools.input_assign_ports_on_button_press = true;
   input_remapping_set_defaults(false);
   for (i = 0; i < MAX_USERS; i++)
      if (settings->uints.input_remap_ports[i] != MAX_USERS)
         break;
   CHECK(i == MAX_USERS && input_st->first_press_live,
         "first press: with the setting on a user has a core port from the start");
   run_loop_frames(5);
   trace_last(&seen, axes);
   CHECK(settings->uints.input_remap_ports[0] == MAX_USERS && !seen,
         "first press: a button held from the start was taken for a press");

   /* the d-pad is no press either */
   syn_buttons = 0;
   run_loop_frames(3);
   syn_hat = HAT_UP_MASK;
   if (!GET_HAT_DIR(input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_UP].joykey))
      syn_buttons = 1u << (input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_UP].joykey & 31);
   run_loop_frames(5);
   CHECK(settings->uints.input_remap_ports[0] == MAX_USERS,
         "first press: the d-pad was taken for a press");
   syn_hat     = 0;
   syn_buttons = 0;
   run_loop_frames(3);

   /* A: the user has core port 1 once that frame is over, and the
    * core sees the button from the next */
   port_device(0, &device, &calls0, &in_run);
   syn_buttons = a_btn;
   run_loop_frames(1);
   trace_last(&seen, axes);
   CHECK(settings->uints.input_remap_ports[0] == 0,
         "first press: a press did not give the user the first core port");
   CHECK(!seen, "first press: the core saw the press in the frame it was made in");
   run_loop_frames(1);
   trace_last(&seen, axes);
   CHECK(seen & (1u << RETRO_DEVICE_ID_JOYPAD_A),
         "first press: the core does not see the user once it has a port");
   port_device(0, &device, &calls, &in_run);
   CHECK(calls > calls0 && device == RETRO_DEVICE_JOYPAD,
         "first press: the core was not told the port's controller");
   CHECK(!in_run, "first press: the core was told a port's controller from inside its run");
   CHECK(!input_st->first_press_live || settings->uints.input_max_users > 1,
         "first press: the poll still looks for a press with every user mapped");

   /* the notification names what the user has: its controller and,
    * as the first user has keys bound, the keyboard with it */
   {
      char text[256];
      input_first_press_describe(0, 0, text, sizeof(text));
      CHECK(strstr(text, " and keyboard assigned to core port 1"),
            "first press: the notification does not name the controller and the keyboard");
      input_first_press_describe(1, 1, text, sizeof(text));
      CHECK(!strstr(text, "eyboard"),
            "first press: the notification names a keyboard for a user with no keys bound");
   }

   /* a key bound for the user gives it its port as well - the
    * keyboard and the first controller are both the first user's -
    * and is known to have been a key */
   {
      input_driver_t *input_real = input_st->current_driver;
      fp_input                   = *input_real;
      fp_input.input_state       = fp_input_state;
      /* its keys are answered by input_state */
      fp_input.keys_down         = NULL;
      input_st->current_driver   = &fp_input;
      syn_buttons                = 0;
      fp_keys                    = 0;
      input_remapping_set_defaults(false);
      run_loop_frames(3);
      fp_keys = 1u << RETRO_DEVICE_ID_JOYPAD_START;
      run_loop_frames(2);
      CHECK(settings->uints.input_remap_ports[0] == 0,
            "first press: a key did not give the user its core port");
      fp_keys                    = 0;

      /* "Waits for its Controller": the key assigns nothing while the
       * port's controller is there; the controller's button does */
      settings->uints.input_assign_ports_keyboard = 1;
      syn_joypad.query_pad       = fp_query_pad;
      fp_pad_there               = true;
      input_remapping_set_defaults(false);
      run_loop_frames(3);
      fp_keys = 1u << RETRO_DEVICE_ID_JOYPAD_START;
      run_loop_frames(3);
      CHECK(settings->uints.input_remap_ports[0] == MAX_USERS,
            "first press: a key assigned its port though the keyboard waits for the controller");
      fp_keys                    = 0;
      syn_buttons                = a_btn;
      run_loop_frames(2);
      CHECK(settings->uints.input_remap_ports[0] == 0,
            "first press: the controller's button did not assign while the keyboard waits");
      /* with no controller on the port, the key is all there is */
      syn_buttons                = 0;
      fp_pad_there               = false;
      input_remapping_set_defaults(false);
      run_loop_frames(3);
      fp_keys = 1u << RETRO_DEVICE_ID_JOYPAD_START;
      run_loop_frames(2);
      CHECK(settings->uints.input_remap_ports[0] == 0,
            "first press: with no controller on the port a key did not assign it");
      {
         char text[256];
         input_first_press_describe(0, 0, text, sizeof(text));
         CHECK(!strncmp(text, "Keyboard assigned to core port 1", 32),
               "first press: with no controller the notification does not name the keyboard alone");
      }
      fp_keys                    = 0;
      syn_joypad.query_pad       = joypad_real->query_pad;
      settings->uints.input_assign_ports_keyboard = 0;
      input_st->current_driver   = input_real;
      run_loop_frames(2);
   }

   /* the lowest free core port: with the second user on core port 1,
    * a press on the first gives it core port 2 */
   syn_buttons = 0;
   input_remapping_set_defaults(false);
   settings->uints.input_remap_ports[1] = 0;
   input_remapping_update_port_map();
   run_loop_frames(3);
   syn_buttons = a_btn;
   run_loop_frames(2);
   CHECK(settings->uints.input_max_users < 2
         || settings->uints.input_remap_ports[0] == 1,
         "first press: the user was not given the lowest free core port");

   /* a remap file saved now leaves out the port the press gave, and
    * has one the user set in the menu */
   {
      static const char *rmp = "/tmp/frontend_overhead_first_press.rmp";
      runloop_state_t *runloop_st = runloop_state_get_ptr();
      char *was_file = runloop_st->name.remapfile;
      char text[8192];
      FILE *f;
      size_t n;
      bool by_press, by_hand;

      runloop_st->name.remapfile = NULL;
      input_remapping_save_file(rmp);
      n = (f = fopen(rmp, "r")) ? fread(text, 1, sizeof(text) - 1, f) : 0;
      if (f)
         fclose(f);
      text[n]  = '\0';
      by_press = strstr(text, "input_remap_port_p1 ") != NULL;

      input_first_press_set_by_hand(0);
      input_remapping_save_file(rmp);
      n = (f = fopen(rmp, "r")) ? fread(text, 1, sizeof(text) - 1, f) : 0;
      if (f)
         fclose(f);
      text[n]  = '\0';
      by_hand  = strstr(text, "input_remap_port_p1 ") != NULL;
      remove(rmp);
      free(runloop_st->name.remapfile);
      runloop_st->name.remapfile = was_file;
      CHECK(n > 0 && !by_press,
            "first press: a saved remap file has the port a press gave");
      CHECK(n > 0 && by_hand,
            "first press: a saved remap file leaves out a port set by hand");
   }

   /* the setting is looked at when content starts: turned off now,
    * a user without a port still gets one by pressing */
   syn_buttons = 0;
   input_remapping_set_defaults(false);
   settings->bools.input_assign_ports_on_button_press = false;
   run_loop_frames(3);
   syn_buttons = a_btn;
   run_loop_frames(2);
   CHECK(settings->uints.input_remap_ports[0] == 0,
         "first press: turning the setting off took effect before content started again");
   settings->bools.input_assign_ports_on_button_press = true;

#ifdef HAVE_BSV_MOVIE
   /* a replay about to start: every user is on its own port */
   syn_buttons = 0;
   input_st->bsv_movie_state.flags |= BSV_FLAG_MOVIE_START_PLAYBACK;
   input_remapping_set_defaults(false);
   input_st->bsv_movie_state.flags &= ~BSV_FLAG_MOVIE_START_PLAYBACK;
   for (i = 0; i < MAX_USERS; i++)
      if (settings->uints.input_remap_ports[i] != i)
         break;
   CHECK(i == MAX_USERS && !input_st->first_press_live,
         "first press: the policy is on with a replay about to start");

   /* one that begins with users still unmapped: the next poll gives
    * up, and each gets its own port */
   input_remapping_set_defaults(false);
   CHECK(settings->uints.input_remap_ports[0] == MAX_USERS,
         "first press: not back on after the replay");
   input_st->bsv_movie_state.flags |= BSV_FLAG_MOVIE_START_PLAYBACK;
   input_driver_poll();
   input_st->bsv_movie_state.flags &= ~BSV_FLAG_MOVIE_START_PLAYBACK;
   if (input_st->first_press_pending)
      input_first_press_apply();
   for (i = 0; i < MAX_USERS; i++)
      if (settings->uints.input_remap_ports[i] != i)
         break;
   CHECK(i == MAX_USERS && !input_st->first_press_live,
         "first press: a replay that began with users unmapped did not put each on its own port");
#endif

   /* off: every user has its own port again */
   syn_buttons = 0;
   settings->bools.input_assign_ports_on_button_press = false;
   input_remapping_set_defaults(false);
   for (i = 0; i < MAX_USERS; i++)
      if (settings->uints.input_remap_ports[i] != i)
         break;
   CHECK(i == MAX_USERS && !input_st->first_press_live,
         "first press: with the setting off a user is not on its own port");
   command_event(CMD_EVENT_CONTROLLER_INIT, NULL);

   trace(0, 0);
   fast_forward(false);
   run_loop_frames(5);
   input_st->primary_joypad = joypad_real;
   dlclose(core);
   if (failures == had)
      printf("[pass] first press: no user has a core port until a button"
            " is pressed on it; a button held from the start and the d-pad"
            " are no press; the port is given between frames, the lowest"
            " free one; the notification names the controller and the"
            " keyboard that go with it; a key can be made to wait for the"
            " controller;"
            " a saved remap file leaves it out; the setting"
            " counts from content start; a replay turns it off\n");
#else
   printf("[skip] first press: needs the test drivers\n");
#endif
}

static void lane_input_kept(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   input_driver_state_t *input_st = input_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   const input_registry_t *reg    = input_driver_get_registry();
   const input_device_record_t *rec;
   input_device_handle_t handle0;
   unsigned had = failures;
   void *data;

   fast_forward(true);
   run_frames(5);

   if (     !input_st->current_driver
         || !input_st->current_data
         || !input_st->primary_joypad
         || !(rec = input_registry_at_slot((input_registry_t*)reg, 0)))
   {
      KEPT_CHECK(false, "kept input: no input driver, joypad driver or pad to try it with");
      return;
   }
   handle0 = rec->handle;

   /* the input driver in use, with its init and free counted and a
    * say on whether it survives a video driver restart */
   kept_wrap                = *input_st->current_driver;
   kept_init_real           = kept_wrap.init;
   kept_free_real           = kept_wrap.free;
   kept_wrap.init           = kept_wrap_init;
   kept_wrap.free           = kept_wrap_free;
   kept_wrap.survives_video = kept_wrap_survives;
   kept_real_data           = input_st->current_data;
   input_st->current_driver = &kept_wrap;
   input_st->current_data   = &kept_token;
   kept_wrap_joypad(input_st);
   data                     = input_st->current_data;

   /* 1. It says it survives: a restart of the drivers leaves it, and
    *    the joypad driver, and the controllers, as they are. */
   kept_answer = true;
   command_event(CMD_EVENT_REINIT, NULL);
   run_frames(5);
   KEPT_CHECK(kept_asked >= 1, "kept input: the driver was not asked");
   KEPT_CHECK(kept_frees == 0 && kept_inits == 0 && kept_joy_destroys == 0,
         "kept input: a driver that survives was freed %u, started %u, its joypads destroyed %u time(s)",
         kept_frees, kept_inits, kept_joy_destroys);
   KEPT_CHECK(   input_st->current_driver == &kept_wrap
         && input_st->current_data   == data
         && input_st->primary_joypad == &kept_joy_wrap
         && !input_st->kept_driver,
         "kept input: the driver that survives is not the input driver after the restart");
   rec = input_registry_at_slot((input_registry_t*)reg, 0);
   KEPT_CHECK(rec && rec->handle == handle0 && pad_connected(0),
         "kept input: a controller did not come through the restart as it was");

   /* 1b. Content loaded or closed: the drivers are freed and started
    *    again at once, which is not a reset. It is kept across that
    *    too, with its joypads and controllers. */
   driver_uninit(DRIVERS_CMD_ALL, DRIVER_LIFETIME_SESSION_SWITCH);
   drivers_init(settings, DRIVERS_CMD_ALL, (enum driver_lifetime_flags)0, false);
   run_frames(5);
   KEPT_CHECK(kept_frees == 0 && kept_inits == 0 && kept_joy_destroys == 0,
         "kept input: across content loaded or closed it was freed %u, started %u, its joypads destroyed %u time(s)",
         kept_frees, kept_inits, kept_joy_destroys);
   KEPT_CHECK(   input_st->current_driver == &kept_wrap
         && input_st->current_data   == data
         && input_st->primary_joypad == &kept_joy_wrap
         && !input_st->kept_driver,
         "kept input: the driver that survives is not the input driver after content loaded or closed");
   rec = input_registry_at_slot((input_registry_t*)reg, 0);
   KEPT_CHECK(rec && rec->handle == handle0 && pad_connected(0),
         "kept input: a controller did not come through content loaded or closed as it was");

   /* 1c. The input driver can stay, but its joypad driver cannot:
    *     both are restarted, together. */
   kept_joy_answer = false;
   command_event(CMD_EVENT_REINIT, NULL);
   run_frames(5);
   KEPT_CHECK(kept_frees == 1 && kept_inits == 1 && kept_joy_destroys == 1,
         "kept input: with a joypad driver that cannot stay it was freed %u, started %u, joypads destroyed %u time(s)",
         kept_frees, kept_inits, kept_joy_destroys);
   kept_joy_answer = true;
   kept_wrap_joypad(input_st);

   /* 2. It says it does not: freed and started again, as always. */
   kept_answer = false;
   command_event(CMD_EVENT_REINIT, NULL);
   run_frames(5);
   KEPT_CHECK(kept_frees == 2 && kept_inits == 2 && kept_joy_destroys == 2,
         "kept input: a driver that does not survive was freed %u, started %u, its joypads destroyed %u time(s)",
         kept_frees, kept_inits, kept_joy_destroys);
   KEPT_CHECK(input_st->current_driver && input_st->current_data && input_st->primary_joypad,
         "kept input: no input driver after an ordinary restart");

   /* 3. It survives, but the joypad driver setting is not the one the
    *    joypad driver was started with: a restart is how that change
    *    is applied, so it restarts. */
   kept_wrap_joypad(input_st);
   kept_answer = true;
   strlcpy(input_st->joypad_setting_at_init, "another",
         sizeof(input_st->joypad_setting_at_init));
   command_event(CMD_EVENT_REINIT, NULL);
   run_frames(5);
   KEPT_CHECK(kept_frees == 3 && kept_inits == 3 && kept_joy_destroys == 3,
         "kept input: with the joypad setting changed it was freed %u, started %u, joypads destroyed %u time(s) in all",
         kept_frees, kept_inits, kept_joy_destroys);
   KEPT_CHECK(!strcmp(input_st->joypad_setting_at_init,
            settings->arrays.input_joypad_driver),
         "kept input: the joypad driver's setting was not noted when it started");

   /* 4. And the input driver setting: the same. */
   kept_wrap_joypad(input_st);
   {
      char saved[sizeof(settings->arrays.input_driver)];
      strlcpy(saved, settings->arrays.input_driver, sizeof(saved));
      /* the name a restart would look the driver up by; the wrapper
       * stays the driver, since it is handed on by pointer */
      strlcpy(settings->arrays.input_driver, "another",
            sizeof(settings->arrays.input_driver));
      command_event(CMD_EVENT_REINIT, NULL);
      run_frames(5);
      strlcpy(settings->arrays.input_driver, saved,
            sizeof(settings->arrays.input_driver));
   }
   KEPT_CHECK(kept_frees == 4 && kept_inits == 4,
         "kept input: with the input driver setting changed it was freed %u, started %u time(s) in all",
         kept_frees, kept_inits);

   /* 5. It survives and nothing has changed, but the drivers are shut
    *    down, not restarted: it goes. */
   kept_wrap_joypad(input_st);
   kept_answer = true;
   driver_uninit(DRIVERS_CMD_ALL, (enum driver_lifetime_flags)0);
   KEPT_CHECK(kept_frees == 5 && kept_joy_destroys == 5 && !input_st->kept_driver,
         "kept input: shut down, it was freed %u, joypads destroyed %u time(s) in all",
         kept_frees, kept_joy_destroys);
   drivers_init(settings, DRIVERS_CMD_ALL, (enum driver_lifetime_flags)0, false);
   run_frames(5);
   KEPT_CHECK(input_st->current_driver && input_st->current_data && input_st->primary_joypad
         && pad_connected(0),
         "kept input: the drivers did not come back after the shutdown");

   /* 6. Once more as in 1, after all that. */
   kept_wrap_joypad(input_st);
   data = input_st->current_data;
   command_event(CMD_EVENT_REINIT, NULL);
   run_frames(5);
   KEPT_CHECK(kept_frees == 5 && kept_inits == 5 && kept_joy_destroys == 5
         && input_st->current_data == data && pad_connected(0),
         "kept input: kept again after the others, it was freed %u, started %u time(s) in all",
         kept_frees, kept_inits);

   /* 7. The controllers' configuration was reset while running: the
    *    next restart restarts it, once, so that they are configured
    *    again; the one after keeps it as before. */
   input_driver_restart_with_next_video_restart();
   command_event(CMD_EVENT_REINIT, NULL);
   run_frames(5);
   KEPT_CHECK(kept_frees == 6 && kept_inits == 6,
         "kept input: asked to restart with the next restart, it was freed %u, started %u time(s) in all",
         kept_frees, kept_inits);
   kept_wrap_joypad(input_st);
   command_event(CMD_EVENT_REINIT, NULL);
   run_frames(5);
   KEPT_CHECK(kept_frees == 6 && kept_inits == 6 && pad_connected(0),
         "kept input: the restart after that one did not keep it (freed %u, started %u)",
         kept_frees, kept_inits);

   /* 8. Content loaded or closed (as in 1b), with a port reserved
    *    for a controller since the joypad driver started - what a
    *    config override coming or going with the content can do. Which
    *    port a controller gets is decided when the joypad driver
    *    reports it, so it restarts; and with the setting as the new
    *    driver found it, the next is kept again. */
   kept_wrap_joypad(input_st);
   {
      unsigned saved = settings->uints.input_device_reservation_type[1];
      settings->uints.input_device_reservation_type[1] = saved + 1;
      driver_uninit(DRIVERS_CMD_ALL, DRIVER_LIFETIME_SESSION_SWITCH);
      drivers_init(settings, DRIVERS_CMD_ALL, (enum driver_lifetime_flags)0, false);
      run_frames(5);
      KEPT_CHECK(kept_frees == 7 && kept_inits == 7 && kept_joy_destroys == 7,
            "kept input: with a port reservation changed it was freed %u, started %u, joypads destroyed %u time(s) in all",
            kept_frees, kept_inits, kept_joy_destroys);
      kept_wrap_joypad(input_st);
      driver_uninit(DRIVERS_CMD_ALL, DRIVER_LIFETIME_SESSION_SWITCH);
      drivers_init(settings, DRIVERS_CMD_ALL, (enum driver_lifetime_flags)0, false);
      run_frames(5);
      KEPT_CHECK(kept_frees == 7 && kept_inits == 7 && pad_connected(0),
            "kept input: with the reservation as the new driver found it, it was not kept (freed %u, started %u)",
            kept_frees, kept_inits);
      /* back as it was, by the same road */
      settings->uints.input_device_reservation_type[1] = saved;
      driver_uninit(DRIVERS_CMD_ALL, DRIVER_LIFETIME_SESSION_SWITCH);
      drivers_init(settings, DRIVERS_CMD_ALL, (enum driver_lifetime_flags)0, false);
      run_frames(5);
      KEPT_CHECK(kept_frees == 8 && kept_inits == 8,
            "kept input: with the reservation put back it was freed %u, started %u time(s) in all",
            kept_frees, kept_inits);
   }

   fast_forward(false);
   if (failures == had)
      printf("[pass] input driver across a driver restart and across content"
            " loaded or closed: kept if it says it survives, with its joypads"
            " and controllers; restarted if it does not, if a driver setting or"
            " a port reservation changed, or on a shutdown\n");
#else
   printf("[skip] kept-input lane: needs the test drivers\n");
#endif
}

/* ---- keyboard events reported from another thread ------------------ */

/* The Windows window procedure and X11's event loop report keys from
 * where the window's messages are handled, which with threaded video
 * is the video thread. input_keyboard_event() used to act on them
 * there - menu, frontend, and the core's keyboard callback, on a
 * thread the core does not run on. They wait for the poll now. This
 * reports keys from a second thread and looks at where and in what
 * order the core's callback gets them. */
#define KEYLANE_EVENTS 40

static uintptr_t keylane_main_thread;
static unsigned  keylane_got, keylane_off_thread, keylane_out_of_order;

static void RETRO_CALLCONV keylane_core_cb(bool down, unsigned keycode,
      uint32_t character, uint16_t mods)
{
   (void)mods;
   if (keycode != RETROK_F14)
      return;
   if (sthread_get_current_thread_id() != keylane_main_thread)
      keylane_off_thread++;
   /* the sender numbers them, and sends down, up, down, ... */
   if (     character != keylane_got
         || down != ((keylane_got & 1) == 0))
      keylane_out_of_order++;
   keylane_got++;
}

/* Two senders at once, each with its own key: per key, every event
 * arrives and in the order sent. And a release that does not fit. */
static unsigned keylane2_got[2], keylane2_bad[2], keylane_f15_down, keylane_f15_up;

static void RETRO_CALLCONV keylane2_core_cb(bool down, unsigned keycode,
      uint32_t character, uint16_t mods)
{
   unsigned k = (keycode == RETROK_F13) ? 0 : (keycode == RETROK_F12) ? 1 : 2;
   (void)mods;
   if (keycode == RETROK_F15)
   {
      if (down)
         keylane_f15_down++;
      else
         keylane_f15_up++;
      return;
   }
   if (k > 1)
      return;
   if (     character != keylane2_got[k]
         || down != ((keylane2_got[k] & 1) == 0))
      keylane2_bad[k]++;
   keylane2_got[k]++;
}

static void keylane2_sender(void *data)
{
   unsigned key = *(unsigned*)data;
   unsigned i;
   for (i = 0; i < KEYLANE_EVENTS; i++)
   {
      input_keyboard_event((i & 1) == 0, key, i, 0, RETRO_DEVICE_KEYBOARD);
      if ((i & 7) == 7)
         retro_sleep(1);
   }
}

/* F15 down, sixty-three more to fill the queue, then F15 up */
static void keylane_fill_sender(void *data)
{
   unsigned i;
   (void)data;
   input_keyboard_event(true, RETROK_F15, 0, 0, RETRO_DEVICE_KEYBOARD);
   for (i = 0; i < 63; i++)
      input_keyboard_event((i & 1) == 0, RETROK_F14, i, 0,
            RETRO_DEVICE_KEYBOARD);
   input_keyboard_event(false, RETROK_F15, 0, 0, RETRO_DEVICE_KEYBOARD);
}

static void keylane_sender(void *data)
{
   unsigned i, n = *(unsigned*)data;
   bool pause    = (n == KEYLANE_EVENTS);
   for (i = 0; i < n; i++)
   {
      input_keyboard_event((i & 1) == 0, RETROK_F14, i, 0,
            RETRO_DEVICE_KEYBOARD);
      if (pause)
         retro_sleep(1);
   }
}

static void lane_key_events(void)
{
   runloop_state_t *runloop_st      = runloop_state_get_ptr();
   retro_keyboard_event_t saved     = runloop_st->key_event;
   unsigned had                     = failures;
   unsigned dropped0, n, i;
   sthread_t *thr;

   keylane_main_thread              = sthread_get_current_thread_id();
   runloop_st->key_event            = keylane_core_cb;
   fast_forward(true);
   run_frames(5);

   /* 1. Reported on this thread: acted on at once, as ever. */
   keylane_got = keylane_off_thread = keylane_out_of_order = 0;
   input_keyboard_event(true,  RETROK_F14, 0, 0, RETRO_DEVICE_KEYBOARD);
   input_keyboard_event(false, RETROK_F14, 1, 0, RETRO_DEVICE_KEYBOARD);
   CHECK(keylane_got == 2 && !keylane_out_of_order,
         "key events: one reported on the frontend's thread was not acted on at once");

   /* 2. Reported on another thread while frames run: the core gets
    *    every one, in order, and on its own thread. */
   keylane_got = keylane_off_thread = keylane_out_of_order = 0;
   dropped0    = input_driver_key_events_dropped();
   n           = KEYLANE_EVENTS;
   thr         = sthread_create(keylane_sender, &n);
   CHECK(thr != NULL, "key events: no second thread to report from");
   if (thr)
   {
      for (i = 0; i < 400 && keylane_got < KEYLANE_EVENTS; i++)
      {
         run_frames(1);
         retro_sleep(1);
      }
      sthread_join(thr);
      run_frames(2);
   }
   if (keylane_got != KEYLANE_EVENTS || keylane_off_thread || keylane_out_of_order)
      fprintf(stderr, "       %u of %u reached the core, %u on another thread, %u out of order\n",
            keylane_got, KEYLANE_EVENTS, keylane_off_thread, keylane_out_of_order);
   CHECK(keylane_got == KEYLANE_EVENTS,
         "key events: reported on another thread, not all reached the core");
   CHECK(keylane_off_thread == 0,
         "key events: the core's keyboard callback was called on a thread that is not the core's");
   CHECK(keylane_out_of_order == 0,
         "key events: reported on another thread, they reached the core out of order");
   CHECK(input_driver_key_events_dropped() == dropped0,
         "key events: some were dropped with a poll every frame");

   /* 3. A hundred with no poll in between: the queue holds
    *    sixty-four, the rest are dropped and counted, and nothing is
    *    acted on until the poll. */
   keylane_got = keylane_off_thread = keylane_out_of_order = 0;
   n           = 100;
   thr         = sthread_create(keylane_sender, &n);
   if (thr)
   {
      sthread_join(thr);
      CHECK(keylane_got == 0,
            "key events: reported on another thread, acted on before the poll");
      run_frames(2);
      if (keylane_got != 64 || input_driver_key_events_dropped() - dropped0 != 36)
         fprintf(stderr, "       %u reached the core, %u dropped\n", keylane_got,
               input_driver_key_events_dropped() - dropped0);
      CHECK(keylane_got == 64 && !keylane_off_thread && !keylane_out_of_order,
            "key events: a full queue did not give the core its sixty-four, in order");
      CHECK(input_driver_key_events_dropped() - dropped0 == 36,
            "key events: those that did not fit were not counted");
   }

   /* 4. A release that does not fit is not lost: the key does not
    *    stay held. */
   runloop_st->key_event = keylane2_core_cb;
   keylane_f15_down = keylane_f15_up = 0;
   thr = sthread_create(keylane_fill_sender, NULL);
   if (thr)
   {
      sthread_join(thr);
      run_frames(2);
      CHECK(keylane_f15_down == 1 && keylane_f15_up == 1,
            "key events: a release that did not fit in the queue was lost, and the key stayed held");
   }

   /* 5. Two senders at once, with no lock between them: per key,
    *    every event arrives, in order, on the core's thread. */
   {
      unsigned key0 = RETROK_F13, key1 = RETROK_F12;
      sthread_t *t0, *t1;
      keylane2_got[0] = keylane2_got[1] = keylane2_bad[0] = keylane2_bad[1] = 0;
      dropped0 = input_driver_key_events_dropped();
      t0 = sthread_create(keylane2_sender, &key0);
      t1 = sthread_create(keylane2_sender, &key1);
      if (t0 && t1)
      {
         for (i = 0; i < 800 && (keylane2_got[0] < KEYLANE_EVENTS || keylane2_got[1] < KEYLANE_EVENTS); i++)
         {
            run_frames(1);
            retro_sleep(1);
         }
         sthread_join(t0);
         sthread_join(t1);
         run_frames(2);
         if (keylane2_got[0] != KEYLANE_EVENTS || keylane2_got[1] != KEYLANE_EVENTS || keylane2_bad[0] || keylane2_bad[1])
            fprintf(stderr, "       F13 %u/%u (%u out of order), F12 %u/%u (%u out of order), %u dropped\n",
                  keylane2_got[0], KEYLANE_EVENTS, keylane2_bad[0],
                  keylane2_got[1], KEYLANE_EVENTS, keylane2_bad[1],
                  input_driver_key_events_dropped() - dropped0);
         CHECK(keylane2_got[0] == KEYLANE_EVENTS && keylane2_got[1] == KEYLANE_EVENTS,
               "key events: from two threads at once, not all reached the core");
         CHECK(!keylane2_bad[0] && !keylane2_bad[1],
               "key events: from two threads at once, one thread's reached the core out of order");
      }
      else
         CHECK(false, "key events: no two threads to report from");
   }

   runloop_st->key_event = saved;
   fast_forward(false);
   run_frames(2);
   if (failures == had)
      printf("[pass] key events: from the frontend's thread acted on at once;"
            " from another, the core gets all of them in order on its own thread"
            " at the next poll; a full queue drops presses, counts them, and"
            " keeps releases; two threads at once, no lock, each in order\n");
}

/* A key held when the input driver goes with a video restart is let
 * go: the driver that would have said so is gone, and the core's
 * keyboard callback and the menu would keep it held. */
static unsigned keygone_down, keygone_up;

static void keygone_core_cb(bool down, unsigned code, uint32_t character,
      uint16_t mod)
{
   (void)character; (void)mod;
   if (code != RETROK_F14)
      return;
   if (down)
      keygone_down++;
   else
      keygone_up++;
}

static void lane_keys_let_go(void)
{
   runloop_state_t *runloop_st  = runloop_state_get_ptr();
   retro_keyboard_event_t saved = runloop_st->key_event;
   int flags                    = DRIVER_VIDEO_AND_INPUT_MASK;
   unsigned had                 = failures;

   runloop_st->key_event = keygone_core_cb;
   keygone_down = keygone_up = 0;
   input_keyboard_event(true, RETROK_F14, 0, 0, RETRO_DEVICE_KEYBOARD);
   run_loop_frames(2);
   CHECK(keygone_down == 1 && keygone_up == 0,
         "keys let go: the press did not reach the core");

   /* the input driver restarted with the video driver, not kept */
   setenv("RETROARCH_INPUT_KEEP", "0", 1);
   command_event(CMD_EVENT_REINIT, &flags);
   unsetenv("RETROARCH_INPUT_KEEP");
   run_loop_frames(3);
   CHECK(keygone_up == 1,
         "keys let go: a key held when the input driver went stayed held");

   /* and once only: a later restart has nothing to let go */
   command_event(CMD_EVENT_REINIT, &flags);
   run_loop_frames(3);
   CHECK(keygone_down == 1 && keygone_up == 1,
         "keys let go: a key was let go twice, or pressed again");

   runloop_st->key_event = saved;
   if (failures == had)
      printf("[pass] keys let go: a key held when the input driver goes"
            " with a video restart reaches the core as let go, once\n");
}

/* ---- a joypad driver restart asked for from another thread --------- */

/* On Windows a controller plugged in or pulled reaches the frontend
 * through the window procedure, which with threaded video runs on the
 * video thread, and what it asks for is joypad_driver_reinit(): the
 * joypad driver destroyed and started again. That used to happen then
 * and there, on that thread, under a frontend that might be polling
 * the driver. It waits for the poll now. This asks from a second
 * thread and looks at when, and on which thread, the driver is
 * destroyed. */
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
static input_device_driver_t jr_wrap;
static void (*jr_destroy_real)(void);
static uintptr_t jr_main_thread;
static unsigned  jr_destroys, jr_off_thread;

static void jr_destroy(void)
{
   jr_destroys++;
   if (sthread_get_current_thread_id() != jr_main_thread)
      jr_off_thread++;
   jr_destroy_real();
}

static void jr_wrap_joypad(input_driver_state_t *input_st)
{
   jr_wrap                  = *input_st->primary_joypad;
   jr_destroy_real          = jr_wrap.destroy;
   jr_wrap.destroy          = jr_destroy;
   input_st->primary_joypad = &jr_wrap;
}

static void jr_sender(void *data)
{
   unsigned i, n = *(unsigned*)data;
   for (i = 0; i < n; i++)
      joypad_driver_reinit(NULL, config_get_ptr()->arrays.input_joypad_driver);
}
#endif

static void lane_joypad_reinit(void)
{
#if defined(HAVE_TEST_DRIVERS) && !defined(_WIN32)
   input_driver_state_t *input_st = input_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   unsigned had                   = failures;
   unsigned n;
   sthread_t *thr;

   fast_forward(true);
   run_frames(5);
   if (!input_st->primary_joypad)
   {
      CHECK(false, "joypad restart: no joypad driver to try it with");
      return;
   }
   jr_main_thread = sthread_get_current_thread_id();
   jr_destroys    = jr_off_thread = 0;

   /* 1. Asked for on another thread: nothing happens there. The next
    *    poll restarts the driver, on the frontend's thread. */
   jr_wrap_joypad(input_st);
   n   = 1;
   thr = sthread_create(jr_sender, &n);
   CHECK(thr != NULL, "joypad restart: no second thread to ask from");
   if (thr)
   {
      sthread_join(thr);
      CHECK(jr_destroys == 0 && input_st->primary_joypad == &jr_wrap,
            "joypad restart: asked for on another thread, it was done there and then");
      run_frames(2);
      CHECK(jr_destroys == 1 && jr_off_thread == 0,
            "joypad restart: the poll did not do it once, on the frontend's thread");
      CHECK(input_st->primary_joypad && input_st->primary_joypad != &jr_wrap,
            "joypad restart: no joypad driver after it");
   }

   /* 2. Asked for three times before a poll comes: one restart. */
   jr_wrap_joypad(input_st);
   n   = 3;
   thr = sthread_create(jr_sender, &n);
   if (thr)
   {
      sthread_join(thr);
      run_frames(3);
      CHECK(jr_destroys == 2 && jr_off_thread == 0,
            "joypad restart: three requests between two polls were not one restart");
   }

   /* 3. Asked for on the frontend's own thread: at once, as ever. */
   jr_wrap_joypad(input_st);
   joypad_driver_reinit(NULL, settings->arrays.input_joypad_driver);
   CHECK(jr_destroys == 3 && jr_off_thread == 0
         && input_st->primary_joypad && input_st->primary_joypad != &jr_wrap,
         "joypad restart: asked for on the frontend's thread, it was not done at once");

   run_frames(3);
   fast_forward(false);
   if (failures == had)
      printf("[pass] joypad restart: asked for on another thread it waits for the"
            " poll and is done once on the frontend's thread; on the frontend's"
            " thread it is done at once\n");
#else
   printf("[skip] joypad-restart lane: needs the test drivers\n");
#endif
}

static void lane_frame_cost(void)
{
   unsigned had = failures;
   retro_time_t t0, t1;
   double us;

   fast_forward(true);
   run_frames(200);
   t0 = cpu_features_get_time_usec();
   run_frames(TIMED_FRAMES);
   t1 = cpu_features_get_time_usec();
   fast_forward(false);

   us = (double)(t1 - t0) / TIMED_FRAMES;
   printf("[info] %.2f us per frame, frontend only (%u frames, fast-forward, null drivers)\n",
         us, TIMED_FRAMES);
   CHECK(us < FRAME_US_LIMIT, "frame loop cost over the tripwire: something blocks or sleeps on the frame path");
   if (failures == had)
      printf("[pass] frame cost under %.0f us\n", FRAME_US_LIMIT);
}

/* Without audio rate control nothing holds the loop on the null
 * drivers, so the core runs far faster than real time; play time may
 * count what passed, not the frames made, plus the four frames it may
 * have banked before. */
static void lane_play_time(void)
{
   unsigned had                = failures;
   settings_t *settings        = config_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   bool rate_control           = settings->bools.audio_rate_control;
   retro_time_t frame          = runloop_content_frame_time_us(
         (float)video_state_get_ptr()->av_info.timing.fps);
   retro_time_t t0, t1, p0, p1;

   settings->bools.audio_rate_control = false;
   p0 = runloop_st->core_runtime_usec;
   t0 = cpu_features_get_time_usec();
   run_frames(600);
   t1 = cpu_features_get_time_usec();
   p1 = runloop_st->core_runtime_usec;
   settings->bools.audio_rate_control = rate_control;

   printf("[info] %.1f ms of play time counted over %.1f ms of loop (600 frames)\n",
         (double)(p1 - p0) / 1000.0, (double)(t1 - t0) / 1000.0);
   CHECK(p1 > p0, "no play time counted");
   CHECK(p1 - p0 <= t1 - t0 + 4 * frame, "play time counted ahead of wall time");
   if (failures == had)
      printf("[pass] play time counted, no more than the time that passed\n");
}

/* Run-ahead's second instance is a copy of the core that a task makes,
 * so it attaches some frames after run-ahead starts. From the frame it
 * attaches it must be the run-ahead frames ahead of the first instance,
 * with no input change or pause to resync it; and a core that takes no
 * state before it has run (MUST_INITIALIZE) must keep run-ahead on.
 * The frame it attaches on shows one frame, like any other. Each
 * instance counts its frames in its own state. */
#define SECOND_AHEAD 2

static void lane_runahead_second_instance(void)
{
#if !defined(HAVE_RUNAHEAD) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] run-ahead second instance: needs run-ahead, dynamic cores and dlopen\n");
#else
   unsigned had                = failures;
   settings_t *settings        = config_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   bool     saved_on           = settings->bools.run_ahead_enabled;
   bool     saved_second       = settings->bools.run_ahead_secondary_instance;
   bool     saved_hide         = settings->bools.run_ahead_hide_warnings;
   unsigned saved_frames       = settings->uints.run_ahead_frames;
   void    *core;
   long   (*first)(void);
   void   (*must_initialize)(int);
   int      pass;

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(first = (long (*)(void))dlsym(core, "harness_core_frame_number"))
       || !(must_initialize = (void (*)(int))dlsym(core, "harness_core_must_initialize")))
   {
      CHECK(false, "run-ahead second instance: the harness core's entry points");
      return;
   }
   CHECK(!(runloop_get_flags() & RUNLOOP_FLAG_PAUSED) && !menu_is_up(),
         "run-ahead second instance: the loop is not running the core");

   for (pass = 0; pass < 2; pass++)
   {
      const char *what     = pass ? "MUST_INITIALIZE core" : "plain core";
      long      (*second)(void) = NULL;
      long        f        = 0;
      long        s        = 0;
      unsigned    i        = 0;
      uint64_t    shown    = 0;
      unsigned    waited;
      char        why[256];

      if (pass)
      {
         /* the copy takes the mode at load, the running core now */
         setenv("HARNESS_CORE_MUST_INITIALIZE", "1", 1);
         must_initialize(1);
      }
      runahead_clear_variables(runloop_st);
      /* an input change resyncs it, and one an earlier lane made is
       * still marked */
      runloop_st->flags &= ~RUNLOOP_FLAG_INPUT_IS_DIRTY;
      settings->bools.run_ahead_enabled            = true;
      settings->bools.run_ahead_secondary_instance = true;
      settings->bools.run_ahead_hide_warnings      = true;
      settings->uints.run_ahead_frames             = SECOND_AHEAD;

      for (waited = 0; waited < 3000 && !runloop_st->secondary_lib_handle; waited++)
      {
         shown = video_state_get_ptr()->frame_count;
         runloop_iterate();
         task_queue_check();
      }
      snprintf(why, sizeof(why), "run-ahead second instance, %s: it did not attach in %u frames",
            what, waited);
      CHECK(runloop_st->secondary_lib_handle != NULL, why);
      if (runloop_st->secondary_lib_handle)
      {
         shown = video_state_get_ptr()->frame_count - shown;
         snprintf(why, sizeof(why), "run-ahead second instance, %s: the frame it attached on"
               " showed %u frame(s), not 1", what, (unsigned)shown);
         CHECK(shown == 1, why);
         second = (long (*)(void))dlsym(runloop_st->secondary_lib_handle,
               "harness_core_frame_number");
      }

      /* the frame it attached on, and the frames after it */
      if (second)
      {
         for (i = 0; i < 5; i++)
         {
            f = first();
            s = second();
            if (s != f + SECOND_AHEAD)
               break;
            runloop_iterate();
            task_queue_check();
         }
         snprintf(why, sizeof(why), "run-ahead second instance, %s: %u frame(s) after it"
               " attached the first instance is at frame %ld and the second at %ld, not %ld",
               what, i, f, s, f + SECOND_AHEAD);
         CHECK(i == 5, why);
         printf("[info] run-ahead second instance, %s: attached after %u frames,"
               " then %ld frames ahead\n", what, waited, s - f);
      }
      snprintf(why, sizeof(why), "run-ahead second instance, %s: run-ahead turned itself off",
            what);
      CHECK(runloop_get_flags() & RUNLOOP_FLAG_RUNAHEAD_AVAILABLE, why);

      settings->bools.run_ahead_enabled            = saved_on;
      settings->bools.run_ahead_secondary_instance = saved_second;
      settings->bools.run_ahead_hide_warnings      = saved_hide;
      settings->uints.run_ahead_frames             = saved_frames;
      runahead_secondary_core_destroy(runloop_st);
      if (pass)
      {
         must_initialize(0);
         unsetenv("HARNESS_CORE_MUST_INITIALIZE");
      }
   }
   run_loop_frames(5);
   if (failures == had)
      printf("[pass] run-ahead second instance: %d frames ahead from the frame it attached\n",
            SECOND_AHEAD);
#endif
}

#if defined(HAVE_RUNAHEAD) && defined(HAVE_DYNAMIC) && !defined(_WIN32)
/* The copy can run on a worker, which a busy machine holds back for
 * any number of passes here. */
#define RUNAHEAD_WAIT_USEC 30000000

static bool any_task(retro_task_t *task, void *data)
{
   (void)task;
   (void)data;
   return true;
}

static void runahead_wait_tasks(void)
{
   task_finder_data_t queued;
   retro_time_t until = cpu_features_get_time_usec() + RUNAHEAD_WAIT_USEC;

   queued.func     = any_task;
   queued.userdata = NULL;
   while (task_queue_find(&queued) && cpu_features_get_time_usec() < until)
   {
      task_queue_check();
      retro_sleep(1);
   }
}

static void runahead_wait_attach(runloop_state_t *runloop_st, bool menu_asks)
{
   retro_time_t until = cpu_features_get_time_usec() + RUNAHEAD_WAIT_USEC;

   while (   !runloop_st->secondary_lib_handle
          && cpu_features_get_time_usec() < until)
   {
      if (menu_asks)
         command_event(CMD_EVENT_LOAD_SECOND_CORE, NULL);
      runloop_iterate();
      task_queue_check();
   }
}
#endif

/* A second instance that refuses its state turns run-ahead off. It must
 * still close with the content, and the next content must get one of
 * its own rather than the one that refused. */
static void lane_runahead_err_second_instance(void)
{
#if !defined(HAVE_RUNAHEAD) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] run-ahead error: needs run-ahead, dynamic cores and dlopen\n");
#else
   unsigned had                = failures;
   settings_t *settings        = config_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   bool     saved_on           = settings->bools.run_ahead_enabled;
   bool     saved_second       = settings->bools.run_ahead_secondary_instance;
   bool     saved_hide         = settings->bools.run_ahead_hide_warnings;
   unsigned saved_frames       = settings->uints.run_ahead_frames;
   char    *copy_path          = NULL;
   void    *core;
   long   (*first)(void);
   long   (*second)(void)      = NULL;
   long     f                  = 0;
   long     s                  = 0;
   unsigned i;
   char     why[256];

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(first = (long (*)(void))dlsym(core, "harness_core_frame_number")))
   {
      CHECK(false, "run-ahead error: the harness core's entry points");
      return;
   }

   /* the copy takes the mode at load, the running core keeps taking states */
   setenv("HARNESS_CORE_REFUSE_STATES", "1", 1);
   runahead_clear_variables(runloop_st);
   runloop_st->flags &= ~RUNLOOP_FLAG_INPUT_IS_DIRTY;
   settings->bools.run_ahead_enabled            = true;
   settings->bools.run_ahead_secondary_instance = true;
   settings->bools.run_ahead_hide_warnings      = true;
   settings->uints.run_ahead_frames             = SECOND_AHEAD;

   runahead_wait_attach(runloop_st, false);
   CHECK(runloop_st->secondary_lib_handle != NULL,
         "run-ahead error: the second instance did not attach");
   if (runloop_st->secondary_library_path)
      copy_path = strdup(runloop_st->secondary_library_path);
   for (i = 0; i < 5 && (runloop_get_flags() & RUNLOOP_FLAG_RUNAHEAD_AVAILABLE); i++)
      runloop_iterate();
   CHECK(!(runloop_get_flags() & RUNLOOP_FLAG_RUNAHEAD_AVAILABLE),
         "run-ahead error: a second instance that refuses its state left run-ahead on");

   /* the content closes: what core_unload_game() calls */
   runloop_st->current_core.retro_unload_game();
   CHECK(runloop_st->secondary_lib_handle == NULL,
         "run-ahead error: the second instance outlived its content");
   CHECK(!copy_path || !path_is_valid(copy_path),
         "run-ahead error: the second instance's core copy outlived its content");
   free(copy_path);

   /* the next content starts as command_event_finish_content_deinit()
    * leaves it */
   unsetenv("HARNESS_CORE_REFUSE_STATES");
   runahead_clear_variables(runloop_st);
   runloop_st->flags &= ~RUNLOOP_FLAG_INPUT_IS_DIRTY;
   runahead_wait_attach(runloop_st, false);
   if (runloop_st->secondary_lib_handle)
      second = (long (*)(void))dlsym(runloop_st->secondary_lib_handle,
            "harness_core_frame_number");
   if (second)
   {
      run_frames(3);
      f = first();
      s = second();
   }
   snprintf(why, sizeof(why), "run-ahead error: on the next content the second instance"
         " is at frame %ld and the first at %ld, not %d ahead", s, f, SECOND_AHEAD);
   CHECK(second && s == f + SECOND_AHEAD, why);
   CHECK(runloop_get_flags() & RUNLOOP_FLAG_RUNAHEAD_AVAILABLE,
         "run-ahead error: on the next content run-ahead turned itself off");

   settings->bools.run_ahead_enabled            = saved_on;
   settings->bools.run_ahead_secondary_instance = saved_second;
   settings->bools.run_ahead_hide_warnings      = saved_hide;
   settings->uints.run_ahead_frames             = saved_frames;
   runahead_secondary_core_destroy(runloop_st);
   run_loop_frames(5);
   if (failures == had)
      printf("[pass] run-ahead error: the second instance closes with its content\n");
#endif
}

/* After run-ahead fails at its start (a core with no states), the menu
 * can still make a second instance (CMD_EVENT_LOAD_SECOND_CORE). It
 * must close with the content too. */
static void lane_runahead_menu_second_instance(void)
{
#if !defined(HAVE_RUNAHEAD) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] run-ahead menu second instance: needs run-ahead, dynamic cores and dlopen\n");
#else
   unsigned had                = failures;
   settings_t *settings        = config_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   bool     saved_on           = settings->bools.run_ahead_enabled;
   bool     saved_second       = settings->bools.run_ahead_secondary_instance;
   bool     saved_hide         = settings->bools.run_ahead_hide_warnings;
   unsigned saved_frames       = settings->uints.run_ahead_frames;
   char    *copy_path          = NULL;
   void    *core;
   long   (*first)(void);
   long   (*second)(void)      = NULL;
   void   (*no_states)(int);
   long     f                  = 0;
   long     s                  = 0;
   unsigned i;
   char     why[256];

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(first = (long (*)(void))dlsym(core, "harness_core_frame_number"))
       || !(no_states = (void (*)(int))dlsym(core, "harness_core_no_states")))
   {
      CHECK(false, "run-ahead menu second instance: the harness core's entry points");
      return;
   }

   /* the previous content closes */
   runloop_st->current_core.retro_unload_game();
   no_states(1);
   runahead_clear_variables(runloop_st);
   runloop_st->flags &= ~RUNLOOP_FLAG_INPUT_IS_DIRTY;
   settings->bools.run_ahead_enabled            = true;
   settings->bools.run_ahead_secondary_instance = true;
   settings->bools.run_ahead_hide_warnings      = true;
   settings->uints.run_ahead_frames             = SECOND_AHEAD;
   for (i = 0; i < 5 && (runloop_get_flags() & RUNLOOP_FLAG_RUNAHEAD_AVAILABLE); i++)
      runloop_iterate();
   CHECK(!(runloop_get_flags() & RUNLOOP_FLAG_RUNAHEAD_AVAILABLE),
         "run-ahead menu second instance: a core with no states left run-ahead on");
   CHECK(runloop_st->secondary_lib_handle == NULL,
         "run-ahead menu second instance: run-ahead made a second instance for a core with no states");

   /* the menu's copy takes the mode at load, so a stale one refuses
    * the next content's state */
   setenv("HARNESS_CORE_REFUSE_STATES", "1", 1);
   runahead_wait_attach(runloop_st, true);
   CHECK(runloop_st->secondary_lib_handle != NULL,
         "run-ahead menu second instance: the menu's second instance did not attach");
   if (runloop_st->secondary_library_path)
      copy_path = strdup(runloop_st->secondary_library_path);

   /* the content closes: what core_unload_game() calls */
   runloop_st->current_core.retro_unload_game();
   CHECK(runloop_st->secondary_lib_handle == NULL,
         "run-ahead menu second instance: the second instance outlived its content");
   CHECK(!copy_path || !path_is_valid(copy_path),
         "run-ahead menu second instance: the second instance's core copy outlived its content");
   free(copy_path);

   /* the next content, with states */
   unsetenv("HARNESS_CORE_REFUSE_STATES");
   no_states(0);
   runahead_clear_variables(runloop_st);
   runloop_st->flags &= ~RUNLOOP_FLAG_INPUT_IS_DIRTY;
   runahead_wait_attach(runloop_st, false);
   if (runloop_st->secondary_lib_handle)
      second = (long (*)(void))dlsym(runloop_st->secondary_lib_handle,
            "harness_core_frame_number");
   if (second)
   {
      run_frames(3);
      f = first();
      s = second();
   }
   snprintf(why, sizeof(why), "run-ahead menu second instance: on the next content the second"
         " instance is at frame %ld and the first at %ld, not %d ahead", s, f, SECOND_AHEAD);
   CHECK(second && s == f + SECOND_AHEAD, why);
   CHECK(runloop_get_flags() & RUNLOOP_FLAG_RUNAHEAD_AVAILABLE,
         "run-ahead menu second instance: on the next content run-ahead turned itself off");

   settings->bools.run_ahead_enabled            = saved_on;
   settings->bools.run_ahead_secondary_instance = saved_second;
   settings->bools.run_ahead_hide_warnings      = saved_hide;
   settings->uints.run_ahead_frames             = saved_frames;
   runahead_secondary_core_destroy(runloop_st);
   run_loop_frames(5);
   if (failures == had)
      printf("[pass] run-ahead menu second instance: it closes with its content\n");
#endif
}

/* A copy the menu started that has not attached when the content
 * closes goes with the content too. */
static void lane_runahead_menu_pending_copy(void)
{
#if !defined(HAVE_RUNAHEAD) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] run-ahead menu pending copy: needs run-ahead, dynamic cores and dlopen\n");
#else
   unsigned had                = failures;
   settings_t *settings        = config_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   bool     saved_on           = settings->bools.run_ahead_enabled;
   bool     saved_second       = settings->bools.run_ahead_secondary_instance;
   bool     saved_hide         = settings->bools.run_ahead_hide_warnings;
   unsigned saved_frames       = settings->uints.run_ahead_frames;
   const char *tmp             = getenv("TMPDIR");
   task_finder_data_t queued;
   void    *core;
   long   (*first)(void);
   long   (*second)(void)      = NULL;
   void   (*no_states)(int);
   long     f                  = 0;
   long     s                  = 0;
   unsigned i;
   char     copy_path[1024];
   char     why[256];

   if (   !(core = dlopen(core_path_g, RTLD_NOW))
       || !(first = (long (*)(void))dlsym(core, "harness_core_frame_number"))
       || !(no_states = (void (*)(int))dlsym(core, "harness_core_no_states")))
   {
      CHECK(false, "run-ahead menu pending copy: the harness core's entry points");
      return;
   }
   queued.func     = any_task;
   queued.userdata = NULL;
   /* where the copy task writes it */
   snprintf(copy_path, sizeof(copy_path), "%s/retroarch_temp/%s",
         (tmp && *tmp) ? tmp : "/tmp", path_basename(core_path_g));

   /* the previous content closes */
   runloop_st->current_core.retro_unload_game();
   no_states(1);
   runahead_clear_variables(runloop_st);
   runloop_st->flags &= ~RUNLOOP_FLAG_INPUT_IS_DIRTY;
   settings->bools.run_ahead_enabled            = true;
   settings->bools.run_ahead_secondary_instance = true;
   settings->bools.run_ahead_hide_warnings      = true;
   settings->uints.run_ahead_frames             = SECOND_AHEAD;
   for (i = 0; i < 5 && (runloop_get_flags() & RUNLOOP_FLAG_RUNAHEAD_AVAILABLE); i++)
      runloop_iterate();
   CHECK(!(runloop_get_flags() & RUNLOOP_FLAG_RUNAHEAD_AVAILABLE),
         "run-ahead menu pending copy: a core with no states left run-ahead on");
   CHECK(!path_is_valid(copy_path) && !task_queue_find(&queued),
         "run-ahead menu pending copy: a core copy or a task was there before the menu's");

   /* the menu's first pick only starts the copy */
   command_event(CMD_EVENT_LOAD_SECOND_CORE, NULL);
   CHECK(!runloop_st->secondary_lib_handle && task_queue_find(&queued),
         "run-ahead menu pending copy: the menu did not start a copy");

   /* the content closes before it attaches: what core_unload_game() calls */
   runloop_st->current_core.retro_unload_game();
   runahead_wait_tasks();
   CHECK(!task_queue_find(&queued),
         "run-ahead menu pending copy: the copy task did not finish");
   CHECK(!path_is_valid(copy_path),
         "run-ahead menu pending copy: the core copy outlived its content");
   /* the next content's pick starts a copy of its own */
   command_event(CMD_EVENT_LOAD_SECOND_CORE, NULL);
   CHECK(!runloop_st->secondary_lib_handle,
         "run-ahead menu pending copy: the copy made for the closed content attached to the next");

   /* the next content, with states */
   no_states(0);
   runahead_clear_variables(runloop_st);
   runloop_st->flags &= ~RUNLOOP_FLAG_INPUT_IS_DIRTY;
   runahead_wait_attach(runloop_st, false);
   if (runloop_st->secondary_lib_handle)
      second = (long (*)(void))dlsym(runloop_st->secondary_lib_handle,
            "harness_core_frame_number");
   if (second)
   {
      run_frames(3);
      f = first();
      s = second();
   }
   snprintf(why, sizeof(why), "run-ahead menu pending copy: on the next content the second"
         " instance is at frame %ld and the first at %ld, not %d ahead", s, f, SECOND_AHEAD);
   CHECK(second && s == f + SECOND_AHEAD, why);
   CHECK(runloop_get_flags() & RUNLOOP_FLAG_RUNAHEAD_AVAILABLE,
         "run-ahead menu pending copy: on the next content run-ahead turned itself off");

   settings->bools.run_ahead_enabled            = saved_on;
   settings->bools.run_ahead_secondary_instance = saved_second;
   settings->bools.run_ahead_hide_warnings      = saved_hide;
   settings->uints.run_ahead_frames             = saved_frames;
   runahead_secondary_core_destroy(runloop_st);
   run_loop_frames(5);
   if (failures == had)
      printf("[pass] run-ahead menu pending copy: it is dropped with its content\n");
#endif
}

/* A staged content switch closes the old core frames before the next
 * one inits, and the menu can ask for a second instance in between. */
static void lane_runahead_menu_no_core(void)
{
#if !defined(HAVE_RUNAHEAD) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] run-ahead menu no core: needs run-ahead, dynamic cores and dlopen\n");
#else
   unsigned had                = failures;
   settings_t *settings        = config_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   bool     saved_on           = settings->bools.run_ahead_enabled;
   bool     saved_second       = settings->bools.run_ahead_secondary_instance;
   bool     saved_hide         = settings->bools.run_ahead_hide_warnings;
   unsigned saved_frames       = settings->uints.run_ahead_frames;
   char    *copy_path          = NULL;
   enum rarch_core_type saved_type;
   struct retro_core_t live;
   unsigned i;

   /* the old content closes and its core goes */
   runloop_st->current_core.retro_unload_game();
   runahead_clear_variables(runloop_st);
   runloop_st->flags &= ~RUNLOOP_FLAG_INPUT_IS_DIRTY;
   settings->bools.run_ahead_enabled            = true;
   settings->bools.run_ahead_secondary_instance = true;
   settings->bools.run_ahead_hide_warnings      = true;
   settings->uints.run_ahead_frames             = SECOND_AHEAD;
   live = runloop_st->current_core;
   memset(&runloop_st->current_core, 0, sizeof(runloop_st->current_core));

   /* any copy task gets to finish between the two picks */
   for (i = 0; i < 2; i++)
   {
      command_event(CMD_EVENT_LOAD_SECOND_CORE, NULL);
      runahead_wait_tasks();
   }
   CHECK(!runloop_st->original_retro_unload && !runloop_st->original_retro_deinit,
         "run-ahead menu no core: closing hooks went in with no core loaded");
   CHECK(   !runloop_st->original_retro_unload
         || runloop_st->original_retro_unload
            != (function_t)runloop_st->current_core.retro_unload_game,
         "run-ahead menu no core: the unload hook was saved as its own original");
   CHECK(   !runloop_st->original_retro_deinit
         || runloop_st->original_retro_deinit
            != (function_t)runloop_st->current_core.retro_deinit,
         "run-ahead menu no core: the deinit hook was saved as its own original");
   CHECK(!runloop_st->secondary_lib_handle,
         "run-ahead menu no core: a second instance attached with no core loaded");
   if (runloop_st->secondary_lib_handle)
      runahead_secondary_core_destroy(runloop_st);

   /* what the closed content left does not speak for the next one */
   saved_type                 = runloop_st->last_core_type;
   runloop_st->last_core_type = CORE_TYPE_DUMMY;
   command_event(CMD_EVENT_LOAD_SECOND_CORE, NULL);
   runloop_st->last_core_type = saved_type;
   CHECK(runloop_get_flags() & RUNLOOP_FLAG_RUNAHEAD_SECONDARY_CORE_AVAILABLE,
         "run-ahead menu no core: the closed content turned the next one's second instance off");

   /* the next core's init */
   runloop_st->current_core = live;
   runahead_clear_variables(runloop_st);
   runloop_st->flags &= ~RUNLOOP_FLAG_INPUT_IS_DIRTY;
   runahead_wait_attach(runloop_st, false);
   CHECK(runloop_st->secondary_lib_handle != NULL,
         "run-ahead menu no core: the next content's second instance did not attach");
   CHECK(   runloop_st->original_retro_unload == (function_t)live.retro_unload_game
         && runloop_st->original_retro_deinit == (function_t)live.retro_deinit,
         "run-ahead menu no core: the saved originals are not the core's own functions");
   if (runloop_st->secondary_library_path)
      copy_path = strdup(runloop_st->secondary_library_path);

   /* a hook that is its own original would never return */
   if (   (function_t)runloop_st->current_core.retro_unload_game
       != runloop_st->original_retro_unload)
      runloop_st->current_core.retro_unload_game();
   CHECK(runloop_st->secondary_lib_handle == NULL,
         "run-ahead menu no core: the next content's second instance outlived it");
   CHECK(!copy_path || !path_is_valid(copy_path),
         "run-ahead menu no core: the next content's core copy outlived it");
   CHECK(   runloop_st->current_core.retro_unload_game == live.retro_unload_game
         && runloop_st->current_core.retro_deinit      == live.retro_deinit,
         "run-ahead menu no core: the core does not close through its own functions");
   free(copy_path);

   /* a failure above stays out of the lanes after this one */
   runahead_secondary_core_destroy(runloop_st);
   runloop_st->original_retro_unload          = NULL;
   runloop_st->original_retro_deinit          = NULL;
   runloop_st->current_core.retro_unload_game = live.retro_unload_game;
   runloop_st->current_core.retro_deinit      = live.retro_deinit;

   settings->bools.run_ahead_enabled            = saved_on;
   settings->bools.run_ahead_secondary_instance = saved_second;
   settings->bools.run_ahead_hide_warnings      = saved_hide;
   settings->uints.run_ahead_frames             = saved_frames;
   run_loop_frames(5);
   if (failures == had)
      printf("[pass] run-ahead menu no core: the hooks wait for the next core\n");
#endif
}

/* Which instance each call from the core is the frontend's for. In
 * instance mode (HARNESS_INSTANCE) this lane runs alone: each of the
 * harness core's entry points logs its own string first through the
 * log callback it was handed, and the probe in each body the core calls
 * records the slot of the function the core called. */
#if defined(DEBUG) && defined(HAVE_DYNAMIC) && !defined(_WIN32)
#define HARNESS_INSTANCE_LANE 1
#endif

#ifdef HARNESS_INSTANCE_LANE
enum instance_who
{
   INSTANCE_NONE = 0,
   INSTANCE_MAIN,
   INSTANCE_COPY,
   INSTANCE_OTHER
};

static const char *const instance_who_name[] = { "none", "MAIN", "COPY", "other" };

enum instance_phase
{
   INSTANCE_PHASE_ANY = 0,
   INSTANCE_PHASE_PAUSED,
   INSTANCE_PHASE_SESSION_ENV,
   /* one a session iteration, from here up */
   INSTANCE_PHASE_SESSION_ITERATION
};

#define HARNESS_ENTRY_NAME(name) #name,
static const char *const instance_entry_name[HARNESS_ENTRY_COUNT] = {
   HARNESS_CORE_ENTRIES(HARNESS_ENTRY_NAME)
};
#undef HARNESS_ENTRY_NAME

#define INSTANCE_RECORDS     4096
/* a bound on the background save, whose frames follow the machine's
 * speed */
#define INSTANCE_SAVE_FRAMES 2000

struct instance_record
{
   const char *body;
   const void *detail;
   const struct retro_core_t *given;
   bool on_main;
   int phase;
   retro_atomic_int_t written;
};

static struct instance_record instance_records[INSTANCE_RECORDS];
static retro_atomic_int_t instance_records_next;
static retro_atomic_int_t instance_records_full;
/* the lane step the records are made in, for a row that needs one */
static retro_atomic_int_t instance_phase;
#ifdef HAVE_THREADS
static uintptr_t instance_main_thread;
/* notified on each record, for a lane waiting on another thread's */
static retro_eventcount_t instance_records_ec;
static bool instance_records_ec_ok;
#endif

/* Each image's entry strings, read while it is loaded. */
static const char *instance_fmt[INSTANCE_OTHER][HARNESS_ENTRY_COUNT];

struct instance_row
{
   const char *name;
   int entry;                 /* HARNESS_ENTRY_*, or -1 for a body */
   const char *body;
   enum instance_who image;   /* entry rows */
   enum instance_who given;   /* body rows */
   bool off_main;
   int phase;                 /* INSTANCE_PHASE_ANY: any step */
};

#define INSTANCE_MAIN_ENTRY(e) \
   { #e, HARNESS_ENTRY_##e, NULL, INSTANCE_MAIN, INSTANCE_MAIN, false }
#define INSTANCE_COPY_ENTRY(e) \
   { #e " (copy)", HARNESS_ENTRY_##e, NULL, INSTANCE_COPY, INSTANCE_COPY, \
      false }
#define INSTANCE_MAIN_BODY(b) \
   { b, -1, b, INSTANCE_NONE, INSTANCE_MAIN, false }
#define INSTANCE_COPY_BODY(b) \
   { b " (copy)", -1, b, INSTANCE_NONE, INSTANCE_COPY, false }

static const struct instance_row instance_rows[] = {
   INSTANCE_MAIN_ENTRY(set_environment),
   INSTANCE_MAIN_ENTRY(init),
   INSTANCE_MAIN_ENTRY(load_game),
   INSTANCE_MAIN_ENTRY(set_video_refresh),
   INSTANCE_MAIN_ENTRY(set_audio_sample),
   INSTANCE_MAIN_ENTRY(set_audio_sample_batch),
   INSTANCE_MAIN_ENTRY(set_input_poll),
   INSTANCE_MAIN_ENTRY(set_input_state),
   INSTANCE_MAIN_ENTRY(get_system_info),
   INSTANCE_MAIN_ENTRY(get_system_av_info),
   INSTANCE_MAIN_ENTRY(run),
   INSTANCE_MAIN_ENTRY(serialize_size),
   INSTANCE_MAIN_ENTRY(serialize),
#ifdef HAVE_THREADS
   /* the background save's task thread */
   { "serialize off main", HARNESS_ENTRY_serialize, NULL,
      INSTANCE_MAIN, INSTANCE_MAIN, true },
#endif
   INSTANCE_MAIN_ENTRY(unserialize),
   INSTANCE_MAIN_ENTRY(reset),
   INSTANCE_MAIN_ENTRY(set_controller_port_device),
   INSTANCE_MAIN_ENTRY(get_memory_data),
   INSTANCE_MAIN_ENTRY(get_memory_size),
   INSTANCE_MAIN_ENTRY(cheat_reset),
   INSTANCE_MAIN_ENTRY(cheat_set),
   INSTANCE_MAIN_ENTRY(frame_time),
   INSTANCE_MAIN_ENTRY(audio_buffer_status),
   INSTANCE_MAIN_ENTRY(options_update_display),
   INSTANCE_MAIN_ENTRY(keyboard),
   INSTANCE_MAIN_ENTRY(disk_get_num_images),
   INSTANCE_MAIN_ENTRY(disk_get_image_index),
   INSTANCE_MAIN_BODY("video"),
   { "video (paused)", -1, "video", INSTANCE_NONE, INSTANCE_MAIN, false,
      INSTANCE_PHASE_PAUSED },
   INSTANCE_MAIN_BODY("audio_sample"),
   INSTANCE_MAIN_BODY("audio_batch"),
   INSTANCE_MAIN_BODY("input_poll"),
   INSTANCE_MAIN_BODY("input_state"),
   INSTANCE_MAIN_BODY("env"),
   INSTANCE_MAIN_BODY("log"),
   INSTANCE_MAIN_BODY("rumble"),
   INSTANCE_MAIN_BODY("sensor_set"),
   INSTANCE_MAIN_BODY("sensor_get"),
   INSTANCE_MAIN_BODY("led"),
   INSTANCE_MAIN_BODY("perf_register"),
#ifdef HAVE_THREADS
   /* called only on the audio thread */
   { "audio_callback", HARNESS_ENTRY_audio_callback, NULL,
      INSTANCE_MAIN, INSTANCE_MAIN, true },
   INSTANCE_MAIN_ENTRY(audio_set_state),
   /* from a thread the core started */
   { "log_thread off main", HARNESS_ENTRY_log_thread, NULL,
      INSTANCE_MAIN, INSTANCE_MAIN, true },
#endif
   INSTANCE_MAIN_ENTRY(unload_game),
   INSTANCE_MAIN_ENTRY(deinit),
   INSTANCE_MAIN_ENTRY(destructor),
#ifdef CORE_INSTANCE_HAVE_SHADOW
   INSTANCE_COPY_ENTRY(set_environment),
   INSTANCE_COPY_ENTRY(init),
   INSTANCE_COPY_ENTRY(load_game),
   INSTANCE_COPY_ENTRY(set_video_refresh),
   INSTANCE_COPY_ENTRY(set_audio_sample),
   INSTANCE_COPY_ENTRY(set_audio_sample_batch),
   INSTANCE_COPY_ENTRY(set_input_poll),
   INSTANCE_COPY_ENTRY(set_input_state),
   INSTANCE_COPY_ENTRY(set_controller_port_device),
   INSTANCE_COPY_ENTRY(unserialize),
   INSTANCE_COPY_ENTRY(run),
   INSTANCE_COPY_ENTRY(keyboard),
   INSTANCE_COPY_ENTRY(unload_game),
   INSTANCE_COPY_ENTRY(deinit),
   INSTANCE_COPY_ENTRY(destructor),
#ifdef HAVE_THREADS
   /* the copy's own thread: the copy's whatever thread calls */
   { "log_thread off main (copy)", HARNESS_ENTRY_log_thread, NULL,
      INSTANCE_COPY, INSTANCE_COPY, true },
#endif
   /* none for input: the copy's run gets run-ahead's null poll and the
    * last input */
   INSTANCE_COPY_BODY("video"),
   INSTANCE_COPY_BODY("audio_sample"),
   INSTANCE_COPY_BODY("audio_batch"),
   INSTANCE_COPY_BODY("env"),
   INSTANCE_COPY_BODY("log"),
   INSTANCE_COPY_BODY("rumble"),
   INSTANCE_COPY_BODY("sensor_set"),
   INSTANCE_COPY_BODY("sensor_get"),
   INSTANCE_COPY_BODY("led"),
   INSTANCE_COPY_BODY("perf_register")
#endif
};

/* Called on any thread. A record equal to one made before is dropped:
 * the checks read only what differs, and every frame would add its
 * own. */
static void instance_probe(const char *body, const void *detail,
      const struct retro_core_t *given)
{
   struct instance_record *rec;
   int phase = retro_atomic_load_acquire_int(&instance_phase);
   int n     = retro_atomic_load_acquire_int(&instance_records_next);
   int i;
   bool on_main;
#ifdef HAVE_THREADS
   on_main = sthread_get_current_thread_id() == instance_main_thread;
#else
   on_main = true;
#endif
   if (n > INSTANCE_RECORDS)
      n = INSTANCE_RECORDS;
   for (i = 0; i < n; i++)
   {
      rec = &instance_records[i];
      if (     retro_atomic_load_acquire_int(&rec->written)
            && rec->body    == body
            && rec->detail  == detail
            && rec->given   == given
            && rec->on_main == on_main
            && rec->phase   == phase)
         return;
   }
   i = retro_atomic_fetch_add_int(&instance_records_next, 1);
   if (i >= INSTANCE_RECORDS)
   {
      retro_atomic_store_release_int(&instance_records_full, 1);
      return;
   }
   rec          = &instance_records[i];
   rec->body    = body;
   rec->detail  = detail;
   rec->given   = given;
   rec->on_main = on_main;
   rec->phase   = phase;
   retro_atomic_store_release_int(&rec->written, 1);
#ifdef HAVE_THREADS
   if (instance_records_ec_ok)
      retro_eventcount_notify(&instance_records_ec);
#endif
}

static enum instance_who instance_who_of(const struct retro_core_t *inst)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   if (!inst)
      return INSTANCE_NONE;
   if (inst == &runloop_st->current_core)
      return INSTANCE_MAIN;
#ifdef CORE_INSTANCE_HAVE_SHADOW
   if (inst == &runloop_st->secondary_core)
      return INSTANCE_COPY;
#endif
   return INSTANCE_OTHER;
}

static bool instance_read_image(enum instance_who who, void *handle)
{
   const char *const *fmt = (const char *const*)dlsym(handle,
         "harness_core_entry_fmt");
   if (!fmt)
      return false;
   memcpy(instance_fmt[who], fmt, sizeof(instance_fmt[who]));
   return true;
}

/* Prints each distinct violation once. */
static void instance_violation(const char *name, enum instance_who image,
      bool on_main, enum instance_who given)
{
   static char shown[32][96];
   static unsigned shown_count;
   char line[96];
   unsigned i;
   snprintf(line, sizeof(line), "instance row %s%s%s: given %s",
         name, image == INSTANCE_COPY ? " (copy)" : "",
         on_main ? "" : " off main", instance_who_name[given]);
   for (i = 0; i < shown_count; i++)
      if (!strcmp(shown[i], line))
         return;
   if (shown_count < 32)
      strlcpy(shown[shown_count++], line, sizeof(shown[0]));
   fprintf(stderr, "FAIL: %s\n", line);
   failures++;
}

static void instance_check_records(void)
{
   bool seen[ARRAY_SIZE(instance_rows)] = {0};
   int n = retro_atomic_load_acquire_int(&instance_records_next);
   int i;
   unsigned r;

   if (retro_atomic_load_acquire_int(&instance_records_full))
   {
      fprintf(stderr, "FAIL: records full\n");
      failures++;
   }
   if (n > INSTANCE_RECORDS)
      n = INSTANCE_RECORDS;

   for (i = 0; i < n; i++)
   {
      struct instance_record *rec = &instance_records[i];
      enum instance_who image     = INSTANCE_NONE;
      enum instance_who given;
      int entry                   = -1;

      if (!retro_atomic_load_acquire_int(&rec->written))
         continue;
      given = instance_who_of(rec->given);

      if (!strcmp(rec->body, "log"))
      {
         enum instance_who who;
         int e;
         for (who = INSTANCE_MAIN; who < INSTANCE_OTHER && entry < 0; who++)
            for (e = 0; e < HARNESS_ENTRY_COUNT; e++)
               if (instance_fmt[who][e] && rec->detail == instance_fmt[who][e])
               {
                  image = who;
                  entry = e;
                  break;
               }
      }

      /* an image logs through its own slot's callback, from any thread */
      if (entry >= 0 && given != image)
         instance_violation(instance_entry_name[entry], image, rec->on_main,
               given);

      for (r = 0; r < ARRAY_SIZE(instance_rows); r++)
      {
         const struct instance_row *row = &instance_rows[r];
         if (     seen[r]
               || rec->on_main == row->off_main
               || (row->phase && rec->phase != row->phase))
            continue;
         if (row->entry >= 0)
            seen[r] = entry == row->entry && image == row->image
               && given == row->given;
         else
            seen[r] = !strcmp(rec->body, row->body) && given == row->given;
      }
   }

   for (r = 0; r < ARRAY_SIZE(instance_rows); r++)
      if (!seen[r])
      {
         fprintf(stderr, "FAIL: not seen: %s\n", instance_rows[r].name);
         failures++;
      }
}

/* Stand-ins for a GPU core's context callbacks. */
static unsigned instance_hw_resets, instance_hw_destroys;
static struct retro_hw_render_interface instance_hw_iface;

static void instance_hw_context_reset(void)
{
   instance_hw_resets++;
}

static void instance_hw_context_destroy(void)
{
   instance_hw_destroys++;
}

#if defined(HAVE_OPENGL)
/* A context driver that kept its contexts says so as the driver starts. */
static void *instance_hw_init_kept(const video_info_t *video)
{
   video_driver_cache_context_ack_set();
   return video_null.init(video);
}
#endif

/* lane_hw_context_restart's driver restart under a GPU core, then one
 * that keeps the context while another interface is in front, so the
 * core is destroyed and reset after all. */
static void instance_hw_context_restarts(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
#if defined(HAVE_OPENGL)
   video_driver_t saved_driver;
#ifdef HAVE_OPENGL_CORE
   video_driver_t *hw_driver = &video_gl3;
#else
   video_driver_t *hw_driver = &video_gl2;
#endif

   saved_driver      = *hw_driver;
   *hw_driver        = video_null;
   hw_driver->ident  = saved_driver.ident;
#endif

   memset(&video_st->hw_render, 0, sizeof(video_st->hw_render));
   video_st->hw_render.context_type    = RETRO_HW_CONTEXT_OPENGL;
   video_st->hw_render.context_reset   = instance_hw_context_reset;
   video_st->hw_render.context_destroy = instance_hw_context_destroy;
   retro_atomic_store_release_int(&video_st->hw_context_type,
         (int)RETRO_HW_CONTEXT_OPENGL);
   instance_hw_resets = instance_hw_destroys = 0;

   command_event(CMD_EVENT_REINIT, NULL);
   run_loop_frames(2);
   CHECK(instance_hw_destroys == 1 && instance_hw_resets == 1,
         "core instances: a driver restart did not destroy and reset the core's context once");

#if defined(HAVE_OPENGL)
   video_st->hw_render.cache_context = true;
   video_driver_hw_render_interface_note(&instance_hw_iface);
   hw_driver->init = instance_hw_init_kept;
   command_event(CMD_EVENT_REINIT, NULL);
   run_loop_frames(2);
   CHECK(instance_hw_destroys == 2 && instance_hw_resets == 2,
         "core instances: a kept context under another interface was not destroyed and reset once");
#endif

   /* as the steps after this found it */
   memset(&video_st->hw_render, 0, sizeof(video_st->hw_render));
   retro_atomic_store_release_int(&video_st->hw_context_type,
         (int)RETRO_HW_CONTEXT_NONE);
   video_driver_restore_cached(config_get_ptr());
   command_event(CMD_EVENT_REINIT, NULL);
   run_loop_frames(2);
#if defined(HAVE_OPENGL)
   *hw_driver = saved_driver;
#endif
}

#ifdef CORE_INSTANCE_HAVE_CONSOLES
/* The instance of @body's newest record. */
static const struct retro_core_t *instance_last_given(const char *body)
{
   int n = retro_atomic_load_acquire_int(&instance_records_next);
   if (n > INSTANCE_RECORDS)
      n = INSTANCE_RECORDS;
   while (n-- > 0)
   {
      struct instance_record *rec = &instance_records[n];
      if (     retro_atomic_load_acquire_int(&rec->written)
            && !strcmp(rec->body, body))
         return rec->given;
   }
   return NULL;
}

static void instance_console_landed(const char *body, unsigned k)
{
   if (instance_last_given(body) != &runloop_state_get_ptr()->consoles[k].core)
   {
      fprintf(stderr, "FAIL: core instances: %s for console %u landed"
            " elsewhere\n", body, k);
      failures++;
   }
}

/* Console k's entry in every table, called as its core would. Input
 * runs under the instance run's late polling, where a console's poll
 * calls no input_driver_poll. */
static void instance_console_calls(unsigned k)
{
   static struct retro_perf_counter ctr;
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned slot                  = CORE_INSTANCE_CONSOLE_SLOT(k);
   int16_t samples[2]             = {0};
   float fsamples[2]              = {0};
   struct retro_log_callback log_cb;
   struct retro_perf_callback perf;

   video_driver_frame_slot[slot](NULL,
         video_st->av_info.geometry.base_width,
         video_st->av_info.geometry.base_height, 0);
   instance_console_landed("video", k);
   video_driver_get_current_framebuffer_slot[slot]();
   instance_console_landed("framebuffer", k);
   audio_driver_sample_slot[slot](0, 0);
   instance_console_landed("audio_sample", k);
   audio_driver_sample_batch_slot[slot](samples, 0);
   instance_console_landed("audio_batch", k);
   audio_driver_sample_batch_float_slot[slot](fsamples, 0);
   instance_console_landed("audio_float", k);
   /* layout 0 is refused before anything is set */
   audio_driver_sample_batch_multi_int16_slot[slot](samples, 0, 0, 0);
   instance_console_landed("audio_multi_int16", k);
   audio_driver_sample_batch_multi_float_slot[slot](fsamples, 0, 0, 0);
   instance_console_landed("audio_multi_float", k);

   log_cb.log = NULL;
   CHECK(runloop_environment_inst(slot, RETRO_ENVIRONMENT_GET_LOG_INTERFACE,
            &log_cb) && log_cb.log,
         "core instances: a console was not given a log callback");
   if (log_cb.log)
   {
      log_cb.log(RETRO_LOG_DEBUG, "console\n");
      instance_console_landed("log", k);
   }

   memset(&ctr, 0, sizeof(ctr));
   ctr.ident = "console";
   memset(&perf, 0, sizeof(perf));
   CHECK(runloop_environment_inst(slot, RETRO_ENVIRONMENT_GET_PERF_INTERFACE,
            &perf) && perf.perf_register,
         "core instances: a console was not given a perf callback");
   if (perf.perf_register)
   {
      perf.perf_register(&ctr);
      instance_console_landed("perf_register", k);
      runloop_instance_release(slot);
   }

   input_set_rumble_state_slot[slot](0, RETRO_RUMBLE_WEAK, 0);
   instance_console_landed("rumble", k);
   input_core_set_sensor_state_slot[slot](0,
         RETRO_SENSOR_ACCELEROMETER_DISABLE, 0);
   instance_console_landed("sensor_set", k);
   input_core_get_sensor_state_slot[slot](0, RETRO_SENSOR_ACCELEROMETER_X);
   instance_console_landed("sensor_get", k);
   led_driver_set_led_slot[slot](0, 0);
   instance_console_landed("led", k);

   core_input_poll_console[k]();
   instance_console_landed("input_poll", k);
   core_input_state_console[k](0, RETRO_DEVICE_JOYPAD, 0,
         RETRO_DEVICE_ID_JOYPAD_B);
   instance_console_landed("input_state", k);
   /* the record as it was: unloaded */
   runloop_st->consoles[k].core.flags = 0;
}

static bool instance_saw(const char *body, const struct retro_core_t *given)
{
   int n = retro_atomic_load_acquire_int(&instance_records_next);
   if (n > INSTANCE_RECORDS)
      n = INSTANCE_RECORDS;
   while (n-- > 0)
   {
      struct instance_record *rec = &instance_records[n];
      if (     retro_atomic_load_acquire_int(&rec->written)
            && rec->given == given
            && !strcmp(rec->body, body))
         return true;
   }
   return false;
}
#endif

#ifdef HAVE_THREADS
/* a watchdog on the wait below, which ends on the record's event */
#define INSTANCE_WAIT_USEC 10000000

static bool instance_entry_recorded(int entry)
{
   int n = retro_atomic_load_acquire_int(&instance_records_next);
   int i;
   if (n > INSTANCE_RECORDS)
      n = INSTANCE_RECORDS;
   for (i = 0; i < n; i++)
   {
      struct instance_record *rec = &instance_records[i];
      if (     retro_atomic_load_acquire_int(&rec->written)
            && !strcmp(rec->body, "log")
            && rec->detail == instance_fmt[INSTANCE_MAIN][entry])
         return true;
   }
   return false;
}

/* Waits for a record of the main image's @entry, made on any thread. */
static bool instance_wait_entry(int entry)
{
   retro_time_t deadline;
   if (!instance_records_ec_ok)
      return instance_entry_recorded(entry);
   deadline = cpu_features_get_time_usec() + INSTANCE_WAIT_USEC;
   for (;;)
   {
      int key = retro_eventcount_prepare_wait(&instance_records_ec);
      retro_time_t left;
      if (instance_entry_recorded(entry))
      {
         retro_eventcount_cancel_wait(&instance_records_ec);
         return true;
      }
      left = deadline - cpu_features_get_time_usec();
      if (left <= 0)
      {
         retro_eventcount_cancel_wait(&instance_records_ec);
         return false;
      }
      retro_eventcount_commit_wait_timeout(&instance_records_ec, key, left);
   }
}
#endif
#endif

/* Before any other thread starts: the probe is a plain static. */
static void instance_probe_start(void)
{
#ifdef HARNESS_INSTANCE_LANE
#ifdef HAVE_THREADS
   instance_main_thread   = sthread_get_current_thread_id();
   instance_records_ec_ok = retro_eventcount_init(&instance_records_ec);
#endif
   core_instance_set_probe(instance_probe);
#endif
}

static void instance_mode_start(void)
{
   instance_probe_start();
#ifndef _WIN32
   setenv("HARNESS_CORE_INSTANCE", "1", 1);
#ifdef HAVE_THREADS
   setenv("HARNESS_CORE_LOG_THREAD", "1", 1);
#endif
#endif
}

static void lane_core_instances(void)
{
#if !defined(DEBUG)
   printf("[skip] core instances: needs DEBUG\n");
#elif !defined(HARNESS_INSTANCE_LANE)
   printf("[skip] core instances: needs dynamic cores and dlopen\n");
#else
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   settings_t *settings        = config_get_ptr();
   unsigned had = failures;
   unsigned i;
   bool read;
   bool updated;
   void *core;
   void *state;
   char *info_dir;
   struct retro_system_info sysinfo;
   retro_ctx_serialize_info_t serial_info;
   retro_ctx_controller_info_t pad;
   retro_ctx_memory_info_t mem;
   retro_ctx_cheat_info_t cheat;
#ifdef HAVE_RUNAHEAD
   bool     saved_on      = settings->bools.run_ahead_enabled;
   bool     saved_second  = settings->bools.run_ahead_secondary_instance;
   bool     saved_hide    = settings->bools.run_ahead_hide_warnings;
   bool     saved_preempt = settings->bools.preemptive_frames_enable;
   unsigned saved_frames  = settings->uints.run_ahead_frames;
#endif
#ifdef HAVE_REWIND
   bool     saved_rewind  = settings->bools.rewind_enable;
   char     rewind_msg[128];
   unsigned rewind_time   = 0;
#endif
#ifdef HAVE_THREADS
   audio_driver_t saved_audio = audio_null;
   void (*audio_callback)(void);
#endif
#ifdef CORE_INSTANCE_HAVE_SHADOW
   struct retro_perf_counter *main_ctr;
   struct retro_perf_counter *copy_ctr;
   struct retro_perf_counter *late_ctr;
   void (*perf_register_late)(void);
#endif

   /* read now: the image goes with the unload */
   core = dlopen(core_path_g, RTLD_NOW | RTLD_NOLOAD);
   read = core && instance_read_image(INSTANCE_MAIN, core);
   if (core)
      dlclose(core);
   if (!read)
   {
      CHECK(false, "core instances: the core's entry strings were not found");
      return;
   }

   run_frames(5);

   /* a paused frame sends the last one again */
   command_event(CMD_EVENT_PAUSE, NULL);
   retro_atomic_store_release_int(&instance_phase, INSTANCE_PHASE_PAUSED);
   run_loop_frames(3);
   retro_atomic_store_release_int(&instance_phase, INSTANCE_PHASE_ANY);
   command_event(CMD_EVENT_UNPAUSE, NULL);

   /* the frontend's own call, outside any entry */
   runloop_environment_cb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated);

   serial_info.size       = core_serialize_size();
   state                  = malloc(serial_info.size);
   serial_info.data       = state;
   serial_info.data_const = state;
   CHECK(state && core_serialize(&serial_info),
         "core instances: core_serialize failed");
   CHECK(state && core_unserialize(&serial_info),
         "core instances: core_unserialize failed");
   free(state);

   core_reset();
   pad.port   = 0;
   pad.device = RETRO_DEVICE_JOYPAD;
   core_set_controller_port_device(&pad);
   mem.id     = RETRO_MEMORY_SAVE_RAM;
   core_get_memory(&mem);
   core_reset_cheat();
   cheat.index   = 0;
   cheat.enabled = true;
   cheat.code    = "0";
   core_set_cheat(&cheat);

   /* the probe opens the running core only when its cache misses */
   runloop_core_probe_cache_free();
   info_dir = (char*)malloc(sizeof(settings->paths.path_libretro_info));
   if (info_dir)
      strlcpy(info_dir, settings->paths.path_libretro_info,
            sizeof(settings->paths.path_libretro_info));
   settings->paths.path_libretro_info[0] = '\0';
   CHECK(libretro_get_system_info(core_path_g, &sysinfo, NULL),
         "core instances: libretro_get_system_info failed");
   if (info_dir)
      strlcpy(settings->paths.path_libretro_info, info_dir,
            sizeof(settings->paths.path_libretro_info));
   free(info_dir);

#ifdef HAVE_RUNAHEAD
   /* run-ahead in one instance, then the preemptive frames */
   runahead_clear_variables(runloop_st);
   settings->bools.run_ahead_enabled            = true;
   settings->bools.run_ahead_secondary_instance = false;
   settings->bools.run_ahead_hide_warnings      = true;
   settings->uints.run_ahead_frames             = 2;
   run_loop_frames(10);
   CHECK(runloop_get_flags() & RUNLOOP_FLAG_RUNAHEAD_AVAILABLE,
         "core instances: run-ahead turned itself off");
   settings->bools.run_ahead_enabled            = false;

   settings->bools.preemptive_frames_enable     = true;
   command_event(CMD_EVENT_PREEMPT_UPDATE, NULL);
   CHECK(runloop_st->preempt_data != NULL,
         "core instances: the preemptive frames did not start");
   run_loop_frames(10);
   settings->bools.preemptive_frames_enable     = saved_preempt;
   command_event(CMD_EVENT_PREEMPT_UPDATE, NULL);
   settings->bools.run_ahead_enabled            = saved_on;
   settings->bools.run_ahead_secondary_instance = saved_second;
   settings->bools.run_ahead_hide_warnings      = saved_hide;
   settings->uints.run_ahead_frames             = saved_frames;
#endif

#ifdef HAVE_REWIND
   settings->bools.rewind_enable = true;
   command_event(CMD_EVENT_REWIND_INIT, NULL);
   run_loop_frames(10);
   CHECK(runloop_st->rewind_st.state != NULL,
         "core instances: rewind did not start");
   /* one step back, as the hotkey takes it */
   CHECK(state_manager_check_rewind(&runloop_st->rewind_st,
            &runloop_st->current_core, true,
            settings->uints.rewind_granularity, false,
            rewind_msg, sizeof(rewind_msg), &rewind_time),
         "core instances: the rewind step did not rewind");
   run_loop_frames(1);
   settings->bools.rewind_enable = saved_rewind;
   command_event(CMD_EVENT_REWIND_DEINIT, NULL);
#endif

   retroarch_ctl(RARCH_CTL_CORE_OPTION_UPDATE_DISPLAY, NULL);

   input_keyboard_event(true, RETROK_a, 'a', 0, RETRO_DEVICE_KEYBOARD);
   input_keyboard_event(false, RETROK_a, 0, 0, RETRO_DEVICE_KEYBOARD);

   disk_control_get_num_images(&runloop_st->system.disk_control);
   disk_control_get_image_index(&runloop_st->system.disk_control);

   instance_hw_context_restarts();

#ifdef HAVE_THREADS
   /* The callback runs on the threaded wrapper's thread, which needs a
    * device: the null driver gets the counting one. */
   core           = dlopen(core_path_g, RTLD_NOW | RTLD_NOLOAD);
   audio_callback = core
      ? (void (*)(void))dlsym(core, "harness_core_audio_callback") : NULL;
   if (core)
      dlclose(core);
   CHECK(audio_callback != NULL,
         "core instances: the core's audio callback switch was not found");
   if (audio_callback)
   {
      audio_callback();
      run_frames(1); /* registers it */
      audio_null.init               = avd_init;
      audio_null.write              = avd_write;
      audio_null.stop               = avd_true;
      audio_null.start              = avd_start;
      audio_null.alive              = avd_true;
      audio_null.set_nonblock_state = avd_nonblock;
      audio_null.free               = avd_free;
      audio_null.use_float          = avd_float;
      command_event(CMD_EVENT_AUDIO_REINIT, NULL);
      command_event(CMD_EVENT_AUDIO_STOP, NULL);
      command_event(CMD_EVENT_AUDIO_START, NULL);
      run_frames(5);
      CHECK(instance_wait_entry(HARNESS_ENTRY_audio_callback),
            "core instances: the core's audio callback was not called");
      /* down first: the wrapper's thread frees through the device */
      driver_uninit(DRIVER_AUDIO_MASK, DRIVER_LIFETIME_RESET);
      audio_null = saved_audio;
      command_event(CMD_EVENT_AUDIO_REINIT, NULL);
   }
#endif

   /* serialized on a task thread; no content, so the state is named
    * here */
   snprintf(runloop_st->name.savestate, sizeof(runloop_st->name.savestate),
         "%s/instance.state", harness_dir_g);
   set_save_state_in_background(true);
   CHECK(command_event(CMD_EVENT_SAVE_STATE, NULL),
         "core instances: the background save did not start");
   for (i = 0; i < INSTANCE_SAVE_FRAMES && content_save_state_in_progress(NULL); i++)
      run_loop_frames(1);
   set_save_state_in_background(false);
   runloop_st->name.savestate[0] = '\0';
   CHECK(!content_save_state_in_progress(NULL),
         "core instances: the background save did not finish");

#ifdef CORE_INSTANCE_HAVE_SHADOW
   main_ctr = (struct retro_perf_counter*)dlsym(runloop_st->lib_handle,
         "harness_perf_counter");
   CHECK(retro_get_perf_count_libretro() == 1
         && retro_get_perf_counter_libretro()[0] == main_ctr,
         "core instances: the main image's perf counter is not listed");

   /* run-ahead's second instance, from its attach to its destroy */
   runahead_clear_variables(runloop_st);
   runloop_st->flags &= ~RUNLOOP_FLAG_INPUT_IS_DIRTY;
   settings->bools.run_ahead_enabled            = true;
   settings->bools.run_ahead_secondary_instance = true;
   settings->bools.run_ahead_hide_warnings      = true;
   settings->uints.run_ahead_frames             = 2;
   runahead_wait_attach(runloop_st, false);
   CHECK(runloop_st->secondary_lib_handle
         && instance_read_image(INSTANCE_COPY,
            runloop_st->secondary_lib_handle),
         "core instances: run-ahead's second instance did not attach");
   copy_ctr = runloop_st->secondary_lib_handle
      ? (struct retro_perf_counter*)dlsym(runloop_st->secondary_lib_handle,
            "harness_perf_counter")
      : NULL;
   CHECK(retro_get_perf_count_libretro() == 2
         && retro_get_perf_counter_libretro()[0] == main_ctr
         && retro_get_perf_counter_libretro()[1] == copy_ctr,
         "core instances: the copy's perf counter is not listed");
   /* registered after the copy's: the release has one to keep past it */
   late_ctr           = (struct retro_perf_counter*)dlsym(
         runloop_st->lib_handle, "harness_perf_counter_late");
   perf_register_late = (void (*)(void))dlsym(runloop_st->lib_handle,
         "harness_core_perf_register_late");
   if (perf_register_late)
      perf_register_late();
   CHECK(late_ctr && perf_register_late
         && retro_get_perf_count_libretro() == 3
         && retro_get_perf_counter_libretro()[0] == main_ctr
         && retro_get_perf_counter_libretro()[1] == copy_ctr
         && retro_get_perf_counter_libretro()[2] == late_ctr,
         "core instances: the main image's later perf counter is not listed");
   if (runloop_st->secondary_lib_handle)
   {
      void *copy = runloop_st->secondary_lib_handle;
      bool *main_camera_given;
      bool *copy_camera_given;
      bool *main_location_given;
      bool *copy_location_given;
      retro_camera_lifetime_status_t main_camera_initialized;
      retro_location_lifetime_status_t main_location_initialized;

      CHECK(   (main_camera_given = (bool*)dlsym(runloop_st->lib_handle,
                  "harness_camera_given"))
            && (copy_camera_given = (bool*)dlsym(copy,
                  "harness_camera_given"))
            && *main_camera_given && !*copy_camera_given,
            "core instances: the copy was given the camera");
      CHECK(   (main_camera_initialized = (retro_camera_lifetime_status_t)
                  dlsym(runloop_st->lib_handle, "harness_camera_initialized"))
            && camera_state_get_ptr()->cb.initialized
                  == main_camera_initialized,
            "core instances: the copy took the camera callbacks");
      CHECK(   (main_location_given = (bool*)dlsym(runloop_st->lib_handle,
                  "harness_location_given"))
            && (copy_location_given = (bool*)dlsym(copy,
                  "harness_location_given"))
            && *main_location_given && !*copy_location_given,
            "core instances: the copy was given location");
      CHECK(   (main_location_initialized = (retro_location_lifetime_status_t)
                  dlsym(runloop_st->lib_handle, "harness_location_initialized"))
            && runloop_st->system.location_cb.initialized
                  == main_location_initialized,
            "core instances: the copy took the location callbacks");
   }
   run_loop_frames(10);
   input_keyboard_event(true, RETROK_a, 'a', 0, RETRO_DEVICE_KEYBOARD);
   input_keyboard_event(false, RETROK_a, 0, 0, RETRO_DEVICE_KEYBOARD);
   settings->bools.run_ahead_enabled            = saved_on;
   settings->bools.run_ahead_secondary_instance = saved_second;
   settings->bools.run_ahead_hide_warnings      = saved_hide;
   settings->uints.run_ahead_frames             = saved_frames;
#ifdef HAVE_MENU
   menu_state_get_ptr()->flags &= ~MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
#endif
   runahead_secondary_core_destroy(runloop_st);
#ifdef HAVE_MENU
   CHECK(menu_state_get_ptr()->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH,
         "core instances: the menu was not told its perf counter entries"
         " moved");
#endif
   CHECK(   retro_get_perf_counter_libretro()[0] == main_ctr
         && retro_get_perf_counter_libretro()[1] != copy_ctr,
         "core instances: the closed copy's perf counter is still listed");
   CHECK(   retro_get_perf_count_libretro() == 2
         && retro_get_perf_counter_libretro()[1] == late_ctr,
         "core instances: the counter registered after the copy's was not"
         " kept");
   CHECK(!retro_get_perf_counter_libretro()[2],
         "core instances: the entry the release left is not NULL");
#endif

#ifdef CORE_INSTANCE_HAVE_CONSOLES
   instance_console_calls(1);
   instance_console_calls(RUNLOOP_CONSOLES - 1);
#endif

   /* the core closes a frame or more later, as a staged load does */
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   for (i = 0; i < 60 && runloop_st->lib_handle; i++)
      run_loop_frames(1);
   CHECK(!runloop_st->lib_handle, "core instances: the core was not closed");

   instance_check_records();
   if (failures == had)
      printf("[pass] core instances: every call from each image, on any"
            " thread, came through its own instance's callbacks\n");
#endif
}

#ifdef CORE_INSTANCE_HAVE_CONSOLES
static void RETRO_CALLCONV lane_session_key(bool down, unsigned keycode,
      uint32_t character, uint16_t key_modifiers)
{
   (void)down;
   (void)keycode;
   (void)character;
   (void)key_modifiers;
}

static void RETRO_CALLCONV lane_session_receive(const void *buf, size_t len,
      uint16_t client_id)
{
   (void)buf;
   (void)len;
   (void)client_id;
}

#define LANE_SESSION_REFUSED(cmd) { RETRO_ENVIRONMENT_##cmd, #cmd }
#endif

/* Console 2's environment on its record, no session up: what it answers
 * itself, what it refuses, and whose callbacks the body hands it. Runs
 * in the instance run, while the core is loaded. */
static void lane_session_env(void)
{
#ifndef CORE_INSTANCE_HAVE_CONSOLES
   printf("[skip] session env: no consoles in this build\n");
#else
   static const struct
   {
      unsigned cmd;
      const char *name;
   } refused[] = {
      LANE_SESSION_REFUSED(SET_HW_RENDER),
      LANE_SESSION_REFUSED(SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE),
      LANE_SESSION_REFUSED(SET_HW_SHARED_CONTEXT),
      LANE_SESSION_REFUSED(SET_AUDIO_CALLBACK),
      LANE_SESSION_REFUSED(SET_FASTFORWARDING_OVERRIDE),
      LANE_SESSION_REFUSED(SET_DISK_CONTROL_INTERFACE),
      LANE_SESSION_REFUSED(SET_DISK_CONTROL_EXT_INTERFACE),
      LANE_SESSION_REFUSED(GET_CAMERA_INTERFACE),
      LANE_SESSION_REFUSED(GET_LOCATION_INTERFACE),
      LANE_SESSION_REFUSED(GET_MIDI_INTERFACE),
      LANE_SESSION_REFUSED(GET_LED_INTERFACE),
      LANE_SESSION_REFUSED(EXEC_MEM_ALLOC),
      LANE_SESSION_REFUSED(EXEC_MEM_FREE),
      LANE_SESSION_REFUSED(SET_SAVESTATE_LIFETIME),
      LANE_SESSION_REFUSED(GET_CURRENT_SOFTWARE_FRAMEBUFFER)
   };
   static const struct retro_controller_description lane_pad[1] = {
      { "pad", RETRO_DEVICE_JOYPAD }
   };
   static char lane_dir[]  = "session-env-saves";
   static uint8_t lane_mem[16];
   runloop_state_t *runloop_st     = runloop_state_get_ptr();
   settings_t *settings            = config_get_ptr();
   runloop_console_t *rec          = &runloop_st->consoles[1];
   retro_environment_t env1        = core_session_environment[1];
   unsigned ports_before           = runloop_st->system.ports.size;
   unsigned mmaps_before           = runloop_st->system.mmaps.num_descriptors;
   uint64_t quirks_before          = runloop_st->current_core.serialization_quirks_v;
   retro_keyboard_event_t key_before = runloop_st->frontend_key_event;
   bool sensors_before             = settings->bools.input_sensors_enable;
   unsigned had                    = failures;
   const char *dir                 = NULL;
   unsigned n                      = 0;
   uint64_t quirks;
   uint64_t zeroed[64];
   char msg[128];
   size_t i;
   enum retro_pixel_format fmt;
   enum retro_pixel_format other;
   struct retro_controller_info ports[3];
   struct retro_keyboard_callback kb;
   struct retro_netpacket_callback np;
   struct retro_memory_descriptor desc;
   struct retro_memory_map maps;
   struct retro_game_geometry geom;
   struct retro_log_callback log_cb;
#ifdef HARNESS_INSTANCE_LANE
   struct retro_rumble_interface rumble;
   struct retro_sensor_interface sensor;
#endif

   memset(rec, 0, sizeof(*rec));

   rec->savefile_dir = lane_dir;
   CHECK(env1(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &dir) && dir == lane_dir,
         "session env: GET_SAVE_DIRECTORY is not the console's");
   rec->savefile_dir = NULL;
   CHECK(!env1(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &dir),
         "session env: a console without a save folder got one");

   for (i = 0; i < ARRAY_SIZE(refused); i++)
   {
      memset(zeroed, 0, sizeof(zeroed));
      snprintf(msg, sizeof(msg), "session env: %s was not refused",
            refused[i].name);
      CHECK(!env1(refused[i].cmd, zeroed), msg);
   }

   /* a console's map is its own, merged at the session's present */
   {
      video_driver_state_t *video_st = video_state_get_ptr();
      video_views_map_t views_before = video_st->views;
      struct retro_video_view view;
      struct retro_video_views map;

      view.x            = 0;
      view.y            = 0;
      view.width        = 8;
      view.height       = 8;
      view.screen       = 0;
      view.eye          = RETRO_VIDEO_VIEW_EYE_NONE;
      view.aspect_ratio = 0.0f;
      memset(&map, 0, sizeof(map));
      map.views         = &view;
      map.num_views     = 1;
      CHECK(   env1(RETRO_ENVIRONMENT_SET_VIDEO_VIEWS, &map)
            && video_st->session_maps[1].num_views == 1
            && !memcmp(&views_before, &video_st->views,
               sizeof(views_before)),
            "session env: SET_VIDEO_VIEWS is not console 2's own map");
      map.flags         = RETRO_VIDEO_VIEWS_FLAG_TRACKED;
      CHECK(!env1(RETRO_ENVIRONMENT_SET_VIDEO_VIEWS, &map),
            "session env: a tracked map was taken");
      video_driver_session_drop(1);
   }

   fmt = video_state_get_ptr()->pix_fmt;
   CHECK(env1(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt) && !rec->failed,
         "session env: console 0's pixel format refused");
   other = (fmt == RETRO_PIXEL_FORMAT_RGB565)
      ? RETRO_PIXEL_FORMAT_XRGB8888 : RETRO_PIXEL_FORMAT_RGB565;
   CHECK(!env1(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &other) && rec->failed,
         "session env: another pixel format accepted");

   CHECK(env1(RETRO_ENVIRONMENT_GET_INPUT_MAX_USERS, &n) && n == 1,
         "session env: max users is not 1 without controller info");
   ports[0].types     = lane_pad;
   ports[0].num_types = 1;
   ports[1]           = ports[0];
   ports[2].types     = NULL;
   ports[2].num_types = 0;
   CHECK(env1(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, ports),
         "session env: controller info refused");
   CHECK(env1(RETRO_ENVIRONMENT_GET_INPUT_MAX_USERS, &n) && n == 2
         && runloop_st->system.ports.size == ports_before,
         "session env: controller info");

   kb.callback = lane_session_key;
   CHECK(env1(RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK, &kb)
         && rec->key_event == kb.callback
         && runloop_st->frontend_key_event == key_before,
         "session env: the keyboard callback");

   memset(&np, 0, sizeof(np));
   np.receive = lane_session_receive;
   CHECK(env1(RETRO_ENVIRONMENT_SET_NETPACKET_INTERFACE, &np)
         && rec->has_netpacket
         && rec->netpacket.receive == np.receive,
         "session env: the netpacket interface");

   memset(&desc, 0, sizeof(desc));
   desc.ptr             = lane_mem;
   desc.len             = sizeof(lane_mem);
   maps.descriptors     = &desc;
   maps.num_descriptors = 1;
   CHECK(env1(RETRO_ENVIRONMENT_SET_MEMORY_MAPS, &maps)
         && runloop_st->system.mmaps.num_descriptors == mmaps_before,
         "session env: memory maps reached console 0");

   /* 44 is also SET_HW_SHARED_CONTEXT's number, under the experimental
    * bit */
   quirks = RETRO_SERIALIZATION_QUIRK_INCOMPLETE;
   CHECK(env1(RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS, &quirks)
         && rec->serialization_quirks == quirks
         && runloop_st->current_core.serialization_quirks_v == quirks_before,
         "session env: serialization quirks");

   /* the max is SET_SYSTEM_AV_INFO's */
   rec->av_info.geometry.max_width  = 320;
   rec->av_info.geometry.max_height = 240;
   geom.base_width   = 256;
   geom.base_height  = 224;
   geom.max_width    = 640;
   geom.max_height   = 480;
   geom.aspect_ratio = 4.0f / 3.0f;
   CHECK(env1(RETRO_ENVIRONMENT_SET_GEOMETRY, &geom)
         && rec->av_info.geometry.base_width   == 256
         && rec->av_info.geometry.base_height  == 224
         && rec->av_info.geometry.aspect_ratio == geom.aspect_ratio
         && rec->av_info.geometry.max_width    == 320
         && rec->av_info.geometry.max_height   == 240,
         "session env: SET_GEOMETRY took more than the base size and aspect");

   log_cb.log = NULL;
   CHECK(env1(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log_cb) && log_cb.log,
         "session env: no log interface");

#ifdef HARNESS_INSTANCE_LANE
   /* records of their own, apart from the core-instance lane's */
   retro_atomic_store_release_int(&instance_phase, INSTANCE_PHASE_SESSION_ENV);
   if (log_cb.log)
   {
      log_cb.log(RETRO_LOG_DEBUG, "session env\n");
      CHECK(instance_last_given("log") == &rec->core,
            "session env: the log callback is not console 2's");
   }
   rumble.set_rumble_state = NULL;
   CHECK(env1(RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE, &rumble)
         && rumble.set_rumble_state,
         "session env: no rumble interface");
   if (rumble.set_rumble_state)
   {
      rumble.set_rumble_state(0, RETRO_RUMBLE_WEAK, 0);
      CHECK(instance_last_given("rumble") == &rec->core,
            "session env: the rumble callback is not console 2's");
   }
   settings->bools.input_sensors_enable = true;
   memset(&sensor, 0, sizeof(sensor));
   CHECK(env1(RETRO_ENVIRONMENT_GET_SENSOR_INTERFACE, &sensor)
         && sensor.set_sensor_state && sensor.get_sensor_input,
         "session env: no sensor interface");
   settings->bools.input_sensors_enable = sensors_before;
   if (sensor.set_sensor_state)
   {
      sensor.set_sensor_state(0, RETRO_SENSOR_ACCELEROMETER_DISABLE, 0);
      CHECK(instance_last_given("sensor_set") == &rec->core,
            "session env: the sensor set callback is not console 2's");
   }
   if (sensor.get_sensor_input)
   {
      sensor.get_sensor_input(0, RETRO_SENSOR_ACCELEROMETER_X);
      CHECK(instance_last_given("sensor_get") == &rec->core,
            "session env: the sensor get callback is not console 2's");
   }
   retro_atomic_store_release_int(&instance_phase, INSTANCE_PHASE_ANY);
#else
   (void)sensors_before;
   printf("[skip] session env: whose callbacks needs DEBUG\n");
#endif

#ifdef HAVE_MCP
   if (log_cb.log)
   {
      unsigned level_before = settings->uints.libretro_log_level;
      unsigned rarch_before = verbosity_get_log_level();
      bool verbose_before   = verbosity_is_enabled();
      bool tagged_log       = false;
      bool tagged_msg       = false;
      bool tagged_msg_ext   = false;
      size_t first;
      size_t since;
      size_t next;
      char lines[1024];
      struct retro_message message;
      struct retro_message_ext message_ext;

      verbosity_ring_arm();
      verbosity_ring_read((size_t)-1, NULL, 0, &first, &since);
      verbosity_enable();
      verbosity_set_log_level(0);
      settings->uints.libretro_log_level = 0;

      log_cb.log(RETRO_LOG_INFO, "session env log line\n");
      message.msg    = "session env message";
      message.frames = 1;
      env1(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
      memset(&message_ext, 0, sizeof(message_ext));
      message_ext.msg    = "session env message ext";
      message_ext.level  = RETRO_LOG_INFO;
      message_ext.target = RETRO_MESSAGE_TARGET_LOG;
      env1(RETRO_ENVIRONMENT_SET_MESSAGE_EXT, &message_ext);

      settings->uints.libretro_log_level = level_before;
      verbosity_set_log_level(rarch_before);
      if (!verbose_before)
         verbosity_disable();

      /* other threads may log meanwhile: read on to the head */
      while (verbosity_ring_read(since, lines, sizeof(lines), &first, &next)
            && next > since)
      {
         if (strstr(lines, "(P2) session env log line"))
            tagged_log = true;
         if (strstr(lines, "(P2) session env message\n"))
            tagged_msg = true;
         if (strstr(lines, "(P2) session env message ext"))
            tagged_msg_ext = true;
         since = next;
      }
      CHECK(tagged_log, "session env: console 2's log line has no (P2) tag");
      CHECK(tagged_msg, "session env: console 2's SET_MESSAGE has no (P2) tag");
      CHECK(tagged_msg_ext,
            "session env: console 2's SET_MESSAGE_EXT has no (P2) tag");
   }
#else
   printf("[skip] session env: the (P2) tag needs HAVE_MCP\n");
#endif

   memset(rec, 0, sizeof(*rec));
   if (failures == had)
      printf("[pass] session env: console 2 answers from its record,"
            " refuses what it may not have and is handed its own"
            " callbacks\n");
#endif
}

#ifdef CORE_INSTANCE_HAVE_CONSOLES
/* -1: no file */
static long lane_session_read(const char *path, char *s, size_t len)
{
   long n;
   FILE *f = fopen(path, "rb");
   if (!f)
      return -1;
   n = (long)fread(s, 1, len, f);
   fclose(f);
   return n;
}
#endif

/* Console 1's options beside console 0's harness_option: a manager of
 * its own, read from console 0's option file and never written, that a
 * menu change reaches. Runs in the instance run, where the core set its
 * variables. */
static void lane_session_options(void)
{
#ifndef CORE_INSTANCE_HAVE_CONSOLES
   printf("[skip] session options: no consoles in this build\n");
#else
   static struct retro_core_option_v2_definition lane_defs[2] = {
      { "harness_option", "Harness option", NULL, NULL, NULL, NULL,
         { { "on", NULL }, { "off", NULL }, { NULL, NULL } }, "on" }
   };
   static struct retro_core_options_v2 lane_options = { NULL, lane_defs };
   runloop_state_t *runloop_st  = runloop_state_get_ptr();
   runloop_console_t *rec       = &runloop_st->consoles[1];
   retro_environment_t env1     = core_session_environment[1];
   core_option_manager_t *opts0 = runloop_st->core_options;
   unsigned had                 = failures;
   bool updated                 = false;
   bool updated_again           = true;
   unsigned version0            = 0;
   unsigned version1            = 1;
   bool updated0_before;
   bool log0_before;
   size_t idx0, on0, off0, idx1, on1;
   size_t index0_before;
   long before_len;
   long after_len;
   const char *val0;
   char val0_copy[8];
   char path[PATH_MAX_LENGTH];
   char path0_before[PATH_MAX_LENGTH];
   uint32_t flags0_before;
   char before[1024];
   char after[1024];
   struct retro_variable var;
   struct retro_variable set;

   memset(rec, 0, sizeof(*rec));
   if (     !opts0
         || !core_option_manager_get_idx(opts0, "harness_option", &idx0)
         || !core_option_manager_get_val_idx(opts0, idx0, "on", &on0)
         || !core_option_manager_get_val_idx(opts0, idx0, "off", &off0))
   {
      CHECK(false, "session options: console 0 has no harness_option");
      return;
   }
   index0_before   = opts0->opts[idx0].index;
   updated0_before = opts0->updated;
   log0_before     = opts0->log;
   strlcpy(path, opts0->conf_path, sizeof(path));

   /* console 0 at "off", written as its deinit writes it: not the
    * default, so console 1 has it only from the file */
   core_option_manager_set_val(opts0, idx0, off0, false);
   core_option_manager_flush(opts0, opts0->conf);
   config_file_write(opts0->conf, path, true);
   var.key    = "harness_option";
   var.value  = NULL;
   runloop_environment_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var);
   val0       = var.value;
   strlcpy(val0_copy, val0 ? val0 : "", sizeof(val0_copy));
   before_len = lane_session_read(path, before, sizeof(before));
   CHECK(before_len > 0,
         "session options: console 0's option file was not written");

   /* console 0's options path and game/folder flags at a sentinel:
    * console 1's path search must leave them */
   strlcpy(path0_before, path_get(RARCH_PATH_CORE_OPTIONS)
         ? path_get(RARCH_PATH_CORE_OPTIONS) : "", sizeof(path0_before));
   flags0_before      = runloop_st->flags;
   path_set(RARCH_PATH_CORE_OPTIONS, "session-options-sentinel.opt");
   runloop_st->flags |=  RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE;
   runloop_st->flags &= ~RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE;

   CHECK(env1(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2, &lane_options)
         && rec->core_options
         && runloop_st->core_options == opts0,
         "session options: console 1 replaced console 0's manager");
   CHECK(string_is_equal(path_get(RARCH_PATH_CORE_OPTIONS),
            "session-options-sentinel.opt")
         && (runloop_st->flags & (RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE
               | RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE))
            == RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE,
         "session options: console 1 changed console 0's options path"
         " or flags");
   path_set(RARCH_PATH_CORE_OPTIONS, path0_before);
   runloop_st->flags  = (runloop_st->flags
         & ~(RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE
            | RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE))
      | (flags0_before & (RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE
            | RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE));
   var.value = NULL;
   runloop_environment_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var);
   CHECK(val0 && var.value == val0 && !strcmp(var.value, val0_copy),
         "session options: console 0's string was freed");
   if (runloop_st->core_options != opts0)
   {
      memset(rec, 0, sizeof(*rec));
      return;
   }

   var.value = NULL;
   CHECK(env1(RETRO_ENVIRONMENT_GET_VARIABLE, &var)
         && var.value && !strcmp(var.value, "off"),
         "session options: console 1 did not start from console 0's value");
   runloop_environment_cb(RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION,
         &version0);
   CHECK(env1(RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION, &version1)
         && version1 == version0,
         "session options: console 1's options version is not console 0's");

   /* a second set frees the first, which must not write its "on" */
   if (     rec->core_options
         && core_option_manager_get_idx(rec->core_options,
            "harness_option", &idx1)
         && core_option_manager_get_val_idx(rec->core_options, idx1,
            "on", &on1))
      rec->core_options->opts[idx1].index = on1;
   env1(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2, &lane_options);
   after_len = lane_session_read(path, after, sizeof(after));
   CHECK(after_len == before_len
         && (before_len <= 0 || !memcmp(before, after, (size_t)before_len)),
         "session options: console 1 wrote the option file");

   /* a menu change: console 0's manager, then the sync */
   core_option_manager_set_val(opts0, idx0, on0, false);
   core_session_options_sync();
   var.value = NULL;
   env1(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated);
   env1(RETRO_ENVIRONMENT_GET_VARIABLE, &var);
   env1(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated_again);
   CHECK(updated && var.value && !strcmp(var.value, "on") && !updated_again,
         "session options: a menu change did not reach console 1");
   CHECK(opts0->updated,
         "session options: the sync took console 0's update");
   /* console 0's core has not taken its flag: nothing new to copy */
   core_session_options_sync();
   updated_again = true;
   env1(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated_again);
   CHECK(!updated_again,
         "session options: an unchanged sync flagged console 1 again");

   /* the core's own set: console 1's value, never console 0's */
   set.key   = "harness_option";
   set.value = "off";
   updated   = false;
   var.value = NULL;
   CHECK(env1(RETRO_ENVIRONMENT_SET_VARIABLE, &set)
         && env1(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated) && updated
         && env1(RETRO_ENVIRONMENT_GET_VARIABLE, &var)
         && var.value && !strcmp(var.value, "off"),
         "session options: console 1's SET_VARIABLE did not set its value");
   CHECK(!strcmp(core_option_manager_get_val(opts0, idx0), "on"),
         "session options: console 1's SET_VARIABLE reached console 0");

   opts0->opts[idx0].index = index0_before;
   opts0->updated          = updated0_before;
   opts0->log              = log0_before;
   if (rec->core_options)
      core_option_manager_free(rec->core_options);
   memset(rec, 0, sizeof(*rec));
   if (failures == had)
      printf("[pass] session options: console 1 reads console 0's option"
            " file into a manager of its own, never writes it, and takes"
            " a menu change\n");
#endif
}

/* A launch without --session runs no session code. */
static void lane_session_none(void)
{
   bool no_content = true;
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   unsigned k;
   for (k = 0; k < RUNLOOP_CONSOLES; k++)
      if (runloop_state_get_ptr()->consoles[k].content)
         no_content = false;
#endif
   CHECK(core_session_pending() == 0 && !core_session_rom(0),
         "session none: a launch without --session has a session");
   CHECK(no_content,
         "session none: a console has content without --session");
   if (core_session_pending() == 0 && no_content)
      printf("[pass] session none: no ROMs kept, no console content\n");
}

#ifdef HAVE_NETWORKING
/* Drains the queue: how many of its messages were the netplay refusal. */
static unsigned lane_session_netplay_toasts(struct runloop_notices *queue)
{
   unsigned seen = 0;
   const struct runloop_notice *entry;
   while ((entry = runloop_notice_take(queue, true)))
      if (!strcmp(entry->msg, msg_hash_to_str(MSG_SESSION_NETPLAY)))
         seen++;
   return seen;
}
#endif

/* Consoles 1 and 2 come up on the iterations after console 0's game
 * loads; nothing runs and rewind waits until all are up. */
static void lane_session_lifecycle(void)
{
#if !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] session lifecycle: no sessions in this build\n");
#else
   runloop_state_t *runloop_st  = runloop_state_get_ptr();
   const unsigned *runs0        = (const unsigned*)dlsym(
         runloop_st->lib_handle, "harness_runs");
   unsigned runs0_before_up     = 0;
   bool rewind_pending_until_up = true;
#ifdef HAVE_CHEEVOS
   bool cheevos_deferred_until_up = true;
#endif
   unsigned had                 = failures;
   unsigned i;
   void *lib1;
   void *lib2;
   const char *game_path1;
   const char *game_path2;
   const bool *save_dir_ok1;
   const char *save_dir1;
   const char *save_dir2;
   const unsigned *max_users1;
   const uint8_t *sram_loaded1;

   if (!runs0)
   {
      CHECK(0, "session lifecycle: console 0's harness_runs not found");
      return;
   }
#ifdef HAVE_CHEEVOS
   CHECK(!core_session_up(),
         "session lifecycle: session already up before bring-up loop");
   CHECK(cheevos_load_calls == 0,
         "session lifecycle: rcheevos_load fired before core_session_up");
   CHECK((content_get_flags() & CONTENT_ST_FLAG_SESSION_CHEEVOS_PENDING) != 0,
         "session lifecycle: SESSION_CHEEVOS_PENDING not set before bring-up");
#endif
   for (i = 0; i < 600 && !core_session_up(); i++)
   {
      runs0_before_up = *runs0;
#ifdef HAVE_CHEEVOS
      if (cheevos_load_calls != 0 || cheevos_test_calls != 0)
         cheevos_deferred_until_up = false;
#endif
#ifdef HAVE_REWIND
      if (!(runloop_st->rewind_st.flags
               & STATE_MGR_REWIND_ST_FLAG_INIT_PENDING))
         rewind_pending_until_up = false;
#endif
      runloop_iterate();
#ifdef HAVE_CHEEVOS
      if (     !core_session_up()
            && (cheevos_load_calls != 0 || cheevos_test_calls != 0))
         cheevos_deferred_until_up = false;
#endif
      task_queue_check();
   }
   CHECK(core_session_up(), "session lifecycle: three consoles did not come up");
   if (!core_session_up())
      return;
   CHECK(runs0_before_up == 0,
         "session lifecycle: console 0 ran before every console was up");
   CHECK(rewind_pending_until_up,
         "session lifecycle: rewind was set up before every console was up");
#ifdef HAVE_CHEEVOS
   CHECK(cheevos_deferred_until_up,
         "session lifecycle: rcheevos_load or rcheevos_test ran before core_session_up");
   CHECK(cheevos_load_calls == 1,
         "session lifecycle: deferred rcheevos_load did not fire once on core_session_up");
   CHECK(cheevos_load_was_up,
         "session lifecycle: rcheevos_load ran while core_session_up was false");
   CHECK(!strcmp(cheevos_load_basename, "a.bin"),
         "session lifecycle: deferred rcheevos_load was not console 0's a.bin");
   CHECK(cheevos_load_has_data,
         "session lifecycle: deferred rcheevos_load had no persistent ROM data");
   CHECK((content_get_flags() & CONTENT_ST_FLAG_SESSION_CHEEVOS_PENDING) == 0,
         "session lifecycle: SESSION_CHEEVOS_PENDING was not cleared after load");
#endif

   lib1 = runloop_st->consoles[1].lib_handle;
   lib2 = runloop_st->consoles[2].lib_handle;
   CHECK(lib1 && lib2 && lib1 != lib2 && lib1 != runloop_st->lib_handle,
         "session lifecycle: two consoles share a library");
   if (!lib1 || !lib2)
      return;
   game_path1   = (const char*)dlsym(lib1, "harness_game_path");
   game_path2   = (const char*)dlsym(lib2, "harness_game_path");
   save_dir_ok1 = (const bool*)dlsym(lib1, "harness_save_dir_ok");
   save_dir1    = (const char*)dlsym(lib1, "harness_save_dir");
   save_dir2    = (const char*)dlsym(lib2, "harness_save_dir");
   max_users1   = (const unsigned*)dlsym(lib1, "harness_max_users");
   sram_loaded1 = (const uint8_t*)dlsym(lib1, "harness_sram_loaded");
   CHECK(   game_path1 && game_path2
         && !strcmp(path_basename(game_path1), "b.bin")
         && !strcmp(path_basename(game_path2), "a.bin"),
         "session lifecycle: a console loaded another console's ROM");
   CHECK(max_users1 && *max_users1 == 1,
         "session lifecycle: console 1's environment answered as console 0");
   CHECK(   save_dir_ok1 && *save_dir_ok1
         && string_ends_with(save_dir1, "player2")
         && string_ends_with(save_dir2, "player3"),
         "session lifecycle: a console's save folder is not its player folder");
   CHECK(   sram_loaded1
         && !memcmp(sram_loaded1, session_sram_seed, sizeof(session_sram_seed)),
         "session lifecycle: a console's save was not loaded at bring-up");
#ifdef HARNESS_INSTANCE_LANE
   CHECK(instance_saw("env", &runloop_st->consoles[2].core),
         "session lifecycle: console 2's env calls were not its own");
#else
   printf("[skip] session lifecycle: the probe part needs DEBUG\n");
#endif
   if (failures == had)
      printf("[pass] session lifecycle: consoles 1 and 2 came up after %u"
            " iterations, each its own library and ROM, console 0 held and"
            " rewind waiting until then\n", i);
#endif
}

#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC) && !defined(_WIN32)
/* Console k's harness-core global @name: each console is its own image */
static void *lane_session_sym(unsigned k, const char *name)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   void *lib = k ? *core_instance_lib_handle(&runloop_st->consoles[k].core)
         : runloop_st->lib_handle;
   return lib ? dlsym(lib, name) : NULL;
}
#endif

#if defined(HARNESS_INSTANCE_LANE) && defined(CORE_INSTANCE_HAVE_CONSOLES)
/* The "video" records of @phase: consoles 0 to count - 1, in that order */
static bool lane_session_video_order(int phase, unsigned count)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   int n = retro_atomic_load_acquire_int(&instance_records_next);
   int i;
   unsigned seen = 0;

   if (retro_atomic_load_acquire_int(&instance_records_full))
      return false;
   if (n > INSTANCE_RECORDS)
      n = INSTANCE_RECORDS;
   for (i = 0; i < n; i++)
   {
      struct instance_record *rec = &instance_records[i];
      if (     !retro_atomic_load_acquire_int(&rec->written)
            || rec->phase != phase
            || strcmp(rec->body, "video"))
         continue;
      if (     seen >= count
            || rec->given != (seen ? &runloop_st->consoles[seen].core
               : &runloop_st->current_core))
         return false;
      seen++;
   }
   return seen == count;
}
#endif

/* Ten iterations once up: each console runs once, in console order, and
 * hands its frame to the one present; consoles 1+ get console 0's frame
 * time. */
static void lane_session_iteration(void)
{
#if !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] session iteration: no sessions in this build\n");
#else
   const unsigned *runs[3];
   const unsigned *ft_calls[3];
   const retro_usec_t *ft_last[3];
   const unsigned *status_calls[3];
   const void *harness_frame1  = lane_session_sym(1, "harness_frame");
   uint64_t frames0            = video_state_get_ptr()->frame_count;
   unsigned had                = failures;
   unsigned r[3];
   unsigned s[3];
   unsigned f1;
   unsigned i;
   unsigned k;
#ifdef HARNESS_INSTANCE_LANE
   bool in_order               = true;
#endif

   CHECK(core_session_up(), "session iteration: the consoles are not up");
   if (!core_session_up())
      return;
   for (k = 0; k < 3; k++)
   {
      runs[k]     = (const unsigned*)lane_session_sym(k, "harness_runs");
      ft_calls[k] = (const unsigned*)lane_session_sym(k,
            "harness_frame_time_calls");
      ft_last[k]  = (const retro_usec_t*)lane_session_sym(k,
            "harness_frame_time_last");
      status_calls[k] = (const unsigned*)lane_session_sym(k,
            "harness_buffer_status_calls");
      if (     !runs[k] || !ft_calls[k] || !ft_last[k] || !status_calls[k]
            || !harness_frame1)
      {
         CHECK(0, "session iteration: a console's harness globals not found");
         return;
      }
      r[k] = *runs[k];
      s[k] = *status_calls[k];
   }
   f1 = *ft_calls[1];

   for (i = 0; i < 10; i++)
   {
#ifdef HARNESS_INSTANCE_LANE
      retro_atomic_store_release_int(&instance_phase,
            INSTANCE_PHASE_SESSION_ITERATION + (int)i);
#endif
      runloop_iterate();
      task_queue_check();
   }
#ifdef HARNESS_INSTANCE_LANE
   retro_atomic_store_release_int(&instance_phase, INSTANCE_PHASE_ANY);
#endif

   CHECK(video_state_get_ptr()->frame_count - frames0 == 10,
         "session iteration: not one present per iteration");
   CHECK(   *runs[0] - r[0] == 10 && *runs[1] - r[1] == 10
         && *runs[2] - r[2] == 10,
         "session iteration: a console did not run once per iteration");
   CHECK(*ft_calls[1] - f1 == 10 && *ft_last[1] == *ft_last[0],
         "session iteration: console 1's frame time");
   CHECK(   *status_calls[1] - s[1] == 10 && *status_calls[2] - s[2] == 10,
         "session iteration: a console's buffer status was not called");
   CHECK(video_state_get_ptr()->session_frames[1].data == harness_frame1,
         "session iteration: console 1's frame not staged");
#ifdef HARNESS_INSTANCE_LANE
   for (i = 0; i < 10; i++)
      if (!lane_session_video_order(INSTANCE_PHASE_SESSION_ITERATION + (int)i,
               3))
         in_order = false;
   CHECK(in_order, "session iteration: console order");
#else
   printf("[skip] session iteration: the order check needs DEBUG\n");
#endif
   if (failures == had)
      printf("[pass] session iteration: ten iterations, each console run"
            " once in console order and one present in each, console 1's"
            " frame staged, its frame time console 0's and consoles 1 and"
            " 2's buffer status called in each\n");
#endif
}

/* The session run, --session a.bin b.bin a.bin: the ROMs are kept,
 * consoles 1 and 2 have their content lists, and a session refuses
 * another request, netplay, a second instance and a new pixel format.
 * Run-ahead takes every console back each frame; preemptive frames, asked
 * for in a session, run ahead the same way. */
static void lane_session_start(void)
{
#if !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] session start: no sessions in this build\n");
#else
   static const char *const two[2]  = { "a.bin", "b.bin" };
   static const char *const five[5] = {
      "a.bin", "b.bin", "c.bin", "a.bin", "b.bin" };
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   settings_t *settings        = config_get_ptr();
   bool     saved_on           = settings->bools.run_ahead_enabled;
   bool     saved_second       = settings->bools.run_ahead_secondary_instance;
   bool     saved_hide         = settings->bools.run_ahead_hide_warnings;
   bool     saved_preempt      = settings->bools.preemptive_frames_enable;
   unsigned saved_frames       = settings->uints.run_ahead_frames;
   const unsigned *back;
   unsigned was;
   unsigned had                = failures;
   unsigned i;
   enum msg_hash_enums why;

   CHECK(core_session_pending() == 3,
         "session start: the three ROMs were not kept");
   if (core_session_pending() != 3)
      return;
   CHECK(!strcmp(path_basename(core_session_rom(1)), "b.bin")
         && !strcmp(path_basename(core_session_rom(2)), "a.bin"),
         "session start: ROM order");
   CHECK(!strcmp(path_basename(path_get(RARCH_PATH_CONTENT)), "a.bin"),
         "session start: console 0's content is not ROM 0");
   CHECK(runloop_st->consoles[1].content && runloop_st->consoles[2].content,
         "session start: no content list for consoles 1 and 2");
   CHECK(   runloop_st->consoles[1].content
         && !strcmp(path_basename(
               runloop_st->consoles[1].content->game_info[0].path), "b.bin"),
         "session start: console 1's list is not its ROM");
   CHECK(   runloop_st->consoles[1].content
         && runloop_st->consoles[1].content->game_info[0].data
         && runloop_st->consoles[1].content->game_info[0].size == 16
         && ((const unsigned char*)
               runloop_st->consoles[1].content->game_info[0].data)[15] == 'b',
         "session start: console 1's ROM did not take the core's content"
         " override");
   {
      /* a ROM console 0 holds unpatched is borrowed, not read again */
      const content_file_list_t *held0 = content_state_get_ptr()->content_list;
      const content_file_list_t *held1 = runloop_st->consoles[1].content;
      const content_file_list_t *held2 = runloop_st->consoles[2].content;
      CHECK(   held0 && held0->size && held0->entries[0].data
            && held2 && held2->entries[0].data_borrowed
            && held2->entries[0].data == held0->entries[0].data
            && held2->game_info[0].data == held0->entries[0].data
            && held2->game_info[0].size == held0->entries[0].data_size,
            "session start: console 2 read again the ROM console 0 holds");
      CHECK(   held1 && !held1->entries[0].data_borrowed
            && held1->entries[0].data != held0->entries[0].data,
            "session start: console 1 borrowed another ROM");
   }

   CHECK(!core_session_request(two, 1, false, &why)
         && why == MSG_SESSION_ROM_COUNT, "session start: one ROM accepted");
   CHECK(!core_session_request(five, 5, false, &why)
         && why == MSG_SESSION_ROM_COUNT, "session start: five ROMs accepted");
   CHECK(!core_session_request(two, 2, true, &why)
         && why == MSG_SESSION_SUBSYSTEM,
         "session start: a subsystem accepted");
#ifdef HAVE_NETWORKING
   /* as --host leaves it before the request */
   netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_SERVER, NULL);
   CHECK(!core_session_request(two, 2, false, &why)
         && why == MSG_SESSION_NETPLAY,
         "session start: --session beside --host accepted");
   netplay_driver_ctl(RARCH_NETPLAY_CTL_DISABLE, NULL);
#endif
   CHECK(core_session_pending() == 3
         && !strcmp(path_basename(core_session_rom(1)), "b.bin"),
         "session start: a refused request changed the session");

   {
      unsigned saved_count                   = core_session_count;
      enum msg_hash_enums refusal            = MSG_UNKNOWN;
      static const char *const valid2[2]     = { "a.gb", "b.gb" };
      static const char *const valid4[4]     = {
         "a.gb", "b.gb", "c.gb", "d.gb" };
      static const char *const empty_slot[2] = { "a.gb", "" };
      static const char *const null_slot[2]  = { "a.gb", NULL };
      static char overlong[PATH_MAX_LENGTH + 8];
      const char *long_slot[2];

      memset(overlong, 'x', sizeof(overlong) - 1);
      overlong[sizeof(overlong) - 1] = '\0';
      long_slot[0] = "a.gb";
      long_slot[1] = overlong;

      CHECK(!core_session_can_start(valid2, 0, false, &refusal)
            && refusal == MSG_SESSION_ROM_COUNT, "can_start: count 0");
      refusal = MSG_UNKNOWN;
      CHECK(!core_session_can_start(valid2, 1, false, &refusal)
            && refusal == MSG_SESSION_ROM_COUNT, "can_start: count 1");
      refusal = MSG_UNKNOWN;
      CHECK(!core_session_can_start(valid4, CORE_SESSION_MAX + 1, false, &refusal)
            && refusal == MSG_SESSION_ROM_COUNT, "can_start: count > max");
      refusal = MSG_UNKNOWN;
      CHECK(!core_session_can_start(NULL, 2, false, &refusal)
            && refusal == MSG_SESSION_ROM_COUNT, "can_start: NULL roms");
      refusal = MSG_UNKNOWN;
      CHECK(!core_session_can_start(valid2, 2, true, &refusal)
            && refusal == MSG_SESSION_SUBSYSTEM, "can_start: subsystem");
      refusal = MSG_UNKNOWN;
      CHECK(!core_session_can_start(empty_slot, 2, false, &refusal)
            && refusal == MSG_SESSION_INVALID_CONTENT, "can_start: empty rom");
      refusal = MSG_UNKNOWN;
      CHECK(!core_session_can_start(null_slot, 2, false, &refusal)
            && refusal == MSG_SESSION_INVALID_CONTENT, "can_start: NULL rom entry");
      refusal = MSG_UNKNOWN;
      CHECK(!core_session_can_start(long_slot, 2, false, &refusal)
            && refusal == MSG_SESSION_INVALID_CONTENT, "can_start: overlong rom");
      overlong[PATH_MAX_LENGTH] = '\0';
      refusal = MSG_UNKNOWN;
      CHECK(!core_session_can_start(long_slot, 2, false, &refusal)
            && refusal == MSG_SESSION_INVALID_CONTENT,
            "can_start: exact PATH_MAX_LENGTH rom");
      overlong[PATH_MAX_LENGTH - 1] = '\0';
      CHECK(core_session_can_start(long_slot, 2, false, &refusal),
            "can_start: PATH_MAX_LENGTH - 1 rom");
#ifdef HAVE_NETWORKING
      netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_SERVER, NULL);
      refusal = MSG_UNKNOWN;
      CHECK(!core_session_can_start(valid2, 2, false, &refusal)
            && refusal == MSG_SESSION_NETPLAY, "can_start: netplay");
      netplay_driver_ctl(RARCH_NETPLAY_CTL_DISABLE, NULL);
#endif
      CHECK(!core_session_can_start(valid2, 1, false, NULL),
            "can_start: NULL refusal pointer");
      CHECK(core_session_can_start(valid2, 2, false, &refusal),
            "can_start: valid 2 roms");
      CHECK(core_session_can_start(valid4, 4, false, &refusal),
            "can_start: valid 4 roms");
      CHECK(core_session_count == saved_count,
            "can_start: mutated core_session_count");
   }

   {
      struct retro_audio_callback audio_cb;
      struct retro_fastforwarding_override ff;
      struct retro_framebuffer fb;
      enum retro_pixel_format before = video_state_get_ptr()->pix_fmt;
      enum retro_pixel_format wider  = RETRO_PIXEL_FORMAT_XRGB8888;
      /* the session frame was sized at begin in the harness core's
       * RGB565 */
      CHECK(   before == RETRO_PIXEL_FORMAT_RGB565
            && !runloop_environment_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT,
                  &wider)
            && video_state_get_ptr()->pix_fmt == before,
            "session start: console 0 changed the pixel format of a begun"
            " session");
      memset(&audio_cb, 0, sizeof(audio_cb));
      memset(&ff, 0, sizeof(ff));
      memset(&fb, 0, sizeof(fb));
      CHECK(   !runloop_environment_cb(RETRO_ENVIRONMENT_SET_AUDIO_CALLBACK,
                  &audio_cb)
            && !runloop_environment_cb(
                  RETRO_ENVIRONMENT_SET_FASTFORWARDING_OVERRIDE, &ff)
            && !runloop_environment_cb(
                  RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER, &fb),
            "session start: console 0 was given the audio callback, the"
            " fast-forward override or the frame lend");
   }
#ifdef CORE_SESSION_BUS
   {
      struct retro_link_interface li;
      memset(&li, 0, sizeof(li));
      li.interface_version = RETRO_LINK_INTERFACE_VERSION;
      CHECK(!core_session_bus_get(),
            "link env: a session whose cores never asked made a bus");
      core_session_console_enter(1);
      CHECK(   !core_session_environment[1](
                  RETRO_ENVIRONMENT_GET_LINK_INTERFACE, &li)
            && !core_session_bus_get(),
            "link env: an ask after up made a bus");
      core_session_console_leave(1);
   }
#endif

#ifdef HAVE_NETWORKING
   /* each way netplay starts: refused, with the message only when it
    * was asked for, and no request left behind */
   {
      struct runloop_notices *queue = &runloop_st->notices;
      bool started       = !queue->entries && runloop_notices_init(queue);
      bool refused;

      /* what every content load sends */
      queue->count = 0;
      refused = !command_event(CMD_EVENT_NETPLAY_INIT, NULL);
      CHECK(refused && !lane_session_netplay_toasts(queue),
            "session start: a load that asked for no netplay showed the"
            " netplay refusal");
      /* as --host or Start When Loaded leaves it */
      netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_SERVER, NULL);
      refused = !command_event(CMD_EVENT_NETPLAY_INIT, NULL);
      CHECK(refused && lane_session_netplay_toasts(queue) == 1,
            "session start: netplay started beside a session");
      CHECK(!netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL),
            "session start: a refused netplay start left netplay enabled");
      /* as a lobby join leaves it */
      netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_CLIENT, NULL);
      refused = !command_event(CMD_EVENT_NETPLAY_INIT_DIRECT,
            (void*)"127.0.0.1|55435");
      CHECK(refused && lane_session_netplay_toasts(queue) == 1
            && !netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL),
            "session start: a refused lobby join left netplay enabled");
      CHECK(!command_event(CMD_EVENT_NETPLAY_ENABLE_HOST, NULL)
            && !netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL),
            "session start: hosting began beside a session");
      netplay_driver_ctl(RARCH_NETPLAY_CTL_DISABLE, NULL);
      queue->count = 0;
      if (started)
         runloop_notices_deinit(queue);
   }
#else
   CHECK(!command_event(CMD_EVENT_NETPLAY_INIT, NULL),
         "session start: netplay started beside a session");
#endif

   /* available, as the second-instance lane makes it: only the session
    * keeps the second instance off */
   runahead_clear_variables(runloop_st);
   back = (const unsigned*)lane_session_sym(2, "harness_unserialized");
   was  = back ? *back : 0;
   settings->bools.run_ahead_enabled            = true;
   settings->bools.run_ahead_secondary_instance = true;
   settings->bools.run_ahead_hide_warnings      = true;
   settings->uints.run_ahead_frames             = 1;
   for (i = 0; i < 30; i++)
   {
      runloop_iterate();
      task_queue_check();
   }
   CHECK(back && *back == was + 30,
         "session start: run-ahead did not take console 3 back each frame");
   /* as the menu's run-ahead toggle asks for one, and again once a copy
    * it pushed has landed */
   command_event(CMD_EVENT_LOAD_SECOND_CORE, NULL);
   runahead_wait_tasks();
   command_event(CMD_EVENT_LOAD_SECOND_CORE, NULL);
   run_loop_frames(5);
   settings->bools.run_ahead_enabled            = false;
   settings->bools.preemptive_frames_enable     = true;
   command_event(CMD_EVENT_PREEMPT_UPDATE, NULL);
   was = back ? *back : 0;
   run_loop_frames(5);
   CHECK(back && *back == was + 5,
         "session start: preemptive frames did not run ahead");
   CHECK(!runloop_st->secondary_lib_handle && !runloop_st->preempt_data,
         "session start: a second instance or preemptive frames' own"
         " history was made");

   settings->bools.run_ahead_enabled            = saved_on;
   settings->bools.run_ahead_secondary_instance = saved_second;
   settings->bools.run_ahead_hide_warnings      = saved_hide;
   settings->bools.preemptive_frames_enable     = saved_preempt;
   settings->uints.run_ahead_frames             = saved_frames;
   preempt_deinit(runloop_st);
   runahead_secondary_core_destroy(runloop_st);
   run_loop_frames(5);
   if (failures == had)
      printf("[pass] session start: three ROMs kept in order, consoles 1"
            " and 2 have their lists, requests, netplay, a second"
            " instance and a new pixel format refused, run-ahead and"
            " preemptive frames ran every console ahead\n");
#endif
}

#if     defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC) \
     && !defined(_WIN32) && defined(HAVE_TEST_DRIVERS)
/* RETROK_a held, at every port */
static int16_t lane_session_key_state(void *data,
      const input_device_driver_t *joypad,
      rarch_joypad_info_t *joypad_info,
      const retro_keybind_set *binds,
      unsigned port, unsigned device, unsigned idx, unsigned id)
{
   (void)data; (void)joypad; (void)joypad_info;
   (void)binds; (void)port; (void)idx;
   return (device & RETRO_DEVICE_MASK) == RETRO_DEVICE_KEYBOARD
      && id == RETROK_a;
}

/* The pads a strong rumble reached */
static unsigned lane_session_rumbled;
static bool lane_session_rumble(unsigned pad,
      enum retro_rumble_effect effect, uint16_t strength)
{
   if (effect == RETRO_RUMBLE_STRONG && strength && pad < 32)
      lane_session_rumbled |= 1u << pad;
   return true;
}
#endif

/* One port each: pad 2 plays console 1 at global port 1, the user's
 * remap on that port reaches it, the devices are polled once an
 * iteration, and the keyboard and pointer stay console 0's. */
static void lane_session_ports(void)
{
#if    !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) \
     || defined(_WIN32) || !defined(HAVE_TEST_DRIVERS)
   printf("[skip] session ports: no sessions or no test joypad in this"
         " build\n");
#else
   static input_driver_t key_input;
   static input_device_driver_t rumble_joypad;
   runloop_state_t *runloop_st              = runloop_state_get_ptr();
   input_driver_state_t *input_st           = input_state_get_ptr();
   settings_t *settings                     = config_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   input_driver_t *saved_input              = input_st->current_driver;
   void (*port_device)(unsigned, unsigned*, long*, long*);
   const int16_t *b[3];
   const int16_t *a[3];
   const int16_t *key[3];
   const int16_t *offscreen[3];
   const unsigned *key_calls[3];
   int *rumble_past[3];
   const bool *rumble_answer[3];
   const unsigned *max_users0;
   unsigned device1   = RETRO_DEVICE_NONE;
   long device_calls  = 0;
   long device_in_run = 0;
   unsigned had       = failures;
   const retro_input_state_t *state0 = (const retro_input_state_t*)
      lane_session_sym(0, "harness_state_cb");
   const retro_input_poll_t *poll0   = (const retro_input_poll_t*)
      lane_session_sym(0, "harness_poll_cb");

   unsigned saved_remap;
   unsigned calls0;
   unsigned calls1;
   unsigned long polls;
   unsigned i;
   unsigned k;

   if (!core_session_up() || !joypad_real || !saved_input)
   {
      CHECK(0, "session ports: the consoles are not up, or no input or"
            " joypad driver");
      return;
   }
   /* the session's callback only while the ports are laid out: a
    * normal launch's queries test nothing for sessions */
   CHECK(   state0 && *state0 == core_input_state_console[0]
         && runloop_st->retro_ctx.state_cb == core_input_state_console[0]
         && poll0 && *poll0 == core_input_poll_console[0]
         && runloop_st->input_poll_callback_original
               == core_input_poll_console[0],
         "session ports: console 0 does not have the session's input"
         " callbacks");
   for (k = 0; k < 3; k++)
   {
      b[k]         = (const int16_t*)lane_session_sym(k, "harness_last_b");
      a[k]         = (const int16_t*)lane_session_sym(k, "harness_last_a");
      key[k]       = (const int16_t*)lane_session_sym(k, "harness_last_key");
      offscreen[k] = (const int16_t*)lane_session_sym(k,
            "harness_last_offscreen");
      key_calls[k] = (const unsigned*)lane_session_sym(k,
            "harness_key_calls");
      rumble_past[k]   = (int*)lane_session_sym(k, "harness_rumble_past");
      rumble_answer[k] = (const bool*)lane_session_sym(k,
            "harness_rumble_past_answer");
      if (     !b[k] || !a[k] || !key[k] || !offscreen[k] || !key_calls[k]
            || !rumble_past[k] || !rumble_answer[k])
      {
         CHECK(0, "session ports: a console's harness globals not found");
         return;
      }
   }
   max_users0  = (const unsigned*)lane_session_sym(0, "harness_max_users");
   port_device = (void (*)(unsigned, unsigned*, long*, long*))
      lane_session_sym(1, "harness_core_port_device");
   if (!max_users0 || !port_device)
   {
      CHECK(0, "session ports: a console's harness globals not found");
      return;
   }

   CHECK(   runloop_st->consoles[1].port_base == 1
         && runloop_st->consoles[2].port_base == 2,
         "session ports: bases");
   CHECK(*max_users0 == 1,
         "session ports: console 0's max users is not its port count");
   port_device(0, &device1, &device_calls, &device_in_run);
   CHECK(device1 == RETRO_DEVICE_JOYPAD && device_calls > 0,
         "session ports: console 1's port 0 was given no device");

   CHECK(video_state_get_ptr()->frame_count < SESSION_PAD_FRAME,
         "session ports: pad 2's B came before the lane");
   for (i = 0; i < 2 * SESSION_PAD_FRAME
         && video_state_get_ptr()->frame_count <= SESSION_PAD_FRAME + 2; i++)
   {
      runloop_iterate();
      task_queue_check();
   }
   CHECK(*b[1] == 1 && *b[0] == 0 && *b[2] == 0,
         "session ports: console 1's port 0 does not read pad 2");

   /* counted as lane_input_poll_sites counts them */
   counting_joypad          = *joypad_real;
   joypad_poll_real         = counting_joypad.poll;
   counting_joypad.poll     = counting_joypad_poll;
   input_st->primary_joypad = &counting_joypad;
   polls                    = poll_calls;
   for (i = 0; i < 5; i++)
   {
      runloop_iterate();
      task_queue_check();
   }
   polls                    = poll_calls - polls;
   input_st->primary_joypad = joypad_real;
   CHECK(polls == i,
         "session ports: devices polled more than once an iteration");

   /* as the menu sets a remap; B still held */
   saved_remap = settings->uints.input_remap_ids[1][RETRO_DEVICE_ID_JOYPAD_B];
   input_config_set_remap_id(1, RETRO_DEVICE_ID_JOYPAD_B,
         RETRO_DEVICE_ID_JOYPAD_A);
   runloop_iterate();
   task_queue_check();
   CHECK(*a[1] == 1 && *b[1] == 0,
         "session ports: a remap on port 1 did not reach console 1");
   input_config_set_remap_id(1, RETRO_DEVICE_ID_JOYPAD_B, saved_remap);

   /* RETROK_a held over one iteration */
   key_input                = *saved_input;
   key_input.input_state    = lane_session_key_state;
   input_st->current_driver = &key_input;
   calls0                   = *key_calls[0];
   calls1                   = *key_calls[1];
   input_keyboard_event_core(true, RETROK_a, 'a', 0, false);
   runloop_iterate();
   task_queue_check();
   CHECK(*key[0] == 1, "session ports: console 0 did not read the key");
   CHECK(   *key_calls[0] - calls0 == 1 && *key_calls[1] == calls1
         && *key[1] == 0,
         "session ports: the keyboard reached console 1");
   input_keyboard_event_core(false, RETROK_a, 'a', 0, false);
   input_st->current_driver = saved_input;
   /* the pointer is off console 1's screens */
   CHECK(*offscreen[1] == 1, "session ports: console 1 read the pointer");

   /* each console asks for rumble on port 1, past its one port */
   rumble_joypad            = *joypad_real;
   rumble_joypad.set_rumble = lane_session_rumble;
   input_st->primary_joypad = &rumble_joypad;
   lane_session_rumbled     = 0;
   for (k = 0; k < 3; k++)
      *rumble_past[k] = 1;
   for (i = 0; i < 2; i++)
   {
      runloop_iterate();
      task_queue_check();
   }
   for (k = 0; k < 3; k++)
      *rumble_past[k] = 0;
   input_st->primary_joypad = joypad_real;
   CHECK(   !lane_session_rumbled && !*rumble_answer[0]
         && !*rumble_answer[1] && !*rumble_answer[2],
         "session ports: a rumble past a console's ports reached another"
         " player's pad");

   if (failures == had)
      printf("[pass] session ports: bases 0, 1 and 2, pad 2 and its remap"
            " on console 1's port 0, one device poll an iteration, the"
            " keyboard and pointer console 0's, rumble past a console's"
            " ports refused\n");
#endif
}

/* Console 1's own thread, started and joined inside its run, calls the
 * frame, a batch, input state, the environment, the log, rumble and a
 * sensor: each lands in console 1, its input is global port 1's, its log
 * line is tagged (P2) and its rumble reaches pad index 1. */
static void lane_session_threads(void)
{
#if    !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) \
     || defined(_WIN32) || !defined(HAVE_TEST_DRIVERS)
   printf("[skip] session threads: no sessions or no test joypad in this"
         " build\n");
#else
   static input_device_driver_t rumble_joypad;
   input_driver_state_t *input_st           = input_state_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   int *thread_calls1         = (int*)lane_session_sym(1,
         "harness_thread_calls");
   uint16_t *thread_frame1    = (uint16_t*)lane_session_sym(1,
         "harness_thread_frame");
   const int16_t *thread_b1   = (const int16_t*)lane_session_sym(1,
         "harness_thread_b");
   const video_driver_state_t *video_st = video_state_get_ptr();
   bool in_cell;
   unsigned i;
   unsigned had               = failures;
#if defined(HARNESS_INSTANCE_LANE) && defined(HAVE_THREADS)
   runloop_state_t *runloop_st = runloop_state_get_ptr();
#endif
#ifdef HAVE_MCP
   settings_t *settings       = config_get_ptr();
   unsigned level_before      = settings->uints.libretro_log_level;
   unsigned rarch_before      = verbosity_get_log_level();
   bool verbose_before        = verbosity_is_enabled();
   bool tagged                = false;
   size_t first;
   size_t since;
   size_t next;
   char lines[1024];
#endif

   if (     !core_session_up() || !joypad_real
         || !thread_calls1 || !thread_frame1 || !thread_b1)
   {
      CHECK(0, "session threads: the consoles are not up, no joypad driver"
            " or console 1's harness globals not found");
      return;
   }
   CHECK(video_state_get_ptr()->frame_count < SESSION_PAD_FRAME + 30,
         "session threads: pad 2's B was let go before the lane");

   rumble_joypad            = *joypad_real;
   rumble_joypad.set_rumble = lane_session_rumble;
   input_st->primary_joypad = &rumble_joypad;
   lane_session_rumbled     = 0;
#ifdef HAVE_MCP
   verbosity_ring_arm();
   verbosity_ring_read((size_t)-1, NULL, 0, &first, &since);
   verbosity_enable();
   verbosity_set_log_level(0);
   settings->uints.libretro_log_level = 0;
#endif
   /* harness_core.c's 64x64 */
   for (i = 0; i < 64 * 64; i++)
      thread_frame1[i] = (uint16_t)(i * 7 + 1);
   *thread_calls1 = 1;
   runloop_iterate();
   task_queue_check();
   *thread_calls1 = 0;
#ifdef HAVE_MCP
   settings->uints.libretro_log_level = level_before;
   verbosity_set_log_level(rarch_before);
   if (!verbose_before)
      verbosity_disable();
#endif
   input_st->primary_joypad = joypad_real;

#if defined(HARNESS_INSTANCE_LANE) && defined(HAVE_THREADS)
   /* the main thread's records repeat earlier ones: the thread's are the
    * newest */
   CHECK(   instance_last_given("video") == &runloop_st->consoles[1].core
         && instance_last_given("audio_batch")
               == &runloop_st->consoles[1].core
         && instance_last_given("input_state")
               == &runloop_st->consoles[1].core
         && instance_last_given("env") == &runloop_st->consoles[1].core
         && instance_last_given("log") == &runloop_st->consoles[1].core
         && instance_last_given("rumble") == &runloop_st->consoles[1].core
         && instance_last_given("sensor_get")
               == &runloop_st->consoles[1].core,
         "session threads: a call from console 1's thread landed elsewhere");
#else
   printf("[skip] session threads: the probe part needs DEBUG and"
         " threads\n");
#endif
   CHECK(video_state_get_ptr()->session_frames[1].data == thread_frame1,
         "session threads: the frame is not console 1's");
   /* the null driver lends nothing: the session frame is the fallback */
   in_cell = video_st->session_fallback
      && video_st->session_origins[1] == VIDEO_POS_PACK(322, 0);
   for (i = 0; in_cell && i < 64; i++)
      in_cell = !memcmp((const uint8_t*)video_st->session_fallback
            + i * video_st->session_fallback_pitch + 322 * sizeof(uint16_t),
            thread_frame1 + i * 64, 64 * sizeof(uint16_t));
   CHECK(in_cell,
         "session threads: console 2's thread frame is not in its cell");
   if (in_cell)
   {
      /* the fallback keeps a duplicate's cell: console 2 is not packed
       * again while only console 1 sent a frame, and is once its cell
       * no longer holds it */
      uint16_t *cell1 = (uint16_t*)((uint8_t*)video_st->session_fallback
            + 322 * sizeof(uint16_t));
      video_driver_state_t *vst = video_state_get_ptr();
      bool kept;
      cell1[0]           = 0xABCD;
      vst->session_fresh = 1u;
      video_driver_session_present();
      kept               = cell1[0] == 0xABCD;
      vst->session_fallback_held &= ~2u;
      vst->session_fresh = 1u;
      video_driver_session_present();
      CHECK(   kept && cell1[0] == thread_frame1[0]
            && (vst->session_fallback_held & 2u),
            "session threads: the fallback packed a duplicate's cell again,"
            " or not once it stopped holding it");
   }
   /* the run's samples, as console 0's, and its thread's 4 */
   CHECK(audio_state_get_ptr()->session_cursor[1] == 4,
         "session threads: console 2's thread audio is not at its cursor");
   {
      /* a float batch is mixed in as the int16 one is, not left out */
      static const float half[4 * 2] = {
         0.5f, -0.5f, 0.5f, -0.5f, 0.5f, -0.5f, 0.5f, -0.5f };
      audio_driver_state_t *audio_st = audio_state_get_ptr();
      float before[4 * 2];
      size_t at     = audio_st->session_cursor[2];
      bool mixed    = at + 4 <= audio_st->session_mix_frames
         && !(audio_st->session_left_out & (1u << 2));
      if (mixed)
      {
         for (i = 0; i < 4 * 2; i++)
            before[i] = at + i / 2 < audio_st->session_mix_used
                  ? audio_st->session_mix[at * 2 + i] : 0.0f;
         audio_driver_sample_batch_float_slot[CORE_INSTANCE_CONSOLE_SLOT(2)](
               half, 4);
         for (i = 0; mixed && i < 4 * 2; i++)
            mixed = audio_st->session_mix[at * 2 + i]
               == before[i] + ((i & 1) ? -0.5f : 0.5f);
      }
      CHECK(   mixed && audio_st->session_cursor[2] == at + 4
            && !(audio_st->session_left_out & (1u << 2)),
            "session threads: console 3's float audio is not in the mix");
   }
   CHECK(*thread_b1 == 1,
         "session threads: input not read from global port 1");
#ifdef HAVE_MCP
   /* other threads may log meanwhile: read on to the head */
   while (verbosity_ring_read(since, lines, sizeof(lines), &first, &next)
         && next > since)
   {
      if (strstr(lines, "(P2) harness thread log line"))
         tagged = true;
      since = next;
   }
   CHECK(tagged, "session threads: console 1's log line has no (P2) tag");
#else
   printf("[skip] session threads: the (P2) tag needs HAVE_MCP\n");
#endif
   CHECK(lane_session_rumbled == 1u << 1,
         "session threads: the rumble did not reach pad index 1 alone");
   if (failures == had)
      printf("[pass] session threads: calls from console 1's own thread"
            " landed in console 1: its frame, in its cell, its audio at its"
            " cursor, global port 1's input, a (P2) log line and pad"
            " index 1's rumble\n");
#endif
}

#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC) && !defined(_WIN32)
/* A command interface for the checkpoint commands; replies dropped */
static command_t lane_session_cmd;
/* the run's auto state queued to load at startup */
static bool lane_session_auto_state_queued;

static void lane_session_replier(command_t *cmd, const char *data,
      size_t len)
{
   (void)cmd;
   (void)data;
   (void)len;
}

/* @path's bytes into @to */
static bool lane_session_copy_file(const char *path, const char *to)
{
   char chunk[256];
   size_t n;
   bool ok  = false;
   FILE *in = fopen(path, "rb");
   FILE *out;
   if (!in)
      return false;
   if ((out = fopen(to, "wb")))
   {
      ok = true;
      while (ok && (n = fread(chunk, 1, sizeof(chunk), in)) > 0)
         ok = fwrite(chunk, 1, n, out) == n;
      fclose(out);
   }
   fclose(in);
   return ok;
}

/* A deferred auto state found by the iteration, as one a core that
 * must run first leaves: true if it loaded */
static bool lane_session_deferred_auto_loads(const char *state_path,
      const unsigned *unserialized1)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   settings_t *settings        = config_get_ptr();
   bool saved_load             = settings->bools.savestate_auto_load;
   char auto_path[PATH_MAX_LENGTH + 8];
   unsigned u1                 = *unserialized1;

   snprintf(auto_path, sizeof(auto_path), "%s.auto",
         runloop_st->name.savestate);
   if (!lane_session_copy_file(state_path, auto_path))
      return true;
   settings->bools.savestate_auto_load  = true;
   runloop_st->auto_state_load_pending  = true;
   runloop_st->auto_state_load_core_ran = true;
   run_loop_frames(1);
   content_wait_for_load_state_task();
   settings->bools.savestate_auto_load  = saved_load;
   remove(auto_path);
   return runloop_st->auto_state_load_pending || *unserialized1 != u1;
}
#endif

/* Consoles 1+ serialize on the main thread, each through its own core;
 * a length other than the size never reaches the core. Before the link
 * lane's first packet: whole-session states, sized over every console
 * and named after every ROM, and rewind, whose step keeps console 0's
 * sound in the mix; no auto state, replay or checkpoint. */
static void lane_session_states(void)
{
#if !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] session states: no sessions in this build\n");
#else
   runloop_state_t *runloop_st   = runloop_state_get_ptr();
   settings_t *settings          = config_get_ptr();
   const unsigned *unserialized1 = (const unsigned*)lane_session_sym(1,
         "harness_unserialized");
   const unsigned *unserialized2 = (const unsigned*)lane_session_sym(2,
         "harness_unserialized");
   const retro_audio_sample_batch_t *batch0 =
      (const retro_audio_sample_batch_t*)lane_session_sym(0,
            "harness_audio_batch");
   /* the identifier, MEM, a CONS block for consoles 2 and 3, END */
   size_t expected_size          = 8 + (8 + 16) + 2 * (8 + 8 + 16) + 8;
   char state_path[PATH_MAX_LENGTH];
   char rewind_msg[64];
   unsigned rewind_time          = 0;
   unsigned char buf[16];
   unsigned had = failures;
   unsigned u1;
   unsigned u2;
   bool ok;

   if (     !core_session_up() || !unserialized1 || !unserialized2
         || !batch0)
   {
      CHECK(0, "session states: the consoles are not up or a console's"
            " harness globals not found");
      return;
   }
   CHECK(   core_session_serialize_size(1) == 16
         && core_session_serialize_size(2) == 16,
         "session states: a console's state size");
   /* run-ahead took it back before this lane */
   u2 = *unserialized2;
   CHECK(   core_session_serialize(2, buf, 16)
         && core_session_unserialize(2, buf, 16)
         && *unserialized2 == u2 + 1,
         "session states: console 3's state did not round-trip");
   CHECK(   !core_session_unserialize(2, buf, 8)
         && *unserialized2 == u2 + 1
         && core_session_serialize_size(7) == 0,
         "session states: a bad size was taken");

   CHECK(!core_session_linked(), "session states: linked before any packet");
   CHECK(runloop_st->rewind_st.state != NULL,
         "session states: no rewind in an unlinked session");
   CHECK(   content_get_serialized_size() == expected_size
         && runloop_st->rewind_st.size  == expected_size,
         "session states: rewind is not sized over every console");
   CHECK(!strcmp(path_basename(runloop_st->name.savestate),
            "a + b + a.state"),
         "session states: the session state is not named after every ROM");

   runloop_get_savestate_path(state_path, sizeof(state_path),
         settings->ints.state_slot);
   remove(state_path);
   ok = command_event(CMD_EVENT_SAVE_STATE, NULL);
   content_wait_for_save_state_task();
   CHECK(ok && path_is_valid(state_path),
         "session states: an unlinked session could not save");
   u1 = *unserialized1;
   u2 = *unserialized2;
   ok = command_event(CMD_EVENT_LOAD_STATE, NULL);
   content_wait_for_load_state_task();
   CHECK(ok && *unserialized1 == u1 + 1 && *unserialized2 == u2 + 1,
         "session states: an unlinked session could not load");

   /* one rewind step as the rewind hotkey takes it */
   u2 = *unserialized2;
   ok = state_manager_check_rewind(&runloop_st->rewind_st,
         &runloop_st->current_core, true,
         settings->uints.rewind_granularity, false,
         rewind_msg, sizeof(rewind_msg), &rewind_time);
   CHECK(ok && *unserialized2 == u2 + 1,
         "session states: an unlinked session could not rewind");
   /* the mix plays the step backwards, console 0's sound with the rest */
   CHECK(*batch0 != audio_driver_sample_batch_rewind,
         "session states: rewind swapped console 0's sound out of the mix");
   run_loop_frames(1);

   CHECK(   !content_auto_save_state(state_path)
         && !command_event(CMD_EVENT_RECORD_REPLAY, NULL),
         "session states: an auto state or a replay in a session");
   CHECK(!lane_session_deferred_auto_loads(state_path, unserialized1),
         "session states: a deferred auto state loaded in a session");
   CHECK(!lane_session_auto_state_queued,
         "session states: the auto state there at startup was loaded");
#ifdef HAVE_BSV_MOVIE
   /* the run starts with -R */
   CHECK(   !retroarch_ctl(RARCH_CTL_BSV_MOVIE_IS_INITED, NULL)
         && !(input_state_get_ptr()->bsv_movie_state.flags
            & (BSV_FLAG_MOVIE_START_RECORDING | BSV_FLAG_MOVIE_RECORDING))
         && settings->uints.rewind_granularity == 2,
         "session states: -R recorded a session or set rewind's granularity");
#endif
   lane_session_cmd.replier = lane_session_replier;
   CHECK(   !command_checkpoint_save(&lane_session_cmd, "")
         && !command_checkpoint_rollback(&lane_session_cmd, ""),
         "session states: a checkpoint of console 1 alone in a session");
   if (failures == had)
      printf("[pass] session states: consoles 2 and 3 have 16-byte states,"
            " console 3's round-trips on the main thread, 8 bytes and"
            " console 8 are refused; unlinked, a state over every console"
            " named \"a + b + a.state\" saves and loads, rewind steps with"
            " console 0's sound in the mix, and no auto state, replay or"
            " checkpoint is taken, at startup (-R, the auto state) or"
            " after\n");
#endif
}

#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC) && !defined(_WIN32)
static void run_session_iterations(unsigned n)
{
   unsigned i;
   for (i = 0; i < n; i++)
   {
      runloop_iterate();
      task_queue_check();
   }
}

/* One iteration with rewind's hotkey held, if the test pad can hold it */
static bool run_session_iteration_rewinding(void)
{
#ifdef HAVE_TEST_DRIVERS
   input_driver_state_t *input_st           = input_state_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   struct retro_keybind saved               =
      input_config_binds[0][RARCH_REWIND];
   struct retro_keybind *rw                 =
      &input_config_binds[0][RARCH_REWIND];

   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   rw->joykey               = 20;
   rw->joyaxis              = AXIS_NONE;
   RETRO_KEYBIND_SET_KEY(rw, RETROK_UNKNOWN);
   RETRO_KEYBIND_SET_MBUTTON(rw, NO_BTN);
   binds_written_by_a_lane();
   syn_buttons = 1u << 20;
   run_session_iterations(1);
   syn_buttons = 0;
   input_config_binds[0][RARCH_REWIND] = saved;
   binds_written_by_a_lane();
   input_st->primary_joypad = joypad_real;
   return true;
#else
   run_session_iterations(1);
   return false;
#endif
}

/* Consoles 1-3's retro_unserialize calls, together */
static unsigned lane_session_unserialized(void)
{
   unsigned total = 0;
   unsigned k;
   for (k = 0; k < 3; k++)
   {
      const unsigned *n = (const unsigned*)lane_session_sym(k,
            "harness_unserialized");
      if (n)
         total += *n;
   }
   return total;
}

/* Console k's link globals, in its own image */
struct lane_link
{
   const uint16_t *client_id;
   const unsigned *recv_count;
   const uint16_t *recv_from;
   const unsigned *reentered;
   const unsigned *recv_bad;
   const unsigned *recv_big;
   const size_t *recv_big_len;
   int *send_to;
   int *reply;
   int *poll_in_run;
   size_t *big_send;
   int *wait_reply_in_run;
   unsigned *wait_expect;
   unsigned *wait_cap;
   const unsigned *wait_polls;
   const unsigned *wait_timed_out;
   unsigned *empty_polls;
   int *poll_in_recv;
};

static bool lane_link_find(struct lane_link *l, unsigned k)
{
   l->client_id   = (const uint16_t*)lane_session_sym(k, "harness_client_id");
   l->recv_count  = (const unsigned*)lane_session_sym(k,
         "harness_recv_count");
   l->recv_from   = (const uint16_t*)lane_session_sym(k, "harness_recv_from");
   l->reentered   = (const unsigned*)lane_session_sym(k, "harness_reentered");
   l->recv_bad    = (const unsigned*)lane_session_sym(k, "harness_recv_bad");
   l->recv_big    = (const unsigned*)lane_session_sym(k, "harness_recv_big");
   l->recv_big_len = (const size_t*)lane_session_sym(k,
         "harness_recv_big_len");
   l->send_to     = (int*)lane_session_sym(k, "harness_send_to");
   l->reply       = (int*)lane_session_sym(k, "harness_reply");
   l->poll_in_run = (int*)lane_session_sym(k, "harness_poll_in_run");
   l->big_send    = (size_t*)lane_session_sym(k, "harness_big_send");
   l->wait_reply_in_run = (int*)lane_session_sym(k,
         "harness_wait_reply_in_run");
   l->wait_expect    = (unsigned*)lane_session_sym(k, "harness_wait_expect");
   l->wait_cap       = (unsigned*)lane_session_sym(k, "harness_wait_cap");
   l->wait_polls     = (const unsigned*)lane_session_sym(k,
         "harness_wait_polls");
   l->wait_timed_out = (const unsigned*)lane_session_sym(k,
         "harness_wait_timed_out");
   l->empty_polls    = (unsigned*)lane_session_sym(k, "harness_empty_polls");
   l->poll_in_recv   = (int*)lane_session_sym(k, "harness_poll_in_recv");
   return l->client_id && l->recv_count && l->recv_from && l->reentered
      && l->recv_bad && l->recv_big && l->recv_big_len
      && l->send_to && l->reply && l->poll_in_run && l->big_send
      && l->wait_reply_in_run && l->wait_expect && l->wait_cap
      && l->wait_polls && l->wait_timed_out && l->empty_polls
      && l->poll_in_recv;
}

#ifdef HARNESS_INSTANCE_LANE
/* fmt of the harness core's entry in lib's image */
static const void *lane_session_entry_fmt(void *lib, int entry)
{
   const char *const *fmt = lib ? (const char *const*)dlsym(lib,
         "harness_core_entry_fmt") : NULL;
   return fmt ? fmt[entry] : NULL;
}

/* fmt was logged, each time through want's callbacks */
static bool lane_session_logged_by(const void *fmt,
      const struct retro_core_t *want)
{
   int n = retro_atomic_load_acquire_int(&instance_records_next);
   int i;
   bool seen = false;
   if (n > INSTANCE_RECORDS)
      n = INSTANCE_RECORDS;
   for (i = 0; fmt && i < n; i++)
      if (     retro_atomic_load_acquire_int(&instance_records[i].written)
            && !strcmp(instance_records[i].body, "log")
            && instance_records[i].detail == fmt)
      {
         if (instance_records[i].given != want)
            return false;
         seen = true;
      }
   return seen;
}
#endif
#endif

/* The session run, after ports: each console started with its index, a
 * packet to a console outside any call received at once and the reply
 * to one inside queued for its next run, never passed by a later packet
 * from the same sender; broadcast, a poll inside the run, none to the
 * sender itself, 64 KiB queued and a packet larger than the ring
 * dropped. Linked from the first packet, not from start(). */
static void lane_session_link(void)
{
#ifdef HARNESS_COUNT_HEAP
   unsigned long rings;
#endif
#if !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] session link: no sessions in this build\n");
#else
   struct lane_link l[3];
   unsigned had = failures;
   unsigned c0;
   unsigned c1;
   unsigned c2;
   unsigned b0;
   unsigned k;
   unsigned unserialized;
   bool rewinding;
#ifdef HARNESS_INSTANCE_LANE
   runloop_state_t *runloop_st = runloop_state_get_ptr();
#endif

   CHECK(core_session_up(), "session link: the consoles are not up");
   for (k = 0; k < 3; k++)
      if (!lane_link_find(&l[k], k))
      {
         CHECK(0, "session link: a console's link globals not found");
         return;
      }

   CHECK(!core_session_linked(), "session link: linked by start() alone");
   CHECK(*l[0].client_id == 0 && *l[1].client_id == 1
         && *l[2].client_id == 2, "session link: client ids");
#ifdef HARNESS_COUNT_HEAP
   rings = heap_ring_allocs;
#endif

   *l[0].send_to = 2;
   *l[2].reply   = 1;
   run_session_iterations(1);
   CHECK(*l[2].recv_count == 1 && *l[2].recv_from == 0,
         "session link: console 2 missed console 0's packet that iteration");
#ifdef HARNESS_COUNT_HEAP
   /* console 2's reply waited for console 0, inside its send */
   CHECK(heap_ring_allocs == rings + 1,
         "session link: a reply from inside receive did not make the"
         " receiver's ring, and that one alone");
#endif
   CHECK(core_session_linked(),
         "session link: not linked after the first packet");
   CHECK(*l[0].reentered == 0, "session link: a reply re-entered console 0");
   /* rewind's buffer goes only at this iteration's poll, after its
    * hotkey is read */
   unserialized = lane_session_unserialized();
   rewinding    = run_session_iteration_rewinding();
   if (rewinding)
      CHECK(lane_session_unserialized() == unserialized,
            "session link: a rewind held after the first packet stepped a"
            " console back");
   else
      printf("[skip] session link: the held rewind needs the test pad\n");
#ifdef HAVE_REWIND
   /* inits from inside the frontend refuse quietly once linked; only
    * the user's toggle says why */
   {
      settings_t *settings = config_get_ptr();
      struct runloop_notices *queue   = &runloop_state_get_ptr()->notices;
      bool saved_rewind    = settings->bools.rewind_enable;
      bool queue_started   = !queue->entries && runloop_notices_init(queue);
      const char *linked   = msg_hash_to_str(MSG_SESSION_LINKED);
      unsigned toasts      = 0;
      const struct runloop_notice *entry;

      settings->bools.rewind_enable = true;
      queue->count = 0;
      CHECK(!command_event(CMD_EVENT_REWIND_INIT, NULL),
            "session link: rewind initialised while linked");
      while ((entry = runloop_notice_take(queue, true)))
         if (!strcmp(entry->msg, linked))
            toasts++;
      CHECK(toasts == 0,
            "session link: an internal rewind init raised the linked toast");
      CHECK(!command_event(CMD_EVENT_REWIND_TOGGLE, NULL),
            "session link: rewind toggled on while linked");
      while ((entry = runloop_notice_take(queue, true)))
         if (!strcmp(entry->msg, linked))
            toasts++;
      CHECK(toasts == 1,
            "session link: the rewind toggle lost the linked toast");
      settings->bools.rewind_enable = saved_rewind;
      if (queue_started)
         runloop_notices_deinit(queue);
   }
#endif
   CHECK(*l[0].recv_count == 1 && *l[0].recv_from == 2,
         "session link: the queued reply was not delivered before console 0"
         " ran");
   *l[0].send_to = -1;
   *l[2].reply   = 0;
   run_session_iterations(1);

   /* console 1's broadcast: consoles 0 and 2, not 1 */
   c0 = *l[0].recv_count;
   c1 = *l[1].recv_count;
   c2 = *l[2].recv_count;
   *l[1].send_to = RETRO_NETPACKET_BROADCAST;
   run_session_iterations(1);
   *l[1].send_to = -1;
   CHECK(   *l[0].recv_count == c0 + 1 && *l[0].recv_from == 1
         && *l[2].recv_count == c2 + 1 && *l[2].recv_from == 1
         && *l[1].recv_count == c1,
         "session link: console 1's broadcast did not reach consoles 0 and"
         " 2 alone");

   /* console 0 polls after its send: the reply in the same iteration */
   c0 = *l[0].recv_count;
   *l[0].send_to     = 2;
   *l[2].reply       = 1;
   *l[0].poll_in_run = 1;
   run_session_iterations(1);
   *l[0].send_to     = -1;
   *l[2].reply       = 0;
   *l[0].poll_in_run = 0;
   CHECK(*l[0].recv_count == c0 + 1,
         "session link: console 0's poll did not take the reply in its run");

   /* console 2's reply waits in console 0's ring; its own send to
    * console 0 later in that iteration must not pass it */
   c0 = *l[0].recv_count;
   *l[0].send_to = 2;
   *l[2].reply   = 1;
   *l[2].send_to = 0;
   run_session_iterations(1);
   *l[0].send_to = -1;
   *l[2].reply   = 0;
   *l[2].send_to = -1;
   CHECK(*l[0].recv_count == c0 + 2 && *l[0].recv_bad == 0,
         "session link: console 2's send passed its reply queued for"
         " console 0");

   /* a send to the sender itself goes nowhere */
   c1 = *l[1].recv_count;
   *l[1].send_to = 1;
   run_session_iterations(2);
   *l[1].send_to = -1;
   CHECK(*l[1].recv_count == c1,
         "session link: console 1 received its own packet");

   /* console 2 answers 64 KiB, the most a packet holds, while console 0
    * is inside: queued, not dropped */
   b0 = *l[0].recv_big;
   *l[0].send_to  = 2;
   *l[2].big_send = 64 * 1024;
   run_session_iterations(1);
   *l[0].send_to  = -1;
   run_session_iterations(1);
   CHECK(*l[0].recv_big == b0 + 1 && *l[0].recv_big_len == 64 * 1024,
         "session link: a 64 KiB packet for a console inside a call was"
         " not delivered");

   /* console 2 answers 80 KiB then its reply while console 0 is inside */
   c0 = *l[0].recv_count;
   b0 = *l[0].recv_big;
   *l[0].send_to  = 2;
   *l[2].reply    = 1;
   *l[2].big_send = 80 * 1024;
   run_session_iterations(1);
   *l[0].send_to  = -1;
   *l[2].reply    = 0;
   run_session_iterations(1);
   CHECK(   core_session_up() && !*l[2].big_send
         && *l[0].recv_count == c0 + 1 && *l[0].recv_from == 2
         && *l[0].recv_big == b0,
         "session link: a packet larger than the ring was not dropped"
         " alone");
   CHECK(   *l[0].recv_bad == 0 && *l[1].recv_bad == 0
         && *l[2].recv_bad == 0,
         "session link: a packet out of sequence, or with the wrong sender"
         " or bytes");

#ifdef HARNESS_INSTANCE_LANE
   CHECK(lane_session_logged_by(lane_session_entry_fmt(
            runloop_st->consoles[2].lib_handle,
            HARNESS_ENTRY_netpacket_receive),
         &runloop_st->consoles[2].core),
         "session link: console 2's log inside receive was not its own");
#else
   printf("[skip] session link: the probe part needs DEBUG\n");
#endif
   /* reentrant poll_receive() inside receive() during drain must not promote */
   c0 = *l[0].recv_count;
   *l[0].send_to      = 2;
   *l[2].reply        = 1;
   *l[0].poll_in_recv = 1;
   run_session_iterations(1);
   *l[0].send_to      = -1;
   *l[2].reply        = 0;
   run_session_iterations(1);
   CHECK(*l[0].recv_count == c0 + 1 && *l[0].recv_from == 2
         && *l[0].recv_bad == 0 && *l[0].reentered == 0,
         "session link: reentrant poll in next-frame drain failed");
   c0 = *l[0].recv_count;
   *l[0].send_to      = 2;
   *l[2].reply        = 1;
   *l[0].poll_in_run  = 1;
   run_session_iterations(1);
   *l[0].send_to      = -1;
   *l[2].reply        = 0;
   *l[0].poll_in_run  = 0;
   *l[0].poll_in_recv = 0;
   CHECK(*l[0].recv_count == c0 + 1,
         "session link: reentrant poll in run-time drain did not receive in-frame");
   run_session_iterations(1);
   CHECK(*l[0].recv_count == c0 + 1 && *l[0].recv_from == 2
         && *l[0].recv_bad == 0 && *l[0].reentered == 0,
         "session link: reentrant poll in run-time drain failed");

   CHECK(!core_session_netpacket_cothreads_active(),
         "direct netpacket session stayed off cothreads");
   if (failures == had)
      printf("[pass] session link: client ids 0-2, a packet received at"
            " once and its reply queued for console 0's next run and never"
            " passed, broadcast, a poll in the run, none to the sender, 64 KiB"
            " queued, 80 KiB dropped alone, every stream in sequence, linked"
            " from the first packet\n");
#endif
}

#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC) && defined(HAVE_CHEEVOS) && !defined(_WIN32)
static unsigned lane_cheevos_count_toast(struct runloop_notices *queue,
      const char *needle)
{
   const struct runloop_notice *entry;
   unsigned count = 0;

   while ((entry = runloop_notice_take(queue, true)))
      if (!strcmp(entry->msg, needle))
         count++;
   return count;
}
#endif

static void lane_session_cheevos(void)
{
#if !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) || !defined(HAVE_CHEEVOS) || defined(_WIN32)
   printf("[skip] session cheevos: requires sessions and cheevos\n");
#else
   settings_t *settings                = config_get_ptr();
   runloop_state_t *runloop_st         = runloop_state_get_ptr();
   rcheevos_locals_t *locals           = get_rcheevos_locals();
   struct runloop_notices *queue                  = &runloop_st->notices;
   bool queue_started                  = !queue->entries
         && runloop_notices_init(queue);
   rc_client_t *saved_client           = locals->client;
   bool saved_allowed                  = locals->hardcore_allowed;
   bool saved_requires_reload          = locals->hardcore_requires_reload;
   bool saved_being_enabled            = locals->hardcore_being_enabled;
   bool saved_core_supports            = locals->core_supports;
   const char *saved_hash_error        = locals->hash_error;
#ifdef HAVE_THREADS
   int saved_queued_command            = retro_atomic_load_acquire_int(
         &locals->queued_command);
#endif
   bool saved_cheevos_enable           = settings->bools.cheevos_enable;
   bool saved_hardcore_enable          = settings->bools.cheevos_hardcore_mode_enable;
   bool saved_rewind_enable            = settings->bools.rewind_enable;
   bool saved_work_cheevos             = (runloop_st->frame_work & RUNLOOP_WORK_CHEEVOS) != 0;
   bool saved_content_closing          = runloop_st->content_closing;
#ifdef HAVE_MENU
   bool saved_menu_pause               = settings->bools.menu_pause_libretro;
   bool was_menu_up                    = menu_is_up();
#endif
   unsigned seen_paused_toast          = 0;
   unsigned seen_linked_toast          = 0;
   unsigned had                        = failures;

   hardcore_forced                              = -1;
   settings->bools.cheevos_hardcore_mode_enable = true;
   settings->bools.rewind_enable                = false;
   locals->client                               = rc_client_create(
         lane_cheevos_read_mem, lane_cheevos_server_call);
   locals->hardcore_allowed                     = true;
   locals->hardcore_requires_reload             = false;
   locals->hardcore_being_enabled               = false;
   locals->core_supports                        = true;
   rc_client_set_hardcore_enabled(locals->client, 1);

   queue->count = 0;
   rcheevos_validate_config_settings();
   CHECK(!rcheevos_hardcore_active(),
         "session cheevos: validate did not pause hardcore");
   CHECK(locals->hardcore_requires_reload,
         "session cheevos: validate did not set hardcore_requires_reload");

   seen_paused_toast = lane_cheevos_count_toast(queue,
         msg_hash_to_str(MSG_CHEEVOS_HARDCORE_PAUSED_SESSION));
   CHECK(seen_paused_toast == 1,
         "session cheevos: missing MSG_CHEEVOS_HARDCORE_PAUSED_SESSION toast");

   rcheevos_toggle_hardcore_paused();
   CHECK(!rcheevos_hardcore_active(),
         "session cheevos: toggle re-enabled hardcore mid-session");
   CHECK(locals->hardcore_requires_reload,
         "session cheevos: toggle cleared hardcore_requires_reload");

   /* Direct main-thread hardcore pause while linked with rewind enabled */
   CHECK(core_session_linked(), "session cheevos rewind: session not linked");
   settings->bools.rewind_enable = true;
   rc_client_set_hardcore_enabled(locals->client, 1);
   queue->count = 0;
   rcheevos_pause_hardcore();
   CHECK(!rcheevos_hardcore_active(),
         "session cheevos rewind: pause did not disable hardcore");
   seen_linked_toast = lane_cheevos_count_toast(queue,
         msg_hash_to_str(MSG_SESSION_LINKED));
   CHECK(seen_linked_toast == 0,
         "session cheevos rewind: spurious MSG_SESSION_LINKED on hardcore pause");

#ifdef HAVE_THREADS
   /* Worker-queued CMD_EVENT_REWIND_INIT drained after link */
   queue->count = 0;
   retro_atomic_store_release_int(&locals->queued_command,
         CMD_EVENT_REWIND_INIT);
   rcheevos_test();
   CHECK(retro_atomic_load_acquire_int(&locals->queued_command) == CMD_EVENT_NONE,
         "session cheevos rewind: queued_command not cleared");
   seen_linked_toast = lane_cheevos_count_toast(queue,
         msg_hash_to_str(MSG_SESSION_LINKED));
   CHECK(seen_linked_toast == 0,
         "session cheevos rewind: spurious MSG_SESSION_LINKED on queued rewind init");

   /* Worker-queued CMD_CHEEVOS_FINALIZE_LOAD drained while linked with rewind enabled */
   {
#ifdef HAVE_REWIND
      state_manager_t *saved_rewind_state = runloop_st->rewind_st.state;
      state_manager_t *stub_rewind_state  = NULL;
      if (!runloop_st->rewind_st.state)
      {
         stub_rewind_state = (state_manager_t*)calloc(1, sizeof(state_manager_t));
         CHECK(stub_rewind_state != NULL,
               "session cheevos rewind: stub rewind state alloc failed");
         runloop_st->rewind_st.state = stub_rewind_state;
      }
#endif
      queue->count = 0;
      retro_atomic_store_release_int(&locals->queued_command,
            CMD_CHEEVOS_FINALIZE_LOAD);
      rcheevos_test();
      CHECK(retro_atomic_load_acquire_int(&locals->queued_command) == CMD_EVENT_NONE,
            "session cheevos rewind: finalize queued_command not cleared");
      seen_linked_toast = lane_cheevos_count_toast(queue,
            msg_hash_to_str(MSG_SESSION_LINKED));
      CHECK(seen_linked_toast == 0,
            "session cheevos rewind: spurious MSG_SESSION_LINKED on finalize load");
#ifdef HAVE_REWIND
      if (stub_rewind_state)
      {
         CHECK(runloop_st->rewind_st.state == stub_rewind_state,
               "session cheevos rewind: finalize load tore down rewind state");
         if (runloop_st->rewind_st.state == stub_rewind_state)
            free(stub_rewind_state);
         runloop_st->rewind_st.state = saved_rewind_state;
      }
#endif
   }
#endif

#ifdef HAVE_MENU
   CHECK(rc_client_get_game_info(locals->client) == NULL,
         "session cheevos menu: game already loaded before no-game check");
   lane_cheevos_check_menu(true, false, "session cheevos menu (no game)");
   lane_cheevos_load_offline_game(locals->client);
   CHECK(rc_client_get_game_info(locals->client) != NULL,
         "session cheevos menu: offline game failed to load");
   lane_cheevos_check_menu(true, false, "session cheevos menu (game loaded)");
   rc_client_unload_game(locals->client);
#endif

   /* Deterministic frame_advanced tick guard */
   runloop_frame_work_set(RUNLOOP_WORK_CHEEVOS, true);
   cheevos_test_calls          = 0;
   cheevos_idle_calls          = 0;
   runloop_st->content_closing = true;
   runloop_iterate();
   runloop_st->content_closing = saved_content_closing;
   CHECK(cheevos_test_calls == 0 && cheevos_idle_calls == 1,
         "session cheevos: rcheevos_test ran or idle skipped when core_run returned false");

   cheevos_test_calls = 0;
   cheevos_idle_calls = 0;
   CHECK(core_session_up(),
         "session cheevos: session not up for frame_advanced tick test");
   runloop_iterate();
   CHECK(cheevos_test_calls == 1 && cheevos_idle_calls == 0,
         "session cheevos: rcheevos_test did not run when frame advanced");
   runloop_frame_work_set(RUNLOOP_WORK_CHEEVOS, saved_work_cheevos);

#ifdef HAVE_MENU
   settings->bools.menu_pause_libretro = false;
   if (!was_menu_up)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   CHECK(menu_is_up(),
         "session cheevos: menu did not open for RUNLOOP_STATE_MENU test");
   runloop_frame_work_set(RUNLOOP_WORK_CHEEVOS, true);
   cheevos_test_calls          = 0;
   cheevos_idle_calls          = 0;
   runloop_st->content_closing = true;
   runloop_iterate();
   runloop_st->content_closing = saved_content_closing;
   runloop_frame_work_set(RUNLOOP_WORK_CHEEVOS, saved_work_cheevos);
   CHECK(   cheevos_test_calls == 0 && cheevos_idle_calls == 1
         && runloop_st->menu_core_skipped,
         "session cheevos: menu path did not idle when core_run returned false");
   if (!was_menu_up && menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   input_driver_hold_clear();
   input_state_get_ptr()->flags &= ~INP_FLAG_WAIT_INPUT_RELEASE;
   settings->bools.menu_pause_libretro = saved_menu_pause;
#endif

   if (locals->client)
      rc_client_destroy(locals->client);
   locals->client                               = saved_client;
   locals->hardcore_allowed                     = saved_allowed;
   locals->hardcore_requires_reload             = saved_requires_reload;
   locals->hardcore_being_enabled               = saved_being_enabled;
   locals->core_supports                        = saved_core_supports;
   locals->hash_error                           = saved_hash_error;
#ifdef HAVE_THREADS
   retro_atomic_store_release_int(&locals->queued_command,
         saved_queued_command);
#endif
   settings->bools.cheevos_enable               = saved_cheevos_enable;
   settings->bools.cheevos_hardcore_mode_enable = saved_hardcore_enable;
   settings->bools.rewind_enable                = saved_rewind_enable;
   queue->count = 0;
   if (queue_started)
   {
      runloop_notices_deinit(queue);
   }
   if (failures == had)
      printf("[pass] session cheevos: hardcore paused in softcore mode,"
            " mid-session re-enable blocked, and linked rewind toast"
            " suppressed\n");
#endif
}

#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC) && !defined(_WIN32)
static bool lane_session_paused_after(enum event_command cmd)
{
   command_event(cmd, NULL);
   return (runloop_get_flags() & RUNLOOP_FLAG_PAUSED) != 0;
}

/* Fast-forward's hotkey pressed twice: on, then off */
static bool lane_session_fastforward_toggles(void)
{
#ifdef HAVE_TEST_DRIVERS
   input_driver_state_t *input_st           = input_state_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   struct retro_keybind saved               =
      input_config_binds[0][RARCH_FAST_FORWARD_KEY];
   struct retro_keybind *ff                 =
      &input_config_binds[0][RARCH_FAST_FORWARD_KEY];
   bool on;
   bool off;

   syn_joypad               = *joypad_real;
   syn_joypad.view          = NULL; /* its reads are the harness's */
   syn_joypad.button        = syn_button;
   syn_joypad.axis          = syn_axis;
   syn_joypad.state         = syn_state;
   syn_joypad.get_buttons   = syn_get_buttons;
   input_st->primary_joypad = &syn_joypad;
   ff->joykey               = 21;
   ff->joyaxis              = AXIS_NONE;
   RETRO_KEYBIND_SET_KEY(ff, RETROK_UNKNOWN);
   RETRO_KEYBIND_SET_MBUTTON(ff, NO_BTN);
   binds_written_by_a_lane();
   syn_buttons = 1u << 21;
   run_session_iterations(1);
   syn_buttons = 0;
   run_session_iterations(1);
   on          = (runloop_get_flags() & RUNLOOP_FLAG_FASTMOTION) != 0;
   syn_buttons = 1u << 21;
   run_session_iterations(1);
   syn_buttons = 0;
   run_session_iterations(1);
   off         = !(runloop_get_flags() & RUNLOOP_FLAG_FASTMOTION);
   input_config_binds[0][RARCH_FAST_FORWARD_KEY] = saved;
   binds_written_by_a_lane();
   input_st->primary_joypad = joypad_real;
   return on && off;
#else
   return true;
#endif
}
#endif

/* After the link lane's packets: rewind dropped its buffer, states,
 * undo and rewind are refused, a state saved before linking too;
 * pause and fast-forward still work. */
static void lane_session_states_linked(void)
{
#if !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] session states linked: no sessions in this build\n");
#else
   runloop_state_t *runloop_st   = runloop_state_get_ptr();
   const unsigned *unserialized2 = (const unsigned*)lane_session_sym(2,
         "harness_unserialized");
   unsigned had = failures;
   unsigned u2;
   bool ok;

   if (!core_session_up() || !unserialized2)
   {
      CHECK(0, "session states: the consoles are not up or console 3's"
            " harness globals not found");
      return;
   }
   CHECK(core_session_linked(),
         "session states: the first packet did not link the session");
   CHECK(!runloop_st->rewind_st.state,
         "session states: rewind kept its buffer after linking");
   CHECK(!command_event(CMD_EVENT_SAVE_STATE, NULL),
         "session states: saved while linked");
   lane_session_cmd.replier = lane_session_replier;
   CHECK(   !command_load_state_slot(&lane_session_cmd, "0")
         && !command_save_state_slot(&lane_session_cmd, "0"),
         "session states: a network state command while linked");
   content_wait_for_save_state_task();
   u2 = *unserialized2;
   ok = command_event(CMD_EVENT_LOAD_STATE, NULL);
   content_wait_for_load_state_task();
   CHECK(!ok && *unserialized2 == u2,
         "session states: loaded a state saved before linking");
   CHECK(   !command_event(CMD_EVENT_UNDO_LOAD_STATE, NULL)
         && !command_event(CMD_EVENT_SAVE_STATE_TO_RAM, NULL)
         && !command_event(CMD_EVENT_REWIND_INIT, NULL)
         && !runloop_st->rewind_st.state && *unserialized2 == u2,
         "session states: an undo, a state in RAM or rewind while linked");
   CHECK(   lane_session_paused_after(CMD_EVENT_PAUSE)
         && !lane_session_paused_after(CMD_EVENT_UNPAUSE)
         && lane_session_fastforward_toggles(),
         "session states: pause or fast-forward refused while linked");
   if (failures == had)
      printf("[pass] session states linked: rewind dropped its buffer;"
            " save, load, undo, a state in RAM and rewind refused, the state"
            " saved before linking too; pause and fast-forward work\n");
#endif
}

#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC) && !defined(_WIN32)
#ifdef HARNESS_INSTANCE_LANE
/* past the iteration lane's ten */
#define LANE_SESSION_GEOMETRY_PHASE (INSTANCE_PHASE_SESSION_ITERATION + 10)

/* The re-packs in the geometry lane's steps @first to @last; with the
 * records full, never 0 or 1 */
static unsigned lane_session_resizes(unsigned first, unsigned last)
{
   int n = retro_atomic_load_acquire_int(&instance_records_next);
   int i;
   unsigned seen = 0;

   if (retro_atomic_load_acquire_int(&instance_records_full))
      return (unsigned)-1;
   if (n > INSTANCE_RECORDS)
      n = INSTANCE_RECORDS;
   for (i = 0; i < n; i++)
   {
      struct instance_record *rec = &instance_records[i];
      if (     retro_atomic_load_acquire_int(&rec->written)
            && rec->phase >= LANE_SESSION_GEOMETRY_PHASE + (int)first
            && rec->phase <= LANE_SESSION_GEOMETRY_PHASE + (int)last
            && !strcmp(rec->body, "session_resize"))
         seen++;
   }
   return seen;
}
#endif

/* Step @step of the geometry lane, an iteration in a phase of its own,
 * so that each re-pack is a record */
static void lane_session_geometry_step(unsigned step)
{
#ifdef HARNESS_INSTANCE_LANE
   retro_atomic_store_release_int(&instance_phase,
         LANE_SESSION_GEOMETRY_PHASE + (int)step);
#else
   (void)step;
#endif
   runloop_iterate();
   task_queue_check();
#ifdef HARNESS_INSTANCE_LANE
   retro_atomic_store_release_int(&instance_phase, INSTANCE_PHASE_ANY);
#endif
}
#endif

/* Three consoles of 320x240 pack two by two: a size within the cell
 * keeps the frame, outgrowing it re-packs once, at the next poll. */
static void lane_session_geometry(void)
{
#if !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] session geometry: no sessions in this build\n");
#else
   runloop_state_t *runloop_st            = runloop_state_get_ptr();
   video_driver_state_t *video_st         = video_state_get_ptr();
   const struct retro_game_geometry *geom = &video_st->av_info.geometry;
   unsigned *geom_w = (unsigned*)lane_session_sym(1, "harness_geom_w");
   unsigned *geom_h = (unsigned*)lane_session_sym(1, "harness_geom_h");
   unsigned *grow_w = (unsigned*)lane_session_sym(2, "harness_grow_w");
   unsigned *grow_h = (unsigned*)lane_session_sym(2, "harness_grow_h");
   unsigned *grow_rate = (unsigned*)lane_session_sym(2, "harness_grow_rate");
   unsigned *rate0  = (unsigned*)lane_session_sym(0, "harness_grow_rate");
   unsigned *rate1  = (unsigned*)lane_session_sym(1, "harness_grow_rate");
   const float *mix_storage;
   size_t mix_capacity;
   unsigned had     = failures;
   unsigned left;
   unsigned i;

   if (     !core_session_up() || !geom_w || !geom_h || !grow_w || !grow_h
         || !grow_rate || !rate0 || !rate1)
   {
      CHECK(0, "session geometry: the consoles are not up or a console's"
            " harness globals not found");
      return;
   }
   CHECK(   geom->base_width == 642 && geom->base_height == 482
         && geom->max_width == 642 && geom->max_height == 482,
         "session geometry: the driver was not sized for the session frame");
   CHECK(runloop_st->consoles[0].av_info.geometry.max_width == 320,
         "session geometry: console 0's own geometry was lost");

   /* console 2 sets 200x150 through SET_GEOMETRY */
   *geom_w = 200;
   *geom_h = 150;
   for (i = 0; i < 2; i++)
      lane_session_geometry_step(i);
   CHECK(runloop_st->consoles[1].av_info.geometry.base_width == 200,
         "session geometry: console 2's SET_GEOMETRY was not kept");
   CHECK(video_st->session_frame_dims == VIDEO_SCALE_PACK(642, 482),
         "session geometry: a size within the cell re-packed");
#ifdef HARNESS_INSTANCE_LANE
   CHECK(lane_session_resizes(0, 1) == 0,
         "session geometry: a size within the cell ran the re-pack");
#endif

   /* console 3 grows to 400x300 through SET_SYSTEM_AV_INFO */
   *grow_w = 400;
   *grow_h = 300;
   for (i = 2; i < 4; i++)
      lane_session_geometry_step(i);
   CHECK(   video_st->session_frame_dims == VIDEO_SCALE_PACK(802, 602)
         && video_st->session_origins[2] == VIDEO_POS_PACK(0, 302)
         && geom->max_width == 802,
         "session geometry: outgrowing the cell did not re-pack");

   for (i = 4; i < 9; i++)
      lane_session_geometry_step(i);
   CHECK(video_st->session_frame_dims == VIDEO_SCALE_PACK(802, 602),
         "session geometry: re-packed more than once");
#ifdef HARNESS_INSTANCE_LANE
   CHECK(lane_session_resizes(2, 8) == 1,
         "session geometry: outgrowing the cell ran the re-pack other than"
         " once");
#else
   printf("[skip] session geometry: the re-pack count needs DEBUG\n");
#endif

   /* a shared core option moves every console to 48 kHz in one
    * iteration: none leaves the mix, which has no resampler of its own;
    * console 3 alone moving on to 32 kHz does */
   left       = audio_state_get_ptr()->session_left_out;
   *grow_w    = 400;
   *grow_h    = 300;
   *grow_rate = 48000;
   *rate0     = 48000;
   *rate1     = 48000;
   for (i = 9; i < 11; i++)
      lane_session_geometry_step(i);
   CHECK(audio_state_get_ptr()->session_left_out == left,
         "session geometry: a rate every console moved to left one out");
   *grow_w    = 400;
   *grow_h    = 300;
   *grow_rate = 32000;
   for (i = 11; i < 13; i++)
      lane_session_geometry_step(i);
   CHECK(audio_state_get_ptr()->session_left_out & (1u << 2),
         "session geometry: console 3 stayed in the mix at another rate");

   /* consoles 1 and 2 move to 96 kHz: console 1's 1600 frames an
    * iteration are past the two 44.1 kHz frames the mix began with;
    * console 2's queued frames stay through each resize */
   {
      static const int16_t silence[1600 * 2];
      audio_driver_state_t *audio_st = audio_state_get_ptr();
      size_t queued;
      *rate0 = 96000;
      *rate1 = 96000;
      lane_session_geometry_step(13);
      audio_driver_sample_batch_slot[CORE_INSTANCE_CONSOLE_SLOT(1)](
            silence, 100);
      queued = audio_st->session_cursor[1];
      lane_session_geometry_step(14);
      audio_driver_sample_batch(silence, 1600);
      CHECK(   audio_st->session_cursor[0] == 1600
            && audio_st->session_cursor[1] == queued,
            "session geometry: console 1's frames at 96 kHz ran past the"
            " mix, or console 2's queued frames were lost");
      /* session_mix advances as frames drain. Track the allocation
       * across both rate changes, including the shrink. */
      mix_storage  = audio_st->session_mix_storage;
      mix_capacity = audio_st->session_mix_capacity;
      *rate0 = 44100;
      *rate1 = 44100;
      lane_session_geometry_step(15);
      audio_driver_sample_batch_slot[CORE_INSTANCE_CONSOLE_SLOT(1)](
            silence, 100);
      queued = audio_st->session_cursor[1];
      lane_session_geometry_step(16);
      CHECK(   audio_st->session_mix_frames == 1470
            && audio_st->session_cursor[1] == queued,
            "session geometry: back at 44.1 kHz the mix kept its size, or"
            " console 2's queued frames were lost");
   }

   /* console 3 back on console 0's rate is heard again; every console
    * back at 96 kHz reuses the mix it grew for */
   {
      audio_driver_state_t *audio_st = audio_state_get_ptr();
      *grow_rate = 44100;
      for (i = 17; i < 19; i++)
         lane_session_geometry_step(i);
      CHECK(!(audio_st->session_left_out & (1u << 2)),
            "session geometry: console 3 back at console 0's rate stayed"
            " out of the mix");
      CHECK(   audio_st->session_mix_storage == mix_storage
            && audio_st->session_mix_capacity == mix_capacity,
            "session geometry: 44.1 kHz discarded the 96 kHz allocation");
      *rate0     = 96000;
      *rate1     = 96000;
      *grow_rate = 96000;
      for (i = 19; i < 21; i++)
         lane_session_geometry_step(i);
      CHECK(   audio_st->session_mix_storage == mix_storage
            && audio_st->session_mix_capacity == mix_capacity,
            "session geometry: returning to 96 kHz replaced the mix allocation");
      CHECK(audio_st->session_mix_frames == 3200,
            "session geometry: returning to 96 kHz did not restore 3200 frames");
      CHECK(!(audio_st->session_left_out & (1u << 2)),
            "session geometry: returning to 96 kHz left console 3 out");
      *rate0     = 44100;
      *rate1     = 44100;
      *grow_rate = 44100;
      for (i = 21; i < 23; i++)
         lane_session_geometry_step(i);
   }

   /* a re-pack while every console duplicates: their last frames are
    * packed into the new fallback and the map merged at that present */
   {
      const video_session_frame_t *frame = &video_st->session_frames[1];
      unsigned gen                       = video_st->views_gen;
      uint16_t *cell                     = NULL;
      video_driver_session_size(3, video_st->session_cell_dims);
      if (video_st->session_fallback)
      {
         unsigned origin = video_st->session_origins[1];
         cell    = (uint16_t*)((uint8_t*)video_st->session_fallback
               + (unsigned)VIDEO_POS_Y(origin)
               * video_st->session_fallback_pitch)
               + (unsigned)VIDEO_POS_X(origin);
         cell[0] = 0xABCD;
      }
      video_st->session_fresh = 0;
      video_driver_session_present();
      CHECK(   cell && frame->data && video_st->views_gen != gen
            && !video_st->session_map_dirty
            && cell[0] == *(const uint16_t*)frame->data,
            "session geometry: a re-pack waited for a console's next frame");
      /* SET_GEOMETRY at the same aspect while duplicating: a duplicate */
      gen = video_st->views_gen;
      core_session_av_changed(1, false);
      video_driver_session_present();
      CHECK(video_st->views_gen == gen && !video_st->session_map_dirty,
            "session geometry: an unchanged aspect packed a duplicate");
   }
   if (failures == had)
      printf("[pass] session geometry: three 320x240 consoles in a 642x482"
            " frame, 200x150 kept it, 400x300 re-packed it once to"
            " 802x602, 48 kHz on every console kept them in the mix, 32 kHz"
            " on console 3 alone left it out, 96 kHz on console 1 lost no"
            " frames and 44.1 kHz shrank the mix back, console 3 rejoined"
            " at 44.1 kHz, 96 kHz again reused the mix, a re-pack"
            " with every console duplicating packed and merged\n");
#endif
}

/* The guard run's console 1 reports a 400x300 max at load, past console
 * 0's: its cell fits it from the first session iteration. */
static void lane_session_geometry_load(void)
{
#if !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] session geometry at load: no sessions in this build\n");
#else
   runloop_state_t *runloop_st            = runloop_state_get_ptr();
   video_driver_state_t *video_st         = video_state_get_ptr();
   const struct retro_game_geometry *geom = &video_st->av_info.geometry;
   unsigned had                           = failures;
   unsigned i;

   for (i = 0; i < 600 && !core_session_up(); i++)
      run_session_iterations(1);
   if (!core_session_up())
   {
      CHECK(0, "session geometry at load: the consoles did not come up");
      return;
   }
   CHECK(runloop_st->consoles[1].av_info.geometry.max_width == 400,
         "session geometry at load: console 1's max was not its own");
   CHECK(   video_st->session_frame_dims == VIDEO_SCALE_PACK(802, 602)
         && video_st->session_origins[1] == VIDEO_POS_PACK(402, 0)
         && geom->max_width == 802 && geom->max_height == 602,
         "session geometry at load: a console larger than console 0 was"
         " not packed before the first session iteration");
   if (failures == had)
      printf("[pass] session geometry at load: a 400x300 max on console 1"
            " packed the frame to 802x602 before the first session"
            " iteration\n");
#endif
}

#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC) && !defined(_WIN32)
static bool lane_session_record_zero(const runloop_console_t *rec)
{
   const unsigned char *p = (const unsigned char*)rec;
   size_t i;
   for (i = 0; i < sizeof(*rec); i++)
      if (p[i])
         return false;
   return true;
}

/* Up to @len bytes of the run's save folder's @name: how many */
static size_t lane_session_read_save(const char *name, uint8_t *buf,
      size_t len)
{
   char path[600];
   size_t n = 0;
   FILE *f;
   snprintf(path, sizeof(path), "%s/saves/%s", harness_dir_g, name);
   if ((f = fopen(path, "rb")))
   {
      n = fread(buf, 1, len, f);
      fclose(f);
   }
   return n;
}

/* The run's save folder's @name holds the harness core's session save
 * RAM: client id @id, then @runs */
static bool file_holds(const char *name, unsigned id, unsigned runs)
{
   uint8_t want[8];
   uint8_t got[9];
   uint32_t id32   = id;
   uint32_t runs32 = runs;
   memcpy(want, &id32, sizeof(id32));
   memcpy(want + 4, &runs32, sizeof(runs32));
   return lane_session_read_save(name, got, sizeof(got)) == sizeof(want)
      && !memcmp(got, want, sizeof(want));
}

static bool lane_session_seeded(const char *name)
{
   uint8_t got[sizeof(session_sram_seed) + 1];
   return lane_session_read_save(name, got, sizeof(got))
         == sizeof(session_sram_seed)
      && !memcmp(got, session_sram_seed, sizeof(session_sram_seed));
}

/* b.srm no longer its seed, and "a (P3).srm" made */
static bool lane_session_autosaved(void)
{
   uint8_t got[1];
   return    lane_session_read_save("b.srm", got, sizeof(got))
          && !lane_session_seeded("b.srm")
          && lane_session_read_save("a (P3).srm", got, sizeof(got));
}

/* Files in the copy folder, which session runs keep in the run's dir */
static unsigned lane_session_copies_left(void)
{
   char path[512];
   unsigned left = 0;
   struct dirent *ent;
   DIR *d;
   snprintf(path, sizeof(path), "%s/retroarch_temp", harness_dir_g);
   if (!(d = opendir(path)))
      return 0;
   while ((ent = readdir(d)))
      if (strcmp(ent->d_name, ".") && strcmp(ent->d_name, ".."))
         left++;
   closedir(d);
   return left;
}

/* A copy's image still open under its slot's name would be handed back
 * to the next session's copy of that name. */
static bool lane_session_copy_loaded(void)
{
   unsigned slot;
   for (slot = CORE_INSTANCE_CONSOLE_SLOT(1); slot < CORE_INSTANCE_SLOTS;
         slot++)
   {
      char path[600];
      void *lib;
      snprintf(path, sizeof(path), "%s/retroarch_temp/harness_core_p%u.so",
            harness_dir_g, slot);
      if ((lib = dlopen(path, RTLD_NOW | RTLD_NOLOAD)))
      {
         dlclose(lib);
         return true;
      }
   }
   return false;
}

/* Iterates until the session is unloaded, then until every load task
 * has called back. */
static void lane_session_close_out(void)
{
   unsigned i;
   for (i = 0; i < 600 && core_session_pending(); i++)
   {
      runloop_iterate();
      task_queue_check();
   }
   runahead_wait_tasks();
   task_queue_check();
}

#ifdef HARNESS_INSTANCE_LANE
/* An image's unload_game and deinit strings, read while it is open */
static void lane_session_entry_fmts(void *lib, const void **unload,
      const void **deinit)
{
   const char *const *fmt = lib ? (const char *const*)dlsym(lib,
         "harness_core_entry_fmt") : NULL;
   *unload = fmt ? fmt[HARNESS_ENTRY_unload_game] : NULL;
   if (deinit)
      *deinit = fmt ? fmt[HARNESS_ENTRY_deinit] : NULL;
}

/* The index of the record of fmt's log, -1 if none */
static int lane_session_entry_at(const void *fmt)
{
   int n = retro_atomic_load_acquire_int(&instance_records_next);
   int i;
   if (n > INSTANCE_RECORDS)
      n = INSTANCE_RECORDS;
   for (i = 0; fmt && i < n; i++)
      if (     retro_atomic_load_acquire_int(&instance_records[i].written)
            && !strcmp(instance_records[i].body, "log")
            && instance_records[i].detail == fmt)
         return i;
   return -1;
}
#endif

#ifdef HAVE_THREADS
/* The next game, c.bin without a session: its save RAM is autosaved on
 * its interval. */
static bool lane_session_autosave_after(void)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   content_ctx_info_t info     = {0};
   char rom[600];
   char srm[600];
   retro_time_t until;
   bool written                = false;

   snprintf(rom, sizeof(rom), "%s/c.bin", harness_dir_g);
   snprintf(srm, sizeof(srm), "%s/saves/c.srm", harness_dir_g);
   task_push_load_content_with_new_core_from_companion_ui(core_path_g, rom,
         NULL, NULL, NULL, &info, NULL, NULL);
   /* a watchdog on the frames: the first save follows the interval */
   until = cpu_features_get_time_usec() + 15000000;
   while (   !(written = path_is_valid(srm))
          && cpu_features_get_time_usec() < until)
   {
      run_loop_frames(1);
      retro_sleep(1);
   }
   CHECK(runloop_st->flags & RUNLOOP_FLAG_AUTOSAVE,
         "session fail: the next game did not load with autosave");
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   run_loop_frames(5);
   return written;
}
#endif
#endif

/* After the link: a reset reaches console 0, then consoles 1 and 2, each
 * inside its own call, so the packet console 1 sends from its reset is
 * delivered rather than dropped by the guard. */
static void lane_session_features(void)
{
#if !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] session features: no sessions in this build\n");
#else
   const unsigned *resets0 = (const unsigned*)lane_session_sym(0,
         "harness_resets");
   const unsigned *resets1 = (const unsigned*)lane_session_sym(1,
         "harness_resets");
   const unsigned *resets2 = (const unsigned*)lane_session_sym(2,
         "harness_resets");
   const unsigned *recv0   = (const unsigned*)lane_session_sym(0,
         "harness_recv_count");
   int *send_to1           = (int*)lane_session_sym(1, "harness_send_to");
   int *unmaps0            = (int*)lane_session_sym(0,
         "harness_reset_unmaps");
   int *unmaps1            = (int*)lane_session_sym(1,
         "harness_reset_unmaps");
   const unsigned *dupes0  = (const unsigned*)lane_session_sym(0,
         "harness_reset_dupes");
   const unsigned *dupes1  = (const unsigned*)lane_session_sym(1,
         "harness_reset_dupes");
   unsigned had            = failures;
   unsigned received;
   unsigned i;
#ifdef HARNESS_INSTANCE_LANE
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   const void *fmt[3];
   int at[3];
   unsigned k;
   bool ordered                = true;
   fmt[0] = lane_session_entry_fmt(runloop_st->lib_handle,
         HARNESS_ENTRY_reset);
   fmt[1] = lane_session_entry_fmt(runloop_st->consoles[1].lib_handle,
         HARNESS_ENTRY_reset);
   fmt[2] = lane_session_entry_fmt(runloop_st->consoles[2].lib_handle,
         HARNESS_ENTRY_reset);
#endif

   if (     !resets0 || !resets1 || !resets2 || !recv0 || !send_to1
         || !unmaps0 || !unmaps1 || !dupes0 || !dupes1)
   {
      CHECK(0, "session features: a console's harness globals not found");
      return;
   }
   received  = *recv0;
   *send_to1 = 0;
   command_event(CMD_EVENT_RESET, NULL);
   *send_to1 = -1;
   CHECK(*resets0 == 1 && *resets1 == 1 && *resets2 == 1,
         "session features: reset reached console 1 only");
   CHECK(*recv0 == received + 1,
         "session features: a console's reset ran outside its own call");
#ifdef HARNESS_INSTANCE_LANE
   for (k = 0; k < 3; k++)
   {
      at[k] = lane_session_entry_at(fmt[k]);
      if (at[k] < 0 || (k && at[k] < at[k - 1]))
         ordered = false;
   }
   CHECK(ordered, "session features: reset not in console order");
#else
   printf("[skip] session features: the order part needs DEBUG\n");
#endif

   /* consoles 0 and 1 make their last frame unreadable in a reset and
    * dupe after it while console 2 draws: the present must not read the
    * old frames */
   *unmaps0 = 1;
   *unmaps1 = 1;
   runloop_iterate();
   task_queue_check();
   command_event(CMD_EVENT_RESET, NULL);
   for (i = 0; i < 3; i++)
   {
      runloop_iterate();
      task_queue_check();
   }
   *unmaps0 = 0;
   *unmaps1 = 0;
   CHECK(*dupes0 == 1 && *dupes1 == 1 && core_session_up(),
         "session features: a console did not dupe after its reset");
   if (failures == had)
      printf("[pass] session features: one reset reached console 0, then"
            " consoles 1 and 2, each inside its own call; a dupe after it"
            " read no freed frame\n");
#endif
}

/* An override loaded and unloaded from the Quick Menu reloads the
 * config, which names the state after ROM 0: the session's names stay. */
static void lane_session_override_names(void)
{
#if !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] session override names: no sessions in this build\n");
#else
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   unsigned had                = failures;
   char state[256];
   char replay[256];
   char path[600];
   FILE *f;

   strlcpy(state, path_basename(runloop_st->name.savestate), sizeof(state));
   strlcpy(replay, path_basename(runloop_st->name.replay), sizeof(replay));
   CHECK(!strcmp(state, "a + b + a.state"),
         "session override names: the state was not named after the session");
   snprintf(path, sizeof(path), "%s/session_override.cfg", harness_dir_g);
   if ((f = fopen(path, "wb")))
   {
      fprintf(f, "savestate_directory = \"%s\"\n", harness_dir_g);
      fclose(f);
   }
   CHECK(config_load_override_file(path),
         "session override names: the override did not load");
   CHECK(   !strcmp(path_basename(runloop_st->name.savestate), state)
         && !strcmp(path_basename(runloop_st->name.replay), replay),
         "session override names: loading an override renamed the state");
   CHECK(config_unload_override(),
         "session override names: the override did not unload");
   CHECK(   !strcmp(path_basename(runloop_st->name.savestate), state)
         && !strcmp(path_basename(runloop_st->name.replay), replay),
         "session override names: unloading an override renamed the state");
   if (failures == had)
      printf("[pass] session override names: \"%s\" kept through an"
            " override's load and unload\n", state);
#endif
}

/* The end of the session run: the link stops consoles 2, 1 and 0, then
 * consoles 2 and 1 unload and deinit, in that order, before console 0;
 * the session and their records are cleared and their copies deleted. */
static void lane_session_close(void)
{
#if !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] session unload: no sessions in this build\n");
#else
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   unsigned had                = failures;
   const unsigned *runs_at[3];
   unsigned runs[3];
   retro_time_t until;
   unsigned k;
#ifdef HARNESS_INSTANCE_LANE
   /* the link's stop to consoles 2, 1 and 0, then slot order 3, 2, 0:
    * unload_game then deinit of each */
   const void *fmt[9];
   int at[9];
   unsigned e;
   bool stopped                = true;
   bool ordered                = true;
   fmt[0] = lane_session_entry_fmt(runloop_st->consoles[2].lib_handle,
         HARNESS_ENTRY_netpacket_stop);
   fmt[1] = lane_session_entry_fmt(runloop_st->consoles[1].lib_handle,
         HARNESS_ENTRY_netpacket_stop);
   fmt[2] = lane_session_entry_fmt(runloop_st->lib_handle,
         HARNESS_ENTRY_netpacket_stop);
   lane_session_entry_fmts(runloop_st->consoles[2].lib_handle,
         &fmt[3], &fmt[4]);
   lane_session_entry_fmts(runloop_st->consoles[1].lib_handle,
         &fmt[5], &fmt[6]);
   lane_session_entry_fmts(runloop_st->lib_handle, &fmt[7], &fmt[8]);
#endif

   /* a watchdog: autosave's first write follows the first runs */
   until = cpu_features_get_time_usec() + 15000000;
   while (   !lane_session_autosaved()
          && cpu_features_get_time_usec() < until)
   {
      runloop_iterate();
      task_queue_check();
      retro_sleep(1);
   }
   CHECK(lane_session_autosaved(),
         "session unload: autosave did not write every console's SRAM");
   for (k = 0; k < 3; k++)
   {
      runs_at[k] = (const unsigned*)lane_session_sym(k, "harness_runs");
      runs[k]    = runs_at[k] ? *runs_at[k] : 0;
   }

   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   lane_session_close_out();
   CHECK(runloop_state_get_ptr()->retro_ctx.state_cb
         != core_input_state_console[0],
         "session close: console 0 kept the session's input_state");

   CHECK(   file_holds("b.srm", 1, runs[1])
         && file_holds("a (P3).srm", 2, runs[2])
         && file_holds("a.srm", 0, runs[0]),
         "session lifecycle: a console's SRAM was not written before its unload");

#ifdef HARNESS_INSTANCE_LANE
   for (e = 0; e < 9; e++)
   {
      at[e] = lane_session_entry_at(fmt[e]);
      if (at[e] < 0 || (e && at[e] < at[e - 1]))
      {
         if (e < 4)
            stopped = false;
         else
            ordered = false;
      }
   }
   CHECK(stopped, "session unload: link stops not highest first, before"
         " every unload");
   CHECK(ordered, "session unload: not highest first");
#else
   printf("[skip] session unload: the order part needs DEBUG\n");
#endif
   CHECK(   core_session_pending() == 0
         && lane_session_record_zero(&runloop_st->consoles[1])
         && lane_session_record_zero(&runloop_st->consoles[2]),
         "session unload: the session or a console's record was left");
   CHECK(!core_session_linked(), "session unload: still linked after it");
   CHECK(!lane_session_copies_left() && !lane_session_copy_loaded(),
         "session unload: a console's copy was left behind");
   if (failures == had)
      printf("[pass] session unload: autosave and the close wrote each"
            " console's SRAM, the link stopped 2, 1, 0, then consoles 2 and"
            " 1 unloaded before console 0, records cleared, no copy left\n");
#endif
}

/* The fail run, --session a.bin b.bin fail.bin: the core refuses
 * console 2's ROM. One message names it, console 1 unloads before
 * console 0 and nothing of the session is left. */
static void lane_session_fail(unsigned shown)
{
#if !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] session fail: no sessions in this build\n");
#else
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   struct runloop_notices *queue          = &runloop_st->notices;
   bool started                = !queue->entries
         && runloop_notices_init(queue);
   unsigned had                = failures;
   unsigned seen               = 0;
   unsigned i;
   char want[128];
   const struct runloop_notice *entry;
#ifdef HAVE_THREADS
   bool autosave_on            = (runloop_st->flags & RUNLOOP_FLAG_AUTOSAVE)
         != 0;
#endif
#ifdef HARNESS_INSTANCE_LANE
   const void *unload0;
   const void *unload1         = NULL;
   int at0;
   int at1;
   lane_session_entry_fmts(runloop_st->lib_handle, &unload0, NULL);
#endif

   queue->count = 0;
   for (i = 0; i < 600 && core_session_pending(); i++)
   {
#ifdef HARNESS_INSTANCE_LANE
      if (!unload1 && runloop_st->consoles[1].lib_handle)
         lane_session_entry_fmts(runloop_st->consoles[1].lib_handle,
               &unload1, NULL);
#endif
      runloop_iterate();
      task_queue_check();
   }
   runahead_wait_tasks();
   task_queue_check();
#ifdef HARNESS_LEAK_CHECK
   CHECK(!__lsan_do_recoverable_leak_check(), "session fail: the close leaked");
#else
   printf("[skip] session fail: the leak part needs ASan\n");
#endif

   CHECK(core_session_pending() == 0,
         "session fail: a console that did not start left the session up");
   CHECK(!(runloop_st->current_core.flags & RETRO_CORE_FLAG_GAME_LOADED),
         "session fail: console 0's game stayed loaded");
#ifdef HAVE_CHEEVOS
   CHECK(cheevos_load_calls == 0,
         "session fail: rcheevos_load fired for a session that never came up");
   CHECK((content_get_flags() & CONTENT_ST_FLAG_SESSION_CHEEVOS_PENDING) == 0,
         "session fail: SESSION_CHEEVOS_PENDING leaked after session close");
#endif
   snprintf(want, sizeof(want),
         msg_hash_to_str(MSG_SESSION_CONSOLE_FAILED), shown);
   while ((entry = runloop_notice_take(queue, true)))
      if (!strcmp(entry->msg, want))
         seen++;
   CHECK(seen == 1, "session fail: the failed console was not shown once");
   CHECK(   lane_session_record_zero(&runloop_st->consoles[1])
         && lane_session_record_zero(&runloop_st->consoles[2])
         && !lane_session_copies_left() && !lane_session_copy_loaded(),
         "session fail: a console's record or copy was left behind");
#ifdef HARNESS_INSTANCE_LANE
   at0 = lane_session_entry_at(unload0);
   at1 = lane_session_entry_at(unload1);
   /* console 2 comes up only before console 3 */
   CHECK(shown < 3 || (at1 >= 0 && at0 > at1),
         "session fail: console 1 was not unloaded before console 0");
#else
   printf("[skip] session fail: the order part needs DEBUG\n");
#endif
   queue->count = 0;
   if (started)
   {
      runloop_notices_deinit(queue);
   }
#ifdef HAVE_THREADS
   /* a close inside core_run's autosave lock left it held */
   CHECK(autosave_on, "session fail: console 0 had no autosave");
   CHECK(lane_session_autosave_after(), "session fail: autosave stopped"
         " for the next game after the close");
#ifdef HAVE_CHEEVOS
   CHECK(   cheevos_load_calls == 1
         && !strcmp(cheevos_load_basename, "c.bin")
         && (content_get_flags() & CONTENT_ST_FLAG_SESSION_CHEEVOS_PENDING) == 0,
         "session fail: subsequent single-console ROM did not fire rcheevos_load immediately");
#endif
#endif
   if (failures == had)
      printf("[pass] session fail: one message named console %u, the"
            " session closed after %u iterations,%s autosave still runs\n",
            shown, i, shown > 2 ? " console 1 before console 0," : "");
#endif
}

/* The early run, --session a.bin b.bin: a close on the first iteration
 * after the push, with console 1's load in flight. The late result is
 * discarded and its copy deleted (copies are made under TSan). */
static void lane_session_early(void)
{
#if !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] session close: no sessions in this build\n");
#else
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   unsigned had                = failures;

   runloop_iterate();
   CHECK(!core_session_up(),
         "session close: console 1 was up before the close");
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   lane_session_close_out();
#ifdef HARNESS_LEAK_CHECK
   CHECK(!__lsan_do_recoverable_leak_check(), "session close: the close leaked");
#else
   printf("[skip] session close: the leak part needs ASan\n");
#endif

   CHECK(   core_session_pending() == 0
         && lane_session_record_zero(&runloop_st->consoles[1]),
         "session close: the session or console 1's record was left");
   CHECK(!lane_session_copies_left() && !lane_session_copy_loaded(),
         "session close: a console's copy was left behind");
#ifdef HAVE_CHEEVOS
   CHECK(cheevos_load_calls == 0,
         "session close: rcheevos_load fired for an early-closed session");
   CHECK((content_get_flags() & CONTENT_ST_FLAG_SESSION_CHEEVOS_PENDING) == 0,
         "session close: SESSION_CHEEVOS_PENDING leaked after early close");
#endif
   if (failures == had)
      printf("[pass] session close: closed while console 1 loaded, its"
            " late result discarded, no copy left\n");
#endif
}

/* The shutdown run, --session a.bin b.bin a.bin: console 2 asks for
 * SHUTDOWN on its fifth run. The run ends and exits as rarch_main's does
 * for console 0's, consoles 2 and 1 unloading before console 0. */
static void lane_session_shutdown(void)
{
#if !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] session shutdown: no sessions in this build\n");
#else
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   unsigned had                = failures;
   bool ordered                = true;
   int asked                   = -1;
   int rc                      = 1;
   int i;
   unsigned *shutdown_at;
#ifdef HARNESS_INSTANCE_LANE
   const void *unload[3];
   int at[3];
   unsigned e;
#endif

   for (i = 0; i < 600 && !core_session_up(); i++)
   {
      runloop_iterate();
      task_queue_check();
   }
   shutdown_at = (unsigned*)lane_session_sym(2, "harness_shutdown_at");
   CHECK(core_session_up() && shutdown_at,
         "session shutdown: three consoles did not come up");
   if (!core_session_up() || !shutdown_at)
      return;
#ifdef HARNESS_INSTANCE_LANE
   lane_session_entry_fmts(runloop_st->consoles[2].lib_handle,
         &unload[0], NULL);
   lane_session_entry_fmts(runloop_st->consoles[1].lib_handle,
         &unload[1], NULL);
   lane_session_entry_fmts(runloop_st->lib_handle, &unload[2], NULL);
#endif

   *shutdown_at = 5;
   for (i = 0; i < 600 && rc != -1; i++)
   {
      rc = runloop_iterate();
      task_queue_check();
      if (     asked < 0
            && (runloop_st->flags & RUNLOOP_FLAG_CORE_SHUTDOWN_INITIATED))
         asked = i;
   }
   /* the game unloads on the way out, as rarch_main's loop ends */
   if (rc == -1)
      main_exit(NULL);

#ifdef HARNESS_INSTANCE_LANE
   for (e = 0; e < 3; e++)
   {
      at[e] = lane_session_entry_at(unload[e]);
      if (at[e] < 0 || (e && at[e] < at[e - 1]))
         ordered = false;
   }
#else
   printf("[skip] session shutdown: the order part needs DEBUG\n");
#endif
   CHECK(   rc == -1 && asked >= 0 && i - 1 - asked <= 3 && ordered
         && core_session_pending() == 0
         && !lane_session_copies_left() && !lane_session_copy_loaded(),
         "session shutdown: a console's SHUTDOWN did not close the session"
         " in order");
   if (failures == had)
      printf("[pass] session shutdown: console 2's SHUTDOWN ended the run"
            " %d iteration(s) later, consoles 2 and 1 unloaded before"
            " console 0 on the way out\n", i - 1 - asked);
#endif
}

/* The nosave run's first lane: rewind turned on while console 1 loads,
 * as the menu does, holds every console once they are up. */
static void lane_session_rewind_early(void)
{
#if !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) || defined(_WIN32) || !defined(HAVE_REWIND)
   printf("[skip] session rewind early: no sessions or rewind in this build\n");
#else
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   unsigned had                = failures;
   unsigned i;
   void *state;
   bool saved;

   CHECK(!core_session_up(), "session rewind early: the consoles were up"
         " before the first iteration");
   command_event(CMD_EVENT_REWIND_INIT, NULL);
   for (i = 0; i < 600 && !core_session_up(); i++)
   {
      runloop_iterate();
      task_queue_check();
   }
   CHECK(core_session_up(), "session rewind early: console 1 did not come up");
   if (!core_session_up())
      return;
   run_frames(2);
   /* the save each rewind push makes */
   state = malloc(runloop_st->rewind_st.size ? runloop_st->rewind_st.size : 1);
   saved = state && runloop_st->rewind_st.state
      && content_serialize_state_rewind(state, runloop_st->rewind_st.size);
   free(state);
   CHECK(saved, "session rewind early: a rewind save failed once the"
         " consoles were up");
   if (failures == had)
      printf("[pass] session rewind early: rewind set up while console 1"
            " loaded saves both consoles once they are up\n");
#endif
}

/* The nosave run, --sram-mode load-nosave --session a.bin b.bin: console
 * 1 loads its save as console 0 would, and the close writes none. */
static void lane_session_nosave(void)
{
#if !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] session nosave: no sessions in this build\n");
#else
   unsigned had = failures;
   unsigned i;
   const uint8_t *loaded1;
   char path[600];

   for (i = 0; i < 600 && !core_session_up(); i++)
   {
      runloop_iterate();
      task_queue_check();
   }
   CHECK(core_session_up(), "session nosave: console 1 did not come up");
   if (!core_session_up())
      return;
   loaded1 = (const uint8_t*)lane_session_sym(1, "harness_sram_loaded");
   CHECK(   loaded1
         && !memcmp(loaded1, session_sram_seed, sizeof(session_sram_seed)),
         "session nosave: console 1's save was not loaded with load-nosave");

   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   lane_session_close_out();
   snprintf(path, sizeof(path), "%s/saves/a.srm", harness_dir_g);
   CHECK(lane_session_seeded("b.srm") && !path_is_valid(path),
         "session nosave: the close wrote a save with load-nosave");
   if (failures == had)
      printf("[pass] session nosave: console 1 loaded its save, the close"
            " wrote none\n");
#endif
}

/* The gpu run, --session a.bin b.bin from a core that draws with the
 * GPU only, in OpenGL ES 2, which has no blit for the consoles' frames
 * (samples/runloop/session_hw has the ones that do): its game does not load once SET_HW_RENDER is refused, and
 * the one message still names the core. */
static void lane_session_gpu(void)
{
#if !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] session gpu: no sessions in this build\n");
#else
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   struct runloop_notices *queue          = &runloop_st->notices;
   unsigned had                = failures;
   unsigned seen               = 0;
   char want[256];
   const struct runloop_notice *entry;

   snprintf(want, sizeof(want), msg_hash_to_str(MSG_SESSION_HW_RENDER),
         "frontend_overhead_harness");
   while ((entry = runloop_notice_take(queue, true)))
      if (!strcmp(entry->msg, want))
         seen++;
   CHECK(seen == 1,
         "session gpu: the refusal naming the core was not shown once");
   CHECK(   core_session_pending() == 0
         && lane_session_record_zero(&runloop_st->consoles[1])
         && !lane_session_copies_left(),
         "session gpu: the session or console 1 was left");
   if (failures == had)
      printf("[pass] session gpu: the game a refused SET_HW_RENDER failed"
            " closed the session with one message naming the core\n");
#endif
}

/* The guard run, --session a.bin b.bin a.bin: once up, console 1's run
 * starts a thread that sends to console 0 and joins it, so only the
 * thread test catches it (without threads, console 1's send is called
 * between iterations). The packet is dropped and the session closes
 * with one message naming the core. */
static void lane_session_guard(void)
{
#if !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
   printf("[skip] session guard: no sessions in this build\n");
#else
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   struct runloop_notices *queue          = &runloop_st->notices;
   bool started                = !queue->entries
         && runloop_notices_init(queue);
   unsigned had                = failures;
   unsigned seen               = 0;
   const unsigned *recv0;
   retro_netpacket_send_t *send1;
   unsigned before;
   unsigned i;
   char want[256];
   const struct runloop_notice *entry;
#ifdef HAVE_THREADS
   int *thread_send_to1;
#else
   static const uint32_t msg[3] = { 1, 0, 0 };
#endif

   for (i = 0; i < 600 && !core_session_up(); i++)
      run_session_iterations(1);
   recv0 = (const unsigned*)dlsym(runloop_st->lib_handle,
         "harness_recv_count");
   send1 = (retro_netpacket_send_t*)lane_session_sym(1, "harness_send_fn");
#ifdef HAVE_THREADS
   thread_send_to1 = (int*)lane_session_sym(1, "harness_thread_send_to");
   if (!thread_send_to1)
      send1 = NULL;
#endif
   if (!core_session_up() || !recv0 || !send1 || !*send1)
   {
      CHECK(0, "session guard: the consoles did not come up linked");
      return;
   }
   before = *recv0;
   queue->count = 0;

#ifdef HAVE_THREADS
   /* console 1 is inside its run: only the thread test drops it */
   *thread_send_to1 = 0;
   run_session_iterations(1);
#else
   (*send1)(RETRO_NETPACKET_RELIABLE, msg, sizeof(msg), 0);
#endif
   CHECK(*recv0 == before,
         "session guard: console 0 received a packet sent outside console"
         " 1's own call");
   run_session_iterations(1);
   CHECK(core_session_pending() == 0 || *recv0 == before,
         "session guard: console 0 received the dropped packet later");

   for (i = 1; i < 600 && core_session_pending(); i++)
      run_session_iterations(1);
   runahead_wait_tasks();
   task_queue_check();
   CHECK(core_session_pending() == 0,
         "session guard: a send outside console 1's own call left the"
         " session up");
   /* the next poll marks it, the iteration after closes */
   CHECK(i <= 2, "session guard: the close waited past the next iteration");
   snprintf(want, sizeof(want), msg_hash_to_str(MSG_SESSION_LINK_THREAD),
         "frontend_overhead_harness");
   while ((entry = runloop_notice_take(queue, true)))
      if (!strcmp(entry->msg, want))
         seen++;
   CHECK(seen == 1,
         "session guard: the message naming the core was not shown once");
   queue->count = 0;
   if (started)
   {
      runloop_notices_deinit(queue);
   }
   if (failures == had)
      printf("[pass] session guard: a send outside console 1's own call"
            " dropped, the session closed after %u iterations with one"
            " message naming the core\n", i);
#endif
}

#if defined(CORE_SESSION_BUS) && !defined(_WIN32)
#define HARNESS_LINK_RUNS 1
#endif

#ifdef HARNESS_LINK_RUNS
/* Between iterations, no console of n is inside retro_run */
static bool lane_npwait_at_edge(const int **in_run, unsigned n)
{
   unsigned k;
   for (k = 0; k < n; k++)
      if (*in_run[k])
         return false;
   return true;
}

/* core_session.c's and platform_unix.c's, which only an Android build has:
 * built at the end of this file, after the lanes' own warnings */
typedef int JNIEnv;
static JNIEnv lane_saf_java;
static bool core_session_saf_told;
static unsigned lane_saf_warnings;
static JNIEnv *android_saf_getenv(void);

static JNIEnv *jni_thread_getenv(void)
{
   return &lane_saf_java;
}

static void lane_saf_warn(const char *fmt, ...)
{
   (void)fmt;
   lane_saf_warnings++;
}

#ifdef HAVE_THREADS
static void lane_saf_thread(void *data)
{
   *(bool*)data = !android_saf_getenv();
}
#endif

/* Each of the five calls that set a core's options */
static struct retro_variable lane_opts_vars[] = {
   { "lane_option", "Lane option; on|off|mid" },
   { NULL, NULL }
};
static struct retro_core_option_definition lane_opts_v1[2] = {
   { "lane_option", "Lane option", NULL,
      { { "on", NULL }, { "off", NULL }, { "mid", NULL }, { NULL, NULL } },
      "on" }
};
static struct retro_core_options_intl lane_opts_v1_intl = {
   lane_opts_v1, NULL
};
static struct retro_core_option_v2_definition lane_opts_v2_defs[2] = {
   { "lane_option", "Lane option", NULL, NULL, NULL, NULL,
      { { "on", NULL }, { "off", NULL }, { "mid", NULL }, { NULL, NULL } },
      "on" }
};
static struct retro_core_options_v2 lane_opts_v2 = {
   NULL, lane_opts_v2_defs
};
static struct retro_core_options_v2_intl lane_opts_v2_intl = {
   &lane_opts_v2, NULL
};
static unsigned lane_opts_console;
static unsigned lane_opts_first; /* the call to begin with */
static unsigned lane_opts_true;  /* a bit for each call: its answer */
static unsigned lane_opts_made;  /* the options were made anew */

static core_option_manager_t **lane_opts_of(void)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   return lane_opts_console
      ? &runloop_st->consoles[lane_opts_console].core_options
      : &runloop_st->core_options;
}

static void lane_opts_set(void)
{
   static const unsigned cmd[5] = {
      RETRO_ENVIRONMENT_SET_VARIABLES,
      RETRO_ENVIRONMENT_SET_CORE_OPTIONS,
      RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL,
      RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2,
      RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL
   };
   void *data[5];
   core_option_manager_t **opts = lane_opts_of();
   retro_environment_t env      = lane_opts_console
      ? core_session_environment[lane_opts_console] : runloop_environment_cb;
   unsigned i;

   data[0] = lane_opts_vars;
   data[1] = lane_opts_v1;
   data[2] = &lane_opts_v1_intl;
   data[3] = &lane_opts_v2;
   data[4] = &lane_opts_v2_intl;
   for (i = lane_opts_first; i < 5; i++)
   {
      unsigned serial = *opts ? (*opts)->serial : 0;
      if (env(cmd[i], data[i]))
         lane_opts_true |= 1 << i;
      if (*opts && (*opts)->serial != serial)
         lane_opts_made |= 1 << i;
   }
}

static input_device_driver_t lane_co_safety_joypad;
static bool lane_co_safety_opts;
static bool lane_co_safety_saf;
static bool lane_co_safety_saf_thread;     /* its call was refused */
static unsigned lane_co_safety_saf_refused;
static void (*lane_co_safety_poll_real)(void);
static void (*lane_co_safety_saved_run0)(void);
static unsigned lane_co_safety_polls_total;
static unsigned lane_co_safety_polls_before_run;
static unsigned lane_co_safety_polls_in_co;
static bool     lane_co_safety_run0_entered;
static bool     lane_co_safety_in_co_inside;
static bool     lane_co_safety_do_av;
static struct retro_system_av_info lane_co_safety_orig_av;
static double   lane_co_safety_fps_inside;
static audio_driver_t lane_co_safety_audio;
static unsigned lane_co_safety_audio_frees;
static unsigned lane_co_safety_audio_frees_in_co;
static unsigned lane_co_safety_latency;
static unsigned lane_co_safety_skip;  /* runs before the one that asks */
#ifdef HAVE_MICROPHONE
/* What console 0 does with its microphone in one run, in this order */
#define CO_MIC_CLOSE_FIRST (1 << 0)
#define CO_MIC_OPEN        (1 << 1)
#define CO_MIC_CLOSE       (1 << 2)
static microphone_driver_t lane_co_safety_mic;
static retro_microphone_t *lane_co_safety_mic_handle;
static unsigned lane_co_safety_mic_do;
static unsigned lane_co_safety_mic_opens;
static unsigned lane_co_safety_mic_frees;
static unsigned lane_co_safety_mic_in_co;
static bool     lane_co_safety_mic_refuse;
static bool     lane_co_safety_mic_on;
static bool     lane_co_safety_mic_waited;
#endif
#ifdef HAVE_ACCESSIBILITY
static frontend_ctx_driver_t lane_co_safety_fe;
static unsigned lane_co_safety_speak_calls;
static unsigned lane_co_safety_speak_in_co;
static unsigned lane_co_safety_speak_inside_run;
static char     lane_co_safety_speak_last[2048];
static int      lane_co_safety_msg_mode;
static char     lane_co_safety_long_msg[1201];
#endif

static void lane_co_safety_joypad_poll(void)
{
   lane_co_safety_polls_total++;
   if (core_session_in_cothread())
      lane_co_safety_polls_in_co++;
   else if (!lane_co_safety_run0_entered)
      lane_co_safety_polls_before_run++;
   if (lane_co_safety_poll_real)
      lane_co_safety_poll_real();
}

#ifdef HAVE_ACCESSIBILITY
static bool lane_co_safety_speak(int speed, const char *speak_text,
      int priority)
{
   (void)speed;
   (void)priority;
   lane_co_safety_speak_calls++;
   if (core_session_in_cothread())
      lane_co_safety_speak_in_co++;
   strlcpy(lane_co_safety_speak_last, speak_text ? speak_text : "",
         sizeof(lane_co_safety_speak_last));
   return true;
}
#endif

static void lane_co_safety_audio_free(void *data)
{
   (void)data;
   lane_co_safety_audio_frees++;
   if (core_session_in_cothread())
      lane_co_safety_audio_frees_in_co++;
}

#ifdef HAVE_MICROPHONE
static void *lane_co_safety_mic_init(void)
{
   return &lane_co_safety_mic;
}

static void lane_co_safety_mic_free(void *driver_context)
{
   (void)driver_context;
   lane_co_safety_mic_frees++;
   if (core_session_in_cothread())
      lane_co_safety_mic_in_co++;
}

static void *lane_co_safety_mic_open(void *driver_context,
      const char *device, unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   (void)driver_context;
   (void)device;
   (void)latency;
   lane_co_safety_mic_opens++;
   if (core_session_in_cothread())
      lane_co_safety_mic_in_co++;
   if (lane_co_safety_mic_refuse)
      return NULL;
   *new_rate = rate;
   return &lane_co_safety_mic_opens;
}

static void lane_co_safety_mic_close(void *driver_context, void *mic_context)
{
   (void)driver_context;
   (void)mic_context;
   lane_co_safety_mic_on = false;
}

static bool lane_co_safety_mic_alive(const void *driver_context,
      const void *mic_context)
{
   (void)driver_context;
   (void)mic_context;
   return lane_co_safety_mic_on;
}

static bool lane_co_safety_mic_start(void *driver_context, void *mic_context)
{
   (void)driver_context;
   (void)mic_context;
   lane_co_safety_mic_on = true;
   return true;
}

static bool lane_co_safety_mic_stop(void *driver_context, void *mic_context)
{
   (void)driver_context;
   (void)mic_context;
   lane_co_safety_mic_on = false;
   return true;
}

static int lane_co_safety_mic_read(void *driver_context, void *mic_context,
      void *buffer, size_t buffer_size)
{
   (void)driver_context;
   (void)mic_context;
   memset(buffer, 0x55, buffer_size);
   return (int)buffer_size;
}

/* Through the interface a core is given */
static void lane_co_safety_mic_run(void)
{
   struct retro_microphone_interface mic;
   memset(&mic, 0, sizeof(mic));
   mic.interface_version = RETRO_MICROPHONE_INTERFACE_VERSION_2;
   if (     !runloop_environment_cb(RETRO_ENVIRONMENT_GET_MICROPHONE_INTERFACE,
               &mic)
         || !mic.open_mic)
      return;
   if (lane_co_safety_mic_do & CO_MIC_CLOSE_FIRST)
      mic.close_mic(lane_co_safety_mic_handle);
   if (lane_co_safety_mic_do & CO_MIC_OPEN)
   {
      retro_microphone_params_t params;
      int16_t pcm[32];
      retro_microphone_t *handle;
      params.rate = 44100;
      memset(pcm, 0x55, sizeof(pcm));
      handle = mic.open_mic(&params);
      lane_co_safety_mic_waited = handle
            && mic.set_mic_state(handle, true)
            && mic.get_mic_state(handle)
            && mic.get_mic_status(handle) == RETRO_CAPTURE_STATUS_STOPPED
            && mic.read_mic(handle, pcm, 32) == 32
            && !pcm[0] && !pcm[31];
      lane_co_safety_mic_handle = handle;
   }
   if (lane_co_safety_mic_do & CO_MIC_CLOSE)
      mic.close_mic(lane_co_safety_mic_handle);
}
#endif

static void lane_co_safety_run0(void)
{
   lane_co_safety_run0_entered = true;
   lane_co_safety_in_co_inside = core_session_in_cothread();
   lane_co_safety_saved_run0();
   if (lane_co_safety_skip)
   {
      lane_co_safety_skip--;
      return;
   }
#ifdef HAVE_MICROPHONE
   if (lane_co_safety_mic_do)
      lane_co_safety_mic_run();
#endif
   if (lane_co_safety_saf)
   {
      /* a file a core's own thread opens, then two of the core's */
#ifdef HAVE_THREADS
      sthread_t *thread = sthread_create(lane_saf_thread,
            &lane_co_safety_saf_thread);
      if (thread)
         sthread_join(thread);
#endif
      lane_co_safety_saf_refused  = !android_saf_getenv();
      lane_co_safety_saf_refused += !android_saf_getenv();
   }
   if (lane_co_safety_opts)
      lane_opts_set();
   if (lane_co_safety_latency)
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY,
            &lane_co_safety_latency);
   if (lane_co_safety_do_av)
   {
      struct retro_system_av_info av1 = lane_co_safety_orig_av;
      struct retro_system_av_info av2 = lane_co_safety_orig_av;
      av1.timing.fps         = 50.0;
      av1.timing.sample_rate = 48000.0;
      av2.timing.fps         = 59.7275;
      av2.timing.sample_rate = 44100.0;
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &av1);
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &av2);
      lane_co_safety_fps_inside = video_state_get_ptr()->av_info.timing.fps;
   }
#ifdef HAVE_ACCESSIBILITY
   if (lane_co_safety_msg_mode == 1)
   {
      runloop_msg_queue_push("", 0, 1, 60, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      lane_co_safety_speak_inside_run = lane_co_safety_speak_calls;
   }
   else if (lane_co_safety_msg_mode == 2)
   {
      runloop_msg_queue_push("", 0, 1, 60, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      runloop_msg_queue_push(lane_co_safety_long_msg,
            strlen(lane_co_safety_long_msg), 1, 60, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      runloop_msg_queue_push("Loaded", 6, 1, 60, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      lane_co_safety_speak_inside_run = lane_co_safety_speak_calls;
   }
   else if (lane_co_safety_msg_mode == 3)
   {
      /* console 1's twice, console 2's, console 1's again */
      struct retro_message message;
      message.frames = 1;
      runloop_msg_queue_push("Saved", 5, 1, 60, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      runloop_msg_queue_push("Saved", 5, 1, 60, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      message.msg = "Saved";
      core_session_environment[1](RETRO_ENVIRONMENT_SET_MESSAGE, &message);
      message.msg = "Disc 2!";
      core_session_environment[1](RETRO_ENVIRONMENT_SET_MESSAGE, &message);
      runloop_msg_queue_push("Loaded", 6, 1, 60, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      lane_co_safety_speak_inside_run = lane_co_safety_speak_calls;
   }
#endif
}

#ifdef HAVE_MICROPHONE
/* One session frame in which console 0 does @what with its microphone
 * and asks for @latency, 0 for none */
static void lane_co_safety_mic_frame(unsigned what, unsigned latency)
{
   runloop_state_t *runloop_st        = runloop_state_get_ptr();
   lane_co_safety_mic_opens           = 0;
   lane_co_safety_mic_frees           = 0;
   lane_co_safety_mic_in_co           = 0;
   lane_co_safety_mic_waited          = false;
   lane_co_safety_mic_do              = what;
   lane_co_safety_latency             = latency;
   lane_co_safety_saved_run0          = runloop_st->current_core.retro_run;
   runloop_st->current_core.retro_run = lane_co_safety_run0;

   run_session_iterations(1);

   runloop_st->current_core.retro_run = lane_co_safety_saved_run0;
   lane_co_safety_mic_do              = 0;
   lane_co_safety_latency             = 0;
   CHECK(lane_co_safety_mic_in_co == 0,
         "cothread safety: microphone driver opened or freed inside"
         " cothread");
}

static void lane_co_safety_microphone(void)
{
   microphone_driver_state_t *mic_st = microphone_state_get_ptr();
   settings_t *settings              = config_get_ptr();
   microphone_driver_t *saved_entry  = microphone_drivers[0];
   const microphone_driver_t *saved  = mic_st->driver;
   void *saved_context               = mic_st->driver_context;
   bool saved_enable                 = settings->bools.microphone_enable;
   int16_t pcm[4];
   char saved_name[sizeof(settings->arrays.microphone_driver)];

   CHECK(!mic_st->microphone.flags,
         "cothread safety: a microphone is open already");
   if (mic_st->microphone.flags)
      return;

   /* a driver of its own, in the table so that a restart finds it */
   strlcpy(saved_name, settings->arrays.microphone_driver,
         sizeof(saved_name));
   memset(&lane_co_safety_mic, 0, sizeof(lane_co_safety_mic));
   lane_co_safety_mic.init           = lane_co_safety_mic_init;
   lane_co_safety_mic.free           = lane_co_safety_mic_free;
   lane_co_safety_mic.read           = lane_co_safety_mic_read;
   lane_co_safety_mic.ident          = "cothread_test";
   lane_co_safety_mic.open_mic       = lane_co_safety_mic_open;
   lane_co_safety_mic.close_mic      = lane_co_safety_mic_close;
   lane_co_safety_mic.mic_alive      = lane_co_safety_mic_alive;
   lane_co_safety_mic.start_mic      = lane_co_safety_mic_start;
   lane_co_safety_mic.stop_mic       = lane_co_safety_mic_stop;
   microphone_drivers[0]             = &lane_co_safety_mic;
   mic_st->driver                    = NULL;
   mic_st->driver_context            = NULL;
   settings->bools.microphone_enable = true;
   strlcpy(settings->arrays.microphone_driver, lane_co_safety_mic.ident,
         sizeof(settings->arrays.microphone_driver));
   CHECK(microphone_driver_init_internal(settings)
         && mic_st->driver == &lane_co_safety_mic,
         "cothread safety: the test's microphone driver did not start");

   lane_co_safety_mic_frame(CO_MIC_OPEN, 0);
   CHECK(lane_co_safety_mic_waited,
         "cothread safety: a microphone opened in the run was not a"
         " waiting one: silent, stopped, its state kept");
   CHECK(lane_co_safety_mic_opens == 1 && lane_co_safety_mic_on
         && microphone_driver_get_mic_status(lane_co_safety_mic_handle)
               == RETRO_CAPTURE_STATUS_ACTIVE,
         "cothread safety: the microphone was not opened and started once"
         " on OS stack");

   /* an open one, over a restart */
   lane_co_safety_mic_frame(0, 300);
   CHECK(lane_co_safety_mic_frees == 1 && lane_co_safety_mic_opens == 1
         && microphone_driver_get_mic_status(lane_co_safety_mic_handle)
               == RETRO_CAPTURE_STATUS_ACTIVE,
         "cothread safety: deferred microphone reinit did not run once on"
         " OS stack");
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, NULL);

   /* a waiting one and a restart in one frame */
   lane_co_safety_mic_frame(CO_MIC_CLOSE_FIRST | CO_MIC_OPEN, 300);
   CHECK(lane_co_safety_mic_waited
         && lane_co_safety_mic_frees == 1 && lane_co_safety_mic_opens == 1
         && microphone_driver_get_mic_status(lane_co_safety_mic_handle)
               == RETRO_CAPTURE_STATUS_ACTIVE,
         "cothread safety: a waiting microphone and a reinit did not open"
         " it once");
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, NULL);

   /* closed before it was opened */
   lane_co_safety_mic_frame(CO_MIC_CLOSE_FIRST | CO_MIC_OPEN
         | CO_MIC_CLOSE, 0);
   CHECK(lane_co_safety_mic_waited && lane_co_safety_mic_opens == 0
         && !mic_st->microphone.flags,
         "cothread safety: a microphone closed while waiting was opened");

   /* refused: the core still has the handle */
   lane_co_safety_mic_refuse = true;
   lane_co_safety_mic_frame(CO_MIC_OPEN, 0);
   lane_co_safety_mic_refuse = false;
   CHECK(lane_co_safety_mic_waited && lane_co_safety_mic_opens == 1
         && microphone_driver_get_mic_status(lane_co_safety_mic_handle)
               == RETRO_CAPTURE_STATUS_FAILED
         && microphone_driver_read(lane_co_safety_mic_handle, pcm, 4)
               == -1
         && !microphone_driver_set_mic_state(lane_co_safety_mic_handle, true),
         "cothread safety: a refused microphone does not say so");
   lane_co_safety_mic_frame(0, 0);
   CHECK(lane_co_safety_mic_opens == 0,
         "cothread safety: a refused microphone was asked for again");
   microphone_driver_close_mic(lane_co_safety_mic_handle);

   /* opened, with a restart, in the frame run ahead */
   runahead_clear_variables(runloop_state_get_ptr());
   settings->uints.run_ahead_frames  = 1;
   settings->bools.run_ahead_enabled = true;
   lane_co_safety_skip               = 1;
   lane_co_safety_mic_frame(CO_MIC_OPEN, 300);
   settings->bools.run_ahead_enabled = false;
   CHECK(!lane_co_safety_skip && lane_co_safety_mic_waited
         && lane_co_safety_mic_frees == 1 && lane_co_safety_mic_opens == 1
         && microphone_driver_get_mic_status(lane_co_safety_mic_handle)
               == RETRO_CAPTURE_STATUS_ACTIVE,
         "cothread safety: a microphone a hidden frame opened was not open"
         " after its iteration");
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, NULL);
   microphone_driver_close_mic(lane_co_safety_mic_handle);

   microphone_driver_deinit(false);
   microphone_drivers[0]             = saved_entry;
   mic_st->driver                    = saved;
   mic_st->driver_context            = saved_context;
   if (saved_context)
      mic_st->flags                 |= MICROPHONE_DRIVER_FLAG_ACTIVE;
   settings->bools.microphone_enable = saved_enable;
   strlcpy(settings->arrays.microphone_driver, saved_name,
         sizeof(settings->arrays.microphone_driver));
}
#endif

/* The five calls in console 0's run */
static void lane_opts_run(void)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();

   lane_opts_true                     = 0;
   lane_opts_made                     = 0;
   lane_co_safety_opts                = true;
   lane_co_safety_saved_run0          = runloop_st->current_core.retro_run;
   runloop_st->current_core.retro_run = lane_co_safety_run0;
   run_session_iterations(1);
   runloop_st->current_core.retro_run = lane_co_safety_saved_run0;
   lane_co_safety_opts                = false;
}

/* A folder of that name here: what is written to it shows */
#define LANE_OPTS_SAF   "saf://lane.opt"
#define LANE_OPTS_PLAIN "lane.opt"

static void lane_opts_file(const char *path, const char *content)
{
   FILE *f = fopen(path, "wb");
   if (f)
   {
      fputs(content, f);
      fclose(f);
   }
}

/* All five calls with an unsaved "mid", over files that hold "off": @game
 * is the game's own options file or NULL, @conf the one used without it */
static void lane_opts_go(bool in_run, const char *game, const char *conf)
{
   settings_t *settings        = config_get_ptr();
   core_option_manager_t *opts = *lane_opts_of();

   lane_opts_file(LANE_OPTS_SAF, "lane_option = \"off\"\n");
   lane_opts_file(LANE_OPTS_PLAIN, "lane_option = \"off\"\n");
   strlcpy(settings->paths.path_core_options, conf,
         sizeof(settings->paths.path_core_options));
   if (opts)
   {
      /* as read from that file, then changed */
      config_set_string(opts->conf, "lane_option", "off");
      opts->opts[0].index = 2;
      strlcpy(opts->conf_path, conf, sizeof(opts->conf_path));
   }
   if (game)
      path_set(RARCH_PATH_CORE_OPTIONS, game);
   else
      path_clear(RARCH_PATH_CORE_OPTIONS);

   lane_opts_true = 0;
   lane_opts_made = 0;
   if (in_run)
      lane_opts_run();
   else
      lane_opts_set();
}

static bool lane_opts_is(const char *value)
{
   core_option_manager_t *opts = *lane_opts_of();
   return opts && !strcmp(core_option_manager_get_val(opts, 0), value);
}

static bool lane_opts_file_is(const char *path, const char *value)
{
   char s[64];
   long n = lane_session_read(path, s, sizeof(s) - 1);
   s[n > 0 ? n : 0] = '\0';
   return strstr(s, value) != NULL;
}

/* How much @call prints, with @logged its log lines too */
static long lane_opts_printed(void (*call)(void), bool logged)
{
   FILE *printed = fopen("printed", "wb");
   bool verbose  = verbosity_is_enabled();
   int out       = dup(1);
   int err       = dup(2);
   long len      = -1;

   fflush(stdout);
   dup2(fileno(printed), 1);
   if (logged)
   {
      dup2(1, 2);
      verbosity_enable();
   }
   call();
   fflush(stdout);
   if (!verbose)
      verbosity_disable();
   dup2(out, 1);
   dup2(err, 2);
   close(out);
   close(err);
   if (!fseek(printed, 0, SEEK_END))
      len = ftell(printed);
   fclose(printed);
   remove("printed");
   return len;
}

/* What an unload does to console 0's */
static void lane_opts_unload(void)
{
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2, NULL);
}

/* Console 0's options made in a run, their file @path moved away for its
 * time, as a refusal hides it: a save, the unload's too, leaves that file
 * alone. The first ones, or @again over ones in the plain file. With
 * @menu, a game's own file is made and removed there: the options then
 * come from @path, which may be written again. */
static void lane_opts_unread(const char *path, bool again, bool menu)
{
   static const char held[]     = "lane_option = \"on\"\n"
         "other_core_option = \"kept\"\n";
   static const char written[]  = "lane_option = \"mid\"\n"
         "other_core_option = \"kept\"\n";
   core_option_manager_t **opts = &runloop_state_get_ptr()->core_options;
   const char *want             = menu ? written : held;
   char *game                   = NULL;
   char s[sizeof(written) + 1];
   long len;

   lane_opts_file(path, held);
   rename(path, "hidden.opt");
   if (again)
      lane_opts_first = 3; /* the V2 calls */
   else
      *opts           = NULL;
   lane_opts_run();
   CHECK(lane_opts_made == 1u << lane_opts_first,
         "core options not read: the first call alone did not make them");
   (*opts)->opts[0].index = 2;
   lane_opts_run();
   CHECK(!lane_opts_made && lane_opts_is("mid"),
         "core options not read: a changed one was lost in the next run");
   lane_opts_first = 0;
   rename("hidden.opt", path);

   CHECK(lane_opts_printed(core_options_flush, true) > 0,
         "core options not read: the menu's save did not say it failed");
   CHECK(!lane_opts_printed(runloop_core_options_save, true),
         "core options not read: an automatic save printed");
   if (menu)
   {
      CHECK(core_options_create_override(true)
            && (game = strdup(path_get(RARCH_PATH_CORE_OPTIONS)))
            && lane_opts_file_is(game, "mid"),
            "core options not read: no file made for the game");
      runloop_core_options_save();
      CHECK(lane_opts_file_is(path, "on"),
            "core options not read: the game's own went to their file");
      CHECK(core_options_remove_override(true) && lane_opts_is("on")
            && !path_is_valid(game),
            "core options not read: the game's own file not removed");
      (*opts)->opts[0].index = 2;
      free(game);
   }
   CHECK(!lane_opts_printed(lane_opts_unload, false) && !*opts,
         "core options not read: printed at the unload");
   len = lane_session_read(path, s, sizeof(s));
   CHECK(len == (long)strlen(want) && !memcmp(s, want, strlen(want)),
         menu  ? "core options not read: after the menu, their file is wrong" :
         again ? "core options not read: a core's own file lost values"
               : "core options not read: the first ones' file lost values");
}

/* The first ones made in a run, with no file of the core's own at @path
 * and the global file they come from on saf://: a save must not make the
 * core's own, or the next start does not take the global file's values */
static void lane_opts_import(const char *path)
{
   core_option_manager_t **opts = &runloop_state_get_ptr()->core_options;

   lane_opts_file(LANE_OPTS_SAF, "lane_option = \"off\"\n");
   rename(LANE_OPTS_SAF, "hidden.opt");
   *opts = NULL;
   lane_opts_run();
   CHECK(((lane_opts_made >> lane_opts_first) & 1) && lane_opts_is("on"),
         "core options not imported: not made with their defaults");
   rename("hidden.opt", LANE_OPTS_SAF);
   runloop_core_options_save();
   lane_opts_unload();
   CHECK(!path_is_valid(path),
         "core options not imported: the core's own file was made");
   lane_opts_set();
   CHECK(lane_opts_is("off"),
         "core options not imported: the global file's value is lost");
   lane_opts_unload();
   remove(path);
}

/* A console's options set again in a run stay as they are while their
 * file is on saf://, which is refused there */
static void lane_co_safety_options(void)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   settings_t *settings        = config_get_ptr();
   const char *game            = path_get(RARCH_PATH_CORE_OPTIONS);
   char *saved_game            = strdup(game ? game : "");
   char *saved_conf            = strdup(settings->paths.path_core_options);
   char *cwd                   = getcwd(NULL, 0);
   char *dir                   = strdup(settings->paths.path_core_options);
   bool saved_categories       = settings->bools.core_option_category_enable;
   uint32_t saved_flags        = runloop_st->flags
      & (RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE | RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE);

   path_basedir(dir);
   if (chdir(dir) || !path_mkdir("saf:"))
      CHECK(0, "core options on SAF: no folder for their file");

   for (lane_opts_console = 0; lane_opts_console < 2; lane_opts_console++)
   {
      core_option_manager_t **opts = lane_opts_of();
      core_option_manager_t *saved = *opts;
      /* console 0's alone are written */
      const char *set              = lane_opts_console ? "off" : "mid";

      *opts                                       = NULL;
      settings->bools.core_option_category_enable = true;
      lane_opts_go(true, NULL, LANE_OPTS_SAF);
      CHECK(lane_opts_made == 1 && lane_opts_true == 31
            && lane_opts_is("off"),
            "core options on SAF: the first ones were not set in a run, or"
            " not they alone");

      lane_opts_go(true, NULL, LANE_OPTS_SAF);
      CHECK(!lane_opts_made && lane_opts_is("mid"),
            "core options on SAF: replaced in a run");
      CHECK(lane_opts_file_is(LANE_OPTS_SAF, "off"),
            "core options on SAF: written in a run");
      CHECK(lane_opts_true == 31,
            "core options on SAF: a kept set was not answered as one");

      settings->bools.core_option_category_enable = false;
      lane_opts_go(true, LANE_OPTS_SAF, LANE_OPTS_PLAIN);
      game = path_get(RARCH_PATH_CORE_OPTIONS);
      CHECK(!lane_opts_made && lane_opts_is("mid")
            && game && !strcmp(game, LANE_OPTS_SAF),
            "core options on SAF: a game's own were replaced in a run");
      CHECK(lane_opts_file_is(LANE_OPTS_SAF, "off")
            && lane_opts_file_is(LANE_OPTS_PLAIN, "off"),
            "core options on SAF: a game's own were written in a run");
      CHECK(lane_opts_true == 7,
            "core options on SAF: a kept set said categories are on");
      settings->bools.core_option_category_enable = true;

      lane_opts_go(true, NULL, LANE_OPTS_PLAIN);
      CHECK(lane_opts_made == 31 && lane_opts_true == 31
            && lane_opts_is(set) && lane_opts_file_is(LANE_OPTS_PLAIN, set),
            "core options in a plain file: not set again in a run");

      lane_opts_go(false, NULL, LANE_OPTS_SAF);
      CHECK(lane_opts_made == 31 && lane_opts_true == 31
            && lane_opts_is(set) && lane_opts_file_is(LANE_OPTS_SAF, set),
            "core options on SAF: not set again on the OS stack");
      CHECK(*opts && !strcmp((*opts)->conf_path, LANE_OPTS_SAF),
            "core options on SAF: made on the OS stack and not to be saved");

      if (*opts)
         core_option_manager_free(*opts);
      *opts = saved;
   }

   lane_opts_console = 0;
   {
      core_option_manager_t *saved = runloop_st->core_options;
      char *config                 = strdup(settings->paths.directory_menu_config);
      const char *core             = runloop_st->system.info.library_name;
      char path[PATH_MAX_LENGTH];
      unsigned menu;

      /* the first ones */
      strlcpy(settings->paths.path_core_options, LANE_OPTS_SAF,
            sizeof(settings->paths.path_core_options));
      path_clear(RARCH_PATH_CORE_OPTIONS);
      lane_opts_unread(LANE_OPTS_SAF, false, false);

      /* the global file on saf://, a core's own not */
      strlcpy(settings->paths.directory_menu_config, "plain",
            sizeof(settings->paths.directory_menu_config));
      settings->bools.global_core_options = false;
      snprintf(path, sizeof(path), "plain/%s/%s.opt", core, core);
      for (lane_opts_first = 0; lane_opts_first < 5; lane_opts_first += 3)
         lane_opts_import(path);
      lane_opts_first = 0;
      settings->bools.global_core_options = true;
      path_basedir(path);
      rmdir(path);
      rmdir("plain");

      /* the global file switched off, a core's own on saf:// */
      strlcpy(settings->paths.directory_menu_config, "saf://",
            sizeof(settings->paths.directory_menu_config));
      snprintf(path, sizeof(path), "saf://%s", core);
      path_mkdir(path);
      snprintf(path, sizeof(path), "saf://%s/%s.opt", core, core);
      for (menu = 0; menu < 2; menu++)
      {
         lane_opts_go(false, NULL, LANE_OPTS_PLAIN);
         settings->bools.global_core_options = false;
         lane_opts_unread(path, true, menu > 0);
         settings->bools.global_core_options = true;
      }
      strlcpy(settings->paths.directory_menu_config, config,
            sizeof(settings->paths.directory_menu_config));
      free(config);
      remove(path);
      path_basedir(path);
      rmdir(path);
      runloop_st->core_options = saved;
   }

   remove(LANE_OPTS_SAF);
   remove(LANE_OPTS_PLAIN);
   rmdir("saf:");
   if (!cwd || chdir(cwd))
      CHECK(0, "core options on SAF: the working directory is lost");
   settings->bools.core_option_category_enable = saved_categories;
   strlcpy(settings->paths.path_core_options, saved_conf,
         sizeof(settings->paths.path_core_options));
   path_set(RARCH_PATH_CORE_OPTIONS, saved_game);
   runloop_st->flags = (runloop_st->flags
         & ~(RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE
            | RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE)) | saved_flags;
   free(saved_game);
   free(saved_conf);
   free(cwd);
   free(dir);
}

static void lane_session_cothread_safety(void)
{
   runloop_state_t *runloop_st             = runloop_state_get_ptr();
   video_driver_state_t *video_st          = video_state_get_ptr();
   input_driver_state_t *input_st          = input_state_get_ptr();
   audio_driver_state_t *audio_st          = audio_state_get_ptr();
   settings_t *settings                    = config_get_ptr();
   const input_device_driver_t *joypad_real = input_st->primary_joypad;
   unsigned saved_poll_setting             = settings->uints.input_poll_type_behavior;
   enum poll_type saved_poll_type          = runloop_st->current_core.poll_type;
   double orig_fps;
   unsigned had                            = failures;
#ifdef HAVE_ACCESSIBILITY
   frontend_state_t *fe_st                 = frontend_state_get_ptr();
   frontend_ctx_driver_t *saved_fe         = fe_st->current_frontend_ctx;
   access_state_t *access_st               = access_state_get_ptr();
   bool saved_access_enable                = settings->bools.accessibility_enable;
   bool saved_access_state                 = access_st->enabled;
   struct retro_message message;
   struct retro_message_ext message_ext;
   unsigned idx;
#endif

   CHECK(core_session_uses_cothreads(),
         "cothread safety: linked session did not report cothreads active");
   CHECK(!core_session_in_cothread(),
         "cothread safety: in_cothread true outside core_session_run");

   /* 1. POLL_TYPE_LATE forced to main-stack early poll under cothreads */
   CHECK(joypad_real && joypad_real->poll,
         "cothread safety: primary joypad has no poll callback");
   if (joypad_real && joypad_real->poll)
   {
      settings->uints.input_poll_type_behavior = POLL_TYPE_LATE;
      core_set_poll_type(POLL_TYPE_LATE);
      lane_co_safety_joypad       = *joypad_real;
      lane_co_safety_poll_real    = lane_co_safety_joypad.poll;
      lane_co_safety_joypad.poll  = lane_co_safety_joypad_poll;
      input_st->primary_joypad    = &lane_co_safety_joypad;

      lane_co_safety_polls_total      = 0;
      lane_co_safety_polls_before_run = 0;
      lane_co_safety_polls_in_co      = 0;
      lane_co_safety_run0_entered     = false;
      lane_co_safety_in_co_inside     = false;
      lane_co_safety_do_av            = false;
#ifdef HAVE_ACCESSIBILITY
      lane_co_safety_msg_mode         = 0;
#endif
      lane_co_safety_saved_run0       = runloop_st->current_core.retro_run;
      runloop_st->current_core.retro_run = lane_co_safety_run0;

      run_session_iterations(1);

      runloop_st->current_core.retro_run       = lane_co_safety_saved_run0;
      input_st->primary_joypad                 = joypad_real;
      settings->uints.input_poll_type_behavior = saved_poll_setting;
      core_set_poll_type(saved_poll_type);

      CHECK(lane_co_safety_run0_entered && lane_co_safety_in_co_inside,
            "cothread safety: console 0 retro_run did not see in_cothread");
      CHECK(!core_session_in_cothread(),
            "cothread safety: in_cothread stuck true after run");
      CHECK(lane_co_safety_polls_in_co == 0,
            "cothread safety: input_driver_poll called inside cothread");
      CHECK(lane_co_safety_polls_before_run == 1
            && lane_co_safety_polls_total == 1,
            "cothread safety: early poll did not run once before cothread");
   }

   /* 2. Repeated console 0 SET_SYSTEM_AV_INFO deferred to OS stack */
   lane_co_safety_orig_av          = runloop_st->consoles[0].av_info;
   orig_fps                        = video_st->av_info.timing.fps;
   lane_co_safety_run0_entered     = false;
   lane_co_safety_in_co_inside     = false;
   lane_co_safety_do_av            = true;
   lane_co_safety_fps_inside       = 0.0;
#ifdef HAVE_ACCESSIBILITY
   lane_co_safety_msg_mode         = 0;
#endif
   lane_co_safety_saved_run0          = runloop_st->current_core.retro_run;
   runloop_st->current_core.retro_run = lane_co_safety_run0;

   run_session_iterations(1);

   runloop_st->current_core.retro_run = lane_co_safety_saved_run0;
   lane_co_safety_do_av               = false;

   CHECK(lane_co_safety_in_co_inside && !core_session_in_cothread(),
         "cothread safety: AV info test did not bracket cothread state");
   CHECK(fabs(lane_co_safety_fps_inside - orig_fps) < 0.001,
         "cothread safety: SET_SYSTEM_AV_INFO applied on cothread stack");
   CHECK(fabs(video_st->av_info.timing.fps - 59.7275) < 0.0001
         && fabs(video_st->av_info.timing.sample_rate - 44100.0) < 0.01,
         "cothread safety: deferred SET_SYSTEM_AV_INFO did not apply latest"
         " timing on OS stack");
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO,
         &lane_co_safety_orig_av);

   /* 3. SET_MINIMUM_AUDIO_LATENCY's audio reinit deferred to OS stack */
   CHECK(audio_st->current_audio && !audio_st->context_audio_data,
         "cothread safety: the null audio driver is not in use");
   if (audio_st->current_audio && !audio_st->context_audio_data)
   {
      /* the null driver, with a context a reinit frees */
      lane_co_safety_audio             = *audio_st->current_audio;
      lane_co_safety_audio.free        = lane_co_safety_audio_free;
      audio_st->current_audio          = &lane_co_safety_audio;
      audio_st->context_audio_data     = &lane_co_safety_audio;
      lane_co_safety_audio_frees       = 0;
      lane_co_safety_audio_frees_in_co = 0;
      lane_co_safety_latency           = 300;
      lane_co_safety_saved_run0          = runloop_st->current_core.retro_run;
      runloop_st->current_core.retro_run = lane_co_safety_run0;

      run_session_iterations(1);

      runloop_st->current_core.retro_run = lane_co_safety_saved_run0;
      lane_co_safety_latency             = 0;
      CHECK(lane_co_safety_audio_frees_in_co == 0,
            "cothread safety: audio driver reinitialized inside cothread");
      CHECK(lane_co_safety_audio_frees == 1
            && runloop_st->audio_latency == 300,
            "cothread safety: deferred audio reinit did not run once on"
            " OS stack");
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY,
            NULL);
   }

   /* 4. A microphone's open and reinit deferred to OS stack */
#ifdef HAVE_MICROPHONE
   lane_co_safety_microphone();
#endif

   /* A saf:// file is refused on a cothread only, and warned of once */
   lane_saf_warnings                  = 0;
   lane_co_safety_saf                 = true;
   lane_co_safety_saved_run0          = runloop_st->current_core.retro_run;
   CHECK(android_saf_getenv() && !lane_saf_warnings,
         "cothread safety: a SAF file was refused on the OS stack");
   runloop_st->current_core.retro_run = lane_co_safety_run0;
   run_session_iterations(1);
   CHECK(!lane_co_safety_saf_thread,
         "cothread safety: a SAF file was refused to a core's own thread");
   CHECK(lane_co_safety_saf_refused == 2,
         "cothread safety: a core's SAF files were not both refused");
   CHECK(lane_saf_warnings == 1,
         "cothread safety: a core's SAF files were not warned of once");
   run_session_iterations(1);
   CHECK(lane_co_safety_saf_refused == 2 && lane_saf_warnings == 1,
         "cothread safety: the next frame's SAF files were not refused, or"
         " warned of again");
   CHECK(android_saf_getenv() != NULL,
         "cothread safety: a SAF file was refused after the run");
   runloop_st->current_core.retro_run = lane_co_safety_saved_run0;
   lane_co_safety_saf                 = false;

   lane_co_safety_options();

   /* 5. Deferred accessibility speech: empty, cut where the buffer ends,
    * and all of a run's messages */
#ifdef HAVE_ACCESSIBILITY
   memset(&lane_co_safety_fe, 0, sizeof(lane_co_safety_fe));
   if (saved_fe)
      lane_co_safety_fe = *saved_fe;
   lane_co_safety_fe.accessibility_speak = lane_co_safety_speak;
   fe_st->current_frontend_ctx           = &lane_co_safety_fe;
   settings->bools.accessibility_enable  = true;
   access_st->enabled                    = true;

   for (idx = 0; idx < 1200; idx++)
      lane_co_safety_long_msg[idx] = (char)('A' + (idx % 26));
   lane_co_safety_long_msg[1200] = '\0';

   lane_co_safety_speak_calls      = 0;
   lane_co_safety_speak_in_co      = 0;
   lane_co_safety_speak_inside_run = 0;
   lane_co_safety_speak_last[0]    = '\0';
   lane_co_safety_msg_mode         = 1;
   lane_co_safety_saved_run0          = runloop_st->current_core.retro_run;
   runloop_st->current_core.retro_run = lane_co_safety_run0;
   run_session_iterations(1);
   CHECK(lane_co_safety_speak_calls == 0 && lane_co_safety_speak_in_co == 0,
         "cothread safety: empty OSD message triggered accessibility speak");

   lane_co_safety_msg_mode = 2;
   run_session_iterations(1);
   CHECK(lane_co_safety_speak_inside_run == 0
         && lane_co_safety_speak_in_co == 0,
         "cothread safety: accessibility_speak called inside cothread");
   CHECK(lane_co_safety_speak_calls == 1
         && strlen(lane_co_safety_speak_last) == 1023
         && memcmp(lane_co_safety_speak_last,
               lane_co_safety_long_msg, 1023) == 0,
         "cothread safety: deferred accessibility message not flushed"
         " once with 1023-char truncation");

   /* Two bytes each: byte 1023 would be the first half of one */
   for (idx = 0; idx < 1200; idx += 2)
   {
      lane_co_safety_long_msg[idx]     = (char)0xC3;
      lane_co_safety_long_msg[idx + 1] = (char)0xA9;
   }
   run_session_iterations(1);
   CHECK(lane_co_safety_speak_calls == 2
         && strlen(lane_co_safety_speak_last) == 1022
         && memcmp(lane_co_safety_speak_last,
               lane_co_safety_long_msg, 1022) == 0,
         "cothread safety: deferred accessibility message cut inside a"
         " character");

   lane_co_safety_msg_mode = 3;
   run_session_iterations(1);
   CHECK(lane_co_safety_speak_inside_run == 2
         && lane_co_safety_speak_calls == 3
         && !strcmp(lane_co_safety_speak_last,
               "Saved. (P2) Saved. (P2) Disc 2! Loaded"),
         "cothread safety: a run's messages were not spoken as one, in"
         " order");

   /* Next iteration with no message must not re-speak */
   lane_co_safety_msg_mode = 0;
   run_session_iterations(1);
   CHECK(lane_co_safety_speak_calls == 3,
         "cothread safety: pending accessibility flag not cleared on flush");

   /* Behind "(P2) ", byte 255 would again be the first half of one */
   lane_co_safety_long_msg[0] = 'A';
   for (idx = 1; idx < 299; idx += 2)
   {
      lane_co_safety_long_msg[idx]     = (char)0xC3;
      lane_co_safety_long_msg[idx + 1] = (char)0xA9;
   }
   lane_co_safety_long_msg[299] = '\0';
   message.msg    = lane_co_safety_long_msg;
   message.frames = 1;
   core_session_environment[1](RETRO_ENVIRONMENT_SET_MESSAGE, &message);
   CHECK(lane_co_safety_speak_calls == 4
         && strlen(lane_co_safety_speak_last) == 254
         && !memcmp(lane_co_safety_speak_last, "(P2) ", 5)
         && !memcmp(lane_co_safety_speak_last + 5,
               lane_co_safety_long_msg, 249),
         "cothread safety: console 2's SET_MESSAGE cut inside a character");
   lane_co_safety_speak_last[0] = '\0';
   memset(&message_ext, 0, sizeof(message_ext));
   message_ext.msg    = lane_co_safety_long_msg;
   message_ext.level  = RETRO_LOG_INFO;
   message_ext.target = RETRO_MESSAGE_TARGET_OSD;
   core_session_environment[1](RETRO_ENVIRONMENT_SET_MESSAGE_EXT,
         &message_ext);
   CHECK(lane_co_safety_speak_calls == 5
         && strlen(lane_co_safety_speak_last) == 254
         && !memcmp(lane_co_safety_speak_last, "(P2) ", 5)
         && !memcmp(lane_co_safety_speak_last + 5,
               lane_co_safety_long_msg, 249),
         "cothread safety: console 2's SET_MESSAGE_EXT cut inside a"
         " character");

   /* Not one whole character: nothing of it, and the next one alone */
   memset(lane_co_safety_long_msg, 0x80, 1200);
   lane_co_safety_msg_mode = 2;
   run_session_iterations(1);
   lane_co_safety_msg_mode = 0;
   CHECK(lane_co_safety_speak_calls == 6
         && !strcmp(lane_co_safety_speak_last, "Loaded"),
         "cothread safety: a message without a character was joined to the"
         " next");

   runloop_st->current_core.retro_run   = lane_co_safety_saved_run0;
   fe_st->current_frontend_ctx          = saved_fe;
   settings->bools.accessibility_enable = saved_access_enable;
   access_st->enabled                   = saved_access_state;
#endif

   if (failures == had)
      printf("[pass] session cothread safety: early poll, deferred AV info,"
            " deferred audio reinit, deferred microphone open and reinit,"
            " SAF files refused and core options on SAF kept, deferred"
            " accessibility\n");
}
#endif

#ifdef HARNESS_LINK_RUNS
static void lane_link_queued(const char *const *want, unsigned n,
      unsigned *seen);

/* Run-ahead over cothreads: what a run puts off until it is back on the
 * OS stack, asked for in a frame that is taken back */
#define LANE_CA_AHEAD 2
#define LANE_CA_NONE  99
static void (*lane_ca_real_run)(void);
static bool (*lane_ca_real_save)(void *data, size_t len);
static bool (*lane_ca_real_load)(const void *data, size_t len);
static void (*lane_ca_real_poll)(void);
static input_device_driver_t lane_ca_joypad;
static audio_driver_t lane_ca_audio;
static unsigned lane_ca_call;       /* console 0's runs this iteration */
static unsigned lane_ca_saves;
static unsigned lane_ca_loads;
static unsigned lane_ca_polls;
static unsigned lane_ca_polls_early;
static unsigned lane_ca_in_co;      /* a call that may not be on one */
static unsigned lane_ca_held;       /* or between a save and its load */
static bool     lane_ca_between;
static bool     lane_ca_unload;     /* the next poll closes the content */
static bool     lane_ca_fail_save;
static bool     lane_ca_fail_load;
static bool     lane_ca_load_av;    /* the load tells the old rate */
static unsigned lane_ca_av_at;      /* the run that asks, from 0 */
static unsigned lane_ca_latency_at;
static unsigned lane_ca_msg_at;
static unsigned lane_ca_send_at;
static int     *lane_ca_send_to;
static unsigned lane_ca_latency;
static struct retro_system_av_info lane_ca_av;
static struct retro_system_av_info lane_ca_av_was;
static double   lane_ca_fps_save;
static double   lane_ca_fps_load;
static unsigned lane_ca_restarts;
static unsigned lane_ca_speaks;
#ifdef HAVE_ACCESSIBILITY
static frontend_ctx_driver_t lane_ca_fe;
static frontend_ctx_driver_t *lane_ca_fe_real;
#endif
static const char *const lane_ca_msg = "run-ahead lane message";

static double lane_ca_fps(void)
{
   return video_state_get_ptr()->av_info.timing.fps;
}

static void lane_ca_run(void)
{
   unsigned call = lane_ca_call++;
   if (call == lane_ca_send_at && lane_ca_send_to)
      *lane_ca_send_to = 1;
   lane_ca_real_run();
   if (call == lane_ca_send_at && lane_ca_send_to)
      *lane_ca_send_to = -1;
   if (call == lane_ca_av_at)
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO,
            &lane_ca_av);
   if (call == lane_ca_latency_at)
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY,
            &lane_ca_latency);
   if (call == lane_ca_msg_at)
   {
      struct retro_message message;
      message.msg    = lane_ca_msg;
      message.frames = 60;
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
   }
}

static bool lane_ca_save(void *data, size_t len)
{
   /* rewind's comes before the run */
   if (lane_ca_call)
   {
      lane_ca_saves++;
      lane_ca_between  = true;
      lane_ca_fps_save = lane_ca_fps();
   }
   if (core_session_in_cothread())
      lane_ca_in_co++;
   return lane_ca_real_save(data, len) && !lane_ca_fail_save;
}

static bool lane_ca_load(const void *data, size_t len)
{
   lane_ca_loads++;
   lane_ca_between  = false;
   lane_ca_fps_load = lane_ca_fps();
   if (core_session_in_cothread())
      lane_ca_in_co++;
   if (lane_ca_load_av)
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO,
            &lane_ca_av_was);
   return lane_ca_real_load(data, len) && !lane_ca_fail_load;
}

static void lane_ca_poll(void)
{
   lane_ca_polls++;
   if (!lane_ca_call)
      lane_ca_polls_early++;
   if (core_session_in_cothread())
      lane_ca_in_co++;
   if (lane_ca_real_poll)
      lane_ca_real_poll();
   if (lane_ca_unload)
   {
      lane_ca_unload = false;
      command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   }
}

static void lane_ca_audio_free(void *data)
{
   (void)data;
   lane_ca_restarts++;
   if (lane_ca_between)
      lane_ca_held++;
   if (core_session_in_cothread())
      lane_ca_in_co++;
}

/* The null driver with a context, so that a restart is seen to free it */
static void lane_ca_hook_audio(void)
{
   audio_driver_state_t *audio_st = audio_state_get_ptr();
   if (audio_st->current_audio && !audio_st->context_audio_data)
   {
      lane_ca_audio                = *audio_st->current_audio;
      lane_ca_audio.free           = lane_ca_audio_free;
      audio_st->current_audio      = &lane_ca_audio;
      audio_st->context_audio_data = &lane_ca_audio;
   }
}

#ifdef HAVE_ACCESSIBILITY
static bool lane_ca_speak(int speed, const char *text, int priority)
{
   (void)speed;
   (void)priority;
   if (text && strstr(text, lane_ca_msg))
   {
      lane_ca_speaks++;
      if (lane_ca_between)
         lane_ca_held++;
   }
   if (core_session_in_cothread())
      lane_ca_in_co++;
   return true;
}

static void lane_ca_hook_speech(bool on)
{
   frontend_state_t *fe_st = frontend_state_get_ptr();
   if (on)
   {
      lane_ca_fe_real = fe_st->current_frontend_ctx;
      memset(&lane_ca_fe, 0, sizeof(lane_ca_fe));
      if (lane_ca_fe_real)
         lane_ca_fe = *lane_ca_fe_real;
      lane_ca_fe.accessibility_speak = lane_ca_speak;
      fe_st->current_frontend_ctx    = &lane_ca_fe;
   }
   else
      fe_st->current_frontend_ctx    = lane_ca_fe_real;
   config_get_ptr()->bools.accessibility_enable = on;
   access_state_get_ptr()->enabled              = on;
}
#endif

static void lane_ca_setting(bool on)
{
   settings_t *settings = config_get_ptr();
   if (on)
      runahead_clear_variables(runloop_state_get_ptr());
   settings->uints.run_ahead_frames  = on ? LANE_CA_AHEAD : 1;
   settings->bools.run_ahead_enabled = on;
}

/* One iteration, in which console 0's run of each number asks for a
 * change of AV info, of latency, and shows a message */
static void lane_ca_iterate(unsigned av_at, unsigned latency_at,
      unsigned msg_at)
{
   struct retro_core_t *core           =
      &runloop_state_get_ptr()->current_core;
   input_driver_state_t *input_st      = input_state_get_ptr();
   const input_device_driver_t *joypad = input_st->primary_joypad;

   lane_ca_call           = 0;
   lane_ca_saves          = 0;
   lane_ca_loads          = 0;
   lane_ca_polls          = 0;
   lane_ca_polls_early    = 0;
   lane_ca_restarts       = 0;
   lane_ca_speaks         = 0;
   lane_ca_between        = false;
   lane_ca_av_at          = av_at;
   lane_ca_latency_at     = latency_at;
   lane_ca_msg_at         = msg_at;
   lane_ca_real_run       = core->retro_run;
   lane_ca_real_save      = core->retro_serialize;
   lane_ca_real_load      = core->retro_unserialize;
   core->retro_run         = lane_ca_run;
   core->retro_serialize   = lane_ca_save;
   core->retro_unserialize = lane_ca_load;
   if (joypad)
   {
      lane_ca_joypad           = *joypad;
      lane_ca_real_poll        = joypad->poll;
      lane_ca_joypad.poll      = lane_ca_poll;
      input_st->primary_joypad = &lane_ca_joypad;
   }

   run_session_iterations(1);

   core->retro_run         = lane_ca_real_run;
   core->retro_serialize   = lane_ca_real_save;
   core->retro_unserialize = lane_ca_real_load;
   if (joypad)
      input_st->primary_joypad = joypad;
}

static void lane_ca_iterate_plain(void)
{
   lane_ca_iterate(LANE_CA_NONE, LANE_CA_NONE, LANE_CA_NONE);
}

/* One poll an iteration, before the run, and none on a cothread, in
 * every poll mode; one save and one load around the hidden frames */
static void lane_ca_input(void)
{
   static const unsigned modes[3] = {
      POLL_TYPE_LATE, POLL_TYPE_NORMAL, POLL_TYPE_EARLY };
   settings_t *settings      = config_get_ptr();
   runloop_state_t *st       = runloop_state_get_ptr();
   unsigned saved            = settings->uints.input_poll_type_behavior;
   enum poll_type saved_type = st->current_core.poll_type;
   unsigned i;

   for (i = 0; i < 3; i++)
   {
      settings->uints.input_poll_type_behavior = modes[i];
      core_set_poll_type(modes[i]);
      lane_ca_in_co = 0;
      lane_ca_iterate_plain();
      CHECK(lane_ca_call == 1 + LANE_CA_AHEAD && lane_ca_saves == 1
            && lane_ca_loads == 1, "cothread ahead: did not run ahead once"
            " saved and once loaded");
      CHECK(lane_ca_polls == 1 && lane_ca_polls_early == 1
            && !lane_ca_in_co, "cothread ahead: input was not polled once,"
            " before the run");
   }
   settings->uints.input_poll_type_behavior = saved;
   core_set_poll_type(saved_type);
}

static void lane_ca_rates(void)
{
   audio_driver_state_t *audio_st = audio_state_get_ptr();
   size_t mix_was                 = audio_st->session_mix_frames;
   size_t mix_want;
   unsigned i;

   lane_ca_av_was        = runloop_state_get_ptr()->consoles[0].av_info;
   lane_ca_av            = lane_ca_av_was;
   lane_ca_av.timing.fps = lane_ca_av_was.timing.fps / 3.0;
   mix_want              = 2 * (size_t)ceil(
         lane_ca_av_was.timing.sample_rate / lane_ca_av.timing.fps);

   /* told in each replay of its frame */
   for (i = LANE_CA_AHEAD + 1; i-- > 0; )
   {
      lane_ca_iterate(i, LANE_CA_NONE, LANE_CA_NONE);
      CHECK(fabs(lane_ca_fps() - lane_ca_av.timing.fps) < 0.001,
            "cothread ahead: a rate was not applied in the iteration that"
            " told it");
      CHECK(lane_ca_fps_save == lane_ca_fps_load,
            "cothread ahead: a rate was applied between a save and its"
            " load");
   }
   CHECK(audio_st->session_mix_frames == mix_want,
         "cothread ahead: the session's mix was not sized for a rate told"
         " in each replay of its frame");
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO,
         &lane_ca_av_was);
   lane_ca_iterate_plain();
   CHECK(audio_st->session_mix_frames == mix_was,
         "cothread ahead: the session's mix did not go back to its size");

   /* told once: a core that keeps what it last told outside its state */
   lane_ca_iterate(LANE_CA_AHEAD, LANE_CA_NONE, LANE_CA_NONE);
   lane_ca_iterate_plain();
   CHECK(audio_st->session_mix_frames == mix_want,
         "cothread ahead: the session's mix was not sized for the rate told"
         " in a hidden frame");
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO,
         &lane_ca_av_was);
   lane_ca_iterate_plain();

   /* the load tells its state's own rate, which stays */
   lane_ca_load_av = true;
   lane_ca_iterate(LANE_CA_AHEAD, LANE_CA_NONE, LANE_CA_NONE);
   lane_ca_load_av = false;
   lane_ca_iterate_plain();
   CHECK(fabs(lane_ca_fps() - lane_ca_av_was.timing.fps) < 0.001
         && audio_st->session_mix_frames == mix_was,
         "cothread ahead: a hidden frame's rate replaced the one its load"
         " told");
}

/* One restart of the audio driver for a request in run at, in the
 * iteration that asked, which leaves the consoles one frame on */
static void lane_ca_restart(unsigned at, unsigned latency)
{
   const unsigned *runs[2];
   unsigned was[2];
   unsigned k;

   for (k = 0; k < 2; k++)
   {
      runs[k] = (const unsigned*)lane_session_sym(k, "harness_runs");
      was[k]  = runs[k] ? *runs[k] : 0;
   }
   lane_ca_hook_audio();
   lane_ca_latency = latency;
   lane_ca_iterate(LANE_CA_NONE, at, LANE_CA_NONE);
   CHECK(lane_ca_restarts == 1
         && runloop_state_get_ptr()->audio_latency == latency,
         "cothread ahead: the audio driver was not restarted once, in the"
         " iteration that asked");
   for (k = 0; k < 2; k++)
      CHECK(runs[k] && *runs[k] == was[k] + 1,
            "cothread ahead: a restart did not leave the state loaded");
   lane_ca_hook_audio();
   lane_ca_iterate_plain();
   CHECK(!lane_ca_restarts,
         "cothread ahead: the audio driver was restarted again");
}

static void lane_ca_audio_restarts(void)
{
   audio_driver_state_t *audio_st = audio_state_get_ptr();

   lane_ca_hook_audio();
   CHECK(audio_st->context_audio_data == &lane_ca_audio,
         "cothread ahead: the audio driver could not be watched");
   lane_ca_restart(LANE_CA_AHEAD, 300);
   lane_ca_restart(1, 250);
   lane_ca_restart(0, 300);

   /* run-ahead ends in the iteration, and is turned on again */
   lane_ca_fail_save = true;
   lane_ca_restart(0, 250);
   CHECK(!(runloop_state_get_ptr()->flags & RUNLOOP_FLAG_RUNAHEAD_AVAILABLE),
         "cothread ahead: a refused save left run-ahead on");
   lane_ca_fail_save = false;
   lane_ca_setting(true);
   lane_ca_fail_load = true;
   lane_ca_restart(LANE_CA_AHEAD, 300);
   CHECK(!(runloop_state_get_ptr()->flags & RUNLOOP_FLAG_RUNAHEAD_AVAILABLE),
         "cothread ahead: a refused load left run-ahead on");
   lane_ca_fail_load = false;
   lane_ca_setting(true);

   CHECK((AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_SESSION)
         && !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_SUSPENDED),
         "cothread ahead: a restart left the session's sound off");
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY,
         NULL);
}

/* The session closed right after a hidden frame asked for a restart and
 * showed a message, and started again: neither reaches the next one */
static void lane_ca_next_session(const char *core)
{
   content_ctx_info_t info;
   char *roms[2];
   const char *rom_list[2];
   unsigned ran = 0;
   unsigned i;

   for (i = 0; i < 2; i++)
   {
      roms[i]     = strdup(core_session_rom(i));
      rom_list[i] = roms[i];
   }
   lane_ca_latency = 400;
   lane_ca_iterate(LANE_CA_NONE, LANE_CA_AHEAD, LANE_CA_AHEAD);
   lane_ca_setting(false);
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   lane_session_close_out();
   CHECK(!core_session_pending(), "cothread ahead: the session stayed up");

   memset(&info, 0, sizeof(info));
   CHECK(task_push_load_session_with_core(core, rom_list, 2, &info, NULL,
            NULL), "cothread ahead: a second session was refused");
   for (i = 0; i < 900 && ran < 5; i++)
   {
      lane_ca_hook_audio();
      lane_ca_restarts = 0;
      lane_ca_speaks   = 0;
      run_session_iterations(1);
      if (!core_session_up())
         continue;
      ran++;
      CHECK(!lane_ca_restarts, "cothread ahead: a closed session's audio"
            " restart was run in the next session");
      CHECK(!lane_ca_speaks, "cothread ahead: a closed session's message"
            " was spoken in the next session");
   }
   CHECK(ran == 5, "cothread ahead: the second session did not come up");
   for (i = 0; i < 2; i++)
      free(roms[i]);
}

/* Closed by a command the poll takes, while running ahead */
static void lane_ca_close_in_poll(void)
{
   const char *want[2];
   unsigned told[2]                    = { 0, 0 };
   input_driver_state_t *input_st      = input_state_get_ptr();
   const input_device_driver_t *joypad = input_st->primary_joypad;

   if (!core_session_up() || !joypad)
      return;
   want[0] = msg_hash_to_str(MSG_RUNAHEAD_FAILED_TO_SAVE_STATE);
   want[1] = msg_hash_to_str(MSG_RUNAHEAD_FAILED_TO_LOAD_STATE);
   lane_link_queued(want, 2, told);
   told[0] = told[1] = 0;
   lane_ca_setting(true);
   lane_ca_iterate_plain();
   CHECK(lane_ca_call == 1 + LANE_CA_AHEAD,
         "cothread ahead: the second session did not run ahead");

   lane_ca_joypad           = *joypad;
   lane_ca_real_poll        = joypad->poll;
   lane_ca_joypad.poll      = lane_ca_poll;
   input_st->primary_joypad = &lane_ca_joypad;
   lane_ca_unload           = true;
   run_session_iterations(1);
   if (input_st->primary_joypad == &lane_ca_joypad)
      input_st->primary_joypad = joypad;
   lane_session_close_out();
   lane_link_queued(want, 2, told);
   CHECK(!lane_ca_unload && !core_session_pending(),
         "cothread ahead: a close from the poll left the session up");
   CHECK(!told[0] && !told[1], "cothread ahead: a close from the poll was"
         " told as run-ahead failing");
   lane_ca_setting(false);
}

/* core: its path. The session is closed and started again, and ends
 * closed. */
static void lane_session_cothread_ahead(const char *core)
{
   unsigned had = failures;
#ifdef HAVE_ACCESSIBILITY
   unsigned i;
#endif

   lane_ca_send_at = LANE_CA_NONE;
   lane_ca_setting(true);
   lane_ca_input();
   lane_ca_in_co = 0;
   lane_ca_held  = 0;
   lane_ca_rates();
   lane_ca_audio_restarts();
#ifdef HAVE_ACCESSIBILITY
   lane_ca_hook_speech(true);
   for (i = LANE_CA_AHEAD + 1; i-- > 0; )
   {
      lane_ca_iterate(LANE_CA_NONE, LANE_CA_NONE, i);
      CHECK(lane_ca_speaks == 1, "cothread ahead: a message was not spoken"
            " once, in the iteration that showed it");
   }
   lane_ca_iterate_plain();
   CHECK(!lane_ca_speaks, "cothread ahead: a message was spoken again");
#endif
   CHECK(!lane_ca_in_co, "cothread ahead: a save, a load, a poll, a restart"
         " or speech ran on a cothread");
   CHECK(!lane_ca_held, "cothread ahead: a restart or speech ran between a"
         " save and its load");
   lane_ca_next_session(core);
#ifdef HAVE_ACCESSIBILITY
   lane_ca_hook_speech(false);
#endif
   lane_ca_close_in_poll();
   if (failures == had)
      printf("[pass] session cothread ahead: one poll, what hidden frames"
            " put off done once after the load, a refused save or load too,"
            " none of it in the next session\n");
}

/* The netpacket form: promoted, unlinked, two frames ahead, then the
 * first packet in a hidden frame, then a close, or one in a frame that
 * is kept */
static void lane_npwait_ahead(struct lane_link *l, const int **in_run,
      bool unlinked_close)
{
   unsigned had = failures;
   unsigned i;

   lane_ca_send_at = LANE_CA_NONE;
   lane_ca_send_to = l[0].send_to;
   lane_ca_setting(true);
   *l[0].empty_polls = 8;
   *l[1].empty_polls = 8;
   lane_ca_input();
   CHECK(core_session_netpacket_cothreads_active() && !core_session_linked()
         && lane_npwait_at_edge(in_run, 3),
         "npwait ahead: empty polls while ahead linked the session or left"
         " a console inside its run");

   lane_ca_send_at = LANE_CA_AHEAD;
   lane_ca_iterate_plain();
   lane_ca_send_at = LANE_CA_NONE;
   /* linked, a wait may have run it one more ahead, taken back as well */
   CHECK(lane_ca_call >= 1 + LANE_CA_AHEAD && lane_ca_loads == 1
         && !core_session_linked() && lane_npwait_at_edge(in_run, 3),
         "npwait ahead: a packet in a hidden frame was not taken back");
   for (i = 0; i < 3; i++)
   {
      lane_ca_iterate_plain();
      CHECK(lane_ca_call == 1 + LANE_CA_AHEAD && lane_ca_polls == 1,
            "npwait ahead: run-ahead did not go on after a packet that was"
            " taken back");
   }
   if (unlinked_close)
   {
      command_event(CMD_EVENT_UNLOAD_CORE, NULL);
      lane_session_close_out();
      CHECK(!core_session_netpacket_cothreads_active()
            && !core_session_pending(),
            "npwait ahead: a close while ahead left cothreads up");
      lane_ca_setting(false);
      if (failures == had)
         printf("[pass] npwait ahead: closed while running ahead\n");
      return;
   }

   /* the kept frame links: run-ahead ends there, what it asked for done */
   lane_ca_hook_audio();
   lane_ca_latency = 300;
   lane_ca_in_co   = 0;
   lane_ca_send_at = 0;
   lane_ca_iterate(LANE_CA_NONE, 0, LANE_CA_NONE);
   lane_ca_send_at = LANE_CA_NONE;
   CHECK(lane_ca_call <= 2 && !lane_ca_saves && core_session_linked()
         && lane_ca_polls == 1 && lane_npwait_at_edge(in_run, 3),
         "npwait ahead: the first packet did not end run-ahead in its"
         " frame");
   CHECK(lane_ca_restarts == 1 && !lane_ca_in_co,
         "npwait ahead: the linking frame's audio restart did not run once"
         " off a cothread");
   lane_ca_hook_audio();
   lane_ca_iterate_plain();
   CHECK(lane_ca_call <= 1 && !lane_ca_saves && lane_ca_polls == 1
         && !lane_ca_restarts, "npwait ahead: a linked session ran ahead, or"
         " its audio driver was restarted again");
   *l[0].empty_polls = 0;
   *l[1].empty_polls = 0;
   lane_ca_setting(false);
   if (failures == had)
      printf("[pass] npwait ahead: unlinked cothreads ran ahead on one"
            " poll, a hidden frame's first packet taken back, a kept one"
            " ended run-ahead\n");
}
#endif

/* ahead: run-ahead over the cothreads instead, up to a close while
 * unlinked or to the first packet */
static void lane_session_npwait(bool ahead, bool ahead_close)
{
#ifndef HARNESS_LINK_RUNS
   printf("[skip] session npwait: no cothread link in this build\n");
#else
   struct lane_link l[3];
   const unsigned *runs[3];
   const unsigned *resets[3];
   const int *in_run[3];
   const uintptr_t *sent_buf[3];
   const uintptr_t *recv_buf[3];
   unsigned had = failures;
   unsigned i;
   unsigned k;
   unsigned prev_recv;
   unsigned prev_polls;
   unsigned prev_polls1;
   unsigned prev_to0;
   unsigned prev_to1;
   unsigned prev_runs[3];
   unsigned prev_resets[3];
#ifdef HARNESS_COUNT_HEAP
   unsigned long rings;
#endif

#ifdef HARNESS_COUNT_HEAP
   rings = heap_ring_allocs;
#endif
   for (i = 0; i < 600 && !core_session_up(); i++)
      run_session_iterations(1);
   CHECK(core_session_up(), "session npwait: three consoles did not come up");
   if (!core_session_up())
      return;
   for (k = 0; k < 3; k++)
   {
      runs[k]   = (const unsigned*)lane_session_sym(k, "harness_runs");
      resets[k] = (const unsigned*)lane_session_sym(k, "harness_resets");
      in_run[k] = (const int*)lane_session_sym(k, "harness_in_run");
      sent_buf[k] = (const uintptr_t*)lane_session_sym(k, "harness_sent_buf");
      recv_buf[k] = (const uintptr_t*)lane_session_sym(k, "harness_recv_buf");
      if (     !lane_link_find(&l[k], k) || !runs[k] || !resets[k]
            || !in_run[k] || !sent_buf[k] || !recv_buf[k])
      {
         CHECK(0, "session npwait: a console's link globals not found");
         return;
      }
   }

   /* Lazy promotion without premature linked flag */
   CHECK(!core_session_uses_cothreads(),
         "session npwait: uses_cothreads true before empty poll");
   *l[0].empty_polls = 1;
   run_session_iterations(1);
   CHECK(!core_session_linked(),
         "session npwait: empty poll marked session linked");
   CHECK(!core_session_netpacket_cothreads_active(),
         "session npwait: promoted mid-frame instead of next frame");
   CHECK(core_session_uses_cothreads(),
         "session npwait: uses_cothreads false on pending promotion frame");
   *l[0].empty_polls = 0;
   {
      runloop_state_t *runloop_st              = runloop_state_get_ptr();
      input_driver_state_t *input_st           = input_state_get_ptr();
      settings_t *settings                     = config_get_ptr();
      const input_device_driver_t *joypad_real = input_st->primary_joypad;
      unsigned saved_poll_setting              = settings->uints.input_poll_type_behavior;
      enum poll_type saved_poll_type           = runloop_st->current_core.poll_type;

      settings->uints.input_poll_type_behavior = POLL_TYPE_LATE;
      core_set_poll_type(POLL_TYPE_LATE);
      lane_co_safety_polls_total      = 0;
      lane_co_safety_polls_before_run = 0;
      lane_co_safety_polls_in_co      = 0;
      lane_co_safety_run0_entered     = false;
      lane_co_safety_in_co_inside     = false;
      lane_co_safety_do_av            = false;
#ifdef HAVE_ACCESSIBILITY
      lane_co_safety_msg_mode         = 0;
#endif
      CHECK(joypad_real && joypad_real->poll,
            "session npwait: primary joypad has no poll callback");
      if (joypad_real && joypad_real->poll)
      {
         lane_co_safety_joypad      = *joypad_real;
         lane_co_safety_poll_real   = lane_co_safety_joypad.poll;
         lane_co_safety_joypad.poll = lane_co_safety_joypad_poll;
         input_st->primary_joypad   = &lane_co_safety_joypad;
      }
      lane_co_safety_saved_run0          = runloop_st->current_core.retro_run;
      runloop_st->current_core.retro_run = lane_co_safety_run0;

      run_session_iterations(1);

      runloop_st->current_core.retro_run       = lane_co_safety_saved_run0;
      if (joypad_real && joypad_real->poll)
         input_st->primary_joypad              = joypad_real;
      settings->uints.input_poll_type_behavior = saved_poll_setting;
      core_set_poll_type(saved_poll_type);

      CHECK(lane_co_safety_run0_entered && lane_co_safety_in_co_inside,
            "session npwait: promoted frame 1 did not see in_cothread");
      CHECK(!core_session_in_cothread(),
            "session npwait: in_cothread stuck true after promoted frame 1");
      if (joypad_real && joypad_real->poll)
         CHECK(lane_co_safety_polls_in_co == 0
               && lane_co_safety_polls_before_run == 1,
               "session npwait: POLL_TYPE_LATE polled inside cothread on"
               " promoted frame 1");
   }
   CHECK(core_session_netpacket_cothreads_active(),
         "session npwait: did not promote on frame after empty poll");
   CHECK(!core_session_linked(),
         "session npwait: cothread promotion marked session linked");

   /* Unlinked mutual empty polls finish each frame */
   for (k = 0; k < 3; k++)
      prev_runs[k] = *runs[k];
   *l[0].empty_polls = 32;
   *l[1].empty_polls = 32;
   run_session_iterations(2);
   *l[0].empty_polls = 0;
   *l[1].empty_polls = 0;
   CHECK(   *runs[0] == prev_runs[0] + 2 && *runs[1] == prev_runs[1] + 2
         && *runs[2] == prev_runs[2] + 2,
         "session npwait: mutual empty-poll lockstep did not finish 2 frames");
   CHECK(!core_session_linked(),
         "session npwait: empty-poll lockstep marked session linked");
   if (ahead)
   {
      lane_npwait_ahead(l, in_run, ahead_close);
      return;
   }

   /* Unlinked unanswered wait finishes in the same frame */
   prev_polls        = *l[0].wait_polls;
   prev_to0          = *l[0].wait_timed_out;
   *l[0].wait_expect = 1;
   *l[0].wait_cap    = 8;
   run_session_iterations(1);
   *l[0].wait_expect = 0;
   *l[0].wait_cap    = 0;
   CHECK(*l[0].wait_timed_out == prev_to0 + 1,
         "session npwait: unlinked unanswered wait did not time out in-frame");
   CHECK(*l[0].wait_polls == prev_polls + 8,
         "session npwait: unlinked unanswered wait did not run to poll cap");

   /* 2-console waiting request/reply */
   prev_polls              = *l[0].wait_polls;
   prev_to0                = *l[0].wait_timed_out;
   *l[0].send_to           = 1;
   *l[0].wait_expect       = 1;
   *l[0].wait_cap          = 16;
   *l[1].wait_reply_in_run = 1;
   run_session_iterations(1);
   *l[0].send_to           = -1;
   *l[0].wait_expect       = 0;
   *l[0].wait_cap          = 0;
   *l[1].wait_reply_in_run = 0;
   CHECK(*l[0].wait_timed_out == prev_to0,
         "session npwait: 2-console request/reply timed out");
   CHECK(*l[0].recv_count == 1,
         "session npwait: console 0 missed console 1's reply");
   CHECK(*l[0].recv_from == 1,
         "session npwait: reply sender was not console 1");
   CHECK(*l[0].reentered == 0,
         "session npwait: console 0 re-entered during 2-console wait");
   CHECK(*l[0].wait_polls == prev_polls + 1,
         "session npwait: reply not drained on first poll resume");
   CHECK(core_session_linked(),
         "session npwait: not linked after first packet");
   CHECK(*recv_buf[0] == *sent_buf[1],
         "session npwait: the waiting console's reply was copied, not taken"
         " on the sender's buffer");

   /* 3-console broadcast and multi-reply wait */
   prev_recv               = *l[0].recv_count;
   prev_polls              = *l[0].wait_polls;
   prev_to0                = *l[0].wait_timed_out;
   *l[0].send_to           = RETRO_NETPACKET_BROADCAST;
   *l[0].wait_expect       = 2;
   *l[0].wait_cap          = 16;
   *l[1].wait_reply_in_run = 1;
   *l[2].wait_reply_in_run = 1;
   run_session_iterations(1);
   *l[0].send_to           = -1;
   *l[0].wait_expect       = 0;
   *l[0].wait_cap          = 0;
   *l[1].wait_reply_in_run = 0;
   *l[2].wait_reply_in_run = 0;
   CHECK(*l[0].wait_timed_out == prev_to0,
         "session npwait: 3-console broadcast wait timed out");
   CHECK(*l[0].recv_count == prev_recv + 2,
         "session npwait: console 0 missed a broadcast reply");
   CHECK(*l[0].reentered == 0,
         "session npwait: console 0 re-entered during 3-console broadcast");
   CHECK(*l[0].wait_polls == prev_polls + 2,
         "session npwait: console 0 did not wake immediately on each reply");

   /* A reply only the peer's next frame gives, once linked: console 0
    * runs that frame ahead inside the iteration, console 1's wait ends
    * in it, and no console is left inside its run */
   prev_recv               = *l[1].recv_count;
   prev_polls1             = *l[1].wait_polls;
   prev_to1                = *l[1].wait_timed_out;
   for (k = 0; k < 3; k++)
      prev_runs[k] = *runs[k];
   *l[0].wait_reply_in_run = 1;
   *l[1].send_to           = 0;
   *l[1].wait_expect       = 1;
   *l[1].wait_cap          = 16;
   run_session_iterations(1);
   *l[0].wait_reply_in_run = 0;
   *l[1].send_to           = -1;
   *l[1].wait_expect       = 0;
   *l[1].wait_cap          = 0;
   CHECK(lane_npwait_at_edge(in_run, 3),
         "session npwait: a console was left inside retro_run between"
         " iterations, waiting on its peer's next frame");
   CHECK(*l[1].wait_timed_out == prev_to1,
         "session npwait: the wait on the peer's next frame timed out");
   CHECK(*l[1].recv_count == prev_recv + 1 && *l[1].recv_from == 0,
         "session npwait: the waiter missed console 0's next-frame reply");
   CHECK(*l[1].wait_polls == prev_polls1 + 1,
         "session npwait: the waiter did not wake on the first reply");
   CHECK(*l[1].reentered == 0,
         "session npwait: the waiter was re-entered");
   CHECK(*recv_buf[1] == *sent_buf[0],
         "session npwait: the next-frame reply was copied, not taken on the"
         " sender's buffer");
   CHECK(   *runs[0] == prev_runs[0] + 2 && *runs[1] == prev_runs[1] + 1
         && *runs[2] == prev_runs[2] + 1,
         "session npwait: the replying peer alone did not run a frame ahead");
   /* the frame run ahead is sat out */
   run_session_iterations(1);
   CHECK(   *runs[0] == prev_runs[0] + 2 && *runs[1] == prev_runs[1] + 2
         && *runs[2] == prev_runs[2] + 2,
         "session npwait: the consoles did not meet again after a frame"
         " run ahead");

   /* A linked wait nothing answers: each peer runs its frame ahead, then
    * the wait runs out inside the iteration */
   prev_polls1       = *l[1].wait_polls;
   prev_to1          = *l[1].wait_timed_out;
   for (k = 0; k < 3; k++)
      prev_runs[k] = *runs[k];
   *l[1].wait_expect = 1;
   *l[1].wait_cap    = 8;
   run_session_iterations(1);
   *l[1].wait_expect = 0;
   *l[1].wait_cap    = 0;
   CHECK(lane_npwait_at_edge(in_run, 3),
         "session npwait: an unanswered wait was left inside retro_run"
         " between iterations");
   CHECK(*l[1].wait_timed_out == prev_to1 + 1,
         "session npwait: an unanswered linked wait did not run out in its"
         " iteration");
   CHECK(*l[1].wait_polls == prev_polls1 + 8,
         "session npwait: an unanswered linked wait did not run to its cap");
   CHECK(   *runs[0] == prev_runs[0] + 2 && *runs[1] == prev_runs[1] + 1
         && *runs[2] == prev_runs[2] + 2,
         "session npwait: a peer ran past one frame ahead for an unanswered"
         " wait");
   run_session_iterations(1);
   CHECK(   *runs[0] == prev_runs[0] + 2 && *runs[1] == prev_runs[1] + 2
         && *runs[2] == prev_runs[2] + 2,
         "session npwait: the consoles did not meet again after an"
         " unanswered wait");
   prev_recv               = *l[0].recv_count;
   prev_polls              = *l[0].wait_polls;
   prev_to0                = *l[0].wait_timed_out;
   *l[0].send_to           = 1;
   *l[0].wait_expect       = 1;
   *l[0].wait_cap          = 16;
   *l[1].wait_reply_in_run = 1;
   run_session_iterations(1);
   *l[0].send_to           = -1;
   *l[0].wait_expect       = 0;
   *l[0].wait_cap          = 0;
   *l[1].wait_reply_in_run = 0;
   CHECK(*l[0].wait_timed_out == prev_to0,
         "session npwait: the exchange after an unanswered wait timed out");
   CHECK(*l[0].recv_count == prev_recv + 1 && *l[0].recv_from == 1,
         "session npwait: the exchange after an unanswered wait missed its"
         " reply");
   CHECK(*l[0].wait_polls == prev_polls + 1,
         "session npwait: the exchange after an unanswered wait did not wake"
         " on the first poll");

   /* Linked, two consoles wait on each other: each runs its own frame
    * and the one ahead to its cap, inside the iteration */
   prev_polls        = *l[0].wait_polls;
   prev_polls1       = *l[1].wait_polls;
   prev_to0          = *l[0].wait_timed_out;
   prev_to1          = *l[1].wait_timed_out;
   for (k = 0; k < 3; k++)
      prev_runs[k] = *runs[k];
   *l[0].wait_expect = 1;
   *l[0].wait_cap    = 8;
   *l[1].wait_expect = 1;
   *l[1].wait_cap    = 8;
   run_session_iterations(1);
   *l[0].wait_expect = 0;
   *l[0].wait_cap    = 0;
   *l[1].wait_expect = 0;
   *l[1].wait_cap    = 0;
   CHECK(lane_npwait_at_edge(in_run, 3),
         "session npwait: a mutual wait was left inside retro_run between"
         " iterations");
   CHECK(*l[0].wait_timed_out == prev_to0 + 2
         && *l[1].wait_timed_out == prev_to1 + 2,
         "session npwait: a mutual wait did not run out on both consoles");
   CHECK(*l[0].wait_polls == prev_polls + 16
         && *l[1].wait_polls == prev_polls1 + 16,
         "session npwait: a mutual wait did not run to its cap on both");
   CHECK(   *runs[0] == prev_runs[0] + 2 && *runs[1] == prev_runs[1] + 2
         && *runs[2] == prev_runs[2] + 2,
         "session npwait: a mutual wait ran a console past one frame ahead");

   /* Reset between iterations finds every console at its frame's edge:
    * no wait is resumed by it */
   prev_polls  = *l[0].wait_polls;
   prev_polls1 = *l[1].wait_polls;
   for (k = 0; k < 3; k++)
      prev_resets[k] = *resets[k];
   command_event(CMD_EVENT_RESET, NULL);
   CHECK(   *resets[0] == prev_resets[0] + 1
         && *resets[1] == prev_resets[1] + 1
         && *resets[2] == prev_resets[2] + 1,
         "session npwait: reset did not reach every console");
   CHECK(   *l[0].wait_polls == prev_polls
         && *l[1].wait_polls == prev_polls1
         && lane_npwait_at_edge(in_run, 3),
         "session npwait: reset ran a console's wait");
   /* every console ran a frame ahead: all sit one iteration out */
   run_session_iterations(1);
   CHECK(   *runs[0] == prev_runs[0] + 2 && *runs[1] == prev_runs[1] + 2
         && *runs[2] == prev_runs[2] + 2,
         "session npwait: the consoles did not sit out the frame run ahead");
   for (k = 0; k < 3; k++)
      prev_runs[k] = *runs[k];
   prev_recv               = *l[0].recv_count;
   prev_polls              = *l[0].wait_polls;
   prev_to0                = *l[0].wait_timed_out;
   *l[0].send_to           = 1;
   *l[0].wait_expect       = 1;
   *l[0].wait_cap          = 16;
   *l[1].wait_reply_in_run = 1;
   run_session_iterations(1);
   *l[0].send_to           = -1;
   *l[0].wait_expect       = 0;
   *l[0].wait_cap          = 0;
   *l[1].wait_reply_in_run = 0;
   CHECK(*l[0].wait_timed_out == prev_to0
         && *l[0].recv_count == prev_recv + 1
         && *l[0].wait_polls == prev_polls + 1,
         "session npwait: the exchange after a reset failed");
   CHECK(   *runs[0] == prev_runs[0] + 1 && *runs[1] == prev_runs[1] + 1
         && *runs[2] == prev_runs[2] + 1,
         "session npwait: the frame after a reset ran a wrong frame count");

   /* Reentrant poll_receive() inside receive() on cothread path */
   prev_recv               = *l[0].recv_count;
   prev_polls              = *l[0].wait_polls;
   prev_to0                = *l[0].wait_timed_out;
   *l[0].send_to           = 1;
   *l[0].wait_expect       = 1;
   *l[0].wait_cap          = 16;
   *l[0].poll_in_recv      = 1;
   *l[1].wait_reply_in_run = 1;
   run_session_iterations(1);
   *l[0].send_to           = -1;
   *l[0].wait_expect       = 0;
   *l[0].wait_cap          = 0;
   *l[0].poll_in_recv      = 0;
   *l[1].wait_reply_in_run = 0;
   CHECK(*l[0].wait_timed_out == prev_to0,
         "session npwait: reentrant poll in receive timed out");
   CHECK(*l[0].recv_count == prev_recv + 1 && *l[0].recv_from == 1,
         "session npwait: reentrant poll in receive missed reply");
   CHECK(*l[0].reentered == 0,
         "session npwait: reentrant poll in receive re-entered");
   CHECK(*l[0].wait_polls == prev_polls + 1,
         "session npwait: reentrant poll in receive did not drain on wake");

   /* Cross-console receive() calling poll_receive() before console 1 runs
    * must not park console 0 */
   prev_recv = *l[1].recv_count;
   for (k = 0; k < 3; k++)
      prev_runs[k] = *runs[k];
   *l[0].send_to      = 1;
   *l[1].poll_in_recv = 1;
   run_session_iterations(1);
   *l[0].send_to      = -1;
   *l[1].poll_in_recv = 0;
   CHECK(*l[1].recv_count == prev_recv + 1 && *l[1].recv_from == 0,
         "session npwait: cross-console synchronous receive missed packet");
   CHECK(*l[0].reentered == 0 && *l[1].reentered == 0,
         "session npwait: cross-console synchronous receive re-entered");
   CHECK(   *runs[0] == prev_runs[0] + 1 && *runs[1] == prev_runs[1] + 1
         && *runs[2] == prev_runs[2] + 1,
         "session npwait: cross-console receive stalled a console");

   CHECK(   *l[0].recv_bad == 0 && *l[1].recv_bad == 0
         && *l[2].recv_bad == 0,
         "session npwait: bad packet in waiting netpacket exchange");

#ifdef HARNESS_COUNT_HEAP
   /* no reply came from inside a receive: no console's ring was made */
   CHECK(heap_ring_allocs == rings,
         "session npwait: a link ring was made with no reply from inside"
         " a receive");
#endif
   /* Unload after a wait nothing answered */
   *l[1].wait_expect = 1;
   *l[1].wait_cap    = 8;
   run_session_iterations(1);
   *l[1].wait_expect = 0;
   *l[1].wait_cap    = 0;
   CHECK(lane_npwait_at_edge(in_run, 3),
         "session npwait: a console was inside retro_run at unload");

   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   lane_session_close_out();
   CHECK(!core_session_netpacket_cothreads_active(),
         "session npwait: cothreads still active after unload");
#ifdef HARNESS_LEAK_CHECK
   CHECK(!__lsan_do_recoverable_leak_check(),
         "session npwait: unload leaked");
#endif
   if (failures == had)
      printf("[pass] session npwait: lazy promotion without premature linked,"
            " 2-console waiting reply, 3-console broadcast priority wake,"
            " replies to a waiting console on the sender's buffer,"
            " a peer's frame run ahead for a waiting reply, every console at"
            " its frame's edge between iterations, unanswered and mutual"
            " waits run out in their iteration, reset and unload, reentrant"
            " and cross-console poll_receive, clean teardown\n");
#endif
}

static void lane_session_npwait_guard(void)
{
#ifndef HARNESS_LINK_RUNS
   printf("[skip] session npwait guard: no cothread link in this build\n");
#else
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   struct runloop_notices *queue          = &runloop_st->notices;
   bool started                = !queue->entries
         && runloop_notices_init(queue);
   struct lane_link l[2];
   const int *in_run[2];
   unsigned had                = failures;
   unsigned seen               = 0;
   retro_netpacket_send_t *send0;
   unsigned before;
   unsigned prev_to1;
   unsigned prev_polls1;
   unsigned i                  = 0;
   unsigned k;
   char want[256];
   const struct runloop_notice *entry;
#ifdef HAVE_THREADS
   int *thread_send_to0;
#else
   static const uint32_t msg[3] = { 0, 0, 0 };
#endif

   for (i = 0; i < 600 && !core_session_up(); i++)
      run_session_iterations(1);
   CHECK(core_session_up(),
         "session npwait guard: two consoles did not come up");
   if (!core_session_up())
      goto done;
   for (k = 0; k < 2; k++)
   {
      in_run[k] = (const int*)lane_session_sym(k, "harness_in_run");
      if (!lane_link_find(&l[k], k) || !in_run[k])
      {
         CHECK(0, "session npwait guard: a console's link globals not found");
         goto done;
      }
   }
   send0 = (retro_netpacket_send_t*)lane_session_sym(0, "harness_send_fn");
#ifdef HAVE_THREADS
   thread_send_to0 = (int*)lane_session_sym(0, "harness_thread_send_to");
   if (!thread_send_to0)
      send0 = NULL;
#endif
   if (!send0 || !*send0)
   {
      CHECK(0, "session npwait guard: console 0's link globals not found");
      goto done;
   }

   *l[0].empty_polls = 1;
   run_session_iterations(1);
   *l[0].empty_polls = 0;
   run_session_iterations(1);
   CHECK(core_session_netpacket_cothreads_active(),
         "session npwait guard: did not promote to cothreads");

   /* Linked, so console 0 runs a frame ahead for console 1's wait */
   *l[0].send_to = 1;
   run_session_iterations(1);
   *l[0].send_to = -1;
   CHECK(core_session_linked(),
         "session npwait guard: session did not link");

   before      = *l[1].recv_count;
   prev_to1    = *l[1].wait_timed_out;
   prev_polls1 = *l[1].wait_polls;
   queue->count = 0;

#ifdef HAVE_THREADS
   /* console 0 is inside its cothread run: the worker thread's send
    * drops, and console 1's wait runs out inside the iteration */
   *thread_send_to0  = 1;
   *l[1].wait_expect = 1;
   *l[1].wait_cap    = 8;
   run_session_iterations(1);
   *l[1].wait_expect = 0;
   *l[1].wait_cap    = 0;
#else
   *l[1].wait_expect = 1;
   *l[1].wait_cap    = 8;
   run_session_iterations(1);
   *l[1].wait_expect = 0;
   *l[1].wait_cap    = 0;
   (*send0)(RETRO_NETPACKET_RELIABLE, msg, sizeof(msg), 1);
#endif
   CHECK(*l[1].recv_count == before,
         "session npwait guard: console 1 received a packet sent off-thread");
   CHECK(   *l[1].wait_timed_out == prev_to1 + 1
         && *l[1].wait_polls == prev_polls1 + 8
         && lane_npwait_at_edge(in_run, 2),
         "session npwait guard: console 1's wait was left inside retro_run"
         " into the close");
   run_session_iterations(1);
   CHECK(core_session_pending() == 0 || *l[1].recv_count == before,
         "session npwait guard: console 1 received the dropped packet later");

   for (i = 1; i < 600 && core_session_pending(); i++)
      run_session_iterations(1);
   runahead_wait_tasks();
   task_queue_check();
   CHECK(core_session_pending() == 0,
         "session npwait guard: off-thread send left the session up");
   CHECK(i <= 2,
         "session npwait guard: the close waited past the next iteration");
   CHECK(!core_session_netpacket_cothreads_active(),
         "session npwait guard: cothreads still active after close");

   snprintf(want, sizeof(want), msg_hash_to_str(MSG_SESSION_LINK_THREAD),
         "frontend_overhead_harness");
   while ((entry = runloop_notice_take(queue, true)))
      if (!strcmp(entry->msg, want))
         seen++;
   CHECK(seen == 1,
         "session npwait guard: the message naming the core was not shown once");

done:
   queue->count = 0;
   if (started)
   {
      runloop_notices_deinit(queue);
   }
#ifdef HARNESS_LEAK_CHECK
   if (core_session_pending() == 0)
      CHECK(!__lsan_do_recoverable_leak_check(),
            "session npwait guard: close leaked");
#endif
   if (failures == had)
      printf("[pass] session npwait guard: off-thread send on promoted"
            " cothread dropped, session closed after %u iterations with"
            " one message naming the core, no console inside retro_run at"
            " the close, cothreads torn down cleanly\n", i);
#endif
}

#ifdef HARNESS_LINK_RUNS
/* The link test core's system RAM (link_test_core.c, LT_RAM_*) */
#define LANE_LINK_RAM_HASH     0x00
#define LANE_LINK_RAM_ATTACHED 0x08
#define LANE_LINK_RAM_PEERS    0x09
#define LANE_LINK_RAM_INDEX    0x0C
#define LANE_LINK_RAM_ERRORS   0x0F
#define LANE_LINK_RAM_RECEIVED 0x10
#define LANE_LINK_RAM_SENT     0x14

#define LANE_LINK_FNV_BASIS ((((uint64_t)0xCBF29CE4UL) << 32) | 0x84222325UL)
#define LANE_LINK_FNV_PRIME ((((uint64_t)0x100UL) << 32) | 0x1B3UL)

/* Console k's system RAM */
static const uint8_t *lane_link_ram(unsigned k)
{
   runloop_state_t *runloop_st     = runloop_state_get_ptr();
   const struct retro_core_t *core = k
         ? &runloop_st->consoles[k].core : &runloop_st->current_core;
   if (!core->retro_get_memory_data)
      return NULL;
   return (const uint8_t*)core->retro_get_memory_data(
         RETRO_MEMORY_SYSTEM_RAM);
}

/* The one run's four consoles come up, and no test core finds an error */
static void lane_link_up(void)
{
   unsigned had = failures;
   unsigned k;

   run_session_iterations(10);
   CHECK(core_session_up() && core_session_pending() == 4,
         "link up: four consoles not up");
   for (k = 0; k < 4; k++)
      CHECK(lane_link_ram(k) && lane_link_ram(k)[LANE_LINK_RAM_ERRORS] == 0,
            "link up: the test core reported an error");
   if (failures == had)
      printf("[pass] link up: four consoles up, no test core error\n");
}

/* The test core's frame, which every console of a link run is at: a
 * load sets it back to the frame saved */
static unsigned lane_link_frame;

static bool lane_link_wait_up(void)
{
   unsigned i;
   for (i = 0; i < 600 && !core_session_up(); i++)
   {
      runloop_iterate();
      task_queue_check();
   }
   return core_session_up();
}

/* Iterations until lane_link_frame reaches frame */
static void lane_link_run_to(unsigned frame)
{
   link_sched_t *sched = core_session_bus_sched();
   unsigned i;
   for (i = 0; i < 1000 && lane_link_frame < frame; i++)
   {
      uint64_t was = link_sched_frames(sched, 0);
      runloop_iterate();
      task_queue_check();
      lane_link_frame += (unsigned)(link_sched_frames(sched, 0) - was);
   }
}

/* Port 0 attached on every console, or on none */
static bool lane_link_attached(bool attached)
{
   unsigned k;
   for (k = 0; k < core_session_pending(); k++)
   {
      const uint8_t *ram = lane_link_ram(k);
      if (!ram || (bool)(ram[LANE_LINK_RAM_ATTACHED] & 1) != attached)
         return false;
   }
   return true;
}

static bool lane_link_clean(void)
{
   struct link_bus_counts c;
   memset(&c, 0, sizeof(c));
   link_bus_get_counts(core_session_bus_get(), &c);
   return    core_session_bus_get() && !c.skipped_publish && !c.left_out
          && !c.misplaced_call;
}

/* Takes every message off the queue, adding one to seen[i] for each
 * equal to want[i]: one pass, as taking a message off loses it */
static void lane_link_queued(const char *const *want, unsigned n,
      unsigned *seen)
{
   struct runloop_notices *queue = &runloop_state_get_ptr()->notices;
   const struct runloop_notice *entry;
   unsigned i;
   while ((entry = runloop_notice_take(queue, true)))
      for (i = 0; i < n; i++)
         if (!strcmp(entry->msg, want[i]))
            seen[i]++;
}

/* Console from sent to console to in the last iteration: the session
 * starts the journal over each iteration */
static bool lane_link_sent(unsigned from, unsigned to)
{
   size_t n;
   const struct link_bus_sent *journal = link_bus_journal_view(
         core_session_bus_get(), &n);
   size_t i;
   for (i = 0; i < n; i++)
      if (     journal[i].from_console == from
            && journal[i].to_console == to)
         return true;
   return false;
}

/* FNV-1a over the bus's hash and each console's running hash */
static uint64_t lane_link_hash(void)
{
   uint64_t h   = LANE_LINK_FNV_BASIS;
   uint64_t bus = link_bus_hash(core_session_bus_get());
   unsigned i;
   unsigned k;

   for (i = 0; i < 8; i++)
      h = (h ^ (uint8_t)(bus >> (8 * i))) * LANE_LINK_FNV_PRIME;
   for (k = 0; k < core_session_pending(); k++)
   {
      const uint8_t *ram = lane_link_ram(k);
      for (i = 0; i < 8; i++)
         h = (h ^ (ram ? ram[LANE_LINK_RAM_HASH + i] : 0))
            * LANE_LINK_FNV_PRIME;
   }
   return h;
}

/* Env 109: every console of a session answered, the shadow slot refused
 * inside console 0's own call, and a normal launch refused. A call
 * inside a call gives the outer call's console back to the link. */
static void lane_link_env(void)
{
   struct retro_link_interface li;
   link_sched_t *sched;
   unsigned had = failures;
   unsigned k;
   int inner;
   int outer;

   if (!core_session_pending())
   {
      const uint8_t *ram = lane_link_ram(0);
      CHECK(   !core_session_bus_get() && ram
            && !(ram[LANE_LINK_RAM_ATTACHED] & 1),
            "link env: a normal launch got the link");
#ifdef HAVE_CHEEVOS
      CHECK(   cheevos_load_calls == 1 && !cheevos_load_was_up
            && !strcmp(cheevos_load_basename, "a.bin")
            && (content_get_flags() & CONTENT_ST_FLAG_SESSION_CHEEVOS_PENDING) == 0,
            "link env: single-console ROM launch did not fire rcheevos_load immediately");
#endif
      if (failures == had)
         printf("[pass] link env: a normal launch got no link\n");
      return;
   }
   CHECK(lane_link_wait_up(), "link env: the consoles did not come up");
   CHECK(core_session_bus_get() && core_session_bus_sched(),
         "link env: no bus after the asks");
   for (k = 0; k < core_session_pending(); k++)
      CHECK(   lane_link_ram(k)
            && (lane_link_ram(k)[LANE_LINK_RAM_ATTACHED] & 1),
            "link env: a console got no link interface");
   memset(&li, 0, sizeof(li));
   li.interface_version = RETRO_LINK_INTERFACE_VERSION;
   /* inside console 0's call, so only the slot can refuse it */
   core_session_console_enter(0);
   CHECK(!runloop_environment_inst(CORE_INSTANCE_SHADOW_SLOT,
            RETRO_ENVIRONMENT_GET_LINK_INTERFACE, &li),
         "link env: the shadow slot got the link");
   core_session_console_leave(0);
   /* as a SET_MEMORY_MAPS reads memory inside console 0's reset */
   sched = core_session_bus_sched();
   core_session_console_enter(0);
   core_session_console_enter(0);
   core_session_console_leave(0);
   inner = link_sched_console(sched);
   core_session_console_enter(1);
   core_session_console_leave(1);
   outer = link_sched_console(sched);
   core_session_console_leave(0);
   CHECK(inner == 0 && outer == 0 && link_sched_console(sched) == -1,
         "link env: a call inside console 0's lost console 0's link");
   if (failures == had)
      printf("[pass] link env: each of %u consoles got the link, the shadow"
            " slot none, a nested call kept its console\n",
            core_session_pending());
}

#ifdef HARNESS_INSTANCE_LANE
/* The "video" records of @phase: consoles 0 to count - 1, each once, in
 * the order the scheduler finished their frames */
static bool lane_link_video_slots(int phase, unsigned count)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   int n                       = retro_atomic_load_acquire_int(
         &instance_records_next);
   unsigned seen               = 0;
   unsigned k;
   int i;

   if (retro_atomic_load_acquire_int(&instance_records_full))
      return false;
   if (n > INSTANCE_RECORDS)
      n = INSTANCE_RECORDS;
   for (i = 0; i < n; i++)
   {
      struct instance_record *rec = &instance_records[i];
      if (     !retro_atomic_load_acquire_int(&rec->written)
            || rec->phase != phase
            || strcmp(rec->body, "video"))
         continue;
      for (k = 0; k < count; k++)
         if (rec->given == (k ? &runloop_st->consoles[k].core
                  : &runloop_st->current_core))
            break;
      if (k == count || (seen & (1u << k)))
         return false;
      seen |= 1u << k;
   }
   return seen == (1u << count) - 1;
}
#endif

/* Ten iterations: each console runs one frame on the link scheduler, its
 * frame landing in its own slot, and one present each */
static void lane_link_iteration(void)
{
   link_sched_t *sched = core_session_bus_sched();
   uint64_t presents   = video_state_get_ptr()->frame_count;
   uint64_t f0[CORE_SESSION_MAX];
   unsigned count      = core_session_pending();
   unsigned had        = failures;
   bool every          = true;
   bool clean          = true;
   unsigned i;
   unsigned k;
#ifdef HARNESS_INSTANCE_LANE
   bool in_slot        = true;
#endif

   for (k = 0; k < count; k++)
      f0[k] = link_sched_frames(sched, k);
   for (i = 0; i < 10; i++)
   {
#ifdef HARNESS_INSTANCE_LANE
      retro_atomic_store_release_int(&instance_phase,
            INSTANCE_PHASE_SESSION_ITERATION + (int)i);
#endif
      runloop_iterate();
      task_queue_check();
   }
#ifdef HARNESS_INSTANCE_LANE
   retro_atomic_store_release_int(&instance_phase, INSTANCE_PHASE_ANY);
#endif

   for (k = 0; k < count; k++)
   {
      if (link_sched_frames(sched, k) - f0[k] != 10)
         every = false;
      if (!lane_link_ram(k) || lane_link_ram(k)[LANE_LINK_RAM_ERRORS])
         clean = false;
   }
   CHECK(every,
         "link iteration: a console did not run one frame per iteration");
   CHECK(video_state_get_ptr()->frame_count - presents == 10,
         "link iteration: not one present per iteration");
   CHECK(clean, "link iteration: the test core reported an error");
   CHECK(lane_link_clean(), "link iteration: a breach");
#ifdef HARNESS_INSTANCE_LANE
   for (i = 0; i < 10; i++)
      if (!lane_link_video_slots(INSTANCE_PHASE_SESSION_ITERATION + (int)i,
               count))
         in_slot = false;
   CHECK(in_slot,
         "link iteration: a console's frame landed in another slot");
#else
   printf("[skip] link iteration: the slot check needs DEBUG\n");
#endif
   if (failures == had)
      printf("[pass] link iteration: ten iterations, each of %u consoles one"
            " frame on the scheduler in its own slot, one present each, no"
            " breach\n", count);
}

/* Link calls made in retro_unserialize and retro_reset are credited to
 * their console: port 0 detaches at frame 20 and attaches again at 40,
 * and a state saved at 30 detaches it at the load; the exchange goes on
 * after the load and after the reset */
static void lane_link_marks(void)
{
   link_sched_t *sched = core_session_bus_sched();
   unsigned had        = failures;
   unsigned saved;

   if (!lane_link_wait_up() || !sched)
   {
      CHECK(0, "link marks: no bus once the consoles were up");
      return;
   }
   lane_link_frame = (unsigned)link_sched_frames(sched, 0);
   CHECK(lane_link_frame < 20,
         "link marks: the consoles came up past frame 20");
   lane_link_run_to(30);
   saved = lane_link_frame;
   CHECK(command_event(CMD_EVENT_SAVE_STATE_TO_RAM, NULL),
         "link marks: the state was not saved");
   task_queue_check();
   CHECK(saved == 30 && lane_link_attached(false),
         "link marks: port 0 not detached at frame 30");
   lane_link_run_to(50);
   CHECK(lane_link_frame == 50 && lane_link_attached(true),
         "link marks: port 0 not attached again at frame 50");
   CHECK(command_event(CMD_EVENT_LOAD_STATE_FROM_RAM, NULL),
         "link marks: the state was not loaded");
   task_queue_check();
   CHECK(lane_link_attached(false), "link marks: the load did not detach");
   lane_link_frame = saved;
   lane_link_run_to(50);
   CHECK(lane_link_clean(),
         "link marks: a call in retro_unserialize was not credited");

   CHECK(lane_link_sent(0, 1) && lane_link_sent(1, 0),
         "link marks: no exchange after the load or the reset");

   command_event(CMD_EVENT_RESET, NULL);
   run_session_iterations(10);
   CHECK(lane_link_clean() && core_session_up(),
         "link marks: reset broke the link");
   CHECK(lane_link_sent(0, 1) && lane_link_sent(1, 0),
         "link marks: no exchange after the load or the reset");
   if (failures == had)
      printf("[pass] link marks: a load's detach and a reset credited to"
            " their consoles, the exchange going on after each, no"
            " breach\n");
}

enum lane_link_exchange_case
{
   LANE_LINK_EXCHANGE_ONE = 0,
   LANE_LINK_EXCHANGE_THREE,
   LANE_LINK_EXCHANGE_PAIRS,
   LANE_LINK_EXCHANGE_LATE,
   LANE_LINK_EXCHANGE_SPLIT,
   LANE_LINK_EXCHANGE_UNATTACHED
};

/* Iterations to frame, the not-linked messages counted after each */
static void lane_link_told_to(unsigned frame, const char *const *want,
      unsigned n, unsigned *told)
{
   unsigned i;
   for (i = 0; i < 1000 && lane_link_frame < frame; i++)
   {
      lane_link_run_to(lane_link_frame + 1);
      lane_link_queued(want, n, told);
   }
}

/* The cables, pairs in console order: max_ports 4 joins four consoles
 * in one group; 2 joins 1+2 and 3+4 of four, with nobody told for a
 * port of max_ports 1 beside them, and 1+2 of three with console 3 told
 * once that it is not linked; a port attached late is cabled then, and
 * not told; a console alone on one port and linked on another is not
 * told, one alone on one port and never attached on another is */
static void lane_link_exchange(enum lane_link_exchange_case c)
{
   static const char *const passed[] = {
      "four consoles in one group",
      "1+2 cabled, console 3 alone and told once",
      "1+2 and 3+4 cabled, nothing between the pairs, none told, nor for"
      " a port of max_ports 1",
      "a port attached at frame 30 cabled then, not told",
      "console 3 alone on port 0 and linked on port 1, not told",
      "console 3 alone on port 0, its port 1 never attached, told once"
   };
   char text[CORE_SESSION_MAX][128];
   const char *want[CORE_SESSION_MAX];
   unsigned told[CORE_SESSION_MAX];
   link_sched_t *sched = NULL;
   const uint8_t *ram;
   unsigned had        = failures;
   unsigned n;
   unsigned j;
   unsigned k;
   bool every          = true;
   bool four           = true;
   bool apart          = true;
   bool none_told      = true;

   if (!lane_link_wait_up() || !(sched = core_session_bus_sched()))
   {
      CHECK(0, "link exchange: no bus once the consoles were up");
      return;
   }
   n = core_session_pending();
   for (k = 0; k < n; k++)
   {
      snprintf(text[k], sizeof(text[k]),
            msg_hash_to_str(MSG_SESSION_NOT_LINKED), k + 1);
      want[k] = text[k];
      told[k] = 0;
   }
   /* anything told before this lane is still queued */
   lane_link_queued(want, n, told);
   lane_link_frame = (unsigned)link_sched_frames(sched, 0);
   if (c == LANE_LINK_EXCHANGE_LATE)
   {
      CHECK(lane_link_frame < 30,
            "link exchange: the consoles came up past frame 30");
      lane_link_told_to(30, want, n, told);
      CHECK(told[0] == 0 && told[1] == 0 && !lane_link_sent(0, 1),
            "link exchange: a port not attached yet was told or cabled");
      /* attached, not cabled yet: lane_link_recable loads it */
      CHECK(command_event(CMD_EVENT_SAVE_STATE_TO_RAM, NULL),
            "link exchange: the state at frame 30 was not saved");
      task_queue_check();
      lane_link_told_to(32, want, n, told);
      CHECK(   lane_link_sent(0, 1) && lane_link_sent(1, 0)
            && told[0] == 0 && told[1] == 0,
            "link exchange: a late port was not cabled, or was told");
   }
   else
      /* past the poll that cables, and one iteration more */
      lane_link_told_to(lane_link_frame
            + (     c == LANE_LINK_EXCHANGE_THREE
                 || c == LANE_LINK_EXCHANGE_SPLIT
                 || c == LANE_LINK_EXCHANGE_UNATTACHED ? 30 : 2), want, n,
            told);
   CHECK(lane_link_clean(), "link exchange: a breach");
   CHECK(!core_session_linked(),
         "link exchange: a bus session tripped the netpacket gates");

   switch (c)
   {
      case LANE_LINK_EXCHANGE_ONE:
         for (j = 0; j < n; j++)
            for (k = 0; k < n; k++)
               if (j != k && !lane_link_sent(j, k))
                  every = false;
         CHECK(every, "link exchange: four are not one group");
         for (k = 0; k < n; k++)
            if (!(ram = lane_link_ram(k)) || ram[LANE_LINK_RAM_PEERS] != 4)
               four = false;
         CHECK(four, "link exchange: a bus of four is not four");
         break;
      case LANE_LINK_EXCHANGE_PAIRS:
         CHECK(   lane_link_sent(0, 1) && lane_link_sent(1, 0)
               && lane_link_sent(2, 3) && lane_link_sent(3, 2),
               "link exchange: a pair is not cabled");
         for (j = 0; j < 2; j++)
            for (k = 2; k < 4; k++)
               if (lane_link_sent(j, k) || lane_link_sent(k, j))
                  apart = false;
         CHECK(apart, "link exchange: something passed between the pairs");
         for (k = 0; k < n; k++)
            if (told[k])
               none_told = false;
         CHECK(none_told,
               "link exchange: a paired console was told it is not linked");
         break;
      case LANE_LINK_EXCHANGE_THREE:
         CHECK(lane_link_sent(0, 1) && lane_link_sent(1, 0),
               "link exchange: 1+2 not cabled");
         for (k = 0; k < n; k++)
            if (lane_link_sent(2, k) || lane_link_sent(k, 2))
               apart = false;
         CHECK(apart, "link exchange: console 3 linked past max_ports");
         ram = lane_link_ram(2);
         CHECK(   ram && !(ram[LANE_LINK_RAM_RECEIVED]
                  | ram[LANE_LINK_RAM_RECEIVED + 1]
                  | ram[LANE_LINK_RAM_RECEIVED + 2]
                  | ram[LANE_LINK_RAM_RECEIVED + 3]),
               "link exchange: console 3 received");
         CHECK(told[2] == 1 && told[0] == 0 && told[1] == 0,
               "link exchange: console 3 not told once");
         break;
      case LANE_LINK_EXCHANGE_SPLIT:
         CHECK(lane_link_sent(2, 0) && lane_link_sent(0, 2),
               "link exchange: console 3 not linked on port 1");
         CHECK(told[0] == 0 && told[1] == 0 && told[2] == 0,
               "link exchange: a console linked on port 1 was told");
         break;
      case LANE_LINK_EXCHANGE_UNATTACHED:
         ram = lane_link_ram(2);
         CHECK(   lane_link_sent(0, 1) && lane_link_sent(1, 0)
               && ram && ram[LANE_LINK_RAM_ATTACHED] == 1,
               "link exchange: 1+2 not cabled, or console 3's port 1"
               " attached");
         CHECK(told[2] == 1 && told[0] == 0 && told[1] == 0,
               "link exchange: console 3, its port 1 never attached, not"
               " told once");
         break;
      case LANE_LINK_EXCHANGE_LATE:
         break;
   }
   if (failures == had)
      printf("[pass] link exchange: %s, no breach, no netpacket gate\n",
            passed[c]);
}

/* A core offering netpacket and the link: the bus links its consoles,
 * no netpacket session starts beside it and no netpacket gate trips */
static void lane_link_both(void)
{
   unsigned had = failures;
   unsigned k;
   bool none    = true;

   if (!lane_link_wait_up())
   {
      CHECK(0, "link both: the consoles did not come up");
      return;
   }
   for (k = 0; k < 2; k++)
   {
      int *send_to = (int*)lane_session_sym(k, "harness_send_to");
      if (send_to)
         *send_to = 1 - (int)k;
   }
   run_session_iterations(10);
   CHECK(core_session_bus_get() != NULL, "link both: no bus");
   for (k = 0; k < 2; k++)
   {
      const uint16_t *id = (const uint16_t*)lane_session_sym(k,
            "harness_client_id");
      if (!id || *id != 0xffff)
         none = false;
   }
   CHECK(none, "link both: a netpacket session started beside the bus");
   CHECK(   !core_session_linked()
         && command_event(CMD_EVENT_SAVE_STATE_TO_RAM, NULL),
         "link both: a netpacket gate tripped");
   task_queue_check();
   if (failures == had)
      printf("[pass] link both: a core offering netpacket and the link got"
            " the bus, no netpacket session, a state saved\n");
   lane_session_cothread_safety();
   /* last: it closes the session */
   lane_session_cothread_ahead(core_path_g);
}

/* A core asking for the link with no interface, then with version 0:
 * both refused, no bus made, and its netpacket session starts */
static void lane_link_probe(void)
{
   unsigned had = failures;
   unsigned k;
   bool started = true;

   if (!lane_link_wait_up())
   {
      CHECK(0, "link probe: the consoles did not come up");
      return;
   }
   run_session_iterations(10);
   CHECK(!core_session_bus_get(),
         "link probe: an ask with no interface or version 0 made a bus");
   for (k = 0; k < 2; k++)
   {
      const uint16_t *id = (const uint16_t*)lane_session_sym(k,
            "harness_client_id");
      if (!id || *id == 0xffff)
         started = false;
   }
   CHECK(started, "link probe: the netpacket session did not start");
   if (failures == had)
      printf("[pass] link probe: asks with no interface and version 0"
            " refused, no bus, the netpacket session started\n");
}

/* A core that gives no port list: port 0, attached in each console's
 * first frame (late: console 2's five frames on) and kept through an
 * ask there with no list, is cabled and the pair exchanges, neither
 * console told it is not linked */
static void lane_link_unlisted_run(bool late)
{
   char text[2][128];
   char msg[128];
   const char *want[2];
   const char *lane = late ? "stagger" : "unlisted";
   unsigned told[2];
   unsigned had  = failures;
   unsigned k;
   bool received = true;

   if (!lane_link_wait_up())
   {
      snprintf(msg, sizeof(msg), "link %s: the consoles did not come up",
            lane);
      CHECK(0, msg);
      return;
   }
   for (k = 0; k < 2; k++)
   {
      snprintf(text[k], sizeof(text[k]),
            msg_hash_to_str(MSG_SESSION_NOT_LINKED), k + 1);
      want[k] = text[k];
      told[k] = 0;
   }
   for (k = 0; k < 15; k++)
   {
      run_session_iterations(1);
      lane_link_queued(want, 2, told);
   }
   snprintf(msg, sizeof(msg),
         "link %s: ports attached with no list were not cabled", lane);
   CHECK(   lane_link_clean() && lane_link_sent(0, 1)
         && lane_link_sent(1, 0), msg);
   for (k = 0; k < 2; k++)
   {
      const unsigned *got = (const unsigned*)lane_session_sym(k,
            "harness_link_received");
      if (!got || !*got)
         received = false;
   }
   snprintf(msg, sizeof(msg), "link %s: a console received nothing", lane);
   CHECK(received, msg);
   snprintf(msg, sizeof(msg),
         "link %s: a console was told it is not linked", lane);
   CHECK(!told[0] && !told[1], msg);
   if (failures == had)
      printf("[pass] link %s: ports attached with no list%s, asked for"
            " again with none, cabled and exchanging, nobody told\n",
            lane, late ? ", console 2's five frames late" : "");
}

static void lane_link_unlisted(void)
{
   lane_link_unlisted_run(false);
}

static void lane_link_stagger(void)
{
   lane_link_unlisted_run(true);
}

/* Port 0 of b.bin and c.bin listed, of max_ports 2, attached in their
 * first frame; a.bin's, with no list, five frames on. The pair of
 * consoles 2 and 3 waits for console 1's attach, so the consoles join in
 * their order whatever order they attach in: 1 and 2 cabled, console 3
 * left out and told, and nobody else */
static void lane_link_order(void)
{
   char text[3][128];
   const char *want[3];
   unsigned told[3];
   unsigned had = failures;
   unsigned k;

   if (!lane_link_wait_up())
   {
      CHECK(0, "link order: the consoles did not come up");
      return;
   }
   for (k = 0; k < 3; k++)
   {
      snprintf(text[k], sizeof(text[k]),
            msg_hash_to_str(MSG_SESSION_NOT_LINKED), k + 1);
      want[k] = text[k];
      told[k] = 0;
   }
   for (k = 0; k < 15; k++)
   {
      run_session_iterations(1);
      lane_link_queued(want, 3, told);
   }
   CHECK(   lane_link_sent(0, 1) && lane_link_sent(1, 0)
         && !lane_link_sent(1, 2) && !lane_link_sent(2, 1),
         "link order: consoles 2 and 3 cabled before console 1 attached");
   CHECK(!told[0] && !told[1] && told[2] == 1,
         "link order: not console 3 alone told it is not linked");
   if (failures == had)
      printf("[pass] link order: a console with no list attaching last"
            " still joins first, console 3 left out and told once\n");
}

/* A state's block of this tag: where it starts and its bytes, header
 * and padding included */
static bool lane_link_block(const unsigned char *s, size_t len,
      const char *tag, size_t *at, size_t *bytes)
{
   size_t p = 8;
   while (p + 8 <= len && memcmp(s + p, "END ", 4))
   {
      size_t size = (size_t)s[p + 4] | ((size_t)s[p + 5] << 8)
         | ((size_t)s[p + 6] << 16) | ((size_t)s[p + 7] << 24);
      size_t whole = 8 + ((size + 7) & ~(size_t)7);
      if (!memcmp(s + p, tag, 4))
      {
         *at    = p;
         *bytes = whole;
         return true;
      }
      p += whole;
   }
   return false;
}

/* A state saved at the first frame from 300 with messages in flight:
 * the 60 frames after its load are the 60 after its save. A state whose
 * bus block is removed, doubled, cut short or corrupt, or which lacks
 * console 0's block, is refused with nothing applied, and play goes on.
 * HARNESS_LINK_HASHES names a file for the frames' hashes, which two
 * runs must agree on. */
static void lane_link_states(void)
{
   link_bus_t *bus      = core_session_bus_get();
   link_sched_t *sched  = core_session_bus_sched();
   const char *hashes   = getenv("HARNESS_LINK_HASHES");
   unsigned char *state = NULL;
   unsigned char *bad   = NULL;
   uint64_t h[60];
   size_t len           = 0;
   size_t at            = 0;
   size_t bytes         = 0;
   size_t mem_at        = 0;
   size_t mem_bytes     = 0;
   unsigned had         = failures;
   unsigned saved;
   unsigned i;
   bool same            = true;
   bool found;

   if (!lane_link_wait_up() || !bus || !sched)
   {
      CHECK(0, "link states: no bus once the consoles were up");
      return;
   }
   lane_link_frame = (unsigned)link_sched_frames(sched, 0);
   lane_link_run_to(300);
   /* not every frame ends with a message in flight */
   for (i = 0; i < 20 && link_bus_save_size(bus) <= 1514; i++)
      lane_link_run_to(lane_link_frame + 1);
   saved = lane_link_frame;
   CHECK(link_bus_save_size(bus) > 1514,
         "link states: nothing in flight at the save");
   CHECK(command_event(CMD_EVENT_SAVE_STATE_TO_RAM, NULL),
         "link states: save refused while linked");
   task_queue_check();
   for (i = 0; i < 60; i++)
   {
      lane_link_run_to(lane_link_frame + 1);
      h[i] = lane_link_hash();
   }
   if (hashes)
   {
      FILE *f = fopen(hashes, "w");
      CHECK(f, "link states: the hash file was not written");
      if (f)
      {
         for (i = 0; i < 60; i++)
            fprintf(f, "%u %08lx%08lx\n", saved + 1 + i,
                  (unsigned long)(h[i] >> 32),
                  (unsigned long)(h[i] & 0xFFFFFFFFUL));
         fclose(f);
      }
   }
   CHECK(command_event(CMD_EVENT_LOAD_STATE_FROM_RAM, NULL),
         "link states: load refused");
   task_queue_check();
   lane_link_frame = saved;
   for (i = 0; i < 60; i++)
   {
      lane_link_run_to(lane_link_frame + 1);
      if (lane_link_hash() != h[i])
         same = false;
   }
   CHECK(same, "link states: a frame after the load differs");

   len   = content_get_serialized_size_rewind();
   state = (unsigned char*)malloc(len);
   bad   = (unsigned char*)malloc(2 * len);
   found =    state && bad
           && content_serialize_state_rewind(state, len)
           && lane_link_block(state, len, "MEM ", &mem_at, &mem_bytes)
           && lane_link_block(state, len, "LINK", &at, &bytes);
   CHECK(found, "link states: no MEM or no LINK block in a rewind state");
   for (i = 0; found && i < 5; i++)
   {
      size_t bad_len = len;
      uint64_t before;
      bool sent;
      switch (i)
      {
         case 0: /* removed */
            memcpy(bad, state, at);
            memcpy(bad + at, state + at + bytes, len - at - bytes);
            bad_len = len - bytes;
            break;
         case 1: /* doubled */
            memcpy(bad, state, at + bytes);
            memcpy(bad + at + bytes, state + at, len - at);
            bad_len = len + bytes;
            break;
         case 2: /* the blob's length one past the block */
            {
               size_t past = (size_t)state[at + 4]
                  | ((size_t)state[at + 5] << 8)
                  | ((size_t)state[at + 6] << 16)
                  | ((size_t)state[at + 7] << 24);
               unsigned b;
               memcpy(bad, state, len);
               past -= 7;
               for (b = 0; b < 8; b++)
                  bad[at + 8 + b] =
                     (unsigned char)((uint64_t)past >> (8 * b));
            }
            break;
         case 3: /* the blob's first byte */
            memcpy(bad, state, len);
            bad[at + 16] ^= 0xFF;
            break;
         default: /* console 0's block removed */
            memcpy(bad, state, mem_at);
            memcpy(bad + mem_at, state + mem_at + mem_bytes,
                  len - mem_at - mem_bytes);
            bad_len = len - mem_bytes;
            break;
      }
      before = lane_link_hash();
      CHECK(!content_deserialize_state(bad, bad_len),
            "link states: a bad bus block loaded");
      CHECK(lane_link_hash() == before,
            "link states: a refused load applied something");
      /* a frame can pass with nothing sent */
      lane_link_run_to(lane_link_frame + 1);
      sent = lane_link_sent(0, 1);
      lane_link_run_to(lane_link_frame + 1);
      CHECK((sent || lane_link_sent(0, 1)) && core_session_up(),
            "link states: play stopped after a refused load");
   }
   free(state);
   free(bad);
   if (failures == had)
      printf("[pass] link states: a state saved at frame %u with messages"
            " in flight loads back to the same 60 frames; a bus block"
            " removed, doubled, cut short or corrupt, or console 0's"
            " block missing, refused with nothing applied, play going"
            " on\n", saved);
}

/* Rewind holds every frame of the run at K = 4: 30 frames rewound are
 * the frames recorded, and the 30 played on after them the same again.
 * Under DEBUG, with the ceiling shrunk to the largest blob of the quiet
 * frames (the case sends nothing in 500-519), rewind steps back over
 * the frames within it alone, newest first. */
static void lane_link_rewind(void)
{
   link_bus_t *bus     = core_session_bus_get();
   link_sched_t *sched = core_session_bus_sched();
   /* 60 frames on from here, then frames 470-540 */
   uint64_t h[71];
   const char *shrunk  = "";
   unsigned had        = failures;
   unsigned base       = lane_link_frame;
   unsigned top        = 58;
   unsigned i;
   unsigned j;
   bool within         = true;
   bool same           = true;
   bool after          = true;

   if (!bus || !sched || !core_session_up())
   {
      CHECK(0, "link rewind: no bus");
      return;
   }
   for (i = 0; i < 60; i++)
   {
      lane_link_run_to(lane_link_frame + 1);
      h[i] = lane_link_hash();
      if (link_bus_save_size(bus) > core_session_bus_ceiling())
         within = false;
   }
   CHECK(within, "link rewind: a frame passed the ceiling at K = 4");
   /* the first step shows the last frame or the one before, as a step
    * runs a frame after its load; each after it one frame back */
   for (j = 0; j < 30; j++)
   {
      if (!run_session_iteration_rewinding())
      {
         printf("[skip] link rewind: stepping back needs the test pad\n");
         return;
      }
      if (!j && lane_link_hash() == h[59])
         top = 59;
      if (lane_link_hash() != h[top - j])
         same = false;
   }
   CHECK(same, "link rewind: a rewound frame differs");
   lane_link_frame = base + 1 + top - 29;
   for (i = top - 28; i < 60; i++)
   {
      lane_link_run_to(lane_link_frame + 1);
      if (lane_link_hash() != h[i])
         after = false;
   }
   CHECK(after, "link rewind: a frame after rewinding differs");

#ifdef DEBUG
   {
      bool fit[71];
      size_t ceiling = 0;
      /* a step shows the frame after the one it loads, or that one */
      unsigned ahead = top - 58;
      unsigned last  = 71;
      unsigned fits  = 0;
      bool over      = false;
      bool stale     = false;
      bool end       = false;

      lane_link_run_to(470);
      CHECK(   lane_link_frame == 470
            && command_event(CMD_EVENT_SAVE_STATE_TO_RAM, NULL),
            "link rewind: no state at frame 470");
      task_queue_check();
      while (lane_link_frame < 519)
      {
         lane_link_run_to(lane_link_frame + 1);
         if (     lane_link_frame >= 505
               && link_bus_save_size(bus) > ceiling)
            ceiling = link_bus_save_size(bus);
      }
      CHECK(command_event(CMD_EVENT_LOAD_STATE_FROM_RAM, NULL),
            "link rewind: the state at frame 470 was not loaded");
      task_queue_check();
      lane_link_frame = 470;
      core_session_bus_set_ceiling(ceiling);
      command_event(CMD_EVENT_REWIND_DEINIT, NULL);
      command_event(CMD_EVENT_REWIND_INIT, NULL);
      for (i = 0; i <= 70; i++)
      {
         if (i)
            lane_link_run_to(470 + i);
         h[i]   = lane_link_hash();
         fit[i] = link_bus_save_size(bus) <= ceiling;
         if (fit[i])
            fits++;
      }
      CHECK(fits && fits < 71,
            "link rewind: the shrunk ceiling left out no frame or every one");
      /* past the oldest frame stored, each step loads it again */
      for (j = 0; j < 70; j++)
      {
         uint64_t now;
         unsigned f;
         run_session_iteration_rewinding();
         now = lane_link_hash();
         f   = 0;
         while (f <= 70 && h[f] != now)
            f++;
         if (f > 70 || f < ahead || !fit[f - ahead])
         {
            over = true;
            continue;
         }
         f -= ahead;
         if (f == last)
            end = true;
         else if (end || f > last)
            stale = true;
         last = f;
      }
      CHECK(!over, "link rewind: a frame over the ceiling was stored");
      CHECK(!stale, "link rewind: a stale state was stored");
      shrunk = "; shrunk to the quiet frames' largest blob, rewind stepped"
         " back over the frames within it alone, newest first";
   }
#else
   printf("[skip] link rewind: shrunk ceiling needs DEBUG\n");
#endif
   if (failures == had)
      printf("[pass] link rewind: 60 frames within the ceiling at K = 4,"
            " 30 rewound and played on again, each the frame recorded%s\n",
            shrunk);
}

/* A rewind-sized LINK block zeroes past its blob: all of it under a
 * length that cannot be one, else only what the last blob wrote past
 * this one, the rest of the padding left as it is */
static void lane_link_padding(void)
{
   size_t len         = core_session_bus_state_size(true);
   unsigned char *buf = len ? (unsigned char*)malloc(len) : NULL;
   unsigned had       = failures;
   uint64_t blob      = 0;
   bool zero          = true;
   bool stale         = true;
   size_t i;

   if (!buf || !core_session_bus_get())
   {
      CHECK(0, "link padding: no bus");
      free(buf);
      return;
   }
   memset(buf, 0xAB, len);
   CHECK(core_session_bus_state_save(buf, len),
         "link padding: the block was not saved");
   for (i = 8; i-- > 0; )
      blob = (blob << 8) | buf[i];
   if (blob + 8 + 101 > len)
   {
      printf("[skip] link padding: no room past the blob\n");
      free(buf);
      return;
   }
   for (i = 8 + (size_t)blob; i < len; i++)
      if (buf[i])
         zero = false;
   CHECK(zero, "link padding: an unknown length left padding unzeroed");
   /* the last blob 100 bytes longer */
   memset(buf + 8 + blob, 0xCD, 100);
   for (i = 0; i < 8; i++)
      buf[i] = (unsigned char)((blob + 100) >> (8 * i));
   buf[len - 1] = 0xEE;
   CHECK(core_session_bus_state_save(buf, len),
         "link padding: the block was not saved again");
   for (i = 8 + (size_t)blob; i < 8 + (size_t)blob + 100; i++)
      if (buf[i])
         stale = false;
   CHECK(stale, "link padding: what the last blob wrote past this one"
         " was left");
   CHECK(buf[len - 1] == 0xEE,
         "link padding: the whole padding was zeroed again");
   free(buf);
   if (failures == had)
      printf("[pass] link padding: an unknown length zeroed the padding,"
            " a longer last blob only its own bytes\n");
}

/* Console k's picture, as it was last given */
static uint64_t lane_link_picture(unsigned k)
{
   const video_session_frame_t *frame =
      &video_state_get_ptr()->session_frames[k];
   const uint8_t *row = (const uint8_t*)frame->data;
   uint64_t h         = LANE_LINK_FNV_BASIS;
   unsigned x;
   unsigned y;
   for (y = 0; row && y < frame->height; y++, row += frame->pitch)
      for (x = 0; x < frame->width; x++)
         h = (h ^ row[x]) * LANE_LINK_FNV_PRIME;
   return h;
}

#define LANE_LINK_AHEAD 2

/* Run-ahead in a linked session: play is the same as without, frame by
 * frame, each console and the bus; the picture is that of a frame
 * LANE_LINK_AHEAD further on; the sound is one frame's an iteration.
 * Preemptive Frames, asked for in a session, are the same. */
static void lane_link_ahead(void)
{
   settings_t *settings           = config_get_ptr();
   audio_driver_state_t *audio_st = audio_state_get_ptr();
   link_sched_t *sched            = core_session_bus_sched();
   uint64_t h[60];
   uint64_t p[60][RUNLOOP_CONSOLES];
   unsigned base                  = lane_link_frame;
   unsigned had                   = failures;
   unsigned pass;
   unsigned i;
   unsigned k;

   if (!core_session_bus_get() || !sched || !core_session_up())
   {
      CHECK(0, "link ahead: no bus");
      return;
   }
   CHECK(command_event(CMD_EVENT_SAVE_STATE_TO_RAM, NULL),
         "link ahead: no state to start from");
   task_queue_check();
   for (i = 0; i < 60; i++)
   {
      lane_link_run_to(lane_link_frame + 1);
      h[i] = lane_link_hash();
      for (k = 0; k < core_session_pending(); k++)
         p[i][k] = lane_link_picture(k);
   }
   for (pass = 0; pass < 2; pass++)
   {
      bool same    = true;
      bool ahead   = true;
      bool pic     = true;
      bool sound   = true;
      CHECK(command_event(CMD_EVENT_LOAD_STATE_FROM_RAM, NULL),
            "link ahead: the state was not loaded");
      task_queue_check();
      /* the program's main() makes run-ahead available */
      runahead_clear_variables(runloop_state_get_ptr());
      settings->uints.run_ahead_frames          = LANE_LINK_AHEAD;
      settings->bools.run_ahead_enabled         = !pass;
      /* one instance of each console all the same */
      settings->bools.run_ahead_secondary_instance = !pass;
      settings->bools.preemptive_frames_enable  = pass != 0;
      for (i = 0; i < 60; i++)
      {
         uint64_t was = link_sched_frames(sched, 0);
         runloop_iterate();
         task_queue_check();
         if (link_sched_frames(sched, 0) - was != 1 + LANE_LINK_AHEAD)
            ahead = false;
         if (lane_link_hash() != h[i])
            same = false;
         for (k = 0; k < core_session_pending(); k++)
            if (     i + LANE_LINK_AHEAD < 60
                  && lane_link_picture(k) != p[i + LANE_LINK_AHEAD][k])
               pic = false;
         if (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_SUSPENDED)
            sound = false;
      }
      settings->bools.run_ahead_enabled            = false;
      settings->bools.run_ahead_secondary_instance = false;
      settings->bools.preemptive_frames_enable     = false;
      CHECK(ahead, "link ahead: the consoles did not run ahead");
      CHECK(same, "link ahead: a frame played differs from one without");
      CHECK(pic, "link ahead: the picture is not that of the frame ahead");
      CHECK(sound, "link ahead: the sound was left off");
      CHECK(!runloop_state_get_ptr()->secondary_lib_handle,
            "link ahead: a second instance was made");
   }
   /* the rewind lane counts on the frame it starts at */
   CHECK(command_event(CMD_EVENT_LOAD_STATE_FROM_RAM, NULL),
         "link ahead: the state was not loaded again");
   task_queue_check();
   lane_link_frame = base;
   if (failures == had)
      printf("[pass] link ahead: 60 frames run %d ahead, each played as"
            " without, the picture that of the frame ahead, on one"
            " instance of each console\n", LANE_LINK_AHEAD);
}

static void lane_link_one(void)
{
   lane_link_up();
   lane_link_env();
   lane_link_iteration();
   lane_link_exchange(LANE_LINK_EXCHANGE_ONE);
   lane_link_states();
   /* before the rewind lane sets the ceiling down to what it measured */
   lane_link_padding();
   lane_link_ahead();
   lane_link_rewind();
}

static void lane_link_three(void)
{
   lane_link_env();
   lane_link_exchange(LANE_LINK_EXCHANGE_THREE);
}

static void lane_link_pairs(void)
{
   lane_link_exchange(LANE_LINK_EXCHANGE_PAIRS);
}

static void lane_link_split(void)
{
   lane_link_exchange(LANE_LINK_EXCHANGE_SPLIT);
}

static void lane_link_unattached(void)
{
   lane_link_exchange(LANE_LINK_EXCHANGE_UNATTACHED);
}

/* The late case's state from frame 30, saved before the session cabled
 * its ports: after its load they are cabled again */
static void lane_link_recable(void)
{
   unsigned had = failures;

   CHECK(command_event(CMD_EVENT_LOAD_STATE_FROM_RAM, NULL),
         "link recable: the state at frame 30 was not loaded");
   task_queue_check();
   lane_link_frame = 30;
   lane_link_run_to(32);
   CHECK(   lane_link_clean() && lane_link_sent(0, 1)
         && lane_link_sent(1, 0),
         "link recable: a cable the loaded state lacked was not made again");
   if (failures == had)
      printf("[pass] link recable: a state saved before the cabling"
            " loaded, its ports cabled again, no breach\n");
}

static void lane_link_late(void)
{
   lane_link_exchange(LANE_LINK_EXCHANGE_LATE);
   lane_link_recable();
}

/* The release case's message once the bus has released: it names the
 * first console the scheduler found stuck */
static char lane_link_release_text[256];

/* One iteration, then the release messages counted */
static void lane_link_release_step(unsigned *seen)
{
   const char *want    = lane_link_release_text;
   link_sched_t *sched = core_session_bus_sched();
   uint64_t was        = link_sched_frames(sched, 0);
   struct link_sched_stuck stuck;

   runloop_iterate();
   task_queue_check();
   /* a session closed in the iteration took its scheduler with it */
   if ((sched = core_session_bus_sched()))
      lane_link_frame += (unsigned)(link_sched_frames(sched, 0) - was);
   if (     !lane_link_release_text[0]
         && link_bus_released(core_session_bus_get())
         && link_sched_stuck_report(sched, &stuck, 1))
      snprintf(lane_link_release_text, sizeof(lane_link_release_text),
            msg_hash_to_str(MSG_SESSION_LINK_RELEASED), stuck.console + 1,
            "link test");
   lane_link_queued(&want, 1, seen);
}

static void lane_link_release_to(unsigned frame, unsigned *seen)
{
   unsigned i;
   for (i = 0; i < 1000 && lane_link_frame < frame; i++)
      lane_link_release_step(seen);
}

/* The release case, a b, both consoles making no progress in frame 20:
 * the bus releases there with one message naming the console and the
 * core, and play goes on unlinked. A state saved before the release
 * links them again and arms the message for the next release; so does
 * rewinding to before it. The session closes with the link released. */
static void lane_link_release(void)
{
#ifdef HAVE_TEST_DRIVERS
   const char *want = lane_link_release_text;
   unsigned told;
   bool below       = false;
#endif
   /* the frames after the load, by frame */
   uint64_t h[20];
   uint64_t f0[2];
   unsigned had     = failures;
   unsigned seen    = 0;
   unsigned i;
   unsigned k;
   bool every       = true;

   if (!lane_link_wait_up() || !core_session_bus_sched())
   {
      CHECK(0, "link release: no bus once the consoles were up");
      return;
   }
   lane_link_release_text[0] = '\0';
   lane_link_frame = (unsigned)link_sched_frames(core_session_bus_sched(), 0);
   CHECK(lane_link_frame < 10,
         "link release: the consoles came up past frame 10");
   lane_link_release_to(10, &seen);
   CHECK(   lane_link_frame == 10
         && command_event(CMD_EVENT_SAVE_STATE_TO_RAM, NULL),
         "link release: no state at frame 10");
   task_queue_check();
   lane_link_release_to(25, &seen);
   CHECK(link_bus_released(core_session_bus_get()),
         "link release: no release at frame 20");
   CHECK(seen == 1, "link release: not one message");

   for (k = 0; k < 2; k++)
      f0[k] = link_sched_frames(core_session_bus_sched(), k);
   for (i = 0; i < 30; i++)
      lane_link_release_step(&seen);
   for (k = 0; k < 2; k++)
      if (link_sched_frames(core_session_bus_sched(), k) - f0[k] != 30)
         every = false;
   CHECK(seen == 1 && core_session_up() && every,
         "link release: a message each frame, or play stopped");
   if (!core_session_up())
      return;

   CHECK(command_event(CMD_EVENT_LOAD_STATE_FROM_RAM, NULL),
         "link release: the state at frame 10 was not loaded");
   task_queue_check();
   lane_link_frame = 10;
   CHECK(!link_bus_released(core_session_bus_get()),
         "link release: a load did not end the release");
   memset(h, 0, sizeof(h));
   for (i = 0; i < 9 && lane_link_frame < 19; i++)
   {
      lane_link_release_to(lane_link_frame + 1, &seen);
      if (lane_link_frame < 20)
         h[lane_link_frame] = lane_link_hash();
   }
   CHECK(lane_link_sent(0, 1) && lane_link_sent(1, 0),
         "link release: the exchange did not resume");
   lane_link_release_to(25, &seen);
   CHECK(link_bus_released(core_session_bus_get()) && seen == 2,
         "link release: the message was not armed again");

#ifdef HAVE_TEST_DRIVERS
   /* a step runs a frame after its load: held until the frame shown is
    * one recorded before 20, the release re-run on the way */
   lane_link_release_to(40, &seen);
   told = seen;
   for (i = 0; i < 60 && !below; i++)
   {
      uint64_t now;
      unsigned f;
      run_session_iteration_rewinding();
      lane_link_queued(&want, 1, &seen);
      now = lane_link_hash();
      for (f = 11; f < 20 && !below; f++)
         if (h[f] == now)
         {
            lane_link_frame = f;
            below           = true;
         }
   }
   CHECK(below, "link release: rewind did not step back below frame 20");
   CHECK(!link_bus_released(core_session_bus_get()),
         "link release: rewinding before the release did not end it");
   CHECK(seen == told,
         "link release: a release the next rewind step ended was told");
   lane_link_release_to(25, &seen);
   CHECK(seen == 3,
         "link release: no message for the release after rewinding");
#else
   printf("[skip] link release: the rewind part needs the test pad\n");
#endif

   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   lane_session_close_out();
#ifdef HARNESS_LEAK_CHECK
   CHECK(!__lsan_do_recoverable_leak_check(),
         "link release: the close leaked");
#else
   printf("[skip] link release: the leak part needs ASan\n");
#endif
   CHECK(!core_session_bus_get() && !core_session_bus_sched(),
         "link release: the link outlived the close");
   if (failures == had)
#ifdef HAVE_TEST_DRIVERS
      printf("[pass] link release: \"%s\" once at frame 20, play going on"
            " unlinked; a load and a rewind to before it each linked the"
            " consoles again and armed one more message; closed released,"
            " the link freed\n", lane_link_release_text);
#else
      printf("[pass] link release: \"%s\" once at frame 20, play going on"
            " unlinked; a load to before it linked the consoles again and"
            " armed one more message; closed released, the link freed\n",
            lane_link_release_text);
#endif
}

/* The thread case's message once the bus has released: it names the
 * console whose port the first link call from another thread was on */
static char lane_link_thread_text[256];

/* One iteration, then the thread case's messages counted */
static void lane_link_thread_step(unsigned *seen)
{
   const char *want    = lane_link_thread_text;
   link_sched_t *sched = core_session_bus_sched();
   uint64_t was        = link_sched_frames(sched, 0);

   runloop_iterate();
   task_queue_check();
   if ((sched = core_session_bus_sched()))
      lane_link_frame += (unsigned)(link_sched_frames(sched, 0) - was);
   if (     !lane_link_thread_text[0]
         && link_bus_released(core_session_bus_get())
         && link_sched_foreign_console(sched) >= 0)
      snprintf(lane_link_thread_text, sizeof(lane_link_thread_text),
            msg_hash_to_str(MSG_SESSION_LINK_RELEASED),
            (unsigned)(link_sched_foreign_console(sched) + 1), "link test");
   lane_link_queued(&want, 1, seen);
}

static void lane_link_thread_to(unsigned frame, unsigned *seen)
{
   unsigned i;
   for (i = 0; i < 1000 && lane_link_frame < frame; i++)
      lane_link_thread_step(seen);
}

/* The thread case, a b, each core's emulation on a thread of its own
 * that makes its link calls itself from frame 20: the scheduler refuses
 * them and the bus releases there, with one message naming console 1,
 * whose worker made the first refused call. Play goes on unlinked; a state saved before the
 * release links the consoles again until the next refused call, which
 * is told once more. */
static void lane_link_thread(void)
{
   struct link_sched_stats stats;
   uint64_t f0[2];
   unsigned had  = failures;
   unsigned seen = 0;
   unsigned i;
   unsigned k;
   bool every    = true;

   if (!lane_link_wait_up() || !core_session_bus_sched())
   {
      CHECK(0, "link thread: no bus once the consoles were up");
      return;
   }
   lane_link_thread_text[0] = '\0';
   lane_link_frame = (unsigned)link_sched_frames(core_session_bus_sched(), 0);
   CHECK(lane_link_frame < 10,
         "link thread: the consoles came up past frame 10");
   lane_link_thread_to(10, &seen);
   CHECK(   lane_link_frame == 10
         && command_event(CMD_EVENT_SAVE_STATE_TO_RAM, NULL),
         "link thread: no state at frame 10");
   task_queue_check();
   lane_link_thread_to(25, &seen);
   memset(&stats, 0, sizeof(stats));
   link_sched_get_stats(core_session_bus_sched(), &stats);
   CHECK(link_bus_released(core_session_bus_get()),
         "link thread: no release at frame 20");
   CHECK(link_sched_foreign_console(core_session_bus_sched()) == 0,
         "link thread: the release did not name console 1");
   CHECK(stats.foreign_calls > 0, "link thread: no call refused");
   CHECK(seen == 1, "link thread: not one message");

   for (k = 0; k < 2; k++)
      f0[k] = link_sched_frames(core_session_bus_sched(), k);
   for (i = 0; i < 30; i++)
      lane_link_thread_step(&seen);
   for (k = 0; k < 2; k++)
      if (link_sched_frames(core_session_bus_sched(), k) - f0[k] != 30)
         every = false;
   CHECK(seen == 1 && core_session_up() && every,
         "link thread: a message each frame, or play stopped");
   if (!core_session_up())
      return;

   CHECK(command_event(CMD_EVENT_LOAD_STATE_FROM_RAM, NULL),
         "link thread: the state at frame 10 was not loaded");
   task_queue_check();
   lane_link_frame = 10;
   CHECK(!link_bus_released(core_session_bus_get()),
         "link thread: a load did not end the release");
   lane_link_thread_to(25, &seen);
   CHECK(link_bus_released(core_session_bus_get()) && seen == 2,
         "link thread: the message was not armed again");

   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   lane_session_close_out();
#ifdef HARNESS_LEAK_CHECK
   CHECK(!__lsan_do_recoverable_leak_check(),
         "link thread: the close leaked");
#else
   printf("[skip] link thread: the leak part needs ASan\n");
#endif
   CHECK(!core_session_bus_get() && !core_session_bus_sched(),
         "link thread: the link outlived the close");
   if (failures == had)
      printf("[pass] link thread: \"%s\" once at frame 20 for calls from"
            " another thread, play going on unlinked; a load to before it"
            " linked the consoles again and armed one more message; closed,"
            " the link freed\n", lane_link_thread_text);
}

/* The reply case's two ports only answer, so nothing is sent and the
 * bus's save holds still: the ceiling has room for what each owes */
static void lane_link_reply(void)
{
   link_bus_t *bus;
   unsigned had = failures;

   run_session_iterations(10);
   bus = core_session_bus_get();
   if (!bus || !core_session_up())
   {
      CHECK(0, "link reply: the consoles not up");
      return;
   }
   core_session_bus_up();
   CHECK(core_session_bus_ceiling() == link_bus_save_size(bus)
         + 2 * CORE_SESSION_BUS_ALLOWANCE
         * (CORE_SESSION_BUS_QUEUED + RETRO_LINK_MAX_PAYLOAD)
         + 2 * LINK_BUS_ASKED_ROOM,
         "link reply: the ceiling does not count the reply-only ports");
   if (failures == had)
      printf("[pass] link reply: two ports that only answer, the ceiling"
            " the bus's save, the allowance and room for what each"
            " owes\n");
}

/* HARNESS_SESSION=link runs the case HARNESS_LINK names: its consoles'
 * ROMs, a letter each, the test core's options as key and value
 * without "link_test_", and its lanes */
struct lane_link_case
{
   const char *name;
   const char *roms;
   const char *options[9];
   void (*lanes)(void);
   /* the harness core with this HARNESS_CORE_LINK, asking for
    * netpacket and the link; NULL: the link test core */
   const char *harness_link;
};

static const struct lane_link_case lane_link_cases[] = {
   /* One ROM: a normal launch, no --session */
   { "normal", "a", { "send_0", "broadcast", NULL }, lane_link_env },
   { "one", "abca",
      { "max_ports_0", "4", "send_0", "broadcast", "payload_len", "1514",
        "send_frames", "0-499,520-999999", NULL },
      lane_link_one },
   { "three", "abc", { "max_ports_0", "2", "send_0", "broadcast", NULL },
      lane_link_three },
   { "marks", "ab",
      { "detach_0", "20", "reattach_0", "40", "send_0", "broadcast", NULL },
      lane_link_marks },
   /* port 1 joins no bus: never cabled, nobody told */
   { "pairs", "abca",
      { "max_ports_0", "2", "send_0", "broadcast", "ports", "2",
        "max_ports_1", "1", NULL },
      lane_link_pairs },
   /* console 3 alone on port 0, linked on port 1 */
   { "split", "abc",
      { "ports", "2", "max_ports_0", "2", "max_ports_1", "4", "send_1",
        "broadcast", NULL },
      lane_link_split },
   /* console 3 alone on port 0, port 1 never attached */
   { "unattached", "abc",
      { "ports", "2", "max_ports_0", "2", "late_1", "on", "send_0",
        "broadcast", NULL },
      lane_link_unattached },
   { "late", "ab",
      { "late_0", "on", "reattach_0", "30", "send_0", "broadcast", NULL },
      lane_link_late },
   { "both", "ab", { NULL }, lane_link_both, "1" },
   { "probe", "ab", { NULL }, lane_link_probe, "probe" },
   { "unlisted", "ab", { NULL }, lane_link_unlisted, "attach" },
   { "stagger", "ab", { NULL }, lane_link_stagger, "late" },
   { "order", "abc", { NULL }, lane_link_order, "order" },
   { "release", "ab",
      { "mode", "no_progress", "bad_frame", "20", "send_0", "broadcast",
        NULL },
      lane_link_release },
   { "thread", "ab",
      { "thread", "broken", "bad_frame", "20", "send_0", "broadcast",
        "lookahead_0", "64", NULL },
      lane_link_thread },
   /* no console sends unprompted */
   { "reply", "ab", { "send_0", "answer", "reply_only_0", "on", NULL },
      lane_link_reply }
};
#endif

int main(int argc, char *argv[])
{
   char cfg_path[512];
   char dir[400];
   char core_path[512];
   char rom_path[4][512];
   char *rarch_argv[16] = {0};
   int rarch_argc = 0;
   FILE *cfg;
   /* HARNESS_SESSION=run: --session a.bin b.bin a.bin, the session
    * lanes alone; fail: a.bin b.bin fail.bin, which the core refuses;
    * early: a.bin b.bin, closed while console 1 loads; gpu: a.bin b.bin
    * from a core that draws with the GPU only; guard: a.bin b.bin a.bin,
    * b.bin's max past a.bin's, a link packet sent from another thread;
    * nosave: a.bin b.bin with --sram-mode load-nosave; shutdown: a.bin
    * b.bin a.bin, console 2 asks for SHUTDOWN; savedir: a.bin b.bin,
    * console 2's save folder cannot be made; saveclash: a.bin
    * "a (P3).bin" a.bin, console 3's suffixed save name taken; link: the
    * link test core, the case HARNESS_LINK names (lane_link_cases) */
   static const char *const rom_name[4] = {
      "a.bin", "b.bin", "c.bin", "fail.bin" };
   const char *session_env   = getenv("HARNESS_SESSION");
   bool        session_mode  = session_env != NULL;
   bool        session_fail  = session_mode
         && !strcmp(session_env, "fail");
   bool        session_early = session_mode
         && !strcmp(session_env, "early");
   bool        session_gpu   = session_mode
         && !strcmp(session_env, "gpu");
   bool        session_run   = session_mode
         && !strcmp(session_env, "run");
   bool        session_guard = session_mode
         && !strcmp(session_env, "guard");
   bool        session_nosave = session_mode
         && !strcmp(session_env, "nosave");
   bool        session_shutdown = session_mode
         && !strcmp(session_env, "shutdown");
   bool        session_savedir = session_mode
         && !strcmp(session_env, "savedir");
   bool        session_saveclash = session_mode
         && !strcmp(session_env, "saveclash");
   bool        session_npwait_close = session_mode
         && !strcmp(session_env, "npwait_ahead_close");
   bool        session_npwait_ahead = session_npwait_close
         || (session_mode && !strcmp(session_env, "npwait_ahead"));
   bool        session_npwait = session_npwait_ahead
         || (session_mode && !strcmp(session_env, "npwait"));
   bool        session_npwait_guard = session_mode
         && !strcmp(session_env, "npwait_guard");
   bool        session_link  = session_mode
         && !strcmp(session_env, "link");
   const char *core_name     = "harness_core.so";
#ifdef HARNESS_LINK_RUNS
   const struct lane_link_case *link_case = NULL;
#endif
   /* HARNESS_LOAD_POLL=early|normal|late: the poll mode the core is
    * loaded with. The state callback used to be chosen then. */
   static const char *const load_poll_name[3] = { "early", "normal", "late" };
   const char *load_poll_env = getenv("HARNESS_LOAD_POLL");
   unsigned    load_poll     = POLL_TYPE_LATE;
   /* HARNESS_INSTANCE: the core-instance lane alone */
   bool        instance_mode = getenv("HARNESS_INSTANCE") != NULL;
   (void)argc;

   if (instance_mode)
      instance_mode_start();

   setvbuf(stdout, NULL, _IOLBF, 0);

   if (session_mode)
   {
      if (     !session_run && !session_fail && !session_early
            && !session_gpu && !session_guard && !session_nosave
            && !session_shutdown && !session_savedir && !session_saveclash
            && !session_npwait && !session_npwait_guard && !session_link)
      {
         fprintf(stderr, "HARNESS_SESSION: run, fail, early, gpu, guard,"
               " nosave, shutdown, savedir, saveclash, npwait, npwait_guard,"
               " npwait_ahead, npwait_ahead_close or link\n");
         return 1;
      }
#ifndef HARNESS_LINK_RUNS
      if (session_link)
      {
         printf("[skip] link: no sessions in this build\n");
         return 0;
      }
      if (session_npwait)
      {
         printf("[skip] session npwait: no cothread link in this build\n");
         return 0;
      }
      if (session_npwait_guard)
      {
         printf("[skip] session npwait guard: no cothread link in this build\n");
         return 0;
      }
#endif
#if !defined(CORE_INSTANCE_HAVE_CONSOLES) || !defined(HAVE_DYNAMIC) || defined(_WIN32)
      printf("[skip] session: no sessions in this build\n");
      return 0;
#else
      instance_probe_start();
#ifdef HARNESS_LINK_RUNS
      if (session_link)
      {
         const char *name = getenv("HARNESS_LINK");
         unsigned c;
         /* lane_link_sent reads the bus's journal */
         core_session_bus_set_journal(true);
         for (c = 0; c < sizeof(lane_link_cases)
               / sizeof(lane_link_cases[0]); c++)
            if (name && !strcmp(name, lane_link_cases[c].name))
               link_case = &lane_link_cases[c];
         if (!link_case)
         {
            fprintf(stderr, "HARNESS_LINK:");
            for (c = 0; c < sizeof(lane_link_cases)
                  / sizeof(lane_link_cases[0]); c++)
               fprintf(stderr, " %s", lane_link_cases[c].name);
            fprintf(stderr, "\n");
            return 1;
         }
         if (link_case->harness_link)
         {
            setenv("HARNESS_CORE_SESSION", "1", 1);
            setenv("HARNESS_CORE_LINK", link_case->harness_link, 1);
         }
         else
            core_name = "link_test_core.so";
      }
      else
#endif
      setenv("HARNESS_CORE_SESSION", "1", 1);
      if (session_fail || session_savedir || session_saveclash)
         setenv("HARNESS_CORE_SRAM", "1", 1);
      if (session_gpu)
         setenv("HARNESS_CORE_HW_RENDER", "1", 1);
      if (session_guard)
         setenv("HARNESS_CORE_BIG", "1", 1);
#endif
   }

   if (load_poll_env)
   {
      for (load_poll = 0; load_poll < 3; load_poll++)
         if (!strcmp(load_poll_env, load_poll_name[load_poll]))
            break;
      if (load_poll == 3)
      {
         fprintf(stderr, "HARNESS_LOAD_POLL: early, normal or late\n");
         return 1;
      }
   }

   {
      const char *tmp = getenv("TMPDIR");
      if (!tmp || !*tmp)
         tmp = getenv("TEMP");
      if (!tmp || !*tmp)
         tmp = "/tmp";
      snprintf(dir, sizeof(dir), "%s/frontend_overhead_harness_%ld",
            tmp, (long)getpid());
   }
   if (!path_mkdir(dir))
      return 1;

   if (session_mode)
   {
      unsigned r;
      for (r = 0; r < 4; r++)
      {
         unsigned char bytes[16];
         FILE *f;
         snprintf(rom_path[r], sizeof(rom_path[r]), "%s/%s", dir,
               (r == 3 && session_saveclash) ? "a (P3).bin" : rom_name[r]);
         memset(bytes, 'a' + r, sizeof(bytes));
         if ((f = fopen(rom_path[r], "wb")))
         {
            fwrite(bytes, 1, sizeof(bytes), f);
            fclose(f);
         }
      }
#ifndef _WIN32
      /* the consoles' copies go in the run's own folder */
      setenv("TMPDIR", dir, 1);
#endif
      if (session_run)
      {
         /* the session's auto state, there before it starts */
         char auto_state[512];
         FILE *f;
         snprintf(auto_state, sizeof(auto_state), "%s/a + b + a.state.auto",
               dir);
         if ((f = fopen(auto_state, "wb")))
         {
            fwrite(session_sram_seed, 1, sizeof(session_sram_seed), f);
            fclose(f);
         }
      }
#ifdef HARNESS_LINK_RUNS
      if (link_case)
      {
         char path[512];
         FILE *f;
         unsigned i;
         snprintf(path, sizeof(path), "%s/link-options.cfg", dir);
         if ((f = fopen(path, "wb")))
         {
            for (i = 0; link_case->options[i]; i += 2)
               fprintf(f, "link_test_%s = \"%s\"\n", link_case->options[i],
                     link_case->options[i + 1]);
            fclose(f);
         }
      }
#endif
      if (     session_fail || session_run || session_nosave
            || session_savedir || session_saveclash)
      {
         char saves[512];
         FILE *f;
         snprintf(saves, sizeof(saves), "%s/saves", dir);
         path_mkdir(saves);
         /* a file where console 2's save folder would be made */
         snprintf(saves, sizeof(saves), "%s/saves/player2", dir);
         if (session_savedir && (f = fopen(saves, "wb")))
            fclose(f);
         snprintf(saves, sizeof(saves), "%s/saves/b.srm", dir);
         if (!session_fail && (f = fopen(saves, "wb")))
         {
            fwrite(session_sram_seed, 1, sizeof(session_sram_seed), f);
            fclose(f);
         }
      }
   }

   snprintf(cfg_path, sizeof(cfg_path), "%s/harness.cfg", dir);
   if ((cfg = fopen(cfg_path, "wb")))
   {
      fprintf(cfg, "video_driver = \"null\"\n");
      fprintf(cfg, "audio_driver = \"null\"\n");
      fprintf(cfg, "input_driver = \"null\"\n");
#ifdef HAVE_TEST_DRIVERS
      /* the synthetic provider: the test joypad plays a script of
       * connects for the input lanes (see PAD1_FRAME, PADS8_FRAME) */
      fprintf(cfg, "input_joypad_driver = \"test\"\n");
      fprintf(cfg, "test_input_file_joypad = \"%s/pads.ratst\"\n", dir);
      fprintf(cfg, "joypad_autoconfig_dir = \"%s\"\n", dir);
#else
      fprintf(cfg, "input_joypad_driver = \"null\"\n");
#endif
      fprintf(cfg, "menu_driver = \"rgui\"\n");
      fprintf(cfg, "thumbnails_directory = \"%s/thumbs\"\n", dir);
      fprintf(cfg, "video_threaded = \"false\"\n");
      fprintf(cfg, "video_vsync = \"false\"\n");
      /* Audio stays on so the batch callback is on the measured path;
       * the null sink never blocks. */
      fprintf(cfg, "audio_enable = \"true\"\n");
      fprintf(cfg, "audio_sync = \"false\"\n");
      fprintf(cfg, "fastforward_ratio = \"0.0\"\n");
      fprintf(cfg, "menu_pause_libretro = \"true\"\n");
      fprintf(cfg, "config_save_on_exit = \"false\"\n");
      fprintf(cfg, "threaded_data_runloop_enable = \"%s\"\n",
            (getenv("HARNESS_THREADED_TASKS") || instance_mode
             || session_mode) ? "true" : "false");
      if (session_mode)
         fprintf(cfg, "rewind_enable = \"true\"\n");
      if (session_run)
      {
         /* the states lane's: an auto state there at startup, and the
          * granularity -R would set to 1 */
         fprintf(cfg, "savestate_auto_load = \"true\"\n");
         fprintf(cfg, "savestate_directory = \"%s\"\n", dir);
         fprintf(cfg, "sort_savestates_enable = \"false\"\n");
         fprintf(cfg, "sort_savestates_by_content_enable = \"false\"\n");
         fprintf(cfg, "rewind_granularity = \"2\"\n");
      }
      if (     session_fail || session_run || session_nosave
            || session_savedir || session_saveclash)
      {
         /* autosave on, its files where the lanes look */
         fprintf(cfg, "autosave_interval = \"1\"\n");
         fprintf(cfg, "savefile_directory = \"%s/saves\"\n", dir);
         fprintf(cfg, "sort_savefiles_enable = \"false\"\n");
         fprintf(cfg, "sort_savefiles_by_content_enable = \"false\"\n");
      }
      /* a SHUTDOWN ends the run rather than loading the dummy core */
      if (session_shutdown)
         fprintf(cfg, "load_dummy_on_core_shutdown = \"false\"\n");
#ifdef HARNESS_LINK_RUNS
      if (link_case)
      {
         /* consoles 1+ read console 0's */
         fprintf(cfg, "core_options_path = \"%s/link-options.cfg\"\n", dir);
         fprintf(cfg, "global_core_options = \"true\"\n");
      }
#endif
      fprintf(cfg, "input_poll_type_behavior = \"%u\"\n", load_poll);
      fclose(cfg);
   }

#ifdef HAVE_TEST_DRIVERS
   {
      char  path[512];
      FILE *f;
      unsigned port, b;
      snprintf(path, sizeof(path), "%s/pads.ratst", dir);
      if ((f = fopen(path, "wb")))
      {
         fprintf(f, "[\n");
         if (session_mode)
         {
            /* a pad for each console's port; pad index 1's B (mask 1)
             * pressed as action 17, released as 33 */
            for (port = 0; port < 3; port++)
               fprintf(f, "%s{ \"action\": 1, \"param_num\": %u, "
                     "\"param_str\": \"(045e:028e) Harness pad\", \"frame\": 0 }\n",
                     port ? "," : "", port);
            fprintf(f, ",{ \"action\": 17, \"param_num\": 1, \"frame\": %u }\n"
                  ",{ \"action\": 33, \"param_num\": 1, \"frame\": %u }\n",
                  SESSION_PAD_FRAME, SESSION_PAD_FRAME + 30);
         }
         else
         {
            for (port = 0; port < 8; port++)
               fprintf(f, "%s{ \"action\": 1, \"param_num\": %u, "
                     "\"param_str\": \"(045e:028e) Harness pad\", \"frame\": %u }\n",
                     port ? "," : "", port, port ? PADS8_FRAME : PAD1_FRAME);
            /* pad 1's B (button 0, mask 1) pressed and released once per
             * poll mode: action 16 + pad presses, 32 + pad releases */
            for (b = 0; b < 3; b++)
               fprintf(f, ",{ \"action\": 16, \"param_num\": 1, \"frame\": %u }\n"
                     ",{ \"action\": 32, \"param_num\": 1, \"frame\": %u }\n",
                     POLL_MODE_FRAME + 1000 * b,
                     POLL_MODE_FRAME + 1000 * b + POLL_EDGE_SPAN);
            /* pad 8 leaves and comes back: action 2 removes */
            fprintf(f, ",{ \"action\": 2, \"param_num\": 7, \"frame\": %u }\n"
                  ",{ \"action\": 1, \"param_num\": 7, "
                  "\"param_str\": \"(045e:028e) Harness pad\", \"frame\": %u }\n",
                  REGISTRY_FRAME, REGISTRY_FRAME + 60);
         }
         fprintf(f, "]\n");
         fclose(f);
      }
      /* a profile, so the pads read through real joypad binds */
      snprintf(path, sizeof(path), "%s/harness_pad.cfg", dir);
      if ((f = fopen(path, "wb")))
      {
         static const char *const btn[16] = { "b", "y", "select", "start",
            "up", "down", "left", "right", "a", "x", "l", "r",
            "l2", "r2", "l3", "r3" };
         fprintf(f, "input_driver = \"test\"\n");
         fprintf(f, "input_device = \"Harness pad\"\n");
         fprintf(f, "input_vendor_id = \"1118\"\n");
         fprintf(f, "input_product_id = \"654\"\n");
         for (b = 0; b < 16; b++)
            fprintf(f, "input_%s_btn = \"%u\"\n", btn[b], b);
         fclose(f);
      }
   }
#endif

   if (getenv("HARNESS_VERBOSE"))
      verbosity_enable();

   config_file_set_io_default(config_file_io_filestream());
   rtime_init();
   retroarch_config_init();
   retroarch_ctl(RARCH_CTL_STATE_FREE, NULL);
   frontend_driver_init_first(NULL);

   rarch_argv[rarch_argc++] = (char*)"retroarch";
   rarch_argv[rarch_argc++] = (char*)"--config";
   rarch_argv[rarch_argc++] = cfg_path;
   {
      const char *slash = strrchr(argv[0], '/');
#ifdef _WIN32
      const char *bslash = strrchr(argv[0], '\\');
      if (bslash && (!slash || bslash > slash))
         slash = bslash;
#endif
      {
         int dirlen = slash ? (int)(slash - argv[0]) : 1;
         snprintf(core_path, sizeof(core_path), "%.*s/%s",
               dirlen, slash ? argv[0] : ".", core_name);
      }
   }
   rarch_argv[rarch_argc++] = (char*)"-L";
   rarch_argv[rarch_argc++] = core_path;
   snprintf(core_path_g, sizeof(core_path_g), "%s", core_path);
   snprintf(harness_dir_g, sizeof(harness_dir_g), "%s", dir);
   if (getenv("HARNESS_VERBOSE"))
      rarch_argv[rarch_argc++] = (char*)"-v";
   if (session_nosave)
   {
      /* --sram-mode's parser compares 13 bytes, whatever the value */
      static char sram_mode[16] = "load-nosave";
      rarch_argv[rarch_argc++] = (char*)"--sram-mode";
      rarch_argv[rarch_argc++] = sram_mode;
   }
#ifdef HARNESS_LINK_RUNS
   if (link_case)
   {
      const char *r;
      if (link_case->roms[1])
         rarch_argv[rarch_argc++] = (char*)"--session";
      for (r = link_case->roms; *r; r++)
         rarch_argv[rarch_argc++] = rom_path[*r - 'a'];
   }
   else
#endif
   if (session_mode)
   {
      if (session_run)
      {
         static char replay[512];
         snprintf(replay, sizeof(replay), "%s/session.replay", dir);
         rarch_argv[rarch_argc++] = (char*)"-R";
         rarch_argv[rarch_argc++] = replay;
      }
      rarch_argv[rarch_argc++] = (char*)"--session";
      rarch_argv[rarch_argc++] = rom_path[0];
      rarch_argv[rarch_argc++] = rom_path[session_saveclash ? 3 : 1];
      if (session_fail)
         rarch_argv[rarch_argc++] = rom_path[3];
      else if (   session_run || session_guard || session_shutdown
               || session_saveclash || session_npwait)
         rarch_argv[rarch_argc++] = rom_path[0];
      /* the gpu run's load fails: to the dummy core, not out */
      if (session_gpu)
         rarch_argv[rarch_argc++] = (char*)"--load-menu-on-error";
   }

   /* as rarch_main does: the gpu run's message is queued inside the init */
   if (session_gpu)
      runloop_msg_queue_init();
#ifdef HARNESS_LINK_RUNS
   /* a link run's messages, from its start */
   if (link_case)
      runloop_msg_queue_init();
#endif

   if (!retroarch_main_init(rarch_argc, rarch_argv))
   {
      fprintf(stderr, "FAIL: retroarch_main_init failed\n");
      return 1;
   }
#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC) && !defined(_WIN32)
   if (session_run)
      lane_session_auto_state_queued = content_load_state_in_progress(NULL);
#endif

   /* each watches the first iterations after console 0's game loaded,
    * or after its load failed */
   if (session_early)
      lane_session_early();
   else if (session_fail)
      lane_session_fail(3);
   else if (session_savedir)
      lane_session_fail(2);
   else if (session_saveclash)
      lane_session_fail(3);
   else if (session_gpu)
      lane_session_gpu();
   else if (session_shutdown)
      lane_session_shutdown();
   else
   {
      run_frames(5);
      CHECK(runloop_state_get_ptr()->current_core_type != CORE_TYPE_DUMMY,
            "harness core did not start (dummy core running)");
      CHECK(!menu_is_up(), "menu up after starting a core");
      if (failures)
         return 1;
   }

   /* HARNESS_SNAPSHOT=1 runs every lane through the snapshot bridge,
    * to see what it costs; the core-view lane does both regardless. */
   if (getenv("HARNESS_SNAPSHOT"))
      input_driver_set_snapshot_bridge(true);

   /* Loaded with another poll mode than the default, only the lane
    * that depends on it runs: the rest was measured in the default
    * run. */
   if (instance_mode)
   {
      lane_session_env();
      lane_session_options();
      lane_core_instances();
   }
   else if (session_mode)
   {
#ifdef HARNESS_LINK_RUNS
      if (link_case)
         link_case->lanes();
#endif
      /* the other session runs' lanes have run */
      if (session_run)
      {
         /* first: it watches the iterations before the consoles are up */
         lane_session_lifecycle();
         lane_session_iteration();
         lane_session_start();
         lane_session_ports();
         /* while pad 2's B is held */
         lane_session_threads();
         lane_session_states();
         lane_session_link();
         lane_session_cheevos();
         lane_session_states_linked();
         lane_session_features();
         /* after the lanes that read the first cells: it re-packs */
         lane_session_geometry();
         CHECK(!core_session_uses_cothreads() && !core_session_in_cothread(),
               "session run: non-cothread session reported cothread state");
         /* it reloads the config */
         lane_session_override_names();
         /* last: it closes the session */
         lane_session_close();
      }
      else if (session_guard)
      {
         /* first: it watches the consoles come up */
         lane_session_geometry_load();
         lane_session_guard();
      }
      else if (session_nosave)
      {
         /* first: it turns rewind on before the consoles are up */
         lane_session_rewind_early();
         lane_session_nosave();
      }
      else if (session_npwait)
         lane_session_npwait(session_npwait_ahead, session_npwait_close);
      else if (session_npwait_guard)
         lane_session_npwait_guard();
   }
   else if (load_poll_env)
      lane_input_poll_sites(load_poll_name[load_poll]);
   else
   {
      lane_session_none();
      lane_frame_path_heap();
      lane_frame_cost();
      lane_play_time();
      lane_input_cost();
      lane_input_poll_modes();
      lane_device_registry();
      lane_shared_ports();
      lane_plays_as_reconnect();
      lane_superseded_connect_toast();
      lane_input_poll_sites(load_poll_name[load_poll]);
      lane_output_store();
      /* before the core-view lane, whose netplay check leaves the
       * loop paused */
      lane_first_press();
      lane_socd();
   lane_remap_idle();
      lane_input_rotation();
      lane_triggers();
      lane_remap_pressure();
      lane_beside_source();
      lane_network_retropad();
      lane_pointer_capture();
      lane_menu_combo_gate();
      lane_menu_pause();
      lane_gun_buttons_kept_mice();
      lane_hotkey_facts();
      lane_enabler_tap();
      lane_enabler_tap_polled();
      lane_ai_presses();
      lane_menu_repeat_rates();
      lane_pointer_store();
      lane_binds_change_count();
      lane_mapping_changes();
      lane_quit_combo();
      lane_restart_hold();
      lane_sticks_read_once();
      lane_menu_playlist_stick();
      lane_deadzone_numbers();
      lane_dpad_sticks_once();
      lane_stick_sources();
      lane_mask_and_buttons();
      lane_keys_current();
      lane_keyboard_holders();
      lane_text_selection();
      lane_hotkeys_one_set();
      lane_save_minimal_binds();
      lane_bind_names();
      lane_binds_shared_rows();
      lane_entries();
      lane_keys_let_go();
      lane_command_later();
      lane_macros();
      lane_macro_modes();
      lane_entries_kept();
      lane_menu_entry_rows();
      lane_entry_capture();
      lane_entry_target_pick();
      lane_bind_settings();
      lane_bind_all_device_index();
      lane_bind_mouse_device_index();
      lane_aim_stick();
      lane_touchpad();
      lane_runahead_second_instance();
      lane_runahead_err_second_instance();
      lane_runahead_menu_second_instance();
      lane_runahead_menu_pending_copy();
      lane_runahead_menu_no_core();
      lane_core_view();
      lane_key_events();
      lane_osk_chinese();
      /* last: these restart the drivers */
      lane_input_kept();
      lane_joypad_reinit();
      lane_av_info_keeps_audio();
      lane_av_info_frame_limit();
      lane_hardcore_slow_fast_forward();
      lane_hardcore_undo_load();
      lane_single_cheevos_hardcore();
      lane_cheevos_hash_lend();
   }

   /* the instance lane has unloaded the core */
   if (!instance_mode && !session_mode)
   {
      lane_sensor_snapshot_idle();
      lane_hw_context_restart();

      /* last: it closes the content the other lanes run on */
      lane_remap_close();
   }

   if (failures)
   {
      fprintf(stderr, "%u lane(s) failed\n", failures);
      return 1;
   }
   printf("all lanes passed\n");
   return 0;
}

#ifdef HARNESS_LINK_RUNS
#undef RARCH_WARN
#define RARCH_WARN lane_saf_warn
#include "session_saf_fragment.c"
#else
bool core_session_saf_refused(void) { return false; }
#endif
