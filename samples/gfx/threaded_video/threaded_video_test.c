/* Harness for threaded video, driving the real frame loop.
 *
 * The thread wrapper is installed and torn down by CMD_EVENT_REINIT,
 * which the runtime toggle in the menu fires through the setting's
 * write handler with a core loaded.  Every crash report on this path
 * has the same shape: a runloop-thread reader (presentable, alive,
 * focus, viewport) or a teardown barrier reaching the wrapper while
 * it is being swapped for the plain driver, or the other way round.
 * None of that is visible from a unit test of video_thread_wrapper.c
 * alone, because the seam is between the wrapper and the runloop.
 *
 * So this links the shipping objects with only main() replaced, boots
 * the frontend on the null drivers with the menu up, installs a
 * retro_run that hands frames to the frontend the way a core does,
 * and then does what the user does: toggle threaded video through
 * the real setting handler, leave the menu, run frames, come back,
 * toggle again - in a loop, under whatever sanitizer the objects
 * were built with.
 *
 * Nothing is stubbed.
 */

#include <gfx/scaler/pixconv.h>
#include <stdio.h>
#include <limits.h>
#include <stdlib.h>
#include <stddef.h>
#include <time.h>
#include <math.h>
#include <string.h>
#include <unistd.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <streams/image_texture_file.h>

#include <boolean.h>

#include "../../../runloop.h"
#include "../../../retroarch.h"
#include "../../../ui/ui_companion_driver.h"
#include "../../../configuration.h"
#include "../../../command.h"
#include "../../../driver.h"
#include "../../../audio/audio_driver.h"
#include "../../../frontend/frontend_driver.h"
#include "../../../frontend/frontend.h"
#include "../../../gfx/video_driver.h"
#include "../../../gfx/gfx_instrument.h"
#include "../../../gfx/video_thread_wrapper.h"
#include "../../../gfx/video_screen_images.h"
#ifdef HAVE_TEMPORAL_UPSCALER
#include "../../../gfx/video_upscaler.h"
#endif
#include "../../../record/record_driver.h"
#include "../../../gfx/font_driver.h"
#include "../../../menu/menu_driver.h"
#include "../../../menu/menu_setting.h"
#include "../../../verbosity.h"
#include "../../../input/input_driver.h"
#include "../../../tasks/task_content.h"
#include "../../../gfx/common/gl_common.h"
#ifdef HAVE_VULKAN
#include <libretro_vulkan.h>
#include "../../../gfx/common/vulkan_common.h"
#endif

#ifdef HAVE_X11
#include <X11/Xlib.h>
#include "../../../gfx/common/x11_common.h"
#endif

#include <time/rtime.h>
#include <retro_timers.h>
#include <features/features_cpu.h>
#include <rthreads/rthreads.h>
#include <file/config_file.h>
#include <formats/image_yuv_blit.h>
#include <formats/video_hw_frame.h>
#include <queues/task_queue.h>

static unsigned failures = 0;
/* The harness's scratch directory */
static char harness_dir[400];
static retro_time_t dplane_grid_base;
static retro_atomic_int_t dplane_grid_period;
/* The synthetic grid's offset from dplane_grid_base, and a shift asked
 * for that the video thread applies at its next present's timestamp:
 * the main thread arms it, so only the video thread moves the grid. */
static retro_atomic_int_t dplane_grid_offset;
static retro_atomic_int_t dplane_grid_shift;

#define CHECK(cond, ...) \
   do { \
      if (!(cond)) \
      { \
         fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
         fprintf(stderr, __VA_ARGS__); \
         fprintf(stderr, "\n"); \
         failures++; \
      } \
   } while (0)

#ifdef HAVE_VIDEO_WINDOWS
/* The frames' layout settings */
static video_views_layout_settings_t wlent_settings;
#endif

static retro_atomic_int_t imgrst_holding;
static retro_atomic_int_t imgrst_cmd;

#define IMGLANE_TAG    0x6000
#define IMGLANE_MAX    128
#define IMGLANE_FRAMES 256

static const video_driver_t          *imglane_inner;
static video_driver_t                 imglane_driver;
static const video_poke_interface_t  *imglane_base;
static video_poke_interface_t         imglane_poke;
static const video_poke_interface_t  *imglane_saved_poke;
static bool                           imglane_saved_images;
/* 0 down, 1 under the wrapper, 2 on the driver's own poke */
static int                            imglane_mode;
static uintptr_t                      imglane_main;
/* The video thread's; the main thread reads them once the ring is
 * drained, or once imglane_unloads or imglane_landings has moved */
static uint32_t      imglane_content[IMGLANE_MAX + 1];
static int           imglane_unload_drawn[IMGLANE_MAX + 1];
static unsigned      imglane_loads;
static uint32_t      imglane_landed[IMGLANE_FRAMES];
static uintptr_t     imglane_drawn_tex[IMGLANE_FRAMES];
static uint8_t       imglane_drawn_gen[IMGLANE_FRAMES];
static uint32_t      imglane_drawn_content[IMGLANE_FRAMES];
static retro_atomic_int_t imglane_landings;
static retro_atomic_int_t imglane_drawn;
static retro_atomic_int_t imglane_unloads;
/* By tag, loaded and not unloaded: the main thread waits on it */
static retro_atomic_int_t imglane_live[IMGLANE_MAX + 1];
/* Texture calls that made the main thread wait: on it, or marshalled */
static retro_atomic_int_t imglane_waits;
static retro_atomic_int_t imglane_unload_main;
/* Frames drawn naming a texture not loaded */
static retro_atomic_int_t imglane_dead;
/* Unloads of a texture the redraw's box named */
static retro_atomic_int_t imglane_boxed;
static retro_atomic_int_t imglane_holding;
static retro_atomic_int_t imglane_refuse_width;
static retro_atomic_int_t imglane_hold_go;
static uint32_t           imglane_px[48 * 32];
static video_views_layout_t imglane_layout;
static video_views_stack_t imglane_stack;
static uintptr_t           imglane_first_image;
static unsigned            imglane_first_image_dims;
static unsigned            imglane_left_out;

/* Sentinels: one run means every upload posted before it has run and
 * its completion is out for the main thread. A node is the wrapper's
 * until its completion is delivered. */
#define IMGLANE_SYNCS 4
static video_thread_async_job_t  imglane_sync_job;
static video_thread_async_load_t imglane_sync_node[IMGLANE_SYNCS];
static bool                      imglane_sync_out[IMGLANE_SYNCS];
static retro_atomic_int_t        imglane_synced;

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
enum { SCRSH_A = 0, SCRSH_B, SCRSH_MAIN, SCRSH_PASS, SCRSH_FILES };
/* scrsh_hold: which loads' task-thread steps wait */
enum { SCRSH_HOLD_MAIN = 1, SCRSH_HOLD_SCREEN = 2, SCRSH_HOLD_ALL = 3,
   /* on the video thread: a screen load's begin, a frame */
   SCRSH_HOLD_BEGIN = 4, SCRSH_HOLD_FRAME = 8,
   SCRSH_HOLD_MAIN_BEGIN = 16 };

/* A pass whose stages compile, so the passes compiled ahead are
 * offered */
static const char scrsh_pass[] =
   "#version 450\n"
   "layout(std140,set=0,binding=0) uniform UBO{mat4 MVP;}global;\n"
   "#pragma stage vertex\n"
   "layout(location=0) in vec4 Position;\n"
   "layout(location=1) in vec2 TexCoord;\n"
   "layout(location=0) out vec2 vTexCoord;\n"
   "void main(){gl_Position=global.MVP*Position;vTexCoord=TexCoord;}\n"
   "#pragma stage fragment\n"
   "layout(location=0) in vec2 vTexCoord;\n"
   "layout(location=0) out vec4 FragColor;\n"
   "layout(set=0,binding=2) uniform sampler2D Source;\n"
   "void main(){FragColor=texture(Source,vTexCoord);}\n";

static video_driver_t      scrsh_driver;
static video_driver_t     *scrsh_saved_video;
static unsigned            scrsh_saved_presets;
static bool                scrsh_saved_enable;
static bool                scrsh_saved_menu;
static bool                scrsh_tasks;
/* The thread the driver's chain is on (the video thread under the
 * wrapper) and the frontend's */
static uintptr_t           scrsh_main;
static uintptr_t           scrsh_front;
/* Under the wrapper: the stub behind it */
static retro_atomic_int_t  scrsh_wrap;
static thread_video_t     *scrsh_thr;
static const video_driver_t *scrsh_inner;
/* The lane restarted the driver: the stub went with it */
static bool                scrsh_reinit;
static char                scrsh_files[SCRSH_FILES][PATH_MAX_LENGTH];
/* Read by the stub's begin */
static bool                scrsh_any_thread;
static unsigned            scrsh_passes;
static unsigned            scrsh_main_passes;
/* Finalizing steps of the main load that ask for one more */
static retro_atomic_int_t  scrsh_main_extra;
static retro_atomic_int_t  scrsh_sink;
/* A step on the task thread waits while its load's bit is set */
static retro_atomic_int_t  scrsh_hold;
static retro_atomic_int_t  scrsh_holding;
/* Steps on the task thread now, and those that met another */
static retro_atomic_int_t  scrsh_stepping;
static retro_atomic_int_t  scrsh_overlaps;
/* Steps on the main thread and offers taken or let go while a step
 * was on the task thread; with scrsh_probe, a step here first gives a
 * stepper started beside it time to step */
static retro_atomic_int_t  scrsh_crossed;
static retro_atomic_int_t  scrsh_probe;
/* Loads begun, those let go, the cancel steps among them, and the
 * main loads finished */
static retro_atomic_int_t  scrsh_begun;
static retro_atomic_int_t  scrsh_ended;
static retro_atomic_int_t  scrsh_cancels;
static retro_atomic_int_t  scrsh_main_done;
/* Set: the held step stores built for its generation as it ends */
static retro_atomic_int_t  scrsh_late;
/* The main load: a pass stepped since its begin; its next begin fails;
 * its cancel steps before any pass, beside a step on the task thread */
static retro_atomic_int_t  scrsh_main_stepped;
static retro_atomic_int_t  scrsh_main_refuse;
static retro_atomic_int_t  scrsh_beside;
/* How long a posted step held on the video thread stays held when
 * nobody lets it go */
static retro_atomic_int_t  scrsh_hold_ms;
/* A screen load: its next begin fails; cancel steps on one that had
 * already ended */
static retro_atomic_int_t  scrsh_screen_refuse;
static retro_atomic_int_t  scrsh_cancel_ended;
/* Offers let go by the frontend's thread under the wrapper */
static retro_atomic_int_t  scrsh_front_releases;
/* The stub's frame: held now; set, it keeps its chains (no release) */
static retro_atomic_int_t  scrsh_frame_held;
static retro_atomic_int_t  scrsh_keep;
/* Set before a wrapped lane begins: the stub says it draws views, so
 * its frames get the map; and the frames that named a preset */
static bool                scrsh_views_on;
static retro_atomic_int_t  scrsh_frames_named;
static video_poke_interface_t scrsh_poke;
static const video_poke_interface_t *scrsh_poke_base;

static int scrsh_begun_from;

static int scrsh_main_done_from;

static int scrsh_alive_gen;
#endif

/* ------------------------------------------------------------------ */

/* calloc() through the link's --wrap (build.sh, everywhere but Apple's
 * linker, which has no --wrap): armed, the next call fails. Only the
 * main thread arms it, before the frontend starts. */
#if !defined(__APPLE__)
#define HARNESS_WRAP_CALLOC 1
void *__real_calloc(size_t nmemb, size_t size);
static bool harness_calloc_fail_next;
/* Deferred shader loads allocated (the screen presets' are) */
static retro_atomic_int_t harness_load_callocs;
void *__wrap_calloc(size_t nmemb, size_t size)
{
   if (harness_calloc_fail_next)
   {
      harness_calloc_fail_next = false;
      return NULL;
   }
   if (nmemb == 1 && size == sizeof(shader_load_deferred_t))
      retro_atomic_fetch_add_int(&harness_load_callocs, 1);
   return __real_calloc(nmemb, size);
}

/* cpu_features_get_time_usec() through the same --wrap: armed (1), the
 * thread that armed it reads harness_clock_now, which the lane moves
 * itself; counting (2), it reads the real clock; either way its reads
 * are counted. Every other thread reads the real clock. */
#define HARNESS_WRAP_CLOCK 1
retro_time_t __real_cpu_features_get_time_usec(void);
static retro_atomic_int_t harness_clock_armed;
static uintptr_t harness_clock_owner;
static retro_time_t harness_clock_now;
/* Reads the armed thread made; that thread's own to count */
static unsigned harness_clock_reads;
/* Reads the other threads made while the clock was left running (2) */
static retro_atomic_int_t harness_clock_reads_off;
retro_time_t __wrap_cpu_features_get_time_usec(void)
{
   int armed = retro_atomic_load_acquire_int(&harness_clock_armed);
   if (armed && sthread_get_current_thread_id() == harness_clock_owner)
   {
      harness_clock_reads++;
      if (armed == 1)
         return harness_clock_now;
   }
   else if (armed == 2)
      retro_atomic_inc_int(&harness_clock_reads_off);
   return __real_cpu_features_get_time_usec();
}

/* A GL driver whose own struct cannot be allocated returns no driver,
 * touching nothing (its init allocates that struct first). Run before
 * the frontend is up: the init's error path frees the current context
 * driver, and there is none yet. */
static void lane_driver_struct_alloc(void)
{
   video_info_t video;
   memset(&video, 0, sizeof(video));
#ifdef HAVE_OPENGL
   harness_calloc_fail_next = true;
   CHECK(!video_gl2.init(&video), "gl: init with no memory for its "
         "struct gave a driver");
   CHECK(!harness_calloc_fail_next, "gl: init did not allocate");
#endif
#ifdef HAVE_OPENGL_CORE
   harness_calloc_fail_next = true;
   CHECK(!video_gl3.init(&video), "glcore: init with no memory for its "
         "struct gave a driver");
   CHECK(!harness_calloc_fail_next, "glcore: init did not allocate");
#endif
   harness_calloc_fail_next = false;
   printf("[pass] driver struct allocation lane\n");
}
#endif

/* The real clock, wrapped or not (no --wrap on Apple's linker) */
static retro_time_t harness_real_usec(void)
{
#ifdef HARNESS_WRAP_CLOCK
   return __real_cpu_features_get_time_usec();
#else
   return cpu_features_get_time_usec();
#endif
}

/* True when HARNESS_VIDEO_DRIVER names a real driver. The lanes that
 * instrument the null driver - fake present reports, fake sizes, fake
 * frame() hooks, heap counting through the null frame path - are
 * skipped then, because what they assert is the wrapper's handling of
 * what the null driver was told to say. Every other lane runs through
 * the real driver, on its real context, and the CI Vulkan lane adds
 * the validation layer on top. */
static bool real_driver(void)
{
   const char *drv = getenv("HARNESS_VIDEO_DRIVER");
   return drv && strcmp(drv, "null") != 0;
}

#ifdef HAVE_COCOA
/* harness_cocoa.m: the harness runs inside Cocoa's application on
 * macOS - see there. */
void harness_cocoa_pump(void);
void harness_cocoa_exit_status(int status);
#endif

static void run_frames(unsigned n)
{
   unsigned i;
   for (i = 0; i < n; i++)
   {
      runloop_iterate();
#ifdef HAVE_COCOA
      /* No native presents or event work on the synthetic display. */
      if (!retro_atomic_load_acquire_int(&dplane_grid_period))
         harness_cocoa_pump();
#endif
   }
}

/* Frames the frontend has accepted from the core; the counter the core
 * cannot fake and the wrapper cannot skip. */
static uint64_t core_frames(void)
{
   return video_state_get_ptr()->frame_count;
}

static bool menu_is_up(void)
{
   return (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE) != 0;
}

/* What the menu does: write the setting's target, then its handler. */
static void set_threaded_via_setting(bool on)
{
   rarch_setting_t *setting = menu_setting_find_enum(MENU_ENUM_LABEL_VIDEO_THREADED);
   CHECK(setting != NULL, "video_threaded setting not found");
   if (!setting)
      return;
   *setting->value.target.boolean = on;
   if (setting->actions && setting->actions->change)
      setting->actions->change(setting);
}

static void expect_wrapper(bool active, const char *when)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   CHECK(video_st->thread_wrapper_active == active,
         "%s: thread_wrapper_active=%d, expected %d",
         when, video_st->thread_wrapper_active, active);
   CHECK(video_st->data != NULL, "%s: no video driver data", when);
   if (active)
   {
      thread_video_t *thr = (thread_video_t*)video_st->data;
      CHECK(thr->thread != NULL, "%s: wrapper active but no thread", when);
      CHECK(thr->driver != NULL && thr->driver_data != NULL,
            "%s: wrapper has no wrapped driver", when);
   }
   /* Runloop-thread readers that go through the wrapper. All of them
    * have to work in either state without touching a stale handle. */
   (void)video_context_driver_presentable();
   (void)video_driver_has_focus();
   (void)video_driver_has_windowed();
   {
      struct video_viewport vp;
      memset(&vp, 0, sizeof(vp));
      video_driver_get_viewport_info(&vp);
   }
}

/* Frames rendered by the wrapper since the last call: proof that the
 * worker is consuming what the runloop hands it. */
static unsigned wrapper_frames_since(unsigned *last)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr = (thread_video_t*)video_st->data;
   unsigned now, d;
   if (!video_st->thread_wrapper_active || !thr)
      return 0;
   now = thr->hit_count;
   d   = now - *last;
   *last = now;
   return d;
}

/* ------------------------------------------------------------------ */
/* Lane: the viewport-parameter publish only writes on a change       */
/*   The snapshot is published once per frame as a catch-all for       */
/*   settings toggles, and the video thread reads it every frame. A    */
/*   publish that stores unconditionally takes the line away from that */
/*   reader sixty times a second to say nothing, so it compares first. */
/*   Nothing else notices if the compare goes: the values are still    */
/*   right, every lane passes, and the line goes back to moving every  */
/*   frame. So the sequence counter is watched instead - it is the one */
/*   thing that stands still exactly when the publish did nothing.     */
/* ------------------------------------------------------------------ */

/* The aspect index as the flag word in slot 0 carries it: six bits
 * above the scale_integer bit (VIDEO_VP_ASPECT_IDX_SHIFT/_BITS in
 * video_driver.c). */
static int published_aspect_idx(video_driver_state_t *video_st)
{
   return (int)(((unsigned)retro_atomic_load_relaxed_int(
               &video_st->vp_params_bits[0]) >> 1) & 0x3fu);
}

static void lane_vp_params_publish(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   int seq0, seq1;
   unsigned saved_idx;

   /* Settle: the first frames publish whatever the boot left unset. */
   run_frames(6);
   seq0 = retro_atomic_load_acquire_int(&video_st->vp_params_seq);
   run_frames(10);
   seq1 = retro_atomic_load_acquire_int(&video_st->vp_params_seq);
   CHECK(seq1 == seq0,
         "the viewport parameters were published %d times over 10 frames "
         "with nothing changed", (seq1 - seq0) / 2);

   /* And it does still publish when something moves: the aspect index
    * rides in the flag word, slot 0. */
   saved_idx = settings->uints.video_aspect_ratio_idx;
   settings->uints.video_aspect_ratio_idx =
      saved_idx ? saved_idx - 1 : saved_idx + 1;
   run_frames(2);
   seq1 = retro_atomic_load_acquire_int(&video_st->vp_params_seq);
   CHECK(seq1 > seq0,
         "a changed viewport parameter was not published (sequence still "
         "%d)", seq1);
   /* The change reached the snapshot, not just the counter. */
   {
      unsigned tries;
      int want = (int)settings->uints.video_aspect_ratio_idx;
      for (tries = 0; tries < 60; tries++)
      {
         if (published_aspect_idx(video_st) == want)
            break;
         run_frames(1);
      }
      CHECK(published_aspect_idx(video_st) == want,
            "the published aspect index is %d, the setting is %d",
            published_aspect_idx(video_st), want);
   }
   settings->uints.video_aspect_ratio_idx = saved_idx;
   run_frames(4);

   /* And still still after the change: back to standing still. */
   seq0 = retro_atomic_load_acquire_int(&video_st->vp_params_seq);
   run_frames(10);
   seq1 = retro_atomic_load_acquire_int(&video_st->vp_params_seq);
   CHECK(seq1 == seq0,
         "the publish did not settle again: %d publishes over 10 quiet "
         "frames", (seq1 - seq0) / 2);

   if (failures == had)
      fprintf(stderr, "[pass] viewport-parameter publish lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: the cache lines that must not be shared                      */
/*   Fields written by different threads are kept off each other's     */
/*   lines by padding in thread_video_t. The padding is what makes     */
/*   the separation, and nothing else notices when a field added       */
/*   above one of the pads moves the field below it back onto the      */
/*   shared line - the suite passes and the throughput goes. So the    */
/*   separations are asserted by offset, on the struct this build      */
/*   actually has.                                                     */
/* ------------------------------------------------------------------ */

#define LINE_OF(f) (offsetof(thread_video_t, f) / VIDEO_THREAD_LINE)

static void lane_line_separation(void)
{
   unsigned had = failures;

   /* The snapshots the video thread publishes every frame against the
    * command packet a sender rewrites for every synchronous command. */
   CHECK(LINE_OF(refresh_rate_bits) != LINE_OF(cmd_data),
         "refresh_rate_bits and cmd_data share line %u",
         (unsigned)LINE_OF(cmd_data));
   CHECK(LINE_OF(stats) != LINE_OF(cmd_data),
         "the statistics slots and cmd_data share line %u",
         (unsigned)LINE_OF(cmd_data));
   CHECK(LINE_OF(vp_pub) != LINE_OF(cmd_data),
         "the viewport slots and cmd_data share line %u",
         (unsigned)LINE_OF(cmd_data));

   /* The per-frame published flags, and worker_running after them
    * before the pad, against the main thread's own. */
   CHECK(LINE_OF(win_flags) != LINE_OF(nonblock),
         "win_flags and nonblock share line %u",
         (unsigned)LINE_OF(nonblock));
   CHECK(LINE_OF(worker_running) != LINE_OF(nonblock),
         "worker_running and nonblock share line %u",
         (unsigned)LINE_OF(nonblock));
   CHECK(LINE_OF(worker_running) != LINE_OF(deferred_head),
         "worker_running and deferred_head share line %u",
         (unsigned)LINE_OF(deferred_head));

   /* What the main thread writes every push - its clock, display
    * pacing's averages and schedule, the handoff counts and what it
    * publishes - against what the video thread writes every frame. */
   CHECK(LINE_OF(core_time) != LINE_OF(miss_run)
         && LINE_OF(core_time) != LINE_OF(drain_cooldown)
         && LINE_OF(core_time) != LINE_OF(drain_pending),
         "core_time shares line %u with the video thread's miss counts",
         (unsigned)LINE_OF(core_time));
   CHECK(LINE_OF(last_time) != LINE_OF(lend),
         "last_time and the lent slots share line %u",
         (unsigned)LINE_OF(last_time));
   CHECK(LINE_OF(handoff.last) != LINE_OF(repeat_request)
         && LINE_OF(handoff.last) != LINE_OF(repeat_group),
         "the handoff counts share line %u with the repeat request",
         (unsigned)LINE_OF(handoff.last));
   CHECK(LINE_OF(content_period_us) != LINE_OF(margin_extra_us)
         && LINE_OF(core_time_us) != LINE_OF(repeat_request)
         && LINE_OF(core_time_us) != LINE_OF(handoff.last),
         "the published pacing values share line %u",
         (unsigned)LINE_OF(core_time_us));

   /* The deferred ring's producer and consumer indices. */
   CHECK(LINE_OF(deferred_head) != LINE_OF(deferred_tail),
         "deferred_head and deferred_tail share line %u",
         (unsigned)LINE_OF(deferred_head));

   if (failures == had)
      fprintf(stderr, "[pass] cache-line separation lane "
            "(struct %u bytes, %u lines)\n",
            (unsigned)sizeof(thread_video_t),
            (unsigned)((sizeof(thread_video_t) + VIDEO_THREAD_LINE - 1)
               / VIDEO_THREAD_LINE));
}

/* ------------------------------------------------------------------ */
/* Lane: the reported sequence, looped                                */
/*   core running, menu up, threaded off -> on, leave menu, run,      */
/*   back to menu, on -> off, leave menu, run.                        */
/* ------------------------------------------------------------------ */

static void lane_toggle_cycle(unsigned cycles)
{
   unsigned had = failures;
   unsigned c;
   unsigned last_hits = 0;

   for (c = 0; c < cycles; c++)
   {
      uint64_t before;

      CHECK(menu_is_up(), "cycle %u: menu not up at start", c);
      expect_wrapper(false, "cycle start");

      set_threaded_via_setting(true);
      expect_wrapper(true, "after threaded on");
      last_hits = 0;
      wrapper_frames_since(&last_hits);

      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
      CHECK(!menu_is_up(), "cycle %u: menu still up after toggle", c);

      before = core_frames();
      run_frames(90);
      CHECK(core_frames() > before, "cycle %u: core did not run", c);
      CHECK(wrapper_frames_since(&last_hits) > 0,
            "cycle %u: wrapper rendered nothing over 90 frames", c);
      expect_wrapper(true, "threaded in game");

      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
      CHECK(menu_is_up(), "cycle %u: menu did not come back", c);
      run_frames(5);
      expect_wrapper(true, "threaded in menu");

      set_threaded_via_setting(false);
      expect_wrapper(false, "after threaded off");

      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
      before = core_frames();
      run_frames(30);
      CHECK(core_frames() > before, "cycle %u: core did not run unthreaded", c);
      expect_wrapper(false, "unthreaded in game");

      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
      run_frames(2);
   }

   if (failures == had)
      fprintf(stderr, "[pass] toggle cycle lane (%u cycles)\n", cycles);
}

/* ------------------------------------------------------------------ */
/* Lane: reinit while threaded and in game                            */
/*   VIDEO_REINIT and full DRIVERS_REINIT with the wrapper up, which  */
/*   is what a resolution or fullscreen change does.                  */
/* ------------------------------------------------------------------ */

#ifdef HAVE_GFX_WIDGETS
#include "../../../gfx/gfx_widgets.h"

static void set_driver(thread_video_t *thr, const video_driver_t *driver);
static void set_poke(thread_video_t *thr, const video_poke_interface_t *poke);
static void set_poke_from(thread_video_t *thr, const video_driver_t *driver);

/* ------------------------------------------------------------------ */
/* Lane: the widgets go only once no frame draws them                 */
/*   Threaded video turned off clears its setting before the reinit,  */
/*   so driver_uninit() waits on the wrapper being up, not on the     */
/*   setting. The widgets turned off tear down once the video thread  */
/*   is past the frame in flight, and the toggle does not wait for    */
/*   it. Either way a frame drawing them must not see them go.        */
/* ------------------------------------------------------------------ */

static const video_driver_t *wolane_inner;
static video_driver_t        wolane_driver;
static retro_atomic_int_t    wolane_slow;
static retro_atomic_int_t    wolane_frames;
static retro_atomic_int_t    wolane_raced;

static bool wolane_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   if (retro_atomic_load_acquire_int(&wolane_slow))
   {
      volatile gfx_widget_font_data_t *font = (volatile gfx_widget_font_data_t*)
         &dispwidget_get_ptr()->gfx_widget_fonts.regular;
      void *had          = font->font;
      retro_time_t until = cpu_features_get_time_usec() + 500000;
      retro_atomic_fetch_add_int(&wolane_frames, 1);
      /* Drawing until the widgets' font goes, or long enough that the
       * teardown would have reached it */
      while (     had
            &&  font->font == had
            &&  cpu_features_get_time_usec() < until) { }
      if (had && font->font != had)
         retro_atomic_store_release_int(&wolane_raced, 1);
   }
   return wolane_inner->frame(data, frame, dims, frame_count,
         pitch, msg, video_info);
}

static void lane_threaded_off_in_flight(void)
{
   static const char *how[3] = { "threaded off", "widgets off",
      "widgets off and on" };
   unsigned had = failures;
   settings_t *settings = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   int c;

   for (c = 0; c < 3; c++)
   {
      dispgfx_widget_t *w;
      thread_video_t *thr;
      retro_time_t took = 0;
      unsigned i;

      set_threaded_via_setting(true);
      run_frames(6);
      expect_wrapper(true, "threaded-off lane");
      w = dispwidget_get_ptr();
      if (!retro_atomic_load_acquire_int(&w->worker))
      {
         fprintf(stderr, "[skip] threaded-off lane (no widgets on this driver)\n");
         set_threaded_via_setting(false);
         return;
      }
      if (menu_is_up())
         command_event(CMD_EVENT_MENU_TOGGLE, NULL);
      run_frames(3);
      video_thread_wait_idle();
      CHECK(w->gfx_widget_fonts.regular.font != NULL,
            "threaded-off lane (%s): no widget font to watch", how[c]);
      thr                 = (thread_video_t*)video_st->data;
      wolane_inner        = thr->driver;
      wolane_driver       = *thr->driver;
      wolane_driver.frame = wolane_frame;
      set_driver(thr, &wolane_driver);
      retro_atomic_store_release_int(&wolane_raced, 0);
      retro_atomic_store_release_int(&wolane_frames, 0);
      retro_atomic_store_release_int(&wolane_slow, 1);
      /* A frame still drawing, then straight off */
      for (i = 0; i < 1000
            && !retro_atomic_load_acquire_int(&wolane_frames); i++)
      {
         run_frames(1);
         if (!retro_atomic_load_acquire_int(&wolane_frames))
            retro_sleep(1);
      }
      if (c == 0)
         set_threaded_via_setting(false);
      else
      {
         settings->bools.menu_enable_widgets = false;
         took = cpu_features_get_time_usec();
         command_event(CMD_EVENT_OSD_NOTIFICATION_TOGGLE, NULL);
         took = cpu_features_get_time_usec() - took;
         /* Back before the teardown could run: put off, not over it */
         if (c == 2)
         {
            settings->bools.menu_enable_widgets = true;
            command_event(CMD_EVENT_OSD_NOTIFICATION_TOGGLE, NULL);
         }
      }
      retro_atomic_store_release_int(&wolane_slow, 0);
      CHECK(retro_atomic_load_acquire_int(&wolane_frames) > 0,
            "threaded-off lane (%s): no frame was in flight", how[c]);
      CHECK(!retro_atomic_load_acquire_int(&wolane_raced),
            "threaded-off lane (%s): the widgets went while a frame "
            "drew them", how[c]);
      if (c > 0)
      {
         CHECK(took < 200000,
               "threaded-off lane (%s): the toggle waited %lld us "
               "for the frame", how[c], (long long)took);
         if (c == 1)
         {
            /* Torn down once the video thread is past the frame */
            for (i = 0; i < 60 && (w->flags & DISPGFX_WIDGET_FLAG_INITED); i++)
               run_frames(1);
            CHECK(!(w->flags & DISPGFX_WIDGET_FLAG_INITED),
                  "threaded-off lane (widgets off): never torn down");
            settings->bools.menu_enable_widgets = true;
            command_event(CMD_EVENT_OSD_NOTIFICATION_TOGGLE, NULL);
         }
         video_thread_wait_idle();
         set_driver(thr, wolane_inner);
         /* And back, on the video thread again */
         for (i = 0; i < 60 && !retro_atomic_load_acquire_int(&w->worker); i++)
            run_frames(1);
         CHECK(retro_atomic_load_acquire_int(&w->worker) && w->active,
               "threaded-off lane (%s): not back after the toggle", how[c]);
         set_threaded_via_setting(false);
      }
      expect_wrapper(false, "threaded-off lane");
      if (!menu_is_up())
         command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   }
   if (failures == had)
      fprintf(stderr, "[pass] threaded-off lane (threaded off, widgets off, off and on)\n");
}
#endif

static void lane_reinit_under_wrapper(unsigned reps)
{
   unsigned had = failures;
   unsigned i;

   set_threaded_via_setting(true);
   command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(10);
   expect_wrapper(true, "before reinit");

   for (i = 0; i < reps; i++)
   {
      int flags = DRIVER_VIDEO_MASK | DRIVER_INPUT_MASK;
      command_event(CMD_EVENT_REINIT, &flags);
      run_frames(10);
      expect_wrapper(true, "after video reinit");
      command_event(CMD_EVENT_REINIT, NULL);
      run_frames(10);
      expect_wrapper(true, "after full reinit");
   }

   command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   set_threaded_via_setting(false);
   expect_wrapper(false, "after lane");

   if (failures == had)
      fprintf(stderr, "[pass] reinit-under-wrapper lane (%u reps)\n", reps);
}

/* ------------------------------------------------------------------ */
/* Lane: the unfocused stub frame across a driver switch              */
/*   Android stubs the frame on focus loss and lifts it on focus      */
/*   gain; a core load in between can switch or rebuild the driver.  */
/* ------------------------------------------------------------------ */

static video_driver_t        stub_a_driver;
static video_driver_t        stub_b_driver;
static video_driver_t        stub_inner_driver;
static const video_driver_t *stub_from;
static const video_driver_t *stub_inner;
static retro_atomic_int_t    stub_a_frames;
static retro_atomic_int_t    stub_b_frames;
static retro_atomic_int_t    stub_inner_frames;

static bool stub_a_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   retro_atomic_fetch_add_int(&stub_a_frames, 1);
   return stub_from->frame(data, frame, dims, frame_count,
         pitch, msg, video_info);
}

static bool stub_b_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   retro_atomic_fetch_add_int(&stub_b_frames, 1);
   return stub_from->frame(data, frame, dims, frame_count,
         pitch, msg, video_info);
}

static bool stub_inner_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   retro_atomic_fetch_add_int(&stub_inner_frames, 1);
   return stub_inner->frame(data, frame, dims, frame_count,
         pitch, msg, video_info);
}

static void lane_stub_frame_switch(void)
{
   unsigned had                   = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   int flags                      = DRIVER_VIDEO_MASK | DRIVER_INPUT_MASK;
   bool reopen_menu               = menu_is_up();
   video_driver_frame_t wrapper_frame;
   thread_video_t *thr;
   int av;

   expect_wrapper(false, "stub-frame lane");
   if (reopen_menu)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(3);

   /* Stubbed under driver A, lifted under driver B */
   stub_from               = video_st->current_video;
   stub_a_driver           = *stub_from;
   stub_a_driver.frame     = stub_a_frame;
   stub_b_driver           = *stub_from;
   stub_b_driver.frame     = stub_b_frame;
   video_st->current_video = &stub_a_driver;
   video_driver_set_stub_frame();
   video_st->current_video = &stub_b_driver;
   video_driver_unset_stub_frame();
   CHECK(stub_a_driver.frame == stub_a_frame,
         "stub-frame lane: driver A's frame was left stubbed");
   CHECK(stub_b_driver.frame == stub_b_frame,
         "stub-frame lane: driver B was given another driver's frame");

   /* While stubbed no frame reaches the driver, and the core is told */
   retro_atomic_store_release_int(&stub_a_frames, 0);
   retro_atomic_store_release_int(&stub_b_frames, 0);
   video_driver_set_stub_frame();
   run_frames(3);
   av = 0;
   runloop_environment_cb(RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE, &av);
   /* Only Android's frame path honours the stub */
#ifdef ANDROID
   CHECK(!retro_atomic_load_acquire_int(&stub_a_frames)
         && !retro_atomic_load_acquire_int(&stub_b_frames),
         "stub-frame lane: %d frames drew while stubbed",
         retro_atomic_load_acquire_int(&stub_a_frames)
         + retro_atomic_load_acquire_int(&stub_b_frames));
#endif
   CHECK(!(av & RETRO_AV_ENABLE_VIDEO),
         "stub-frame lane: video reported enabled while stubbed");
   video_driver_unset_stub_frame();
   run_frames(3);
   av = 0;
   runloop_environment_cb(RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE, &av);
   CHECK(retro_atomic_load_acquire_int(&stub_b_frames) > 0
         && !retro_atomic_load_acquire_int(&stub_a_frames),
         "stub-frame lane: after the stub, B drew %d frames and A %d",
         retro_atomic_load_acquire_int(&stub_b_frames),
         retro_atomic_load_acquire_int(&stub_a_frames));
   CHECK(av & RETRO_AV_ENABLE_VIDEO,
         "stub-frame lane: video reported disabled after the stub");
   video_st->current_video = (video_driver_t*)stub_from;

   /* Under the wrapper, rebuilt while stubbed: the wrapper's vtable
    * keeps its frame and the driver behind it draws nothing */
   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "stub-frame lane");
   wrapper_frame = video_st->current_video->frame;
   video_driver_set_stub_frame();
   CHECK(video_st->current_video->frame == wrapper_frame,
         "stub-frame lane: the wrapper's frame was replaced");
   command_event(CMD_EVENT_REINIT, &flags);
   run_frames(1);
   expect_wrapper(true, "stub-frame lane, after reinit");
   thr                     = (thread_video_t*)video_st->data;
   stub_inner              = thr->driver;
   stub_inner_driver       = *thr->driver;
   stub_inner_driver.frame = stub_inner_frame;
   set_driver(thr, &stub_inner_driver);
   retro_atomic_store_release_int(&stub_inner_frames, 0);
   run_frames(3);
   video_thread_wait_idle();
#ifdef ANDROID
   CHECK(!retro_atomic_load_acquire_int(&stub_inner_frames),
         "stub-frame lane: %d frames drew behind a wrapper rebuilt "
         "while stubbed",
         retro_atomic_load_acquire_int(&stub_inner_frames));
#endif
   video_driver_unset_stub_frame();
   run_frames(5);
   video_thread_wait_idle();
   CHECK(retro_atomic_load_acquire_int(&stub_inner_frames) > 0,
         "stub-frame lane: nothing drew behind the wrapper after the stub");
   CHECK(video_st->current_video->frame == wrapper_frame,
         "stub-frame lane: the rebuilt wrapper's frame was replaced");
   set_driver(thr, stub_inner);
   set_threaded_via_setting(false);
   expect_wrapper(false, "stub-frame lane");

   if (reopen_menu)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   if (failures == had)
      fprintf(stderr, "[pass] stub-frame lane (driver switch, wrapper rebuild)\n");
}

/* ------------------------------------------------------------------ */
/* Lane: toggle with the menu closed                                  */
/*   Setting written while the core is running, no menu in between,  */
/*   as a hotkey or override would do it.                            */
/* ------------------------------------------------------------------ */

static void lane_toggle_in_game(unsigned cycles)
{
   unsigned had = failures;
   unsigned c;

   command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   CHECK(!menu_is_up(), "menu still up");

   for (c = 0; c < cycles; c++)
   {
      set_threaded_via_setting(true);
      run_frames(20);
      expect_wrapper(true, "in-game on");
      set_threaded_via_setting(false);
      run_frames(20);
      expect_wrapper(false, "in-game off");
   }

   command_event(CMD_EVENT_MENU_TOGGLE, NULL);

   if (failures == had)
      fprintf(stderr, "[pass] toggle-in-game lane (%u cycles)\n", cycles);
}


/* ------------------------------------------------------------------ */
/* Lane: driver pacing                                                */
/*   The runloop's side of Driver Pacing against a fake backend in    */
/*   the driver's poke slots: one wait a content frame with a fresh   */
/*   identity, the input and simulation markers on that identity in   */
/*   order, the mode asked for while owned and taken off once when    */
/*   not - the menu, threaded video, BFI, a backend that fails - and  */
/*   the pacing record saying so. On a real driver without the       */
/*   extension (lavapipe) the device reason is reported and nothing   */
/*   is released.                                                     */
/* ------------------------------------------------------------------ */

static video_poke_interface_t         dplane_poke;
static const video_poke_interface_t  *dplane_saved_poke;
static unsigned dplane_sets, dplane_last_mode, dplane_set_answer;
static unsigned dplane_waits, dplane_last_max;
static uint64_t dplane_last_id, dplane_wait_answer_from;
static unsigned dplane_marks;
/* (id, marker) of the last few markers, oldest first */
static uint64_t dplane_mark_id[8];
static unsigned dplane_mark_kind[8];

static unsigned dplane_set(void *data, unsigned mode)
{
   (void)data;
   dplane_sets++;
   dplane_last_mode = mode;
   if (!mode)
      return VIDEO_DRIVER_PACING_REASON_OFF;
   return dplane_set_answer;
}

/* The identity the frame loop waits for: the frame it handed over
 * last, which its next release names plus one */
static uint64_t dplane_last_wait_id, dplane_last_next_id;
/* On the video thread, the identities the frames arrive with */
static retro_atomic_size_t dplane_seen_id, dplane_seen_frames, dplane_seen_interval;

static bool dplane_wait(void *data, uint64_t frame_id, uint64_t next_id,
      unsigned max_wait_us)
{
   (void)data;
   dplane_last_next_id = next_id;
   dplane_waits++;
   dplane_last_wait_id  = frame_id;
   dplane_last_max      = max_wait_us;
   if (dplane_wait_answer_from)
      return false;
   dplane_last_id = frame_id + 1;
   return true;
}

static void dplane_mark(void *data, uint64_t id, unsigned marker)
{
   (void)data;
   memmove(dplane_mark_id,   dplane_mark_id + 1,   7 * sizeof(dplane_mark_id[0]));
   memmove(dplane_mark_kind, dplane_mark_kind + 1, 7 * sizeof(dplane_mark_kind[0]));
   dplane_mark_id[7]   = id;
   dplane_mark_kind[7] = marker;
   dplane_marks++;
}

static bool dplane_focus(void *data)
{
   (void)data;
   return true;
}

/* The fake driver under the wrapper: the null driver with the
 * pacing pokes, and a frame that notes what the packet carried */
static const video_driver_t          *dplane_inner;
static video_driver_t                 dplane_driver;
static const video_poke_interface_t  *dplane_inner_poke;
static video_poke_interface_t         dplane_thread_poke;

static bool dplane_frame(void *data, const void *frame, unsigned dims,
      uint64_t frame_count, unsigned pitch, const char *msg,
      video_frame_info_t *video_info)
{
   if (video_info && video_info->driver_pacing_id)
   {
      retro_atomic_store_release_size(&dplane_seen_id,
            (size_t)video_info->driver_pacing_id);
      retro_atomic_store_release_size(&dplane_seen_interval,
            (size_t)video_info->driver_pacing_interval_us);
      retro_atomic_fetch_add_size(&dplane_seen_frames, 1);
   }
   /* The synthetic display must not inherit a real backend's swap clock. */
   if (retro_atomic_load_acquire_int(&dplane_grid_period))
      return true;
   return dplane_inner->frame(data, frame, dims, frame_count, pitch, msg,
         video_info);
}

/* A display that reports its vblank, on a grid from dplane_grid_base,
 * while dplane_grid_period is set; none otherwise, whatever the driver
 * underneath can say, so the hold's grid is the clock's. */
static retro_atomic_int_t dplane_fresh_timestamp;

static retro_time_t dplane_last_vblank(void *data)
{
   retro_time_t now = cpu_features_get_time_usec();
   int period = retro_atomic_load_acquire_int(&dplane_grid_period);
   (void)data;
   if (retro_atomic_load_acquire_int(&dplane_fresh_timestamp))
   {
      /* Model a callback preempted across a display tick. Test only. */
      retro_sleep(2);
      return cpu_features_get_time_usec();
   }
   if (!period)
      return 0;
   {
      int shift = retro_atomic_load_acquire_int(&dplane_grid_shift);
      retro_time_t base;
      if (shift)
      {
         /* The present a hold is waiting through: model its timestamp
          * landing after the hold took its aim, as on a real display,
          * then move the grid. Test only. */
         retro_sleep(1);
         retro_atomic_store_release_int(&dplane_grid_offset,
               (retro_atomic_load_acquire_int(&dplane_grid_offset) + shift)
               % period);
         retro_atomic_store_release_int(&dplane_grid_shift, 0);
         now = cpu_features_get_time_usec();
      }
      base = dplane_grid_base
         + retro_atomic_load_acquire_int(&dplane_grid_offset);
      return base + (now - base) / period * period;
   }
}

static float dplane_refresh(void *data)
{
   int period = retro_atomic_load_acquire_int(&dplane_grid_period);
   (void)data;
   return period ? 1000000.0f / (float)period : 0.0f;
}

static void dplane_get_poke(void *data, const video_poke_interface_t **iface)
{
   dplane_inner->poke_interface(data, &dplane_inner_poke);
   dplane_thread_poke                    = *dplane_inner_poke;
   dplane_thread_poke.driver_pacing_set  = dplane_set;
   dplane_thread_poke.driver_pacing_wait = dplane_wait;
   dplane_thread_poke.driver_pacing_mark = dplane_mark;
   dplane_thread_poke.get_last_present_time = dplane_last_vblank;
   if (retro_atomic_load_acquire_int(&dplane_grid_period))
      dplane_thread_poke.get_refresh_rate = dplane_refresh;
   *iface                                = &dplane_thread_poke;
}

typedef struct
{
   retro_time_t phase, core, render, extra, elapsed, due;
} dplane_phase_sample_t;
static dplane_phase_sample_t dplane_phase_samples[3][30];

/* Read the presenter-owned phase flag between frames on its owner. */
static uintptr_t dplane_read_phase(void *data)
{
   thread_video_t *thr = (thread_video_t*)data;
   return thr->phase_from_display ? 1 : 0;
}

static void dplane_phase_report(void)
{
   unsigned pass, i;
   for (pass = 0; pass < 3; pass++)
      for (i = 0; i < 30; i++)
      {
         const dplane_phase_sample_t *s = &dplane_phase_samples[pass][i];
         fprintf(stderr, "phase sample %u/%u: phase=%ld core=%ld render=%ld"
               " extra=%ld elapsed=%ld due_phase=%ld us\n", pass, i,
               (long)s->phase, (long)s->core, (long)s->render,
               (long)s->extra, (long)s->elapsed, (long)s->due);
      }
}

/* Where 30 driver-released frames started against the display's grid:
 * how many of them within a millisecond of their median phase, which a
 * loaded machine's odd late wake does not move, that median, and how
 * long they took. */
static void dplane_phase_measure(thread_video_t *thr, unsigned pass,
      unsigned *on_phase, retro_time_t *median, retro_time_t *took)
{
   retro_time_t p = retro_atomic_load_acquire_int(&dplane_grid_period);
   retro_time_t d[30], first = 0, t0, m;
   unsigned i, j;
   t0 = cpu_features_get_time_usec();
   for (i = 0; i < 30; i++)
   {
      retro_time_t ph, reported_core;
      retro_time_t began = cpu_features_get_time_usec();
      bool pacing;
      dplane_phase_sample_t *sample = &dplane_phase_samples[pass][i];
      run_frames(1);
      ph = (thr->run_start - dplane_grid_base) % p;
      sample->phase = ph;
      sample->core = thr->core_time;
      sample->extra = retro_atomic_load_acquire_int(&thr->margin_extra_us);
      sample->elapsed = cpu_features_get_time_usec() - began;
      sample->due = (thr->content_due - dplane_grid_base) % p;
      video_thread_pacing_stats(&pacing, &reported_core, &sample->render);
      if (!i)
         first = ph;
      d[i] = ph - first;
      while (d[i] > p / 2)
         d[i] -= p;
      while (d[i] <= -p / 2)
         d[i] += p;
   }
   *took = cpu_features_get_time_usec() - t0;
   for (i = 1; i < 30; i++)
      for (j = i; j > 0 && d[j - 1] > d[j]; j--)
      {
         retro_time_t t = d[j];
         d[j]     = d[j - 1];
         d[j - 1] = t;
      }
   m     = d[15];
   *on_phase = 0;
   for (i = 0; i < 30; i++)
      if (d[i] - m <= 1000 && m - d[i] <= 1000)
         (*on_phase)++;
   *median = ((first + m) % p + p) % p;
}

/* Where the last released frame started on the synthetic grid as it
 * stands now, offset and all. */
static retro_time_t dplane_grid_phase(thread_video_t *thr, retro_time_t p)
{
   retro_time_t base = dplane_grid_base
      + retro_atomic_load_acquire_int(&dplane_grid_offset);
   retro_time_t ph   = (thr->run_start - base) % p;
   return ph < 0 ? ph + p : ph;
}

/* The display's grid moves @shift_us at the present the hold is waiting
 * through. The hold aimed from the snapshot before that present; the
 * present measures the vblank it aimed at, and the hold re-aims on it,
 * so the very next frame starts on its phase of the moved grid, not
 * @shift_us off it as an aim kept from the old snapshot would. Returns
 * how far off that frame started, in microseconds. */
static retro_time_t dplane_reaim_trial(thread_video_t *thr, retro_time_t p,
      int shift_us)
{
   retro_time_t before, after, d;
   run_frames(10);
   before = dplane_grid_phase(thr, p);
   retro_atomic_store_release_int(&dplane_grid_shift, shift_us);
   /* One frame: its hold waits through the present that moves the
    * grid, and run_start is where that hold released the next one. A
    * frame later the hold aims from the moved grid's own snapshot, so
    * any later frame follows it with or without a re-aim. */
   run_frames(1);
   after = dplane_grid_phase(thr, p);
   d     = after - before;
   while (d > p / 2)
      d -= p;
   while (d <= -p / 2)
      d += p;
   return d < 0 ? -d : d;
}

static void lane_driver_pacing(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   unsigned had                   = failures;
   unsigned saved_bfi             = settings->uints.video_black_frame_insertion;
   enum poll_type_override_t saved_poll = runloop_st->core_poll_type_override;
   unsigned waits;
   video_driver_t *saved_driver;
   video_driver_t focused_driver;

   command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   CHECK(!menu_is_up(), "driver pacing lane: menu still up");
   /* The harness core never polls itself: early polling puts the
    * frame's input sample where the runloop makes it. */
   runloop_st->core_poll_type_override = POLL_TYPE_OVERRIDE_EARLY;
   set_threaded_via_setting(false);
   run_frames(3);
   expect_wrapper(false, "driver pacing lane");
   /* This lane tests pacing policy with a focused game. Desktop focus
    * may change asynchronously while the synthetic backend runs. */
   saved_driver         = video_st->current_video;
   focused_driver       = *saved_driver;
   focused_driver.focus = dplane_focus;
   video_st->current_video = &focused_driver;

   /* Explicitly remove the backend: capable hardware may otherwise
    * satisfy this request through the real driver's pacing hooks. */
   dplane_saved_poke = video_st->poke;
   dplane_poke       = *video_st->poke;
   dplane_poke.driver_pacing_set  = NULL;
   dplane_poke.driver_pacing_wait = NULL;
   dplane_poke.driver_pacing_mark = NULL;
   video_st->poke = &dplane_poke;
   settings->uints.video_driver_pacing = VIDEO_DRIVER_PACING_ON;
   run_frames(5);
   CHECK(video_st->driver_pacing_reason == VIDEO_DRIVER_PACING_REASON_DRIVER,
         "no backend: reason %u", video_st->driver_pacing_reason);
   CHECK(!(runloop_st->pace & RUNLOOP_PACE_DRIVER), "no backend: paced by the driver");
   CHECK(runloop_st->driver_pacing_frame_id == 0, "no backend: a frame identity");

   /* A backend that answers */
   dplane_poke.driver_pacing_set  = dplane_set;
   dplane_poke.driver_pacing_wait = dplane_wait;
   dplane_poke.driver_pacing_mark = dplane_mark;
   video_st->poke     = &dplane_poke;
   dplane_sets = dplane_waits = dplane_marks = 0;
   dplane_last_id = dplane_wait_answer_from = 0;
   dplane_set_answer  = VIDEO_DRIVER_PACING_REASON_NONE;

   run_frames(20);
   CHECK(dplane_last_wait_id == 19,
         "backend up: the last wait named the frame handed over, %llu",
         (unsigned long long)dplane_last_wait_id);
   CHECK(dplane_last_next_id == runloop_st->driver_pacing_frame_id,
         "backend up: the wait named the identity it released, %llu vs %llu",
         (unsigned long long)dplane_last_next_id,
         (unsigned long long)runloop_st->driver_pacing_frame_id);
   CHECK(video_st->driver_pacing_reason == VIDEO_DRIVER_PACING_REASON_NONE,
         "backend up: reason %u", video_st->driver_pacing_reason);
   CHECK(video_st->driver_pacing_mode == VIDEO_DRIVER_PACING_ON, "backend up: mode");
   CHECK(dplane_last_mode == VIDEO_DRIVER_PACING_ON, "backend up: asked for On");
   CHECK(runloop_st->pace & RUNLOOP_PACE_DRIVER, "backend up: the pacing record");
   CHECK(dplane_waits == 20, "backend up: %u waits for 20 frames", dplane_waits);
   CHECK(dplane_last_id == 20 && runloop_st->driver_pacing_frame_id == 20,
         "backend up: identity %llu, runloop holds %llu",
         (unsigned long long)dplane_last_id,
         (unsigned long long)runloop_st->driver_pacing_frame_id);
   CHECK(dplane_last_max >= 20000 && dplane_last_max <= 210000,
         "backend up: the wait bound %u us", dplane_last_max);
   /* The last frame: released (SIMULATION_START on 20) after the
    * frame before it sampled input on 19 */
   CHECK(dplane_mark_kind[7] == VIDEO_DRIVER_PACING_MARK_SIMULATION_START
         && dplane_mark_id[7] == 20,
         "the release marks the start of frame 20 (got %u on %llu)",
         dplane_mark_kind[7], (unsigned long long)dplane_mark_id[7]);
   CHECK(dplane_mark_kind[6] == VIDEO_DRIVER_PACING_MARK_INPUT_SAMPLE
         && dplane_mark_id[6] == 19,
         "frame 19 sampled its input before frame 20 was released (got %u on %llu)",
         dplane_mark_kind[6], (unsigned long long)dplane_mark_id[6]);
   CHECK(dplane_mark_kind[5] == VIDEO_DRIVER_PACING_MARK_SIMULATION_START
         && dplane_mark_id[5] == 19,
         "frame 19 was released before it sampled input");
   {
      char pbuf[64];
      runloop_pace_string(pbuf, sizeof(pbuf));
      CHECK(strstr(pbuf, "Driver") != NULL, "pacing string: %s", pbuf);
      runloop_driver_pacing_string(pbuf, sizeof(pbuf));
      CHECK(!strcmp(pbuf, "On"), "status string: %s", pbuf);
   }

   /* The menu up: the mode is taken off, once, and nothing released */
   waits       = dplane_waits;
   dplane_sets = 0;
   command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(5);
   CHECK(video_st->driver_pacing_reason == VIDEO_DRIVER_PACING_REASON_SUSPENDED,
         "menu: reason %u", video_st->driver_pacing_reason);
   /* The panel lends each formatter only the remaining space. */
   {
      char buf[64], full[64];
      size_t cap;
      size_t n = runloop_driver_pacing_string(full, sizeof(full));
      CHECK(n == strlen(full) && n > 2, "suspended pacing description");
      for (cap = 0; cap <= n + 1; cap++)
      {
         size_t used;
         memset(buf, '!', sizeof(buf));
         used = runloop_driver_pacing_string(buf, cap);
         CHECK(used == (cap ? cap - 1 : 0) && buf[cap] == '!'
               && (!cap || (!buf[used] && !memcmp(buf, full, used))),
               "driver pacing at capacity %u", (unsigned)cap);
      }
   }
   CHECK(dplane_sets == 1 && dplane_last_mode == VIDEO_DRIVER_PACING_OFF,
         "menu: the mode taken off once (%u sets, last %u)",
         dplane_sets, dplane_last_mode);
   CHECK(dplane_waits == waits, "menu: a release");
   CHECK(runloop_st->driver_pacing_frame_id == 0, "menu: an identity kept");
   CHECK(!(runloop_st->pace & RUNLOOP_PACE_DRIVER), "menu: the pacing record");
   command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(5);
   CHECK(dplane_waits == waits + 5 && dplane_last_mode == VIDEO_DRIVER_PACING_ON,
         "back in game: releases resume");

   /* Black Frame Insertion: its extra presents go out of band on the
    * same frame, so the release stays owned */
   waits = dplane_waits;
   settings->uints.video_black_frame_insertion = 1;
   run_frames(3);
   CHECK(video_st->driver_pacing_reason == VIDEO_DRIVER_PACING_REASON_NONE
         && dplane_waits == waits + 3,
         "BFI: reason %u, %u releases", video_st->driver_pacing_reason,
         dplane_waits - waits);
   settings->uints.video_black_frame_insertion = saved_bfi;
   /* Scanline Sync paces the present itself */
   waits = dplane_waits;
   settings->bools.video_scanline_sync = true;
   run_frames(3);
   CHECK(video_st->driver_pacing_reason == VIDEO_DRIVER_PACING_REASON_MODE
         && dplane_waits == waits && dplane_last_mode == VIDEO_DRIVER_PACING_OFF,
         "Scanline Sync: reason %u, %u releases", video_st->driver_pacing_reason,
         dplane_waits - waits);
   settings->bools.video_scanline_sync = false;
   run_frames(3);
   CHECK(dplane_waits == waits + 3, "Scanline Sync off: releases resume");

   /* A release the backend could not give: that frame paces as
    * before, the next is asked again */
   waits = dplane_waits;
   dplane_wait_answer_from = 1;
   run_frames(3);
   CHECK(dplane_waits == waits + 3, "failed releases: still asked");
   CHECK(!(runloop_st->pace & RUNLOOP_PACE_DRIVER)
         && runloop_st->driver_pacing_frame_id == 0,
         "failed release: paced as before, no identity");
   dplane_wait_answer_from = 0;

   /* A backend that refuses the mode */
   dplane_set_answer = VIDEO_DRIVER_PACING_REASON_FAILED;
   waits = dplane_waits;
   run_frames(3);
   CHECK(video_st->driver_pacing_reason == VIDEO_DRIVER_PACING_REASON_FAILED
         && dplane_waits == waits,
         "backend failed: reason %u, %u releases",
         video_st->driver_pacing_reason, dplane_waits - waits);
   dplane_set_answer = VIDEO_DRIVER_PACING_REASON_NONE;
   run_frames(2);

   /* Off: taken off once, then left alone */
   dplane_sets = 0;
   settings->uints.video_driver_pacing = VIDEO_DRIVER_PACING_OFF;
   run_frames(5);
   CHECK(video_st->driver_pacing_reason == VIDEO_DRIVER_PACING_REASON_OFF
         && video_st->driver_pacing_mode == VIDEO_DRIVER_PACING_OFF,
         "off: reason %u mode %u", video_st->driver_pacing_reason,
         video_st->driver_pacing_mode);
   CHECK(dplane_sets == 1 && dplane_last_mode == VIDEO_DRIVER_PACING_OFF,
         "off: taken off once (%u sets)", dplane_sets);

   video_st->poke = dplane_saved_poke;
   video_st->current_video = saved_driver;

   /* Threaded video: the pokes cross the wrapper to the driver, the
    * identity rides the frame packet to the video thread, and the
    * wait names the frame handed over */
   settings->uints.video_driver_pacing = VIDEO_DRIVER_PACING_ON;
   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "driver pacing lane, threaded");
   {
      thread_video_t *thr = (thread_video_t*)video_st->data;
      if (thr)
      {
         size_t seen_id, seen_frames;
         /* Focus held, as above: the wrapper is the current driver now */
         video_thread_wait_idle();
         saved_driver            = video_st->current_video;
         focused_driver          = *saved_driver;
         focused_driver.focus    = dplane_focus;
         video_st->current_video = &focused_driver;
         dplane_inner                 = thr->driver;
         dplane_driver                = *thr->driver;
         dplane_driver.frame          = dplane_frame;
         dplane_driver.poke_interface = dplane_get_poke;
         dplane_grid_base = cpu_features_get_time_usec();
         set_driver(thr, &dplane_driver);
         set_poke_from(thr, &dplane_driver);
         retro_atomic_store_release_size(&dplane_seen_id, 0);
         retro_atomic_store_release_size(&dplane_seen_frames, 0);
         dplane_sets = dplane_waits = dplane_marks = 0;
         dplane_last_id = dplane_last_wait_id = 0;
         run_frames(20);
         video_thread_wait_idle();
         seen_id     = retro_atomic_load_acquire_size(&dplane_seen_id);
         seen_frames = retro_atomic_load_acquire_size(&dplane_seen_frames);
         CHECK(video_st->driver_pacing_reason == VIDEO_DRIVER_PACING_REASON_NONE,
               "threaded: reason %u", video_st->driver_pacing_reason);
         CHECK(runloop_st->pace & RUNLOOP_PACE_DRIVER, "threaded: the pacing record");
         CHECK(dplane_waits >= 19 && dplane_last_wait_id + 1 == runloop_st->driver_pacing_frame_id,
               "threaded: %u waits, the last for frame %llu with %llu released",
               dplane_waits, (unsigned long long)dplane_last_wait_id,
               (unsigned long long)runloop_st->driver_pacing_frame_id);
         /* The fake backend releases at once, so the loop runs ahead
          * and a slow presenter (lavapipe) drops frames: what it draws
          * carries an identity the loop released, never one ahead */
         CHECK(seen_frames >= 1 && seen_id <= runloop_st->driver_pacing_frame_id,
               "threaded: the video thread saw %u frames with an identity, last %u, loop at %llu",
               (unsigned)seen_frames, (unsigned)seen_id,
               (unsigned long long)runloop_st->driver_pacing_frame_id);
         CHECK(dplane_mark_kind[7] == VIDEO_DRIVER_PACING_MARK_SIMULATION_START
               && dplane_mark_id[7] == runloop_st->driver_pacing_frame_id,
               "threaded: the release marked the start of the released frame");
         /* Display pacing: the driver's sleep is the hold's release.
          * Every frame is released by the driver, at the content's
          * period, and the presenter's hold stands aside for each
          * rather than sleep a second time. */
         {
            uint64_t stood  = thr->driver_released;
            unsigned before = dplane_waits;
            unsigned content = (unsigned)runloop_content_frame_time_us(
                  video_st->core_hz);
            settings->bools.video_threaded_display_pacing = true;
            run_frames(5);
            video_thread_wait_idle();
            CHECK(video_st->driver_pacing_reason == VIDEO_DRIVER_PACING_REASON_NONE
                  && (runloop_st->pace & RUNLOOP_PACE_DRIVER)
                  && (runloop_st->pace & RUNLOOP_PACE_DISPLAY),
                  "display pacing on: reason %u, pace 0x%x",
                  video_st->driver_pacing_reason, runloop_st->pace);
            CHECK(dplane_waits - before >= 5,
                  "display pacing on: %u releases for 5 frames",
                  dplane_waits - before);
            CHECK(thr->driver_released - stood >= 4,
                  "display pacing on: the hold stood aside for %u of 5 frames",
                  (unsigned)(thr->driver_released - stood));
            CHECK(video_st->driver_pacing_interval_us == content
                  && retro_atomic_load_acquire_size(&dplane_seen_interval)
                     == content,
                  "display pacing on: the content's period %u us to the"
                  " driver (asked %u, presenter saw %u)", content,
                  video_st->driver_pacing_interval_us,
                  (unsigned)retro_atomic_load_acquire_size(
                     &dplane_seen_interval));
            /* A release the driver could not give: the hold holds. The
             * first frame pushed was released before the answer turned. */
            stood                   = thr->driver_released;
            dplane_wait_answer_from = 1;
            run_frames(3);
            CHECK(thr->driver_released - stood <= 1,
                  "display pacing, failed releases: the hold stood aside"
                  " %u times", (unsigned)(thr->driver_released - stood));
            dplane_wait_answer_from = 0;
            settings->bools.video_threaded_display_pacing = false;
            run_frames(5);
            CHECK((runloop_st->pace & RUNLOOP_PACE_DRIVER)
                  && !(runloop_st->pace & RUNLOOP_PACE_DISPLAY),
                  "display pacing off: the driver alone, pace 0x%x",
                  runloop_st->pace);
         }
         /* With the display's vblank in hand, the driver's interval
          * keeps the rate and the hold keeps the phase: the released
          * frames start where the display wants them, after a hitch
          * (a state load at start-up) as after display pacing is
          * turned off and on again, and are not run unthrottled by a
          * release that does not sleep. */
         if (getenv("HARNESS_SKIP_PHASE_GRID"))
            fprintf(stderr, "[skip] synthetic display phase grid (host timer jitter)\n");
         else
         {
            float saved_hz   = settings->floats.video_refresh_rate;
            double saved_fps = video_st->av_info.timing.fps;
            bool saved_ask   = settings->bools.video_present_timing_from_display;
            bool saved_vs    = settings->bools.video_vsync;
            unsigned content = (unsigned)runloop_content_frame_time_us(
                  video_st->core_hz);
            retro_time_t mean0, took0, mean1, took1, mean2, took2, d, d2;
            retro_time_t period = 8333;
            unsigned on_phase0, on_phase1, on_phase2;
            unsigned phase_failures = failures;
            unsigned i, reaim_on    = 0;
            retro_time_t reaim_worst = 0;
            settings->floats.video_refresh_rate = 120.0f;
            settings->bools.video_present_timing_from_display = true;
            settings->bools.video_vsync = false;
            command_event(CMD_EVENT_VIDEO_SET_BLOCKING_STATE, NULL);
            retro_atomic_store_release_int(&dplane_grid_period, 8333);
            video_thread_wait_idle();
            set_poke_from(thr, &dplane_driver);
            settings->bools.video_threaded_display_pacing = true;
            run_frames(10);
            retro_atomic_store_release_int(&dplane_fresh_timestamp, 1);
            run_frames(5);
            video_thread_wait_idle();
            CHECK(video_thread_run_blocking(dplane_read_phase, thr) == 1,
                  "phase: a timestamp sampled during the callback is past");
            retro_atomic_store_release_int(&dplane_fresh_timestamp, 0);
            /* The hitch's frame reads as core time to reserve, which
             * the average sheds over a few dozen frames */
            retro_sleep(30);
            run_frames(40);
            dplane_phase_measure(thr, 0, &on_phase0, &mean0, &took0);
            CHECK((runloop_st->pace & RUNLOOP_PACE_DRIVER)
                  && (runloop_st->pace & RUNLOOP_PACE_DISPLAY),
                  "phase: Display+Driver, pace 0x%x", runloop_st->pace);
            CHECK(took0 >= (retro_time_t)content * 30 * 3 / 4,
                  "phase: 30 released frames in %.1f ms, run unthrottled"
                  " (content %.1f ms)", took0 / 1000.0, content / 1000.0);
            CHECK(on_phase0 >= 24,
                  "phase: %u of 30 released frames started on one phase"
                  " of the display's grid after a hitch", on_phase0);
            settings->bools.video_threaded_display_pacing = false;
            run_frames(5);
            settings->bools.video_threaded_display_pacing = true;
            run_frames(40);
            dplane_phase_measure(thr, 1, &on_phase1, &mean1, &took1);
            d = mean1 - mean0;
            while (d > period / 2)
               d -= period;
            while (d <= -period / 2)
               d += period;
            if (d < 0)
               d = -d;
            CHECK(on_phase1 >= 24 && d <= 1500,
                  "phase: after the toggle %u of 30 on one phase, %.2f ms"
                  " from the start-up phase", on_phase1, d / 1000.0);
            /* Slightly under half the display's rate: the due time crosses
             * half a display period twice in 30 frames, stepping a third
             * vblank each time without losing phase. */
            video_thread_wait_idle();
            video_st->av_info.timing.fps = 58.0;
            dplane_phase_measure(thr, 2, &on_phase2, &mean2, &took2);
            video_thread_wait_idle();
            video_st->av_info.timing.fps = saved_fps;
            d2 = mean2 - mean0;
            while (d2 > period / 2)
               d2 -= period;
            while (d2 <= -period / 2)
               d2 += period;
            if (d2 < 0)
               d2 = -d2;
            CHECK(on_phase2 >= 24 && d2 <= 1500,
                  "phase: across a cadence step %u of 30 on one phase,"
                  " %.2f ms from the start-up phase", on_phase2, d2 / 1000.0);
            /* A present during the hold measures the vblank it aimed
             * at: the grid moves 3 ms there - under half a period, so
             * it is the same vblank - and the next frame follows it
             * at once. Four trials on it, out of up to twelve: a loaded
             * host's late wake lands anywhere, a hold kept on the old
             * snapshot lands 3 ms off every time. */
            for (i = 0; i < 12 && reaim_on < 4; i++)
            {
               retro_time_t off = dplane_reaim_trial(thr, period, 3000);
               if (off > reaim_worst)
                  reaim_worst = off;
               if (off <= 1000)
                  reaim_on++;
            }
            retro_atomic_store_release_int(&dplane_grid_offset, 0);
            CHECK(reaim_on >= 4,
                  "phase: after the grid moved during a hold %u of %u"
                  " frames followed it at once (worst %.2f ms off)",
                  reaim_on, i, reaim_worst / 1000.0);
            fprintf(stderr, "   driver pacing phase: start-up %u/30 on phase"
                  " in %.1f ms, toggled %u/30, %.2f ms apart,"
                  " cadence step %u/30, %.2f ms apart,"
                  " re-aimed %u/%u\n",
                  on_phase0, took0 / 1000.0, on_phase1, d / 1000.0,
                  on_phase2, d2 / 1000.0, reaim_on, i);
            if (failures != phase_failures)
               dplane_phase_report();
            retro_atomic_store_release_int(&dplane_grid_period, 0);
            video_thread_wait_idle();
            set_poke_from(thr, &dplane_driver);
            settings->bools.video_threaded_display_pacing = false;
            settings->bools.video_vsync = saved_vs;
            command_event(CMD_EVENT_VIDEO_SET_BLOCKING_STATE, NULL);
            settings->bools.video_present_timing_from_display = saved_ask;
            settings->floats.video_refresh_rate = saved_hz;
         }
         video_thread_wait_idle();
         set_driver(thr, dplane_inner);
         set_poke(thr, dplane_inner_poke);
         video_st->current_video = saved_driver;
      }
   }
   settings->uints.video_driver_pacing = VIDEO_DRIVER_PACING_OFF;
   run_frames(2);
   set_threaded_via_setting(false);
   run_frames(2);
   runloop_st->core_poll_type_override = saved_poll;

   command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   if (failures == had)
      fprintf(stderr, "[pass] driver pacing lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: swap counter                                                 */
/*   Advances by presents-per-frame on both paths, and by exactly one */
/*   per present (no BFI, no sub-frames here). Read from the runloop  */
/*   thread after a barrier so the worker's tally is complete.        */
/* ------------------------------------------------------------------ */

static void lane_swap_count(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   uint64_t before, after, frames0, frames1;

   /* Direct path. */
   command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(3);
   expect_wrapper(false, "swapcount direct");
   before  = video_st->swap_count;
   frames0 = core_frames();
   run_frames(40);
   after   = video_st->swap_count;
   frames1 = core_frames();
   CHECK(after - before == frames1 - frames0,
         "direct path: swap_count moved %llu over %llu presented frames",
         (unsigned long long)(after - before),
         (unsigned long long)(frames1 - frames0));

   /* Threaded path: the worker owns it; wait_idle drains it. */
   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "swapcount threaded");
   video_thread_wait_idle();
   before  = video_thread_swap_count();
   run_frames(40);
   video_thread_wait_idle();
   after   = video_thread_swap_count();
   {
      thread_video_t *thr = (thread_video_t*)video_st->data;
      CHECK(after > before, "threaded path: swap_count did not advance");
      CHECK(after - before <= 40 + 3,
            "threaded path: swap_count %llu over 40 frames",
            (unsigned long long)(after - before));
      (void)thr;
   }

   /* A restart: the count carries on from before the new driver's first
    * present. */
   command_event(CMD_EVENT_REINIT, NULL);
   before = after;
   after  = video_thread_swap_count();
   CHECK(after >= before,
         "threaded path: swap_count %llu after a restart, %llu before",
         (unsigned long long)after, (unsigned long long)before);
   set_threaded_via_setting(false);
   command_event(CMD_EVENT_MENU_TOGGLE, NULL);

   if (failures == had)
      fprintf(stderr, "[pass] swap-count lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: the statistics snapshot                                      */
/*   The overlay's numbers are published as a seqlock, so the readers  */
/*   take no lock. Two things about the publication have to hold: what */
/*   a reader gets is what the field holds, field by field; and the    */
/*   64-bit counters, which travel as two int-wide halves, survive a   */
/*   carry out of the low half.                                        */
/*                                                                    */
/*   Ground truth is the field read on the video thread itself. The    */
/*   video thread can publish between the two reads, so each           */
/*   comparison is bracketed: truth, snapshot, truth again, and only   */
/*   an unchanged bracket is asserted on.                              */
/* ------------------------------------------------------------------ */

/* The wrapped driver's vtable and poke table are read by the video
 * thread on every pass, so a lane that swaps them in does so on that
 * thread, through a blocking command, as the wrapper itself does. */
typedef struct
{
   thread_video_t *thr;
   const video_driver_t *driver;
   const video_poke_interface_t *poke;
   bool set_driver, set_poke;
} worker_install_t;

static uintptr_t worker_install_run(void *data)
{
   worker_install_t *w = (worker_install_t*)data;
   if (w->set_driver)
      w->thr->driver = w->driver;
   if (w->set_poke)
   {
      w->thr->poke   = w->poke;
      retro_atomic_store_release_int(&w->thr->movie_capable,
            w->poke && w->poke->import_movie_frame ? 1 : 0);
   }
   return 0;
}

static void set_driver(thread_video_t *thr, const video_driver_t *driver)
{
   worker_install_t w;
   memset(&w, 0, sizeof(w));
   w.thr        = thr;
   w.driver     = driver;
   w.set_driver = true;
   video_thread_run_blocking(worker_install_run, &w);
}

static void set_poke(thread_video_t *thr, const video_poke_interface_t *poke)
{
   worker_install_t w;
   memset(&w, 0, sizeof(w));
   w.thr      = thr;
   w.poke     = poke;
   w.set_poke = true;
   video_thread_run_blocking(worker_install_run, &w);
}

/* The poke a swapped-in driver reports, installed the same way */
static void set_poke_from(thread_video_t *thr, const video_driver_t *driver)
{
   const video_poke_interface_t *poke = NULL;
   driver->poke_interface(thr->driver_data, &poke);
   set_poke(thr, poke);
}

/* The presenter's fields belong to the video thread and are written
 * without a lock, so ground truth is read on that thread, through a
 * blocking command, while it is between frames. */
typedef struct
{
   thread_video_t *thr;
   uint64_t     repeats, swaps;
   retro_time_t avg, max, render;
   bool         armed, phase, latdisp;
   /* set the count instead of reading it, for the carry lane */
   bool         set_swaps;
   uint64_t     swaps_in;
} worker_truth_t;

static uintptr_t worker_truth_read(void *data)
{
   worker_truth_t *t   = (worker_truth_t*)data;
   thread_video_t *thr = t->thr;
   if (t->set_swaps)
      thr->video_st->swap_count = t->swaps_in;
   t->repeats = thr->frames_repeated;
   t->swaps   = thr->video_st->swap_count;
   t->avg     = thr->latency_avg;
   t->max     = thr->latency_max;
   t->render  = thr->render_time;
   t->armed   = thr->present_repeat;
   t->phase   = thr->phase_from_display;
   t->latdisp = thr->latency_from_display;
   return 0;
}

static void worker_truth(thread_video_t *thr, worker_truth_t *t)
{
   memset(t, 0, sizeof(*t));
   t->thr = thr;
   video_thread_run_blocking(worker_truth_read, t);
}

static void worker_set_swaps(thread_video_t *thr, uint64_t swaps)
{
   worker_truth_t t;
   memset(&t, 0, sizeof(t));
   t.thr       = thr;
   t.set_swaps = true;
   t.swaps_in  = swaps;
   video_thread_run_blocking(worker_truth_read, &t);
}

/* Every published field against the field it came from. Callable from
 * any lane with the wrapper up, and meant to be: a flag bit dropped
 * from the word is invisible while its source is false, so the lanes
 * that drive one of these bools true call this at the end. */
static void stats_snapshot_check(const char *when)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;
   unsigned tries;
   bool     settled = false;

   if (     !video_st->thread_wrapper_active
         || !(thr = (thread_video_t*)video_st->data))
      return;

   for (tries = 0; tries < 64 && !settled; tries++)
   {
      uint64_t     t_repeats, t_swaps, t_repeats2, t_swaps2;
      retro_time_t t_avg, t_max, t_core, t_render;
      retro_time_t t_avg2, t_max2, t_core2, t_render2;
      bool         t_armed, t_phase, t_latdisp, t_pacing;
      bool         t_armed2, t_phase2, t_latdisp2, t_pacing2;
      uint64_t     s_repeats, s_swaps;
      retro_time_t s_avg, s_max, s_core, s_render;
      bool         s_armed, s_phase, s_latdisp, s_pacing;

      worker_truth_t truth;

      video_thread_wait_idle();
      worker_truth(thr, &truth);
      t_repeats = truth.repeats;
      t_swaps   = truth.swaps;
      t_avg     = truth.avg;
      t_max     = truth.max;
      t_core    = thr->core_time;
      t_render  = truth.render;
      t_armed   = truth.armed;
      t_phase   = truth.phase;
      t_latdisp = truth.latdisp;
      t_pacing  = thr->display_pacing;

      s_armed   = video_thread_presenter_stats(&s_repeats, &s_phase);
      video_thread_latency_stats(&s_avg, &s_max, &s_latdisp);
      video_thread_pacing_stats(&s_pacing, &s_core, &s_render);
      s_swaps   = video_thread_swap_count();

      worker_truth(thr, &truth);
      t_repeats2 = truth.repeats;
      t_swaps2   = truth.swaps;
      t_avg2     = truth.avg;
      t_max2     = truth.max;
      t_core2    = thr->core_time;
      t_render2  = truth.render;
      t_armed2   = truth.armed;
      t_phase2   = truth.phase;
      t_latdisp2 = truth.latdisp;
      t_pacing2  = thr->display_pacing;

      if (     t_repeats != t_repeats2 || t_swaps   != t_swaps2
            || t_avg     != t_avg2     || t_max     != t_max2
            || t_core    != t_core2    || t_render  != t_render2
            || t_armed   != t_armed2   || t_phase   != t_phase2
            || t_latdisp != t_latdisp2 || t_pacing  != t_pacing2)
         continue;                    /* a publish landed; take another */

      settled = true;
      CHECK(s_repeats == t_repeats, "%s: published repeats %llu, field %llu",
            when, (unsigned long long)s_repeats, (unsigned long long)t_repeats);
      CHECK(s_swaps   == t_swaps,   "%s: published swaps %llu, field %llu",
            when, (unsigned long long)s_swaps, (unsigned long long)t_swaps);
      CHECK(s_avg     == t_avg,     "%s: published latency avg %lld, field %lld",
            when, (long long)s_avg, (long long)t_avg);
      CHECK(s_max     == t_max,     "%s: published latency worst %lld, field %lld",
            when, (long long)s_max, (long long)t_max);
      CHECK(s_core    == t_core,    "%s: published core time %lld, field %lld",
            when, (long long)s_core, (long long)t_core);
      CHECK(s_render  == t_render,  "%s: published render time %lld, field %lld",
            when, (long long)s_render, (long long)t_render);
      CHECK(s_armed   == t_armed,   "%s: published repeat armed %d, field %d",
            when, (int)s_armed, (int)t_armed);
      CHECK(s_phase   == t_phase,   "%s: published display phase %d, field %d",
            when, (int)s_phase, (int)t_phase);
      CHECK(s_latdisp == t_latdisp, "%s: published latency source %d, field %d",
            when, (int)s_latdisp, (int)t_latdisp);
      CHECK(s_pacing  == t_pacing,  "%s: published display pacing %d, field %d",
            when, (int)s_pacing, (int)t_pacing);
   }
   CHECK(settled, "%s: the published snapshot never settled against the "
         "fields", when);
}

/* The statistics text is appended to a line at a time; a buffer the
 * lines do not fit in must end terminated at its last byte, with
 * nothing written past it and nothing more taken. */
static void lane_stat_text_bounds(void)
{
   unsigned had = failures;
   static char buf[VIDEO_STAT_TEXT_SIZE + 64];
   size_t len    = 0;
   unsigned i;

   memset(buf, 0x5a, sizeof(buf));
   for (i = 0; i < 200; i++)
      len = video_driver_stat_appendf(buf, len,
            " Line %04u: %s\n", i, "a statistics line of some length");
   CHECK(len == VIDEO_STAT_TEXT_SIZE - 1,
         "an overfull statistics text ended at %u, not %u",
         (unsigned)len, (unsigned)(VIDEO_STAT_TEXT_SIZE - 1));
   CHECK(buf[VIDEO_STAT_TEXT_SIZE - 1] == '\0',
         "an overfull statistics text is not terminated");
   CHECK((unsigned char)buf[VIDEO_STAT_TEXT_SIZE] == 0x5a,
         "a statistics append wrote past the buffer");
   CHECK(video_driver_stat_appendf(buf, len, "%s", "more") == len,
         "a full statistics buffer took more text");

   if (failures == had)
      fprintf(stderr, "[pass] stat text bounds lane\n");
}

static void lane_stats_snapshot(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;

   set_threaded_via_setting(true);
   run_frames(8);
   expect_wrapper(true, "stats snapshot lane");
   if (!(thr = (thread_video_t*)video_st->data))
      return;
   stats_snapshot_check("stats snapshot lane");

   /* A submitted panel stays with its slot while the next frame
    * formats into the reclaimed buffer. Empty frames lend nothing. */
   {
      settings_t *settings = config_get_ptr();
      bool show = settings->bools.video_statistics_show;
      bool hide = settings->bools.video_statistics_hide_in_menu;
      unsigned i;
      video_thread_wait_idle();
      settings->bools.video_statistics_hide_in_menu = false;
      for (i = 0; i < 6; i++)
      {
         char *written = thr->stat_write;
         unsigned j;
         bool found = false;
         settings->bools.video_statistics_show = i != 3;
         run_frames(1);
         video_thread_wait_idle();
         if (i == 3)
         {
            CHECK(thr->stat_write == written, "hidden panel exchanged a buffer");
            continue;
         }
         for (j = 0; j < 2; j++)
         {
            const struct video_thread_frame_slot *slot = &thr->frame.slot[j];
            CHECK(slot->stat_owned != thr->stat_write, "producer owns queued text");
            if (slot->video_info.stat_text == written)
               found = slot->video_info.stat_text_len != 0
                     && slot->video_info.stat_text_len == strlen(written);
         }
         CHECK(found, "statistics frame %u did not retain the formatted buffer", i);
      }
      settings->bools.video_statistics_show = show;
      settings->bools.video_statistics_hide_in_menu = hide;
   }

   /* The carry. The count is put on the wire as two int-wide halves, so
    * seed it two short of the boundary and let the frames take it
    * across. */
   {
      uint64_t saved, truth, seen;
      worker_truth_t wt;
      video_thread_wait_idle();
      worker_truth(thr, &wt);
      saved = wt.swaps;
      worker_set_swaps(thr, 0xFFFFFFFEull);
      run_frames(12);
      video_thread_wait_idle();
      seen = video_thread_swap_count();
      worker_truth(thr, &wt);
      truth = wt.swaps;
      CHECK(truth > 0xFFFFFFFFull,
            "the count did not cross the carry (%llu)",
            (unsigned long long)truth);
      CHECK(seen >= 0x100000000ull && truth - seen <= 4,
            "across the carry the count read %llu, field %llu",
            (unsigned long long)seen, (unsigned long long)truth);
      worker_set_swaps(thr, saved);
   }

   set_threaded_via_setting(false);
   run_frames(2);

   if (failures == had)
      fprintf(stderr, "[pass] stats snapshot lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: the viewport and the rate, published and read without a lock */
/*   Both come from the wrapped driver on the video thread, and both   */
/*   are read from elsewhere - an input driver asks for the viewport    */
/*   every poll, the runloop asks for the rate every iteration. What   */
/*   the reader gets must be what the driver reported.                  */
/* ------------------------------------------------------------------ */

static video_driver_t                 vplane_driver;
static const video_driver_t          *vplane_inner;
static video_poke_interface_t          vplane_poke;
static const video_poke_interface_t  *vplane_inner_poke;
/* What the fake driver reports. Written by the lane between frames with
 * the worker idle, read on the video thread. */
static retro_atomic_int_t vplane_w, vplane_h, vplane_rate_milli;

static void vplane_viewport_info(void *data, struct video_viewport *vp)
{
   (void)data;
   vp->pos         = VIDEO_POS_PACK(3, 5);
   vp->dims        = VIDEO_SCALE_PACK((unsigned)retro_atomic_load_acquire_int(&vplane_w),
         (unsigned)retro_atomic_load_acquire_int(&vplane_h));
   vp->full_dims   = VIDEO_SCALE_PACK(VIDEO_SCALE_W(vp->dims)  + 7, VIDEO_SCALE_H(vp->dims) + 9);
}

static float vplane_refresh(void *data)
{
   (void)data;
   return retro_atomic_load_acquire_int(&vplane_rate_milli) / 1000.0f;
}

static void vplane_get_poke(void *data, const video_poke_interface_t **iface)
{
   vplane_inner->poke_interface(data, &vplane_inner_poke);
   vplane_poke                  = *vplane_inner_poke;
   vplane_poke.get_refresh_rate = vplane_refresh;
   *iface                       = &vplane_poke;
}

/* The viewport the frontend is told, and whether read_vp followed it -
 * that is what CMD_READ_VIEWPORT compares against, so a screenshot's
 * readback depends on it. */
static void vplane_expect(thread_video_t *thr, unsigned w, unsigned h,
      const char *when)
{
   struct video_viewport vp;
   unsigned tries;
   memset(&vp, 0, sizeof(vp));
   for (tries = 0; tries < 200; tries++)
   {
      run_frames(1);
      video_thread_wait_idle();
      video_driver_get_viewport_info(&vp);
      if (VIDEO_SCALE_W(vp.dims) == w && VIDEO_SCALE_H(vp.dims) == h)
         break;
   }
   CHECK(VIDEO_SCALE_W(vp.dims) == w && VIDEO_SCALE_H(vp.dims) == h,
         "%s: the viewport read %ux%u, the driver reported %ux%u",
         when, VIDEO_SCALE_W(vp.dims), VIDEO_SCALE_H(vp.dims), w, h);
   CHECK(VIDEO_POS_X(vp.pos) == 3 && VIDEO_POS_Y(vp.pos) == 5,
         "%s: the viewport's origin read %d,%d, not 3,5", when, VIDEO_POS_X(vp.pos), VIDEO_POS_Y(vp.pos));
   CHECK(VIDEO_SCALE_W(vp.full_dims) == w + 7 && VIDEO_SCALE_H(vp.full_dims) == h + 9,
         "%s: the full size read %ux%u, not %ux%u", when,
         VIDEO_SCALE_W(vp.full_dims), VIDEO_SCALE_H(vp.full_dims), w + 7, h + 9);
   {
      unsigned pos  = (unsigned)retro_atomic_load_acquire_int(&thr->read_vp[VIDEO_THREAD_VP_POS]);
      unsigned dims = (unsigned)retro_atomic_load_acquire_int(&thr->read_vp[VIDEO_THREAD_VP_WH]);
      unsigned full = (unsigned)retro_atomic_load_acquire_int(&thr->read_vp[VIDEO_THREAD_VP_FULL_WH]);
      CHECK(dims == vp.dims && pos == vp.pos && full == vp.full_dims,
            "%s: read_vp did not follow the reported viewport (%ux%u vs %ux%u)",
            when, VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), VIDEO_SCALE_W(vp.dims), VIDEO_SCALE_H(vp.dims));
   }
}

static void lane_viewport_publish(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;

   set_threaded_via_setting(true);
   run_frames(4);
   expect_wrapper(true, "viewport lane");
   if (!(thr = (thread_video_t*)video_st->data))
      return;

   retro_atomic_store_release_int(&vplane_w, 321);
   retro_atomic_store_release_int(&vplane_h, 241);
   retro_atomic_store_release_int(&vplane_rate_milli, 59940);
   video_thread_wait_idle();
   vplane_inner                = thr->driver;
   vplane_driver               = *thr->driver;
   vplane_driver.viewport_info = vplane_viewport_info;
   vplane_driver.poke_interface = vplane_get_poke;
   set_driver(thr, &vplane_driver);
   set_poke_from(thr, &vplane_driver);

   vplane_expect(thr, 321, 241, "first report");

   /* A resize: the published viewport has to follow, and read_vp with
    * it. */
   retro_atomic_store_release_int(&vplane_w, 640);
   retro_atomic_store_release_int(&vplane_h, 480);
   vplane_expect(thr, 640, 480, "after a resize");

   /* The rate the main thread is told is the driver's. */
   {
      unsigned tries;
      float rate = 0.0f;
      for (tries = 0; tries < 200; tries++)
      {
         run_frames(1);
         video_thread_wait_idle();
         /* Through the wrapper's own poke, which is what the frontend
          * holds - not the wrapped driver's, which is the fake above. */
         rate = video_st->poke && video_st->poke->get_refresh_rate
            ? video_st->poke->get_refresh_rate(video_st->data) : 0.0f;
         if (rate > 59.9f && rate < 59.95f)
            break;
      }
      CHECK(rate > 59.9f && rate < 59.95f,
            "the rate read %.3f, the driver reported 59.940", (double)rate);
      retro_atomic_store_release_int(&vplane_rate_milli, 100000);
      for (tries = 0; tries < 200; tries++)
      {
         run_frames(1);
         video_thread_wait_idle();
         rate = video_st->poke->get_refresh_rate(video_st->data);
         if (rate > 99.9f && rate < 100.1f)
            break;
      }
      CHECK(rate > 99.9f && rate < 100.1f,
            "after the driver changed its rate the read gave %.3f, not 100",
            (double)rate);
   }

   /* The steady state an input driver polls in: the viewport has not
    * changed since the last read above. */
   {
      struct video_viewport vp;
      float        rate;

      video_thread_wait_idle();
      video_driver_get_viewport_info(&vp);
      rate = video_st->poke->get_refresh_rate(video_st->data);
      CHECK(VIDEO_SCALE_W(vp.dims) == 640 && VIDEO_SCALE_H(vp.dims) == 480,
            "the steady read gave %ux%u", VIDEO_SCALE_W(vp.dims), VIDEO_SCALE_H(vp.dims));
      CHECK(rate > 99.9f && rate < 100.1f,
            "the steady read gave rate %.3f", (double)rate);
   }

   video_thread_wait_idle();
   set_driver(thr, vplane_inner);
   set_poke(thr, vplane_inner_poke);
   run_frames(2);
   set_threaded_via_setting(false);
   run_frames(2);

   if (failures == had)
      fprintf(stderr, "[pass] viewport publish lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: the context API behind the wrapper                           */
/*   A driver without a context driver of its own - Direct3D - is     */
/*   known by its ident, and the frontend asks the current driver.    */
/*   Behind the wrapper that is the wrapper, whose ident is not the   */
/*   driver's, so the API read as NONE and the GPU names keyed on     */
/*   the API were not found. The query sees the wrapped driver.       */
/* ------------------------------------------------------------------ */

static video_driver_t        apilane_driver;
static const video_driver_t *apilane_inner;

static void lane_context_api_behind_wrapper(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;
   struct gfx_gpu_names *names;

   enum gfx_ctx_api api;

   set_threaded_via_setting(true);
   run_frames(4);
   expect_wrapper(true, "context api lane");
   if (!(thr = (thread_video_t*)video_st->data))
      return;

   video_thread_wait_idle();
   apilane_inner = thr->driver;
   api           = video_context_driver_get_api();
   /* A driver with a context driver of its own is known by that;
    * one without, by its ident */
   if (api == GFX_CTX_NONE)
   {
      apilane_driver       = *thr->driver;
      apilane_driver.ident = "d3d11";
      set_driver(thr, &apilane_driver);

      CHECK(!strcmp(video_driver_get_ident(), "d3d11"),
            "ident behind the wrapper: %s", video_driver_get_ident());
      api = video_context_driver_get_api();
      CHECK(api == GFX_CTX_DIRECT3D11_API,
            "context api behind the wrapper: %d, wanted %d",
            (int)api, (int)GFX_CTX_DIRECT3D11_API);

      /* and the GPU names the driver published are found by it */

      names  = gfx_gpu_names_new();
      gfx_gpu_names_append(&names, "harness adapter");
      video_driver_set_gpu_api_devices(GFX_CTX_DIRECT3D11_API, names);
      CHECK(video_driver_get_gpu_api_devices(video_context_driver_get_api()) == names,
            "the GPU names are not found by the api the wrapper reports");
      video_driver_set_gpu_api_devices(GFX_CTX_DIRECT3D11_API, NULL);
      free(names);
   }

   video_thread_wait_idle();
   set_driver(thr, apilane_inner);
   run_frames(2);
   set_threaded_via_setting(false);
   run_frames(2);

   if (failures == had)
      fprintf(stderr, "[pass] context api behind the wrapper lane (api %d)\n",
            (int)api);
}

/* ------------------------------------------------------------------ */
/* Lane: headset calls behind the wrapper                             */
/*   The headset's rates and a stereo request go to the wrapped       */
/*   driver, and its answers come back; the status and the eye poses  */
/*   come from the headset's host. The request and the poses are      */
/*   run on the video thread, whose frame reads what they change.     */
/*   Without the forwards the menu offered the fallback rates, the    */
/*   runloop never learned the headset's rate, and a VR core saw no   */
/*   headset at all. A rate that fits still leaves threaded video on  */
/*   the window's pacing.                                             */
/* ------------------------------------------------------------------ */

static video_driver_t                hslane_driver;
static const video_driver_t         *hslane_inner;
static video_poke_interface_t        hslane_poke;
static const video_poke_interface_t *hslane_inner_poke;
#ifdef HAVE_OPENXR
static unsigned                      hslane_info_calls;
static uintptr_t                     hslane_info_thread;
static bool                          hslane_info_stereo;
static bool                          hslane_info_fail;
static unsigned                      hslane_pose_calls;
static uintptr_t                     hslane_pose_thread;
static bool                          hslane_focused;
static unsigned                      hslane_space_calls;
static unsigned                      hslane_sample_calls;
static uint32_t                      hslane_sample_flags;
static bool                          hslane_sample_fail;
static bool                          hslane_tracking = true;
static unsigned                      hslane_eye_w    = 1832;
static unsigned                      hslane_eye_h    = 1920;
#endif

/* Out of order, and fewer than any fallback list. Twice the harness
 * core's 60 fps, so the headset would pace it. */
static float hslane_hz = 120.0f;
static float hslane_refresh(void *data, float *rates, unsigned cap,
      unsigned *count)
{
   (void)data;
   *count = 0;
   if (cap >= 2)
   {
      rates[0] = 120.0f;
      rates[1] = 80.0f;
      *count   = 2;
   }
   return hslane_hz;
}

static void hslane_get_poke(void *data, const video_poke_interface_t **iface)
{
   hslane_inner->poke_interface(data, &hslane_inner_poke);
   hslane_poke                     = *hslane_inner_poke;
   hslane_poke.get_headset_refresh = hslane_refresh;
   *iface                          = &hslane_poke;
}

#ifdef HAVE_OPENXR
static uint32_t hslane_views_flags(void *data)
{
   (void)data;
   return 1u << GFX_CTX_FLAGS_VIDEO_VIEWS;
}

static uint32_t hslane_inline_flags(void *data)
{
   (void)data;
   return 1u << GFX_CTX_FLAGS_HEADSET_INLINE;
}

static unsigned hslane_host_state(void *user)
{
   (void)user;
   return VIDEO_XR_HEADSET_PRESENTING
        | (hslane_tracking ? VIDEO_XR_HEADSET_TRACKING : 0)
        | (hslane_focused ? VIDEO_XR_HEADSET_FOCUSED : 0);
}

static bool hslane_set_info(void *data, const video_vr_content_info_t *info)
{
   (void)data;
   hslane_info_calls++;
   hslane_info_thread = sthread_get_current_thread_id();
   hslane_info_stereo = info && info->stereo_native;
   return !hslane_info_fail;
}

static unsigned hslane_tokens;
static bool hslane_eye_state(void *user, struct retro_vr_eye_state out[2],
      unsigned *token)
{
   (void)user;
   hslane_pose_calls++;
   hslane_pose_thread = sthread_get_current_thread_id();
   memset(out, 0, 2 * sizeof(*out));
   out[0].position[0] = -0.032f;
   out[1].position[0] =  0.032f;
   /* Which eyes these are, for the give check */
   out[0].position[1] = (float)hslane_tokens;
   *token             = hslane_tokens++;
   return !hslane_sample_fail;
}

/* The video thread parked in a command posted from another thread, as
 * the shader params lane does */
static retro_atomic_int_t hslane_parked;
static retro_atomic_int_t hslane_sampled;
static bool               hslane_sampled_while_parked;

static uintptr_t hslane_park(void *data)
{
   unsigned waited;
   (void)data;
   retro_atomic_store_release_int(&hslane_parked, 1);
   for (waited = 0; waited < 2000
         && !retro_atomic_load_acquire_int(&hslane_sampled); waited++)
      retro_sleep(1);
   hslane_sampled_while_parked =
      retro_atomic_load_acquire_int(&hslane_sampled) != 0;
   return 0;
}

static void hslane_poster(void *data)
{
   (void)data;
   video_thread_run_blocking(hslane_park, NULL);
}

/* Everything queued for the video thread has run: a blocking command
 * runs behind it */
static uintptr_t hslane_noop(void *data) { (void)data; return 0; }
static void hslane_barrier(void)
{
   video_thread_run_blocking(hslane_noop, NULL);
}

/* A frame drawn: the video thread samples after it, past the release
 * wait_idle returns on, so a command behind it waits for the sample */
static void hslane_frame(void)
{
   run_frames(1);
   video_thread_wait_idle();
   hslane_barrier();
}

/* The eyes a frame was drawn from: which, and on which thread */
static unsigned  hslane_give_calls;
static unsigned  hslane_give_token;
static uintptr_t hslane_give_thread;
static void hslane_give(void *user, unsigned token)
{
   (void)user;
   hslane_give_calls++;
   hslane_give_token  = token;
   hslane_give_thread = sthread_get_current_thread_id();
}

static bool hslane_set_space(void *user, enum retro_vr_reference_space *space,
      unsigned *w, unsigned *h)
{
   (void)user;
   hslane_space_calls++;
   *space = RETRO_VR_REFERENCE_SPACE_LOCAL;
   *w     = hslane_eye_w;
   *h     = hslane_eye_h;
   return true;
}

static bool hslane_sample(void *user, unsigned ahead, uint32_t *frame_flags)
{
   (void)user;
   (void)ahead;
   hslane_sample_calls++;
   *frame_flags |= hslane_sample_flags;
   return !hslane_sample_fail;
}

/* The hands: located where, how often, and on which thread. */
static unsigned  hslane_hands_calls;
static uintptr_t hslane_hands_thread;
static bool hslane_locate_hands(void *user)
{
   (void)user;
   hslane_hands_calls++;
   hslane_hands_thread = sthread_get_current_thread_id();
   return true;
}

static bool hslane_controller_poses(void *user,
      struct retro_vr_controller_poses *out)
{
   (void)user;
   memset(out, 0, sizeof(*out));
   out->hands[1].flags = RETRO_VR_HAND_ACTIVE;
   return true;
}

static bool hslane_eye_size(void *user, unsigned *w, unsigned *h)
{
   (void)user;
   *w = hslane_eye_w;
   *h = hslane_eye_h;
   return true;
}
#endif

/* ------------------------------------------------------------------ */
/* Lane: shader parameter writes                                      */
/*   The frontend sets a parameter of the driver's own shader with one */
/*   atomic store, without waiting on the video thread that reads it  */
/*   each frame: parked in a command, the video thread sees the value */
/*   at once. Each write was a blocking round trip before.            */
/* ------------------------------------------------------------------ */

static video_driver_t                splane_driver;
static const video_driver_t         *splane_inner;
static video_poke_interface_t        splane_poke;
static const video_poke_interface_t *splane_inner_poke;
static struct video_shader          *splane_live;
static retro_atomic_int_t            splane_held;
static retro_atomic_int_t            splane_written;
static bool                          splane_written_while_parked;
static float                         splane_live_seen;

static struct video_shader *splane_get_shader(void *data)
{
   (void)data;
   return splane_live;
}

static void splane_get_poke(void *data, const video_poke_interface_t **iface)
{
   splane_inner->poke_interface(data, &splane_inner_poke);
   splane_poke                    = *splane_inner_poke;
   splane_poke.get_current_shader = splane_get_shader;
   *iface                         = &splane_poke;
}

/* The video thread parked in a command posted from another thread,
 * until the main thread has written or 2 s have passed: a write that
 * waited for the video thread fails the check rather than the run */
static uintptr_t splane_park(void *data)
{
   unsigned waited;
   (void)data;
   retro_atomic_store_release_int(&splane_held, 1);
   for (waited = 0; waited < 2000
         && !retro_atomic_load_acquire_int(&splane_written); waited++)
      retro_sleep(1);
   splane_written_while_parked =
      retro_atomic_load_acquire_int(&splane_written) != 0;
   splane_live_seen = video_shader_param_get(&splane_live->parameters[1]);
   return 0;
}

static void splane_poster(void *data)
{
   (void)data;
   video_thread_run_blocking(splane_park, NULL);
}

static void lane_shader_params(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   video_shader_ctx_t    shader_info;
   thread_video_t       *thr;
   sthread_t            *poster;

   set_threaded_via_setting(true);
   run_frames(4);
   expect_wrapper(true, "shader params lane");
   if (!(thr = (thread_video_t*)video_st->data))
      return;
   if (!(splane_live = (struct video_shader*)calloc(1, sizeof(*splane_live))))
      return;
   splane_live->num_parameters = 2;
   video_shader_param_set(&splane_live->parameters[0], 0.25f);
   video_shader_param_set(&splane_live->parameters[1], 0.5f);

   video_thread_wait_idle();
   splane_inner                 = thr->driver;
   splane_driver                = *thr->driver;
   splane_driver.poke_interface = splane_get_poke;
   set_driver(thr, &splane_driver);
   set_poke_from(thr, &splane_driver);

   CHECK(     video_shader_driver_get_current_shader(&shader_info)
         && shader_info.data == splane_live,
         "shader params lane: the frontend was not given the driver's "
         "shader");

   retro_atomic_store_release_int(&splane_held, 0);
   retro_atomic_store_release_int(&splane_written, 0);
   if ((poster = sthread_create(splane_poster, NULL)))
   {
      while (!retro_atomic_load_acquire_int(&splane_held))
         retro_sleep(1);
      video_shader_driver_set_parameter(splane_live, 1, 0.75f);
      retro_atomic_store_release_int(&splane_written, 1);
      sthread_join(poster);
   }
   CHECK(poster && splane_written_while_parked,
         "shader params lane: the write waited for the video thread");
   CHECK(splane_live_seen == 0.75f,
         "shader params lane: the video thread read %.2f, not the value "
         "written", (double)splane_live_seen);
   CHECK(video_shader_param_get(&splane_live->parameters[0]) == 0.25f,
         "shader params lane: a parameter not written changed");

   video_thread_wait_idle();
   set_driver(thr, splane_inner);
   set_poke_from(thr, splane_inner);
   free(splane_live);
   splane_live = NULL;
   run_frames(2);

   if (failures == had)
      fprintf(stderr, "[pass] shader params lane: written without "
            "waiting, read by the video thread\n");
}

static void lane_headset_calls(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;
   unsigned values[8];
   float rates[4];
   unsigned n;
   unsigned count = 0;
   float hz       = 0.0f;

   set_threaded_via_setting(true);
   run_frames(4);
   expect_wrapper(true, "headset lane");
   if (!(thr = (thread_video_t*)video_st->data))
      return;

   video_thread_wait_idle();
   hslane_inner                         = thr->driver;
   hslane_driver                        = *thr->driver;
   hslane_driver.poke_interface         = hslane_get_poke;
#ifdef HAVE_OPENXR
   hslane_driver.set_vr_content_info    = hslane_set_info;
#endif
   set_driver(thr, &hslane_driver);
   set_poke_from(thr, &hslane_driver);

   /* The menu's list: the two fixed choices, then the driver's rates
    * in order, not the list offered while no headset answers. */
   n = video_driver_headset_rate_choices(values, 8);
   CHECK(n == 4 && values[2] == 80 && values[3] == 120,
         "headset lane: %u rate choices (%u, %u, ...), wanted the "
         "driver's 80 and 120", n, n > 2 ? values[2] : 0,
         n > 3 ? values[3] : 0);
   if (video_st->poke && video_st->poke->get_headset_refresh)
      hz = video_st->poke->get_headset_refresh(video_st->data, rates, 4,
            &count);
   CHECK(hz == 120.0f && count == 2,
         "headset lane: the wrapper's poke answered %.1f Hz with %u rates",
         (double)hz, count);

#ifdef HAVE_OPENXR
   /* The runloop's poll, every iteration */
   run_frames(2);
   CHECK(video_st->headset_hz == 120.0f,
         "headset lane: the runloop took the headset's rate as %.1f Hz",
         (double)video_st->headset_hz);

   /* The rate fits, and vsync is what lets a headset pace, but threaded
    * video stays on the window's pacing. */
   {
      settings_t *settings = config_get_ptr();
      settings->bools.video_vsync = true;
      run_frames(2);
      CHECK(video_st->headset_interval == 0,
            "headset lane: the headset paced threaded video (interval %u)",
            video_st->headset_interval);
      settings->bools.video_vsync = false;
      run_frames(2);
   }

   CHECK(video_driver_headset_view_toggle() == VIDEO_HEADSET_VIEW_LAST
         && video_st->headset_view == VIDEO_HEADSET_VIEW_IMMERSIVE,
         "headset lane: the Headset View changed without a headset");

   {
      video_xr_host_t host;
      memset(&host, 0, sizeof(host));
      host.state     = hslane_host_state;
      host.eye_state = hslane_eye_state;
      host.give      = hslane_give;
      host.set_space = hslane_set_space;
      host.sample    = hslane_sample;
      host.eye_size  = hslane_eye_size;
      host.locate_hands     = hslane_locate_hands;
      host.controller_poses = hslane_controller_poses;
      video_driver_set_xr_host(&host);
   }
   CHECK(video_driver_views_status() & RETRO_VIDEO_VIEWS_STATUS_HMD,
         "headset lane: the views status did not carry the host's HMD");

   /* Headset View: Stereoscopic drops HMD, Flat also STEREO. */
   {
      unsigned view   = video_driver_headset_view_toggle();
      unsigned status = video_driver_views_status();
      CHECK(view == VIDEO_HEADSET_VIEW_STEREOSCOPIC
            && !(status & RETRO_VIDEO_VIEWS_STATUS_HMD)
            &&  (status & RETRO_VIDEO_VIEWS_STATUS_STEREO),
            "headset lane: Stereoscopic view %u gave status 0x%x",
            view, status);
      view   = video_driver_headset_view_toggle();
      status = video_driver_views_status();
      CHECK(view == VIDEO_HEADSET_VIEW_FLAT
            && !(status & (RETRO_VIDEO_VIEWS_STATUS_HMD
                         | RETRO_VIDEO_VIEWS_STATUS_STEREO)),
            "headset lane: Flat view %u gave status 0x%x", view, status);
      view   = video_driver_headset_view_toggle();
      CHECK(view == VIDEO_HEADSET_VIEW_IMMERSIVE
            && (video_driver_views_status() & RETRO_VIDEO_VIEWS_STATUS_HMD),
            "headset lane: Immersive view %u did not give HMD back", view);
   }

   hslane_focused = false;
   CHECK(!video_driver_headset_focused(),
         "headset lane: the headset was focused without the host saying so");
   hslane_focused = true;
   CHECK(video_driver_headset_focused(),
         "headset lane: the host's focus did not reach the frontend");
   hslane_focused = false;

   {
      video_vr_content_info_t info;
      bool ok = false;
      memset(&info, 0, sizeof(info));
      info.stereo_native = true;
      hslane_info_calls  = 0;
      if (video_st->current_video->set_vr_content_info)
         ok = video_st->current_video->set_vr_content_info(video_st->data,
               &info);
      CHECK(ok && hslane_info_calls == 1 && hslane_info_stereo,
            "headset lane: a stereo request reached the driver %u times "
            "(answer %d)", hslane_info_calls, ok);
      CHECK(!hslane_info_calls
            || hslane_info_thread == sthread_get_thread_id(thr->thread),
            "headset lane: the stereo request ran off the video thread");
   }

   /* The video thread samples after each frame it draws; the core reads
    * the newest without waiting on it, and the eyes it drew from are
    * given there before its frame is drawn */
   {
      struct retro_vr_frame_state fs;
      unsigned calls;
      bool ok;
      memset(&fs, 0, sizeof(fs));
      hslane_pose_calls = 0;
      video_driver_vr_sample_tracking();
      run_frames(2);
      video_thread_wait_idle();
      video_driver_vr_sample_tracking();
      calls = hslane_pose_calls;
      ok    = video_driver_get_vr_frame_state(&fs);
      CHECK(ok && calls >= 1 && fs.eyes[1].position[0] == 0.032f,
            "headset lane: the eye poses were sampled %u times "
            "(answer %d)", calls, ok);
      CHECK(hslane_pose_calls == calls,
            "headset lane: reading the frame state asked the host");
      CHECK(!calls
            || hslane_pose_thread == sthread_get_thread_id(thr->thread),
            "headset lane: the eye poses were read off the video thread");
      hslane_give_calls = 0;
      run_frames(1);
      video_thread_wait_idle();
      CHECK(     hslane_give_calls == 1
            && hslane_give_token == (unsigned)fs.eyes[0].position[1]
            && hslane_give_thread == sthread_get_thread_id(thr->thread),
            "headset lane: the eyes the core drew from were given %u "
            "times (token %u)", hslane_give_calls, hslane_give_token);
   }

   /* Sampling does not wait for the video thread: parked in a command
    * from another thread, it finds the sample taken */
   {
      sthread_t *poster;
      retro_atomic_store_release_int(&hslane_parked, 0);
      retro_atomic_store_release_int(&hslane_sampled, 0);
      if ((poster = sthread_create(hslane_poster, NULL)))
      {
         struct retro_vr_frame_state fs;
         while (!retro_atomic_load_acquire_int(&hslane_parked))
            retro_sleep(1);
         video_driver_vr_sample_tracking();
         video_driver_get_vr_frame_state(&fs);
         retro_atomic_store_release_int(&hslane_sampled, 1);
         sthread_join(poster);
      }
      CHECK(poster && hslane_sampled_while_parked,
            "headset lane: sampling waited for the video thread");
   }

   /* A core sends its map every frame: the same one is applied once. */
   {
      struct retro_video_view v[2];
      struct retro_video_views views;
      memset(v, 0, sizeof(v));
      v[0].eye    = RETRO_VIDEO_VIEW_EYE_LEFT;
      v[0].width  = 640;
      v[0].height = 480;
      v[1]        = v[0];
      v[1].eye    = RETRO_VIDEO_VIEW_EYE_RIGHT;
      v[1].x      = 640;
      memset(&views, 0, sizeof(views));
      views.views           = v;
      views.num_views       = 2;
      views.flags           = RETRO_VIDEO_VIEWS_FLAG_TRACKED;
      views.reference_space = RETRO_VR_REFERENCE_SPACE_STAGE;
      hslane_space_calls    = 0;
      hslane_info_calls     = 0;
      video_driver_set_views(&views);
      views.recommended_view_width  = 0;
      views.recommended_view_height = 0;
      video_driver_set_views(&views);
      CHECK(hslane_space_calls == 1 && hslane_info_calls == 1,
            "headset lane: a map sent twice was applied %u times",
            hslane_space_calls);
      CHECK(     views.recommended_view_width == 1832
            && views.recommended_view_height == 1920,
            "headset lane: the second send lost the eye size (%ux%u)",
            views.recommended_view_width, views.recommended_view_height);
      views.reference_space = RETRO_VR_REFERENCE_SPACE_LOCAL;
      video_driver_set_views(&views);
      CHECK(hslane_space_calls == 2,
            "headset lane: a map in another space was not applied");

      /* A refused map is asked again, not answered from the old grant. */
      hslane_info_fail      = true;
      hslane_info_calls     = 0;
      views.reference_space = RETRO_VR_REFERENCE_SPACE_STAGE;
      video_driver_set_views(&views);
      video_driver_set_views(&views);
      CHECK(hslane_info_calls == 2,
            "headset lane: a refused map was not asked again (%u)",
            hslane_info_calls);
      hslane_info_fail      = false;
      video_driver_set_views(&views);

      /* After a refusal the same map reaches the driver again. */
      hslane_info_calls     = 0;
      hslane_info_fail      = true;
      views.reference_space = RETRO_VR_REFERENCE_SPACE_LOCAL;
      video_driver_set_views(&views);
      hslane_info_fail      = false;
      views.reference_space = RETRO_VR_REFERENCE_SPACE_STAGE;
      video_driver_set_views(&views);
      CHECK(hslane_info_calls == 2,
            "headset lane: a map after a refusal was answered from the cache (%u)",
            hslane_info_calls);

      /* The core going drops its content on the video thread, once,
       * queued there rather than waited for: parked, the video thread
       * has not had it when the call returns. */
      {
         sthread_t *poster;
         hslane_info_calls = 0;
         retro_atomic_store_release_int(&hslane_parked, 0);
         retro_atomic_store_release_int(&hslane_sampled, 0);
         if ((poster = sthread_create(hslane_poster, NULL)))
         {
            while (!retro_atomic_load_acquire_int(&hslane_parked))
               retro_sleep(1);
            video_driver_vr_content_clear();
            CHECK(hslane_info_calls == 0,
                  "headset lane: the core's going ran off the video thread");
            retro_atomic_store_release_int(&hslane_sampled, 1);
            sthread_join(poster);
         }
         CHECK(poster && hslane_sampled_while_parked,
               "headset lane: the core's going waited for the video thread");
      }
      hslane_barrier();
      CHECK(hslane_info_calls == 1 && !hslane_info_stereo
            && hslane_info_thread == sthread_get_thread_id(thr->thread),
            "headset lane: the core's going reached the driver %u times",
            hslane_info_calls);
      video_driver_vr_content_clear();
      hslane_barrier();
      CHECK(hslane_info_calls == 1,
            "headset lane: a second clear reached the driver");
      views.num_views = 0;
      video_driver_set_views(&views);
   }

   /* While the headset tracks, a TRACKED map is one pair of eyes, any
    * map learns the eye size, and a size that changes behind the
    * core's back comes as TARGET_RESIZED, once. */
   {
      struct retro_video_view v[2];
      struct retro_video_views views;
      struct retro_vr_frame_state fs;
      memset(v, 0, sizeof(v));
      v[0].width      = 400;
      v[0].height     = 240;
      v[1]            = v[0];
      v[1].y          = 240;
      v[1].screen     = 1;
      memset(&views, 0, sizeof(views));
      views.views     = v;
      views.num_views = 2;
      views.flags     = RETRO_VIDEO_VIEWS_FLAG_TRACKED;
      CHECK(!video_driver_set_views(&views),
            "headset lane: a TRACKED map without a pair of eyes was taken");
      views.flags = 0;
      CHECK(     video_driver_set_views(&views)
            && views.recommended_view_width == 1832
            && views.recommended_view_height == 1920,
            "headset lane: a flat map was given %ux%u, not the eye size",
            views.recommended_view_width, views.recommended_view_height);

      hslane_tracking = false;
      views.flags     = RETRO_VIDEO_VIEWS_FLAG_TRACKED;
      CHECK(     video_driver_set_views(&views)
            && !views.recommended_view_width
            && !views.recommended_view_height,
            "headset lane: without tracking the flag counted (%ux%u)",
            views.recommended_view_width, views.recommended_view_height);
      hslane_tracking = true;

      /* The eyes side by side on screen 0. */
      v[0].eye              = RETRO_VIDEO_VIEW_EYE_LEFT;
      v[1]                  = v[0];
      v[1].eye              = RETRO_VIDEO_VIEW_EYE_RIGHT;
      v[1].x                = 400;
      views.reference_space = RETRO_VR_REFERENCE_SPACE_LOCAL;
      CHECK(video_driver_set_views(&views),
            "headset lane: the eye pair was refused");
      hslane_eye_w = 2000;
      hslane_eye_h = 2016;
      video_driver_vr_driver_changed();
      video_driver_vr_sample_tracking();
      memset(&fs, 0, sizeof(fs));
      CHECK(     video_driver_get_vr_frame_state(&fs)
            && (fs.flags & RETRO_VR_FRAME_TARGET_RESIZED),
            "headset lane: a new eye size after a reinit was not flagged "
            "(flags %u)", (unsigned)fs.flags);
      video_driver_vr_sample_tracking();
      memset(&fs, 0, sizeof(fs));
      CHECK(     video_driver_get_vr_frame_state(&fs)
            && !(fs.flags & RETRO_VR_FRAME_TARGET_RESIZED),
            "headset lane: TARGET_RESIZED came twice");
      views.recommended_view_width  = 0;
      views.recommended_view_height = 0;
      CHECK(     video_driver_set_views(&views)
            && views.recommended_view_width == 2000
            && views.recommended_view_height == 2016,
            "headset lane: the map was not answered with the new size "
            "(%ux%u)", views.recommended_view_width,
            views.recommended_view_height);
      hslane_eye_w    = 1832;
      hslane_eye_h    = 1920;
      views.num_views = 0;
      hslane_info_calls = 0;
      CHECK(video_driver_set_views(&views),
            "headset lane: an empty TRACKED map was refused");
      CHECK(hslane_info_calls == 1 && !hslane_info_stereo,
            "headset lane: an empty TRACKED map left the content up (%u)",
            hslane_info_calls);

      /* A flat map, or an empty one, after a tracked map drops it too. */
      views.num_views = 2;
      CHECK(video_driver_set_views(&views),
            "headset lane: the eye pair was refused again");
      hslane_info_calls = 0;
      views.flags       = 0;
      CHECK(video_driver_set_views(&views),
            "headset lane: a flat map was refused");
      CHECK(hslane_info_calls == 1 && !hslane_info_stereo,
            "headset lane: a flat map left the content up (%u)",
            hslane_info_calls);
      views.flags     = RETRO_VIDEO_VIEWS_FLAG_TRACKED;
      CHECK(video_driver_set_views(&views),
            "headset lane: the eye pair was refused a third time");
      hslane_info_calls = 0;
      views.num_views   = 0;
      views.flags       = 0;
      CHECK(video_driver_set_views(&views),
            "headset lane: an empty map was refused");
      CHECK(hslane_info_calls == 1 && !hslane_info_stereo,
            "headset lane: an empty map left the content up (%u)",
            hslane_info_calls);

      /* A size the core is handed with its map is no news to it. */
      views.flags           = RETRO_VIDEO_VIEWS_FLAG_TRACKED;
      views.num_views       = 2;
      views.reference_space = RETRO_VR_REFERENCE_SPACE_LOCAL;
      CHECK(video_driver_set_views(&views),
            "headset lane: the eye pair was refused a fourth time");
      hslane_eye_w          = 2000;
      hslane_eye_h          = 2016;
      views.reference_space = RETRO_VR_REFERENCE_SPACE_STAGE;
      CHECK(video_driver_set_views(&views),
            "headset lane: the eye pair in another space was refused");
      video_driver_vr_sample_tracking();
      memset(&fs, 0, sizeof(fs));
      CHECK(     video_driver_get_vr_frame_state(&fs)
            && !(fs.flags & RETRO_VR_FRAME_TARGET_RESIZED),
            "headset lane: a size given with the map came as TARGET_RESIZED");

      /* The core going takes a resize it was due with it. */
      hslane_eye_w = 1832;
      hslane_eye_h = 1920;
      video_driver_vr_driver_changed();
      video_driver_vr_content_clear();
      video_driver_vr_sample_tracking();
      memset(&fs, 0, sizeof(fs));
      CHECK(     video_driver_get_vr_frame_state(&fs)
            && !(fs.flags & RETRO_VR_FRAME_TARGET_RESIZED),
            "headset lane: a resize outlived the core's content");

      /* A map sent from retro_run is sampled before the poses answer. */
      {
         runloop_state_t *runloop_st = runloop_state_get_ptr();
         struct retro_vr_frame_state fs2;
         views.reference_space       = RETRO_VR_REFERENCE_SPACE_LOCAL;
         runloop_st->core_vr_content = false;
         hslane_sample_calls         = 0;
         CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_VIDEO_VIEWS,
               &views), "headset lane: the environment refused the map");
         memset(&fs2, 0, sizeof(fs2));
         CHECK(     runloop_environment_cb(
                  RETRO_ENVIRONMENT_GET_VR_FRAME_STATE, &fs2)
               && hslane_sample_calls == 1,
               "headset lane: the poses after a map were sampled %u times",
               hslane_sample_calls);
         runloop_st->core_vr_content = false;
         video_driver_vr_content_clear();
      }

      /* A flag waits for a frame state that returns it: through samples
       * while the headset does not track, and maps sent then, which
       * are given no size; and from a sample that failed. The core
       * going takes it. */
      views.flags           = RETRO_VIDEO_VIEWS_FLAG_TRACKED;
      views.num_views       = 2;
      views.reference_space = RETRO_VR_REFERENCE_SPACE_LOCAL;
      CHECK(video_driver_set_views(&views),
            "headset lane: the eye pair was refused a fifth time");
      hslane_eye_w    = 2000;
      hslane_eye_h    = 2016;
      video_driver_vr_driver_changed();
      hslane_tracking = false;
      video_driver_set_views(&views);
      video_driver_vr_sample_tracking();
      hslane_tracking = true;
      video_driver_vr_sample_tracking();
      memset(&fs, 0, sizeof(fs));
      CHECK(     video_driver_get_vr_frame_state(&fs)
            && (fs.flags & RETRO_VR_FRAME_TARGET_RESIZED),
            "headset lane: a resize was lost while the headset did not "
            "track (flags %u)", (unsigned)fs.flags);
      hslane_sample_flags = RETRO_VR_FRAME_RECENTERED;
      hslane_sample_fail  = true;
      hslane_frame();
      video_driver_vr_sample_tracking();
      CHECK(!video_driver_get_vr_frame_state(&fs),
            "headset lane: the poses of a failed sample answered");
      hslane_sample_flags = 0;
      hslane_sample_fail  = false;
      hslane_frame();
      video_driver_vr_sample_tracking();
      memset(&fs, 0, sizeof(fs));
      CHECK(     video_driver_get_vr_frame_state(&fs)
            && fs.flags == RETRO_VR_FRAME_RECENTERED,
            "headset lane: a failed sample's recenter came as flags %u",
            (unsigned)fs.flags);
      video_driver_vr_sample_tracking();
      memset(&fs, 0, sizeof(fs));
      CHECK(video_driver_get_vr_frame_state(&fs) && !fs.flags,
            "headset lane: flags a frame state returned came again (%u)",
            (unsigned)fs.flags);
      hslane_eye_w        = 1832;
      hslane_eye_h        = 1920;
      hslane_sample_flags = RETRO_VR_FRAME_RECENTERED;
      hslane_sample_fail  = true;
      hslane_frame();
      video_driver_vr_sample_tracking();
      hslane_sample_flags = 0;
      hslane_sample_fail  = false;
      video_driver_vr_content_clear();
      video_driver_vr_sample_tracking();
      hslane_frame();
      video_driver_vr_sample_tracking();
      memset(&fs, 0, sizeof(fs));
      CHECK(video_driver_get_vr_frame_state(&fs) && !fs.flags,
            "headset lane: flags outlived the core's content (%u)",
            (unsigned)fs.flags);
   }

   /* The hands: not located until a core asks, then with each sample,
    * on the video thread - under the wrapper the first ask answers from
    * the next sample rather than locating them here; not for the next
    * core. */
   {
      struct retro_vr_controller_poses hands;
      unsigned calls;
      hslane_hands_calls = 0;
      video_driver_vr_sample_tracking();
      hslane_frame();
      video_driver_vr_sample_tracking();
      CHECK(hslane_hands_calls == 0,
            "headset lane: the hands were located %u times unasked",
            hslane_hands_calls);
      memset(&hands, 0, sizeof(hands));
      CHECK(     !video_driver_get_vr_controller_poses(&hands)
            && hslane_hands_calls == 0,
            "headset lane: the first ask located the hands off the video "
            "thread (%u)", hslane_hands_calls);
      hslane_frame();
      video_driver_vr_sample_tracking();
      CHECK(     video_driver_get_vr_controller_poses(&hands)
            && hslane_hands_calls >= 1
            && hands.hands[1].flags == RETRO_VR_HAND_ACTIVE,
            "headset lane: asked hands were located %u times by the next "
            "sample", hslane_hands_calls);
      CHECK(hslane_hands_thread == sthread_get_thread_id(thr->thread),
            "headset lane: the hands were located off the video thread");
      video_driver_vr_content_clear();
      calls = hslane_hands_calls;
      video_driver_vr_sample_tracking();
      hslane_frame();
      CHECK(hslane_hands_calls == calls,
            "headset lane: the hands outlived the core's content");
   }

#endif

   video_thread_wait_idle();
   set_driver(thr, hslane_inner);
   set_poke(thr, hslane_inner_poke);
#ifdef HAVE_OPENXR
   /* No headset again: the poll puts the configured rate back. */
   run_frames(2);
   CHECK(video_st->headset_hz == 0.0f,
         "headset lane: the headset's rate stayed at %.1f Hz",
         (double)video_st->headset_hz);
#endif
   run_frames(2);
   set_threaded_via_setting(false);
   run_frames(2);
#ifdef HAVE_OPENXR
   /* The driver's free forgets the host. */
   CHECK(!video_driver_xr_headset(),
         "headset lane: the host outlived its driver");
   video_driver_set_xr_host(NULL);
   /* A view left at Flat narrows nothing once the headset is gone:
    * a desktop Stereo Mode keeps STEREO. */
   {
      settings_t *settings  = config_get_ptr();
      unsigned stereo       = settings->uints.video_stereo_mode;
      uint32_t (*get_flags)(void*) =
         video_st->current_video_context.get_flags;
      unsigned status;
      video_st->current_video_context.get_flags = hslane_views_flags;
      settings->uints.video_stereo_mode = VIDEO_STEREO_MODE_ANAGLYPH;
      video_st->headset_view            = VIDEO_HEADSET_VIEW_FLAT;
      status                            = video_driver_views_status();
      CHECK(status & RETRO_VIDEO_VIEWS_STATUS_STEREO,
            "headset lane: Flat took STEREO from a desktop Stereo Mode "
            "(status 0x%x)", status);
      video_st->headset_view            = VIDEO_HEADSET_VIEW_IMMERSIVE;
      settings->uints.video_stereo_mode = stereo;
      video_st->current_video_context.get_flags = get_flags;
   }
#endif

   if (failures == had)
      fprintf(stderr, "[pass] headset calls lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: presenter repeats                                            */
/*   With video_threaded_present_repeat on and a driver that can      */
/*   present its last frame again (the null driver can), a stalled    */
/*   core must not stall the display: the worker keeps presenting at  */
/*   the refresh period, each repeat advancing swap_count by one and  */
/*   never counting as a rendered frame for the idle barrier.         */
/* ------------------------------------------------------------------ */
/* Lane: GET_TARGET_REFRESH_RATE with a headset                       */
/*   The headset's rate is the target only while the runloop runs at  */
/*   it: a headset's own context (the Quest's) with no fit. A fitting */
/*   headset paces the core at its own rate, a window paces at the    */
/*   configured one, and the wrapper holds the core at its own, so    */
/*   each of those targets the configured rate. A core following the  */
/*   answer at 120 on a 60 Hz config rendered twice the frames.       */
/* ------------------------------------------------------------------ */

#ifdef HAVE_OPENXR
static uintptr_t hslane_set_host(void *host)
{
   video_driver_set_xr_host((const video_xr_host_t*)host);
   return 0;
}

static float hslane_target(void)
{
   float hz = 0.0f;
   CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_GET_TARGET_REFRESH_RATE,
         &hz), "target rate lane: the environment refused the rate");
   return hz;
}
#endif

static void lane_headset_target_rate(void)
{
#ifdef HAVE_OPENXR
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   float saved_hz                 = settings->floats.video_refresh_rate;
   bool saved_vsync               = settings->bools.video_vsync;
   uint32_t (*get_flags)(void*)   = video_st->current_video_context.get_flags;
   const video_poke_interface_t *saved_poke;
   thread_video_t *thr;
   video_xr_host_t host;

   settings->floats.video_refresh_rate = 60.0f;
   settings->bools.video_vsync         = true;
   memset(&host, 0, sizeof(host));
   host.state     = hslane_host_state;
   host.eye_state = hslane_eye_state;
   host.give      = hslane_give;
   host.set_space = hslane_set_space;
   host.sample    = hslane_sample;
   host.eye_size  = hslane_eye_size;

   /* Threaded: the wrapper holds the core at its own rate, whatever
    * the headset's. A driver's free forgets the host, so it is set
    * after each reinit. */
   set_threaded_via_setting(true);
   run_frames(2);
   expect_wrapper(true, "target rate lane");
   if (!(thr = (thread_video_t*)video_st->data))
      return;
   /* As a driver does: the thread samples for the core's next frame
    * after its ring is idle */
   video_thread_run_blocking(hslane_set_host, &host);
   CHECK(video_driver_xr_headset() & VIDEO_XR_HEADSET_PRESENTING,
         "target rate lane: the host is not presenting");
   video_thread_wait_idle();
   hslane_inner                 = thr->driver;
   hslane_driver                = *thr->driver;
   hslane_driver.poke_interface = hslane_get_poke;
   set_driver(thr, &hslane_driver);
   set_poke_from(thr, &hslane_driver);
   hslane_hz = 120.0f;
   video_st->current_video_context.get_flags = hslane_inline_flags;
   run_frames(2);
   CHECK(video_st->headset_hz == 120.0f && !video_st->headset_interval,
         "target rate lane: threaded took %.1f Hz, interval %u",
         (double)video_st->headset_hz, video_st->headset_interval);
   CHECK(hslane_target() == 60.0f,
         "target rate lane: threaded video targeted %.1f Hz on a 120 Hz "
         "headset", (double)hslane_target());
   hslane_hz = 90.0f;
   run_frames(2);
   CHECK(hslane_target() == 60.0f,
         "target rate lane: threaded video targeted %.1f Hz on a 90 Hz "
         "headset", (double)hslane_target());
   video_thread_wait_idle();
   set_driver(thr, hslane_inner);
   set_poke(thr, hslane_inner_poke);
   video_st->current_video_context.get_flags = get_flags;
   hslane_hz = 120.0f;
   run_frames(2);
   set_threaded_via_setting(false);
   run_frames(2);
   expect_wrapper(false, "target rate lane");
   video_driver_set_xr_host(&host);
   CHECK(video_driver_xr_headset() & VIDEO_XR_HEADSET_PRESENTING,
         "target rate lane: the host is not presenting (direct)");

   /* Direct: the poke is the driver's own. */
   saved_poke                      = video_st->poke;
   hslane_poke                     = *saved_poke;
   hslane_poke.get_headset_refresh = hslane_refresh;
   video_st->poke                  = &hslane_poke;
   get_flags = video_st->current_video_context.get_flags;

   /* A headset's own context: the fit paces at 60, so 60 is targeted;
    * with no fit the core runs at the headset's rate. */
   video_st->current_video_context.get_flags = hslane_inline_flags;
   run_frames(2);
   CHECK(video_st->headset_hz == 120.0f && video_st->headset_interval == 2,
         "target rate lane: the headset took %.1f Hz, interval %u",
         (double)video_st->headset_hz, video_st->headset_interval);
   CHECK(hslane_target() == 60.0f,
         "target rate lane: a fitting headset targeted %.1f Hz",
         (double)hslane_target());
   hslane_hz = 90.0f;
   run_frames(2);
   CHECK(video_st->headset_interval == 0 && hslane_target() == 90.0f,
         "target rate lane: a headset with no fit targeted %.1f Hz "
         "(interval %u)", (double)hslane_target(), video_st->headset_interval);

   /* A window: its vsync paces at the configured rate either way. The
    * rates are adjusted as the headset's rate changes. */
   video_st->current_video_context.get_flags = hslane_views_flags;
   hslane_hz = 120.0f;
   run_frames(2);
   CHECK(video_st->headset_interval == 2 && hslane_target() == 60.0f,
         "target rate lane: a window with a 120 Hz headset targeted %.1f Hz",
         (double)hslane_target());
   hslane_hz = 90.0f;
   run_frames(2);
   CHECK(video_st->headset_interval == 0 && hslane_target() == 60.0f,
         "target rate lane: a window with a 90 Hz headset targeted %.1f Hz",
         (double)hslane_target());

   video_st->current_video_context.get_flags = get_flags;
   video_st->poke                            = saved_poke;
   video_driver_set_xr_host(NULL);
   run_frames(2);
   CHECK(video_st->headset_hz == 0.0f && hslane_target() == 60.0f,
         "target rate lane: without a headset %.1f Hz, targeted %.1f Hz",
         (double)video_st->headset_hz, (double)hslane_target());
   settings->floats.video_refresh_rate = saved_hz;
   settings->bools.video_vsync         = saved_vsync;
   run_frames(2);

   if (failures == had)
      fprintf(stderr, "[pass] target rate lane: a headset is the target "
            "only while the runloop runs at its rate\n");
#endif
}

/* ------------------------------------------------------------------ */

static void lane_present_repeat(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   thread_video_t *thr;
   uint64_t swaps0, swaps1, rep0, rep1;

   settings->bools.video_threaded_present_repeat = true;

   command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   set_threaded_via_setting(true);
   run_frames(10);
   expect_wrapper(true, "repeat lane");
   thr = (thread_video_t*)video_st->data;
   video_thread_wait_idle();

   /* Core stall: no frames for roughly four display periods. */
   /* Both counts from one read on the video thread, so a repeat that
    * lands between two reads cannot split the pair */
   { worker_truth_t wt; worker_truth(thr, &wt); rep0 = wt.repeats; swaps0 = wt.swaps; }
   retro_sleep(70);
   video_thread_wait_idle();          /* must not block on repeats */
   { worker_truth_t wt; worker_truth(thr, &wt); rep1 = wt.repeats; swaps1 = wt.swaps; }
   CHECK(rep1 > rep0, "no repeats during a 70 ms core stall");
   CHECK(rep1 - rep0 >= 2 && rep1 - rep0 <= 8,
         "%llu repeats over 70 ms at 60 Hz", (unsigned long long)(rep1 - rep0));
   CHECK(swaps1 - swaps0 == rep1 - rep0,
         "swap_count moved %llu for %llu repeats",
         (unsigned long long)(swaps1 - swaps0), (unsigned long long)(rep1 - rep0));

   /* Core back: rendering resumes, repeats stop competing with it. */
   run_frames(30);
   expect_wrapper(true, "after stall");

   /* BFI: a repeat replays the whole light+dark group, so it comes
    * half as often and moves swap_count by two. */
   settings->uints.video_black_frame_insertion = 1;
   run_frames(5);
   video_thread_wait_idle();
   { worker_truth_t wt; worker_truth(thr, &wt); rep0 = wt.repeats; swaps0 = wt.swaps; }
   retro_sleep(70);
   video_thread_wait_idle();
   { worker_truth_t wt; worker_truth(thr, &wt); rep1 = wt.repeats; swaps1 = wt.swaps; }
   CHECK(rep1 > rep0, "no group repeats during a 70 ms stall under BFI");
   CHECK(rep1 - rep0 <= 4,
         "%llu group repeats over 70 ms at 60 Hz with BFI 1 (period should be ~33 ms)",
         (unsigned long long)(rep1 - rep0));
   CHECK(swaps1 - swaps0 == 2 * (rep1 - rep0),
         "swap_count moved %llu for %llu group repeats of two swaps",
         (unsigned long long)(swaps1 - swaps0), (unsigned long long)(rep1 - rep0));
   settings->uints.video_black_frame_insertion = 0;
   run_frames(5);

   /* Repeats are armed here, and the presenter's phase came from the
    * driver's own timestamps, so this is where the flags word carries
    * bits the snapshot lane's own state leaves clear. */
   stats_snapshot_check("repeat lane");

   /* Off: no repeats at all through the same stall. */
   settings->bools.video_threaded_present_repeat = false;
   run_frames(5);
   video_thread_wait_idle();
   { worker_truth_t wt; worker_truth(thr, &wt); rep0 = wt.repeats; }
   retro_sleep(70);
   video_thread_wait_idle();
   { worker_truth_t wt; worker_truth(thr, &wt); rep1 = wt.repeats; }
   CHECK(rep1 == rep0,
         "repeats happened with the setting off");

   set_threaded_via_setting(false);
   command_event(CMD_EVENT_MENU_TOGGLE, NULL);

   if (failures == had)
      fprintf(stderr, "[pass] present-repeat lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: every marshalled command replies                            */
/*   Each wrapper entry point that crosses to the video thread is    */
/*   called once with the wrapper up; a command that never replied   */
/*   would hang the caller, and one that replied twice would hand    */
/*   the next caller a stale reply. After all of them the worker     */
/*   still has to consume frames.                                    */
/* ------------------------------------------------------------------ */

static void lane_every_command_replies(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   const video_driver_t *drv;
   const video_poke_interface_t *poke = NULL;
   void *data;
   unsigned last_hits = 0;
   unsigned dims = 0;
   float hz;

   command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   set_threaded_via_setting(true);
   run_frames(5);
   expect_wrapper(true, "command lane");
   drv  = video_st->current_video;
   data = video_st->data;
   wrapper_frames_since(&last_hits);

   /* video_driver_t */
   drv->set_nonblock_state(data, true, false, 1);
   drv->set_nonblock_state(data, false, true, 2);
   drv->set_nonblock_state(data, false, false, 1);
   if (drv->set_viewport)
      drv->set_viewport(data, VIDEO_SCALE_PACK(640, 480), false, true);
   if (drv->set_rotation)
      drv->set_rotation(data, 1), drv->set_rotation(data, 0);
   if (drv->set_shader)
      drv->set_shader(data, RARCH_SHADER_NONE, NULL);
   (void)drv->alive(data);
   (void)drv->focus(data);
   (void)drv->has_windowed(data);
   (void)drv->suppress_screensaver(data, true);

   /* video_poke_interface_t */
   if (drv->poke_interface)
      drv->poke_interface(data, &poke);
   CHECK(poke != NULL, "wrapper has no poke interface");
   if (poke)
   {
      if (poke->set_filtering)       poke->set_filtering(data, 0, true, false);
      if (poke->get_video_output_size) poke->get_video_output_size(data, &dims, NULL, 0);
      if (poke->get_video_output_prev) poke->get_video_output_prev(data);
      if (poke->get_video_output_next) poke->get_video_output_next(data);
      if (poke->set_aspect_ratio)    poke->set_aspect_ratio(data, 0);
      if (poke->apply_state_changes) poke->apply_state_changes(data);
      if (poke->set_texture_enable)  poke->set_texture_enable(data, false, false);
      if (poke->show_mouse)          poke->show_mouse(data, true);
      if (poke->grab_mouse_toggle)   poke->grab_mouse_toggle(data), poke->grab_mouse_toggle(data);
      if (poke->set_hdr_menu_nits)   poke->set_hdr_menu_nits(data, 200.0f);
      if (poke->set_hdr_paper_white_nits) poke->set_hdr_paper_white_nits(data, 200.0f);
      if (poke->set_hdr_expand_gamut) poke->set_hdr_expand_gamut(data, 1);
      if (poke->set_hdr_scanlines)   poke->set_hdr_scanlines(data, false);
      if (poke->set_hdr_subpixel_layout) poke->set_hdr_subpixel_layout(data, 0);
      if (poke->get_current_shader)  (void)poke->get_current_shader(data);
      if (poke->get_flags)           (void)poke->get_flags(data);
      CHECK(poke->get_refresh_rate != NULL, "wrapper does not forward get_refresh_rate");
      if (poke->get_refresh_rate)
      {
         hz = poke->get_refresh_rate(data);
         CHECK(hz >= 0.0f, "refresh rate %f", hz);
      }
      CHECK(poke->present_last != NULL, "wrapper does not forward present_last");
      if (poke->present_last)
         (void)poke->present_last(data);
   }

   run_frames(30);
   CHECK(wrapper_frames_since(&last_hits) > 0,
         "worker stopped consuming after the command walk");
   video_thread_wait_idle();

   set_threaded_via_setting(false);
   command_event(CMD_EVENT_MENU_TOGGLE, NULL);

   if (failures == had)
      fprintf(stderr, "[pass] every-command-replies lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: a second ring waiter                                        */
/*   Ring progress is broadcast, so another thread may block in      */
/*   video_thread_wait_idle() while the main thread paces on the     */
/*   ring and drains it for the menu. Neither may starve.            */
/* ------------------------------------------------------------------ */

static slock_t *idle_lock;
static int idle_stop;
static unsigned idle_waits;
static void idle_waiter(void *p)
{
   (void)p;
   for (;;)
   {
      bool stop;
      slock_lock(idle_lock);
      stop = idle_stop != 0;
      slock_unlock(idle_lock);
      if (stop)
         break;
      video_thread_wait_idle();
      slock_lock(idle_lock);
      idle_waits++;
      slock_unlock(idle_lock);
      retro_sleep(1);
   }
}

static void lane_second_ring_waiter(void)
{
   unsigned had = failures;
   sthread_t *t;
   unsigned last_hits = 0;

   set_threaded_via_setting(true);
   run_frames(5);
   expect_wrapper(true, "second waiter");
   wrapper_frames_since(&last_hits);

   idle_lock  = slock_new();
   idle_stop  = 0;
   idle_waits = 0;
   t = sthread_create(idle_waiter, NULL);
   CHECK(t != NULL, "could not start waiter thread");

   /* In game (paced ring wait on main) and in menu (drain wait). */
   command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(60);
   command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(60);

   slock_lock(idle_lock);
   idle_stop = 1;
   slock_unlock(idle_lock);
   if (t)
      sthread_join(t);
   slock_free(idle_lock);
   CHECK(idle_waits > 0, "waiter thread never got through wait_idle");
   CHECK(wrapper_frames_since(&last_hits) > 0,
         "worker stopped consuming with a second ring waiter");

   set_threaded_via_setting(false);

   if (failures == had)
      fprintf(stderr, "[pass] second-ring-waiter lane (%u idle waits)\n", idle_waits);
}

typedef struct
{
   thread_video_t *thr;
   video_frame_info_t *info;
   uint64_t expected, seen[2], after[2];
   unsigned current;
   bool returned[2];
#ifdef HAVE_GFX_WIDGETS
   bool replay_widgets_visible[2];
   bool inactive_widgets_visible, retired_widgets_visible;
   bool retired_widgets_checked;
#endif
} replay_swap_t;

static replay_swap_t *replay_swap;

static bool replay_swap_frame(void *data, const void *frame,
      unsigned dims, uint64_t count, unsigned pitch, const char *msg,
      video_frame_info_t *info)
{
   (void)data;
   (void)frame;
   (void)dims;
   (void)count;
   (void)pitch;
   (void)msg;
   replay_swap->seen[replay_swap->current] = info->swap_count;
#ifdef HAVE_GFX_WIDGETS
   replay_swap->replay_widgets_visible[replay_swap->current] =
         info->widgets_visible;
#endif
   return true;
}

static uintptr_t replay_swap_run(void *data)
{
   replay_swap_t *t = (replay_swap_t*)data;
   thread_video_t *thr = t->thr;
   const video_driver_t *inner = thr->driver;
   video_driver_t driver = *inner;
   uint64_t saved = thr->video_st->swap_count;
   unsigned i;
#ifdef HAVE_GFX_WIDGETS
   dispgfx_widget_t *widgets;
   int saved_worker;
#endif

   replay_swap = t;
   driver.frame = replay_swap_frame;
   thr->driver = &driver;
   thr->video_st->swap_count = t->expected;
#ifdef HAVE_GFX_WIDGETS
   widgets = dispwidget_get_ptr();
   saved_worker = retro_atomic_load_acquire_int(&widgets->worker);
   retro_atomic_store_release_int(&widgets->worker, 1);
   t->info->widgets_userdata = widgets;
   t->info->fps_show = true;
#endif
   for (i = 0; i < 2; i++)
   {
      t->current = i;
      t->seen[i] = 0;
      t->info->swap_count = i ? UINT64_MAX : 0;
#ifdef HAVE_GFX_WIDGETS
      t->info->widgets_active = i == 0;
      t->info->widgets_visible = i != 0;
#endif
      t->returned[i] = thr->video_st->current_video->frame(thr, NULL,
            VIDEO_SCALE_PACK(1, 1), 0, 0, NULL, t->info);
      t->after[i] = thr->video_st->swap_count;
   }
#ifdef HAVE_GFX_WIDGETS
   retro_atomic_store_release_int(&widgets->worker, saved_worker);
   t->info->widgets_active = false;
   t->inactive_widgets_visible = gfx_widgets_visible(t->info);
   t->retired_widgets_checked = widgets->video_st != NULL;
   t->retired_widgets_visible = false;
   if (t->retired_widgets_checked)
   {
      saved_worker = retro_atomic_load_acquire_int(&widgets->worker);
      retro_atomic_store_release_int(&widgets->worker, 0);
      t->info->widgets_active = true;
      t->retired_widgets_visible = gfx_widgets_visible(t->info);
      retro_atomic_store_release_int(&widgets->worker, saved_worker);
   }
#endif
   thr->video_st->swap_count = saved;
   thr->driver = inner;
   replay_swap = NULL;
   return 0;
}

static void lane_replay_swap_count(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   replay_swap_t t;
   unsigned i;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "replay swap counter lane");
   t.thr = (thread_video_t*)video_st->data;
   t.info = (video_frame_info_t*)calloc(1, sizeof(*t.info));
   CHECK(t.info != NULL, "replay frame info allocation failed");
   if (!t.info)
      return;
   t.expected = (uint64_t)UINT32_MAX + 19;
   video_thread_run_blocking(replay_swap_run, &t);
   for (i = 0; i < 2; i++)
   {
      CHECK(t.returned[i], "inline replay was refused");
      CHECK(t.seen[i] == t.expected,
            "inline replay carried a stale swap counter");
      CHECK(t.after[i] == t.expected,
            "inline replay counted an extra present");
   }
#ifdef HAVE_GFX_WIDGETS
   CHECK(t.replay_widgets_visible[0],
         "inline replay did not detect visible widgets");
   CHECK(!t.replay_widgets_visible[1],
         "inline replay retained stale widget visibility");
   CHECK(!t.inactive_widgets_visible,
         "inline replay treated inactive widgets as visible");
   CHECK(!t.retired_widgets_visible,
         "inline replay treated retired widgets as visible");
   if (!t.retired_widgets_checked)
      fprintf(stderr, "[skip] retired widget visibility (no widget context)\n");
#endif
   free(t.info);
   set_threaded_via_setting(false);
   if (failures == had)
      fprintf(stderr, "[pass] replay swap counter lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: geometry and AV-info changes                                 */
/* ------------------------------------------------------------------ */

static unsigned viewport_borrow_calls;

static float viewport_borrow_translate(void *data, unsigned width, unsigned height)
{
   settings_t *settings = config_get_ptr();
   (void)data;
   (void)width;
   (void)height;
   if (++viewport_borrow_calls == 1)
   {
      settings->floats.video_vp_bias_y = 1.0f;
      video_driver_aspect_ratio_put(&video_state_get_ptr()->aspect_ratio_bits, 1.0f);
      video_driver_publish_vp_params();
   }
   return 1.0f;
}

static void lane_viewport_snapshot_borrow(void)
{
   settings_t *settings = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   float (*saved_translate)(void*, unsigned, unsigned) =
         video_st->current_video_context.translate_aspect;
   float saved_aspect = video_driver_get_aspect_ratio();
   float saved_bias_x = settings->floats.video_vp_bias_x;
   float saved_bias_y = settings->floats.video_vp_bias_y;
   unsigned saved_index = settings->uints.video_aspect_ratio_idx;
   unsigned saved_scale = video_st->scale_dims;
   bool saved_integer = settings->bools.video_scale_integer;
   struct video_viewport vp;
   unsigned had = failures;
#ifdef HAVE_OVERLAY
   int saved_overlay = retro_atomic_load_acquire_int(&video_st->overlay_vp_flags);
   retro_atomic_store_release_int(&video_st->overlay_vp_flags, 0);
#endif

   settings->bools.video_scale_integer = false;
   settings->uints.video_aspect_ratio_idx = ASPECT_RATIO_CORE;
   settings->floats.video_vp_bias_x = 0.0f;
   settings->floats.video_vp_bias_y = 0.0f;
   video_driver_aspect_ratio_put(&video_st->aspect_ratio_bits, 2.0f);
   video_driver_publish_vp_params();
   viewport_borrow_calls = 0;
   video_st->current_video_context.translate_aspect = viewport_borrow_translate;
   memset(&vp, 0, sizeof(vp));
   vp.full_dims = VIDEO_SCALE_PACK(1000, 1000);
   video_driver_update_viewport(&vp, false, true, true);
   CHECK(vp.pos == VIDEO_POS_PACK(0, 0) && vp.dims == VIDEO_SCALE_PACK(1000, 500),
         "viewport borrow: mixed aspect/bias generations (%d,%d %ux%u)",
         VIDEO_POS_X(vp.pos), VIDEO_POS_Y(vp.pos),
         VIDEO_SCALE_W(vp.dims), VIDEO_SCALE_H(vp.dims));

   video_viewport_get_scaled_aspect2(&vp, vp.full_dims, true, 1.0f, 2.0f);
   CHECK(vp.pos == VIDEO_POS_PACK(0, 500) && vp.dims == VIDEO_SCALE_PACK(1000, 500),
         "viewport borrow: public scaler did not read fresh parameters");
   video_driver_update_viewport(&vp, false, true, true);
   CHECK(vp.pos == VIDEO_POS_PACK(0, 0) && vp.dims == vp.full_dims,
         "viewport borrow: next update missed the new generation");
   CHECK(viewport_borrow_calls == 2, "viewport borrow: context callback count");

   vp.full_dims = VIDEO_SCALE_PACK(640, 480);
   video_driver_update_viewport(&vp, true, true, true);
   CHECK(vp.pos == VIDEO_POS_PACK(0, 0) && vp.dims == vp.full_dims
            && viewport_borrow_calls == 2
            && video_st->scale_dims == VIDEO_SCALE_PACK(1000, 1000),
         "viewport borrow: forced-full viewport touched scaling state");

   video_st->current_video_context.translate_aspect = saved_translate;
   settings->bools.video_scale_integer = saved_integer;
   settings->uints.video_aspect_ratio_idx = saved_index;
   settings->floats.video_vp_bias_x = saved_bias_x;
   settings->floats.video_vp_bias_y = saved_bias_y;
   video_driver_aspect_ratio_put(&video_st->aspect_ratio_bits, saved_aspect);
   video_driver_publish_vp_params();
#ifdef HAVE_OVERLAY
   retro_atomic_store_release_int(&video_st->overlay_vp_flags, saved_overlay);
#endif
   video_st->scale_dims = saved_scale;
   if (failures == had)
      fprintf(stderr, "[pass] viewport borrow: one generation, fresh public reads, full bypass\n");
}

static void lane_environment_debug_logging(void)
{
   static const struct {
      bool enabled;
      unsigned level;
   } modes[] = {
      {false, RETRO_LOG_DEBUG},
      {true, RETRO_LOG_INFO},
      {true, RETRO_LOG_DEBUG}
   };
   video_driver_state_t *video_st = video_state_get_ptr();
   struct retro_system_av_info saved = video_st->av_info;
   struct retro_system_av_info info = saved;
   unsigned saved_level = verbosity_get_log_level();
   bool saved_enabled = verbosity_is_enabled();
   bool saved_pause = video_st->frame_delay_pause;
   unsigned saved_target = video_st->frame_delay_target;
   unsigned had = failures;
   unsigned mode;
   char path[96];
   char output[2048];
   char expected[128];

   CHECK(!is_logging_to_file(), "environment logs: file sink already active");
   if (is_logging_to_file())
      return;
   snprintf(path, sizeof(path), "env-geometry-log-%ld.log", (long)getpid());
   info.geometry.base_width++;
   snprintf(expected, sizeof(expected),
         "[Environ] SET_GEOMETRY: %ux%u, Aspect: %.3f.",
         info.geometry.base_width, info.geometry.base_height,
         info.geometry.aspect_ratio);
   for (mode = 0; mode < sizeof(modes) / sizeof(modes[0]); mode++)
   {
      FILE *fp;
      size_t len;
      retro_main_log_file_init(path, false);
      CHECK(is_logging_to_file(), "environment logs: cannot open capture");
      if (!is_logging_to_file())
         break;
      if (modes[mode].enabled)
         verbosity_enable();
      else
         verbosity_disable();
      verbosity_set_log_level(modes[mode].level);
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &saved.geometry);
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &info.geometry);
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info);
      if (saved_enabled)
         verbosity_enable();
      else
         verbosity_disable();
      verbosity_set_log_level(saved_level);
      retro_main_log_file_deinit();
      retro_main_log_file_init(NULL, false);
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &saved.geometry);

      fp = fopen(path, "rb");
      CHECK(fp != NULL, "environment logs: cannot read capture");
      if (!fp)
         break;
      len = fread(output, 1, sizeof(output) - 1, fp);
      output[len] = '\0';
      fclose(fp);
      if (modes[mode].enabled && modes[mode].level == RETRO_LOG_DEBUG)
         CHECK(strstr(output, "[DEBUG]") && strstr(output, expected)
                  && strstr(output, "[Environ] SET_GEOMETRY.")
                  && strstr(output, "[Environ] SET_SYSTEM_AV_INFO:"),
               "environment logs: debug mode missed changed/duplicate calls");
      else
         CHECK(!strstr(output, "[Environ] SET_GEOMETRY")
                  && !strstr(output, "[Environ] SET_SYSTEM_AV_INFO"),
               "environment logs: mode %u emitted a debug trace", mode);
   }
   remove(path);
   video_st->frame_delay_pause = saved_pause;
   video_st->frame_delay_target = saved_target;
   if (failures == had)
      fprintf(stderr, "[pass] environment logs: debug-only, changed and duplicate calls\n");
}

static void lane_square_pixel_geometry(void)
{
   static const unsigned cases[][4] = {
      {320, 240, 4, 3},
      {320, 160, 2, 1},
      {160, 320, 1, 2},
      {1920, 1080, 16, 9},
      {8191, 8190, 8191, 8190},
      {8192, 8192, 1, 1},
      {1, 1, 1, 1}
   };
   settings_t *settings = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   struct retro_game_geometry saved = video_st->av_info.geometry;
   struct retro_game_geometry geom = saved;
   struct aspect_ratio_elem saved_square = aspectratio_lut[ASPECT_RATIO_SQUARE];
   unsigned saved_aspect = settings->uints.video_aspect_ratio_idx;
   unsigned saved_rotation = settings->uints.video_rotation;
   bool saved_pause = video_st->frame_delay_pause;
   unsigned had = failures;
   unsigned i, rotation;
   char expected[sizeof(aspectratio_lut[ASPECT_RATIO_SQUARE].name)];
   retro_time_t start;

   settings->uints.video_aspect_ratio_idx = ASPECT_RATIO_SQUARE;
   for (rotation = 0; rotation < 4; rotation++)
   {
      settings->uints.video_rotation = rotation;
      for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
      {
         unsigned x = cases[i][2];
         unsigned y = cases[i][3];
         geom.base_width = cases[i][0];
         geom.base_height = cases[i][1];
         /* Rotation alone need not make SET_GEOMETRY notify the driver. */
         runloop_environment_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &geom);
         video_driver_set_aspect_ratio();
         if (retroarch_get_rotation() % 2)
         {
            unsigned tmp = x;
            x = y;
            y = tmp;
         }
         snprintf(expected, sizeof(expected),
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_ASPECT_RATIO_SQUARE_PIXEL),
               x, y);
         CHECK(!strcmp(aspectratio_lut[ASPECT_RATIO_SQUARE].name, expected),
               "square pixels: %ux%u rotation %u label %s, expected %s",
               geom.base_width, geom.base_height, rotation,
               aspectratio_lut[ASPECT_RATIO_SQUARE].name, expected);
         CHECK(fabs(aspectratio_lut[ASPECT_RATIO_SQUARE].value
                  - (float)x / y) < 0.000001,
               "square pixels: wrong aspect for %ux%u rotation %u",
               geom.base_width, geom.base_height, rotation);
      }
   }
   geom.base_width = 0;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &geom);
   CHECK(!strcmp(aspectratio_lut[ASPECT_RATIO_SQUARE].name, expected),
         "square pixels: zero width changed the aspect label");
   geom.base_width = 1;
   geom.base_height = 0;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &geom);
   CHECK(!strcmp(aspectratio_lut[ASPECT_RATIO_SQUARE].name, expected),
         "square pixels: zero height changed the aspect label");

   geom.base_height = 8190;
   start = cpu_features_get_time_usec();
   for (i = 0; i < 1000; i++)
   {
      geom.base_width = 8191 + (i & 1);
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &geom);
   }
   fprintf(stderr, "[info] square-pixel geometry %.3f us/call\n",
         (double)(cpu_features_get_time_usec() - start) / 1000.0);

   settings->uints.video_rotation = saved_rotation;
   settings->uints.video_aspect_ratio_idx = saved_aspect;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &saved);
   aspectratio_lut[ASPECT_RATIO_SQUARE] = saved_square;
   video_driver_set_aspect_ratio();
   video_st->frame_delay_pause = saved_pause;
   if (failures == had)
      fprintf(stderr, "[pass] square-pixel geometry: reduced ratios, rotation and zero sizes\n");
}

static unsigned avc_aspects;
static unsigned avc_cursors;
static unsigned avc_nonblocks;
static int avc_viewport_x;
static unsigned avc_inits;
static void *(*avc_inner_init)(const video_info_t *video);

static void *avc_init(const video_info_t *video)
{
   avc_inits++;
   return avc_inner_init(video);
}

static void avc_aspect(void *data, unsigned index)
{
   struct video_viewport vp;
   (void)data;
   (void)index;
   memset(&vp, 0, sizeof(vp));
   video_viewport_get_scaled_aspect2(&vp, VIDEO_SCALE_PACK(1000, 1000),
         true, 1.0f, 0.5f);
   avc_viewport_x = VIDEO_POS_X(vp.pos);
   avc_aspects++;
}

static void avc_cursor(void *data, bool state)
{
   (void)data;
   (void)state;
   avc_cursors++;
}

static void avc_nonblock(void *data, bool state, bool adaptive,
      unsigned interval)
{
   (void)data;
   (void)state;
   (void)adaptive;
   (void)interval;
   avc_nonblocks++;
}

static void lane_aspect_hint_changes(void)
{
   static const struct {
      unsigned index;
      float configured;
      bool automatic;
      bool resize;
   } modes[] = {
      {ASPECT_RATIO_CORE, -1.0f, false, true},
      {ASPECT_RATIO_CONFIG, -1.0f, true, true},
      {ASPECT_RATIO_CONFIG, -1.0f, false, false},
      {ASPECT_RATIO_CONFIG, 1.5f, true, false},
      {ASPECT_RATIO_4_3, -1.0f, true, false},
      {ASPECT_RATIO_SQUARE, -1.0f, true, false},
      {ASPECT_RATIO_CUSTOM, -1.0f, true, false},
      {ASPECT_RATIO_FULL, -1.0f, true, false}
   };
   settings_t *settings = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   struct retro_system_av_info saved = video_st->av_info;
   struct retro_system_av_info info;
   const video_poke_interface_t *saved_poke = video_st->poke;
   video_poke_interface_t poke;
   unsigned saved_aspect = settings->uints.video_aspect_ratio_idx;
   unsigned saved_crt = settings->uints.crt_switch_resolution;
   unsigned saved_target = video_st->frame_delay_target;
   float saved_configured = settings->floats.video_aspect_ratio;
   bool saved_automatic = settings->bools.video_aspect_ratio_auto;
   bool saved_delay_auto = settings->bools.video_frame_delay_auto;
   bool saved_pause = video_st->frame_delay_pause;
   unsigned had = failures;
   unsigned mode, api, step;

   memset(&poke, 0, sizeof(poke));
   poke.set_aspect_ratio = avc_aspect;
   video_st->poke = &poke;
   settings->uints.crt_switch_resolution = 0;
   settings->bools.video_frame_delay_auto = true;
   for (mode = 0; mode < sizeof(modes) / sizeof(modes[0]); mode++)
   {
      settings->uints.video_aspect_ratio_idx = modes[mode].index;
      settings->floats.video_aspect_ratio = modes[mode].configured;
      settings->bools.video_aspect_ratio_auto = modes[mode].automatic;
      for (api = 0; api < 2; api++)
      {
         unsigned cmd = api ? RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO
                            : RETRO_ENVIRONMENT_SET_GEOMETRY;
         runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &saved);
         info = saved;
         info.geometry.aspect_ratio = 1.75f;
         if (info.geometry.aspect_ratio == saved.geometry.aspect_ratio)
            info.geometry.aspect_ratio = 1.5f;
         avc_aspects = 0;
         video_st->frame_delay_pause = false;
         video_st->frame_delay_target = 5;
         CHECK(runloop_environment_cb(cmd, api ? (void*)&info : (void*)&info.geometry),
               "aspect hint: mode %u API %u rejected", mode, api);
         CHECK(video_st->av_info.geometry.aspect_ratio == info.geometry.aspect_ratio,
               "aspect hint: mode %u API %u discarded metadata", mode, api);
         CHECK(avc_aspects == (unsigned)modes[mode].resize
                  && video_st->frame_delay_pause == modes[mode].resize
                  && video_st->frame_delay_target == 5,
               "aspect hint: mode %u API %u resize count %u, pause %u",
               mode, api, avc_aspects, video_st->frame_delay_pause);

         avc_aspects = 0;
         video_st->frame_delay_pause = false;
         info.geometry.base_width++;
         CHECK(runloop_environment_cb(cmd, api ? (void*)&info : (void*)&info.geometry),
               "aspect hint: base-size update rejected");
         CHECK(avc_aspects == 1 && video_st->frame_delay_pause,
               "aspect hint: mode %u API %u missed base-size resize", mode, api);

         info = saved;
         info.geometry.aspect_ratio = 0.0f;
         runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info);
         for (step = 0; step < 6; step++)
         {
            bool resize = false;
            float fallback = (float)info.geometry.base_width / info.geometry.base_height;
            switch (step)
            {
               case 0: info.geometry.aspect_ratio = -1.0f; break;
               case 1: info.geometry.aspect_ratio = fallback; break;
               case 2: info.geometry.aspect_ratio = 0.0f; break;
               case 3:
                  info.geometry.aspect_ratio = fallback + 0.25f;
                  resize = modes[mode].resize;
                  break;
               case 4:
                  info.geometry.aspect_ratio = -2.0f;
                  resize = modes[mode].resize;
                  break;
               default: info.geometry.aspect_ratio = -3.0f; break;
            }
            avc_aspects = 0;
            video_st->frame_delay_pause = false;
            video_st->frame_delay_target = 5;
            CHECK(runloop_environment_cb(cmd, api ? (void*)&info : (void*)&info.geometry),
                  "aspect hint: equivalent update rejected");
            CHECK(video_st->av_info.geometry.aspect_ratio == info.geometry.aspect_ratio,
                  "aspect hint: equivalent metadata discarded");
            CHECK(avc_aspects == (unsigned)resize
                     && video_st->frame_delay_pause == resize
                     && video_st->frame_delay_target == 5,
                  "aspect hint: mode %u API %u step %u resize %u, pause %u",
                  mode, api, step, avc_aspects, video_st->frame_delay_pause);
         }
      }
   }
   settings->uints.video_aspect_ratio_idx = saved_aspect;
   settings->floats.video_aspect_ratio = saved_configured;
   settings->bools.video_aspect_ratio_auto = saved_automatic;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &saved);
   settings->uints.crt_switch_resolution = saved_crt;
   settings->bools.video_frame_delay_auto = saved_delay_auto;
   video_st->poke = saved_poke;
   video_driver_set_aspect_ratio();
   video_st->frame_delay_pause = saved_pause;
   video_st->frame_delay_target = saved_target;
   if (failures == had)
      fprintf(stderr, "[pass] aspect hints: metadata retained, only dependent viewports resized\n");
}

static unsigned avr_inits, avr_frees, avr_finalizes;
static unsigned avr_handles[32];
static retro_atomic_int_t avr_frames;
static double avr_fps, avr_rate;
static unsigned avr_fb_dims;

static void *avr_init(const struct record_params *params)
{
   avr_fps = params->fps;
   avr_rate = params->samplerate;
   avr_fb_dims = params->fb_dims;
   return &avr_handles[avr_inits++];
}

static void avr_free(void *data)
{
   (void)data;
   avr_frees++;
}

static bool avr_finalize(void *data)
{
   (void)data;
   avr_finalizes++;
   return true;
}

static bool avr_video(void *data, const struct record_video_data *frame)
{
   (void)data;
   (void)frame;
   retro_atomic_fetch_add_int(&avr_frames, 1);
   return true;
}

static bool avr_audio(void *data, const struct record_audio_data *audio)
{
   (void)data;
   (void)audio;
   return true;
}

static const record_driver_t avr_driver = {
   avr_init, avr_free, avr_video, avr_audio, avr_finalize, "av-info-test", NULL, NULL
};

static void lane_av_info_recording(void)
{
   settings_t *settings = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   recording_state_t *rec_st = recording_state_get_ptr();
   recording_state_t *saved_rec;
   struct retro_system_av_info saved_av = video_st->av_info;
   struct retro_system_av_info info;
   const record_driver_t *saved_driver = record_drivers[0];
   unsigned saved_aspect = settings->uints.video_aspect_ratio_idx;
   unsigned saved_crt = settings->uints.crt_switch_resolution;
   unsigned saved_target = video_st->frame_delay_target;
   bool saved_pause = video_st->frame_delay_pause;
   bool saved_gpu = settings->bools.video_gpu_record;
   bool saved_history = settings->bools.history_list_enable;
   bool was_menu = menu_is_up();
   char saved_ident[sizeof(settings->arrays.record_driver)];
   unsigned had = failures;
   unsigned stream, step;

   CHECK(!rec_st->data && !rec_st->start_pending
            && !video_st->record_gpu_buffer,
         "AV-info recording: recorder already active");
   if (rec_st->data || rec_st->start_pending || video_st->record_gpu_buffer)
      return;
   saved_rec = (recording_state_t*)malloc(sizeof(*saved_rec));
   CHECK(saved_rec != NULL, "AV-info recording: state allocation failed");
   if (!saved_rec)
      return;
   *saved_rec = *rec_st;
   memcpy(saved_ident, settings->arrays.record_driver, sizeof(saved_ident));
   record_drivers[0] = &avr_driver;
   strcpy(settings->arrays.record_driver, avr_driver.ident);
   settings->bools.video_gpu_record = false;
   settings->bools.history_list_enable = false;
   settings->uints.crt_switch_resolution = 0;
   if (was_menu)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);

   for (stream = 0; stream < 2; stream++)
   {
      void *owner;
      int frames;
      memset(rec_st, 0, sizeof(*rec_st));
      strcpy(rec_st->output_dir, ".");
      rec_st->enable = true;
      rec_st->streaming_enable = stream != 0;
      avr_inits = avr_frees = avr_finalizes = 0;
      retro_atomic_store_relaxed_int(&avr_frames, 0);
      settings->uints.video_aspect_ratio_idx = ASPECT_RATIO_4_3;
      video_driver_set_aspect_ratio();
      CHECK(recording_init(), "AV-info recording: fake encoder did not open");
      owner = rec_st->data;
      CHECK(owner != NULL, "AV-info recording: encoder has no owner");
      run_frames(3);
      frames = retro_atomic_load_acquire_int(&avr_frames);
      CHECK(frames > 0, "AV-info recording: no frames reached the encoder");

      info = saved_av;
      info.geometry.aspect_ratio = saved_av.geometry.aspect_ratio == 1.75f
         ? 1.5f : 1.75f;
      CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info),
            "AV-info recording: ignored hint rejected");
      CHECK(avr_inits == 1 && !avr_frees && !avr_finalizes
               && rec_st->data == owner && rec_st->enable
               && rec_st->streaming_enable == (stream != 0),
            "AV-info recording: ignored hint restarted encoder (stream %u)", stream);
      CHECK(video_st->av_info.geometry.aspect_ratio == info.geometry.aspect_ratio,
            "AV-info recording: ignored hint discarded");
      run_frames(3);
      CHECK(retro_atomic_load_acquire_int(&avr_frames) > frames,
            "AV-info recording: frames stopped after ignored hint");

      {
         float ignored_hint = info.geometry.aspect_ratio;
         settings->uints.video_aspect_ratio_idx = ASPECT_RATIO_CORE;
         info.geometry.aspect_ratio = 0.0f;
         runloop_environment_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &info.geometry);
         video_driver_set_aspect_ratio();
         for (step = 0; step < 4; step++)
         {
            info.geometry.aspect_ratio = step == 1
               ? (float)info.geometry.base_width / info.geometry.base_height
               : -(float)step;
            CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info),
                  "AV-info recording: equivalent hint rejected");
            CHECK(avr_inits == 1 && !avr_frees && !avr_finalizes
                     && rec_st->data == owner && rec_st->enable,
                  "AV-info recording: equivalent hint restarted encoder (stream %u step %u)",
                  stream, step);
         }
         frames = retro_atomic_load_acquire_int(&avr_frames);
         run_frames(3);
         CHECK(retro_atomic_load_acquire_int(&avr_frames) > frames,
               "AV-info recording: equivalent hints stopped frames");
         settings->uints.video_aspect_ratio_idx = ASPECT_RATIO_4_3;
         info.geometry.aspect_ratio = ignored_hint;
         runloop_environment_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &info.geometry);
         video_driver_set_aspect_ratio();
      }

      for (step = 0; step < 5; step++)
      {
         unsigned before = avr_inits;
         switch (step)
         {
            case 0: info.timing.fps *= 0.5; break;
            case 1: info.timing.sample_rate *= 0.5; break;
            case 2: info.geometry.base_width++; break;
            case 3: info.geometry.max_width++; break;
            default:
               settings->uints.video_aspect_ratio_idx = ASPECT_RATIO_CORE;
               video_driver_set_aspect_ratio();
               info.geometry.aspect_ratio += 0.25f;
               break;
         }
         CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info),
               "AV-info recording: parameter update rejected");
         CHECK(avr_inits == before + 1 && avr_frees == avr_inits - 1
                  && avr_finalizes == avr_frees && rec_st->data
                  && rec_st->enable && rec_st->streaming_enable == (stream != 0),
               "AV-info recording: stream %u step %u missed restart", stream, step);
         CHECK(avr_fps == info.timing.fps && avr_rate == info.timing.sample_rate
                  && avr_fb_dims == VIDEO_SCALE_PACK(info.geometry.max_width,
                     info.geometry.max_height),
               "AV-info recording: restart used stale parameters");
      }
      command_event(CMD_EVENT_RECORD_DEINIT, NULL);
      CHECK(avr_frees == avr_inits && avr_finalizes == avr_inits && !rec_st->data,
            "AV-info recording: final encoder was not retired");
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &saved_av);
   }
   if (was_menu)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   settings->uints.video_aspect_ratio_idx = saved_aspect;
   settings->uints.crt_switch_resolution = saved_crt;
   settings->bools.video_gpu_record = saved_gpu;
   settings->bools.history_list_enable = saved_history;
   memcpy(settings->arrays.record_driver, saved_ident, sizeof(saved_ident));
   record_drivers[0] = saved_driver;
   *rec_st = *saved_rec;
   free(saved_rec);
   video_driver_set_aspect_ratio();
   video_st->frame_delay_pause = saved_pause;
   video_st->frame_delay_target = saved_target;
   if (failures == had)
      fprintf(stderr, "[pass] AV-info recording: ignored hints retain encoder; parameter changes restart\n");
}

static void lane_av_info_silent_audio(void)
{
   settings_t *settings = config_get_ptr();
   audio_driver_state_t *audio_st = audio_state_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   struct retro_system_av_info orig = video_st->av_info;
   bool enabled = settings->bools.audio_enable;
   unsigned th, off, timing, had = failures;
   settings->bools.audio_enable = true;
   command_event(CMD_EVENT_AUDIO_REINIT, NULL);
   for (th = 0; th < 2; th++)
   {
      set_threaded_via_setting(th != 0);
      run_frames(3);
      video_thread_wait_idle();
      CHECK(!audio_st->context_audio_data && !audio_st->resampler_data,
            "silent AV info: unexpected live audio context");
      for (off = 0; off < 2; off++)
         for (timing = 0; timing < 2; timing++)
         {
            struct retro_system_av_info info = orig;
            float *input = audio_st->input_data;
            const float marker = 0.125f;
            CHECK(input != NULL, "silent AV info: missing recording scratch");
            if (!input)
               continue;
            settings->bools.audio_enable = off == 0;
            input[0] = marker;
            if (timing)
               info.timing.fps *= 0.999;
            else
               info.timing.sample_rate += 44.0;
            CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info),
                  "silent AV info: update rejected");
            CHECK(audio_st->input_data == input && audio_st->input_data[0] == marker,
                  "silent AV info: timing update recreated audio scratch");
            runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &orig);
         }
   }
   if (audio_st->input_data)
      audio_st->input_data[0] = 0.0f;
   settings->bools.audio_enable = enabled;
   set_threaded_via_setting(false);
   if (failures == had)
      fprintf(stderr, "[pass] silent AV info: timing changes retain scratch, threaded and inline\n");
}

static void lane_av_info_changes(void)
{
   settings_t *settings            = config_get_ptr();
   video_driver_state_t *video_st  = video_state_get_ptr();
   struct retro_system_av_info orig = video_st->av_info;
   struct retro_system_av_info info = orig;
   const video_poke_interface_t *saved_poke = video_st->poke;
   video_poke_interface_t poke;
   video_driver_t *saved_video = video_st->current_video;
   video_driver_t video = *saved_video;
   bool saved_auto                 = settings->bools.video_frame_delay_auto;
   bool saved_fullscreen           = settings->bools.video_fullscreen;
   bool saved_pause                = video_st->frame_delay_pause;
   unsigned saved_aspect           = settings->uints.video_aspect_ratio_idx;
   unsigned saved_scale            = video_st->scale_dims;
   unsigned saved_target           = video_st->frame_delay_target;
   float saved_bias                = settings->floats.video_vp_bias_x;
   float saved_hz                  = video_st->core_hz;
   float marker                    = saved_hz + 7.0f;
   unsigned had                    = failures;
   unsigned before_nonblocks;
   unsigned i;
   retro_time_t start;
   retro_time_t geometry_time;
   retro_time_t av_time;

   memset(&poke, 0, sizeof(poke));
   poke.set_aspect_ratio           = avc_aspect;
   poke.show_mouse                 = avc_cursor;
   video_st->poke                 = &poke;
   settings->bools.video_frame_delay_auto = true;
   settings->bools.video_fullscreen = true;
   settings->uints.video_aspect_ratio_idx = ASPECT_RATIO_CORE;
   settings->floats.video_vp_bias_x = 0.75f;
   video_driver_publish_vp_params();
   avc_aspects = avc_cursors = avc_nonblocks = 0;
   video.set_nonblock_state        = avc_nonblock;
   video_st->current_video         = &video;
   video_st->core_hz              = marker;
   video_st->frame_delay_pause    = false;
   video_st->frame_delay_target   = 5;

   CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info),
         "av changes: duplicate AV info rejected");
   CHECK(!avc_aspects && !avc_cursors && !video_st->frame_delay_pause,
         "av changes: duplicate AV info touched video");
   CHECK(video_st->core_hz == marker,
         "av changes: duplicate AV info recalculated timing");

   CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &info.geometry),
         "av changes: duplicate geometry rejected");
   CHECK(!avc_aspects && !video_st->frame_delay_pause,
         "av changes: duplicate geometry touched video");

   start = cpu_features_get_time_usec();
   for (i = 0; i < 10000; i++)
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &info.geometry);
   geometry_time = cpu_features_get_time_usec() - start;
   start = cpu_features_get_time_usec();
   for (i = 0; i < 10000; i++)
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info);
   av_time = cpu_features_get_time_usec() - start;
   CHECK(!avc_aspects && !avc_cursors && video_st->core_hz == marker,
         "av changes: duplicate burst did work");
   fprintf(stderr, "[info] duplicate geometry %.3f us/call, AV info %.3f us/call\n",
         (double)geometry_time / 10000.0, (double)av_time / 10000.0);

   (void)driver_set_audio_input_rate(false);
   CHECK(!avc_nonblocks && video_st->core_hz == marker,
         "av changes: audio input update touched video timing");

   info.timing.sample_rate *= 0.5;
   CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info),
         "av changes: sample rate rejected");
   CHECK(!avc_aspects && !avc_cursors && !video_st->frame_delay_pause
         && video_st->frame_delay_target == 5,
         "av changes: sample rate touched geometry or frame delay");
   CHECK(video_st->av_info.timing.sample_rate == info.timing.sample_rate
         && video_st->core_hz == (avc_nonblocks
            ? (float)info.timing.fps : marker),
         "av changes: sample rate did not update timing");
   CHECK(avc_nonblocks <= 1,
         "av changes: sample rate repeated video timing setup (%u calls)",
         avc_nonblocks);

   before_nonblocks = avc_nonblocks;
   info.timing.fps *= 0.5;
   CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info),
         "av changes: FPS rejected");
   CHECK(!avc_aspects && !avc_cursors && video_st->frame_delay_pause,
         "av changes: FPS touched geometry or missed frame delay");
   CHECK(video_st->core_hz == (float)info.timing.fps,
         "av changes: FPS did not update timing");
   CHECK(avc_nonblocks > before_nonblocks,
         "av changes: FPS did not update video pacing");

   video_st->core_hz               = marker;
   settings->floats.video_vp_bias_x = 0.25f;
   info.geometry.base_width--;
   CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info),
         "av changes: geometry rejected");
   CHECK(avc_aspects == 1 && !avc_cursors && avc_viewport_x == 125,
         "av changes: geometry missed resize or published after notification");
   CHECK(video_st->core_hz == marker,
         "av changes: geometry recalculated timing");

   info.geometry.aspect_ratio = 1.5f;
   CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info),
         "av changes: aspect ratio rejected");
   CHECK(avc_aspects == 2 && video_st->core_hz == marker,
         "av changes: aspect ratio missed resize or recalculated timing");

   info.geometry.base_width++;
   info.geometry.max_width++;
   CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &info.geometry),
         "av changes: SET_GEOMETRY rejected");
   CHECK(avc_aspects == 3 && video_st->core_hz == marker
         && video_st->av_info.geometry.max_width == orig.geometry.max_width
         && video_st->av_info.timing.fps == info.timing.fps,
         "av changes: SET_GEOMETRY changed maxima or timing");

   info.geometry.max_width = orig.geometry.max_width;
   info.geometry.base_height--;
   info.timing.fps = orig.timing.fps;
   CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info),
         "av changes: combined update rejected");
   CHECK(avc_aspects == 4 && video_st->core_hz == (float)info.timing.fps,
         "av changes: combined update missed geometry or timing");

   video_st->current_video         = saved_video;
   video_st->poke                  = saved_poke;
   settings->bools.video_fullscreen = saved_fullscreen;
   settings->bools.video_frame_delay_auto = saved_auto;
   settings->uints.video_aspect_ratio_idx = saved_aspect;
   settings->floats.video_vp_bias_x = saved_bias;
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &orig);
   video_driver_set_aspect_ratio();

   avc_inits                      = 0;
   avc_inner_init                  = video_null.init;
   video_null.init                = avc_init;
   info                           = orig;
   info.geometry.max_width++;
   settings->bools.video_frame_delay_auto = true;
   video_st->frame_delay_target    = 5;
   CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info),
         "av changes: new maximum rejected");
   CHECK(avc_inits == 1 && video_st->frame_delay_target == 0
         && video_st->av_info.geometry.max_width == info.geometry.max_width,
         "av changes: new maximum missed reinit or frame-delay reset");
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &orig);
   video_null.init                = avc_inner_init;
   settings->bools.video_frame_delay_auto = saved_auto;
   video_st->frame_delay_pause     = saved_pause;
   video_st->frame_delay_target    = saved_target;
   video_st->core_hz               = saved_hz;
   video_st->scale_dims            = saved_scale;
   if (failures == had)
      printf("[pass] AV info changes: duplicates, geometry, timing, maxima, publish order\n");
}

static void lane_max_geometry_capacity(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
   settings_t *settings          = config_get_ptr();
   struct retro_system_av_info orig = video_st->av_info;
   struct retro_system_av_info info;
   bool saved_capability         = video_null.max_geometry_in_place;
   bool saved_auto               = settings->bools.video_frame_delay_auto;
   unsigned had                  = failures;
   unsigned threaded;

   if (     video_st->pix_fmt != RETRO_PIXEL_FORMAT_0RGB1555
         && video_st->pix_fmt != RETRO_PIXEL_FORMAT_RGB565
         && video_st->pix_fmt != RETRO_PIXEL_FORMAT_XRGB8888)
      return;
   video_null.max_geometry_in_place = true;
   settings->bools.video_frame_delay_auto = true;
   for (threaded = 0; threaded < 2; threaded++)
   {
      unsigned capacity;
      void *driver_data;
      set_threaded_via_setting(threaded != 0);
      command_event(CMD_EVENT_REINIT, NULL);
      run_frames(2);
      video_thread_wait_idle();
      capacity = video_st->max_geometry_capacity;
      CHECK(capacity >= orig.geometry.max_width && capacity > 1,
            "max geometry: backend capacity not captured");
      driver_data    = video_st->data;
      avc_inner_init = video_null.init;
      video_null.init = avc_init;
      avc_inits       = 0;
      video_st->frame_delay_pause  = false;
      video_st->frame_delay_target = 5;
      info = orig;
      info.geometry.max_width = capacity - 1;
      CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info),
            "max geometry: fitting update rejected");
      info.geometry.max_width = capacity;
      CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info),
            "max geometry: regrow rejected");
      CHECK(!avc_inits && video_st->data == driver_data
            && video_st->max_geometry_capacity == capacity
            && !video_st->frame_delay_pause && video_st->frame_delay_target == 5,
            "max geometry: fitting maxima restarted video or disturbed pacing");

      info.geometry.max_width = capacity + 1;
      CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info),
            "max geometry: larger update rejected");
      CHECK(avc_inits == 1 && video_st->frame_delay_target == 0,
            "max geometry: insufficient capacity did not rebuild video");
      video_null.init = avc_inner_init;
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &orig);
   }
   set_threaded_via_setting(false);

   /* Defer teardown so exclusion checks need no hardware/filter instance. */
   {
      enum retro_pixel_format format = video_st->pix_fmt;
      struct retro_hw_render_callback *hw = VIDEO_DRIVER_GET_HW_CONTEXT_INTERNAL(video_st);
      enum retro_hw_context_type context = hw->context_type;
      int context_type = retro_atomic_load_acquire_int(&video_st->hw_context_type);
      bool switching = runloop_st->content_switching;
#ifdef HAVE_VIDEO_FILTER
      void *filter = video_st->state_filter;
      rarch_softfilter_t *filter_token = (rarch_softfilter_t*)calloc(1, sizeof(void*));
#endif
      unsigned exclusion;
      runloop_st->content_switching = true;
      for (exclusion = 0; exclusion < 5; exclusion++)
      {
         info = orig;
         info.geometry.max_width = video_st->max_geometry_capacity - 1;
         if (exclusion == 0)
            video_st->pix_fmt = RETRO_PIXEL_FORMAT_XRGB2101010;
         else if (exclusion == 1)
         {
            hw->context_type = RETRO_HW_CONTEXT_OPENGL;
            retro_atomic_store_release_int(&video_st->hw_context_type,
                  RETRO_HW_CONTEXT_OPENGL);
         }
         else if (exclusion == 2)
            info.geometry.max_width = 0;
         else if (exclusion == 3)
            video_st->pix_fmt = format == RETRO_PIXEL_FORMAT_XRGB8888
               ? RETRO_PIXEL_FORMAT_RGB565 : RETRO_PIXEL_FORMAT_XRGB8888;
#ifdef HAVE_VIDEO_FILTER
         else
            video_st->state_filter = filter_token;
#else
         else
            continue;
#endif
         video_st->frame_delay_pause = false;
         video_st->frame_delay_target = 5;
         runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info);
         CHECK(video_st->frame_delay_target == 0,
               "max geometry: exclusion %u reused incompatible storage", exclusion);
         video_st->pix_fmt = format;
         hw->context_type = context;
         retro_atomic_store_release_int(&video_st->hw_context_type, context_type);
#ifdef HAVE_VIDEO_FILTER
         video_st->state_filter = filter;
#endif
         video_st->av_info = orig;
      }
      /* A Vulkan core's frames are its own images: any maximum fits. */
      info = orig;
      info.geometry.max_width  = video_st->max_geometry_capacity * 4;
      info.geometry.max_height = video_st->max_geometry_capacity * 4;
      retro_atomic_store_release_int(&video_st->hw_context_type,
            RETRO_HW_CONTEXT_VULKAN);
      video_st->frame_delay_pause  = false;
      video_st->frame_delay_target = 5;
      CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info),
            "max geometry: Vulkan core's larger maximum rejected");
      CHECK(    video_st->frame_delay_target == 5 && !video_st->frame_delay_pause
            && video_st->av_info.geometry.max_width == info.geometry.max_width,
            "max geometry: Vulkan core's larger maximum restarted video");
      retro_atomic_store_release_int(&video_st->hw_context_type, context_type);
      video_st->av_info = orig;
      runloop_st->content_switching = switching;
#ifdef HAVE_VIDEO_FILTER
      free(filter_token);
#endif
   }
   video_null.max_geometry_in_place = saved_capability;
   settings->bools.video_frame_delay_auto = saved_auto;
   command_event(CMD_EVENT_REINIT, NULL);
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] maximum geometry capacity: reuse, regrow, overflow, exclusions and Vulkan cores\n");
}

static void lane_max_geometry_live(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   struct retro_system_av_info orig = video_st->av_info;
   struct retro_system_av_info info;
   unsigned had = failures;
   unsigned threaded;
   unsigned loans = 0;
   bool reopen_menu = menu_is_up();
   if (reopen_menu)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   for (threaded = 0; threaded < 2; threaded++)
   {
      video_driver_t *driver;
      void *instance;
      unsigned capacity;
      struct retro_framebuffer fb;
      unsigned bpp = video_st->pix_fmt == RETRO_PIXEL_FORMAT_XRGB8888 ? 4 : 2;
      uint8_t *pixels;
      size_t pitch;
      set_threaded_via_setting(threaded != 0);
      run_frames(2);
      video_thread_wait_idle();
      driver = video_st->current_video;
      if (threaded)
         driver = (video_driver_t*)((thread_video_t*)video_st->data)->driver;
      capacity = video_st->max_geometry_capacity;
      CHECK(capacity >= orig.geometry.max_width && capacity > 1,
            "live max geometry: driver did not opt in");
      if (!capacity)
         break;
      instance = video_st->data;
      avc_inner_init = driver->init;
      driver->init = avc_init;
      avc_inits = 0;
      info = orig;
      info.geometry.max_width = capacity - 1;
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info);
      info.geometry.max_width = capacity;
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info);
      CHECK(!avc_inits && video_st->data == instance,
            "live max geometry: fitting size restarted the driver");
      memset(&fb, 0, sizeof(fb));
      fb.width = capacity;
      fb.height = orig.geometry.base_height;
      fb.access_flags = RETRO_MEMORY_ACCESS_WRITE;
      if (runloop_environment_cb(RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER, &fb))
      {
         unsigned row;
         uint64_t before = threaded
            ? ((thread_video_t*)video_st->data)->frame.zero_copy_count : 0;
         for (row = 0; row < fb.height; row++)
            memset((uint8_t*)fb.data + row * fb.pitch, 0x55, fb.width * bpp);
         video_driver_frame(fb.data, fb.width, fb.height, fb.pitch);
         if (threaded)
            CHECK(((thread_video_t*)video_st->data)->frame.zero_copy_count == before + 1,
                  "live max geometry: lent frame was copied");
         loans++;
      }
      video_thread_wait_idle();
      info.geometry.max_width = capacity + 1;
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info);
      CHECK(avc_inits == 1 && video_st->max_geometry_capacity > capacity,
            "live max geometry: growth did not rebuild storage");
      driver->init = avc_inner_init;
      pitch = (size_t)(capacity + 1) * bpp;
      pixels = (uint8_t*)malloc(pitch * orig.geometry.base_height);
      CHECK(pixels != NULL, "live max geometry: frame allocation failed");
      if (pixels)
      {
         memset(pixels, 0x55, pitch * orig.geometry.base_height);
         video_driver_frame(pixels, capacity + 1, orig.geometry.base_height, pitch);
         run_frames(2);
         video_thread_wait_idle();
         free(pixels);
      }
      runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &orig);
   }
   set_threaded_via_setting(false);
   if (reopen_menu)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   if (failures == had)
      fprintf(stderr, "[pass] live maximum geometry: kept instance, %u loans, safe growth\n", loans);
}

struct snapshot_identity
{
   const void *pixels;
   unsigned dims;
   unsigned first;
};

static void snapshot_identity_read(void *data, const void *pixels,
      unsigned dims, size_t pitch)
{
   struct snapshot_identity *seen = (struct snapshot_identity*)data;
   (void)pitch;
   seen->pixels = pixels;
   seen->dims = dims;
   seen->first = pixels ? *(const uint16_t*)pixels : 0;
}

static void lane_reinit_frame_ownership(void)
{
   static const int partial[] = { DRIVER_LED_MASK, DRIVER_AUDIO_MASK, DRIVER_MENU_MASK };
   struct snapshot_identity seen;
   const void *owned;
   enum retro_pixel_format format = video_state_get_ptr()->pix_fmt;
   unsigned bpp = format == RETRO_PIXEL_FORMAT_SCRGB_RGBA16F ? 8
      : (format == RETRO_PIXEL_FORMAT_RGB565 || format == RETRO_PIXEL_FORMAT_0RGB1555) ? 2 : 4;
   uint8_t *pixels = (uint8_t*)calloc(320 * 240, bpp);
   unsigned had = failures;
   int flags;
   unsigned i;
   CHECK(pixels != NULL, "reinit ownership: allocation failed");
   if (!pixels)
      return;
   set_threaded_via_setting(false);
   *(uint16_t*)pixels = 0x1234;
   video_driver_cached_frame_publish(pixels, VIDEO_SCALE_PACK(320, 240), 320 * bpp);
   for (i = 0; i < sizeof(partial) / sizeof(partial[0]); i++)
   {
      flags = partial[i];
      command_event(CMD_EVENT_REINIT, &flags);
      memset(&seen, 0, sizeof(seen));
      video_driver_cached_frame_read(&seen, snapshot_identity_read);
      CHECK(seen.pixels == pixels && seen.first == 0x1234,
            "reinit ownership: a non-video restart copied or lost the frame (%u)", i);
   }
   flags = DRIVER_VIDEO_AND_INPUT_MASK;
   command_event(CMD_EVENT_REINIT, &flags);
   memset(&seen, 0, sizeof(seen));
   video_driver_cached_frame_read(&seen, snapshot_identity_read);
   CHECK(seen.pixels && seen.pixels != pixels && seen.first == 0x1234
         && seen.dims == VIDEO_SCALE_PACK(320, 240),
         "reinit ownership: video teardown did not preserve owned pixels");
   owned = seen.pixels;
   free(pixels);
   command_event(CMD_EVENT_REINIT, &flags);
   memset(&seen, 0, sizeof(seen));
   video_driver_cached_frame_read(&seen, snapshot_identity_read);
   CHECK(seen.pixels == owned && seen.first == 0x1234,
         "reinit ownership: repeated teardown lost the retained snapshot");
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] reinit frame ownership: borrow retained, teardown snapshot preserved\n");
}

typedef struct
{
   retro_eventcount_t event;
   retro_atomic_int_t held;
   retro_atomic_int_t done;
   bool completed;
} geometry_gate_t;

static bool geometry_gate_wait(geometry_gate_t *gate, retro_atomic_int_t *value)
{
   retro_time_t end = cpu_features_get_time_usec() + 2000000;
   while (!retro_atomic_load_acquire_int(value))
   {
      int key = retro_eventcount_prepare_wait(&gate->event);
      retro_time_t left = end - cpu_features_get_time_usec();
      if (retro_atomic_load_acquire_int(value) || left <= 0)
      {
         retro_eventcount_cancel_wait(&gate->event);
         break;
      }
      retro_eventcount_commit_wait_timeout(&gate->event, key, left);
   }
   return retro_atomic_load_acquire_int(value) != 0;
}

static uintptr_t geometry_park(void *data)
{
   geometry_gate_t *gate = (geometry_gate_t*)data;
   retro_atomic_store_release_int(&gate->held, 1);
   retro_eventcount_notify(&gate->event);
   gate->completed = geometry_gate_wait(gate, &gate->done);
   return 0;
}

static unsigned geometry_aspects;
static unsigned geometry_index;
static uintptr_t geometry_thread;

static void geometry_aspect(void *data, unsigned index)
{
   (void)data;
   geometry_aspects++;
   geometry_index  = index;
   geometry_thread = sthread_get_current_thread_id();
}

static uintptr_t geometry_fence(void *data)
{
   (void)data;
   return 0;
}

static unsigned nonblock_calls;
static unsigned nonblock_values[8];
static uintptr_t nonblock_thread;

static void nonblock_record(void *data, bool state, bool adaptive,
      unsigned interval)
{
   (void)data;
   if (nonblock_calls < 8)
      nonblock_values[nonblock_calls] = (interval << 2)
         | (adaptive ? 2 : 0) | (state ? 1 : 0);
   nonblock_calls++;
   nonblock_thread = sthread_get_current_thread_id();
}

static uintptr_t nonblock_reentrant(void *data)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   (void)data;
   video_st->current_video->set_nonblock_state(video_st->data, false, true, 3);
   return nonblock_calls;
}

static uintptr_t nonblock_ring_swap(void *data)
{
   thread_video_t *thr = (thread_video_t*)video_state_get_ptr()->data;
   thread_packet_t **ring = (thread_packet_t**)data;
   thread_packet_t *saved = thr->deferred;
   thr->deferred = *ring;
   *ring = saved;
   return 0;
}

static void lane_nonblock_queue(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   struct retro_system_av_info orig = video_st->av_info;
   struct retro_system_av_info info = orig;
   const video_driver_t *saved_driver;
   video_driver_t driver;
   geometry_gate_t gate;
   thread_packet_t *ring = NULL;
   thread_video_t *thr;
   unsigned had = failures;
   unsigned i;
   int head;

   set_threaded_via_setting(true);
   run_frames(3);
   video_thread_wait_idle();
   thr = (thread_video_t*)video_st->data;
   saved_driver = thr->driver;
   driver = *saved_driver;
   driver.set_nonblock_state = nonblock_record;
   set_driver(thr, &driver);
   nonblock_calls = 0;
   memset(&gate, 0, sizeof(gate));
   retro_atomic_int_init(&gate.held, 0);
   retro_atomic_int_init(&gate.done, 0);
   if (!retro_eventcount_init(&gate.event))
   {
      CHECK(false, "nonblock queue: eventcount allocation failed");
      set_driver(thr, saved_driver);
      set_threaded_via_setting(false);
      return;
   }
   CHECK(video_thread_run_queued(geometry_park, &gate),
         "nonblock queue: could not queue gate");
   CHECK(geometry_gate_wait(&gate, &gate.held),
         "nonblock queue: worker did not enter gate");
   head = retro_atomic_load_acquire_int(&thr->deferred_head);
   video_st->current_video->set_nonblock_state(thr, true, false, 1);
   CHECK(thr->nonblock, "nonblock queue: producer state was not updated");
   video_st->current_video->set_nonblock_state(thr, false, true, 2);
   video_st->current_video->set_nonblock_state(thr, false, false, 1);
   video_st->current_video->set_nonblock_state(thr, false, false, 1);
   CHECK(!thr->nonblock, "nonblock queue: producer state was not restored");
   info.timing.fps *= 0.999;
   CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info),
         "nonblock queue: FPS update rejected");
   CHECK(retro_atomic_load_acquire_int(&thr->deferred_head) == head + 5,
         "nonblock queue: setters did not remain queued");
   retro_atomic_store_release_int(&gate.done, 1);
   retro_eventcount_notify(&gate.event);
   video_thread_run_blocking(geometry_fence, NULL);
   CHECK(gate.completed, "nonblock queue: setter waited for the worker");
   CHECK(nonblock_calls == 5 && nonblock_values[0] == 5
         && nonblock_values[1] == 10 && nonblock_values[2] == 4
         && nonblock_values[3] == 4,
         "nonblock queue: lost, reordered or coalesced settings");
   CHECK(nonblock_thread == sthread_get_thread_id(thr->thread),
         "nonblock queue: callback ran on the wrong thread");
   CHECK(video_thread_run_blocking(nonblock_reentrant, NULL) == 6
         && nonblock_values[5] == 14,
         "nonblock queue: reentrant setter did not run inline");

   retro_atomic_store_relaxed_int(&gate.held, 0);
   retro_atomic_store_relaxed_int(&gate.done, 0);
   CHECK(video_thread_run_queued(geometry_park, &gate),
         "nonblock queue: could not queue full-ring gate");
   CHECK(geometry_gate_wait(&gate, &gate.held),
         "nonblock queue: full-ring worker did not enter gate");
   for (i = 0; i < VIDEO_THREAD_DEFERRED_MAX - 1; i++)
      CHECK(video_thread_run_queued(geometry_fence, NULL),
            "nonblock queue: could not fill ring");
   video_st->current_video->set_nonblock_state(thr, true, true, 4);
   CHECK(nonblock_calls == 7 && nonblock_values[6] == 19,
         "nonblock queue: full-ring fallback lost settings");
   video_thread_run_blocking(nonblock_ring_swap, &ring);
   video_st->current_video->set_nonblock_state(thr, false, false, 2);
   CHECK(nonblock_calls == 8 && nonblock_values[7] == 8,
         "nonblock queue: missing-ring fallback lost settings");
   video_thread_run_blocking(nonblock_ring_swap, &ring);
   set_driver(thr, saved_driver);
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &orig);
   video_thread_run_blocking(geometry_fence, NULL);
   retro_eventcount_free(&gate.event);
   set_threaded_via_setting(false);
   if (failures == had)
      fprintf(stderr, "[pass] nonblock queue: FPS update, FIFO, repeat, reentrant and fallback\n");
}

static void lane_geometry_burst(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   struct retro_game_geometry orig = video_st->av_info.geometry;
   struct retro_game_geometry geom = orig;
   const video_poke_interface_t *saved_poke;
   video_poke_interface_t poke;
   geometry_gate_t gate;
   thread_video_t *thr;
   unsigned had = failures;
   unsigned i;
   int head;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "geometry burst");
   video_thread_wait_idle();
   thr = (thread_video_t*)video_st->data;
   saved_poke = thr->poke;
   poke = *saved_poke;
   poke.set_aspect_ratio = geometry_aspect;
   set_poke(thr, &poke);
   geometry_aspects = 0;
   memset(&gate, 0, sizeof(gate));
   retro_atomic_int_init(&gate.held, 0);
   retro_atomic_int_init(&gate.done, 0);
   if (!retro_eventcount_init(&gate.event))
   {
      CHECK(false, "geometry burst: eventcount allocation failed");
      set_poke(thr, saved_poke);
      set_threaded_via_setting(false);
      return;
   }
   if (video_thread_run_queued(geometry_park, &gate))
   {
      CHECK(geometry_gate_wait(&gate, &gate.held),
            "geometry burst: worker did not enter the gate");
      for (i = 1; i < VIDEO_THREAD_DEFERRED_MAX; i++)
         CHECK(video_thread_run_queued(geometry_fence, NULL),
               "geometry burst: could not fill the command ring");
      head = retro_atomic_load_acquire_int(&thr->deferred_head);
      for (i = 0; i < VIDEO_THREAD_DEFERRED_MAX * 2; i++)
      {
         geom.base_width = orig.base_width - ((i + 1) & 1);
         CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &geom),
               "geometry burst: update rejected");
      }
      CHECK(retro_atomic_load_acquire_int(&thr->deferred_head) == head,
            "geometry burst: resize requests consumed command packets");
      retro_atomic_store_release_int(&gate.done, 1);
      retro_eventcount_notify(&gate.event);
      video_thread_run_blocking(geometry_fence, NULL);
      CHECK(gate.completed, "geometry burst: setter waited for the worker");
      run_frames(3);
      video_thread_wait_idle();
      CHECK(geometry_aspects == 1,
            "geometry burst: %u notifications instead of one", geometry_aspects);
      CHECK(geometry_index == config_get_ptr()->uints.video_aspect_ratio_idx
            && geometry_thread == sthread_get_thread_id(thr->thread),
            "geometry burst: wrong index or callback thread");
   }
   else
      CHECK(false, "geometry burst: could not queue worker gate");
   set_poke(thr, saved_poke);
   retro_eventcount_free(&gate.event);
   set_threaded_via_setting(false);
   if (failures == had)
      fprintf(stderr, "[pass] geometry burst: coalesced without packets or waits\n");
}

/* ------------------------------------------------------------------ */
/* Lane: wrapper entry points called from inside frame()               */
/* ------------------------------------------------------------------ */

static video_driver_t reentrant_driver;
static const video_driver_t *reentrant_inner;
static unsigned reentrant_frames;

static bool reentrant_frame(void *data, const void *frame,
      unsigned dims, uint64_t count, unsigned pitch, const char *msg,
      video_frame_info_t *info)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   const video_driver_t *cur      = video_st->current_video;
   const video_poke_interface_t *poke = NULL;
   bool ret;

   /* As ozone/xmb do: through the frontend's current driver, which is
    * the wrapper, from the video thread. */
   if (cur && cur->set_viewport)
      cur->set_viewport(video_st->data, dims, false, true);
   if (cur && cur->set_nonblock_state)
      cur->set_nonblock_state(video_st->data, false, false, 1);
   if (cur && cur->poke_interface)
      cur->poke_interface(video_st->data, &poke);
   if (poke && poke->set_aspect_ratio)
      poke->set_aspect_ratio(video_st->data, 0);
   if (poke && poke->set_hdr_menu_nits)
      poke->set_hdr_menu_nits(video_st->data, 100.0f);
   if (poke && poke->get_refresh_rate)
      (void)poke->get_refresh_rate(video_st->data);

   ret = reentrant_inner->frame(data, frame, dims, count, pitch, msg, info);
   reentrant_frames++;
   return ret;
}

static void lane_reentrant_from_frame(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;
   const video_driver_t *drv;
   unsigned before, i;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "reentrant lane");
   thr = (thread_video_t*)video_st->data;

   /* Swap the wrapped driver for one whose frame() re-enters. */
   video_thread_wait_idle();
   reentrant_inner  = thr->driver;
   reentrant_driver = *thr->driver;
   reentrant_driver.frame = reentrant_frame;
   set_driver(thr, &reentrant_driver);
   reentrant_frames = 0;

   /* Frames from the core while the main thread also sends commands
    * of its own, so the inline path and the mailbox coexist. */
   drv    = video_st->current_video;
   before = reentrant_frames;
   for (i = 0; i < 60; i++)
   {
      run_frames(1);
      if (drv->set_rotation)
         drv->set_rotation(video_st->data, i & 3);
      if ((i % 7) == 0 && drv->set_viewport)
         drv->set_viewport(video_st->data, VIDEO_SCALE_PACK(800, 600), false, true);
   }
   video_thread_wait_idle();
   CHECK(reentrant_frames > before,
         "re-entering frame() never completed (self-wait)");

   set_driver(thr, reentrant_inner);
   set_threaded_via_setting(false);

   if (failures == had)
      fprintf(stderr, "[pass] reentrant-from-frame lane (%u frames)\n", reentrant_frames);
}


/* ------------------------------------------------------------------ */
/* Lane: the window thread presents a cached frame                     */
/*   Win32's modal size/move loop pumps on the thread that owns the    */
/*   window, and under threaded video that is the video thread. The    */
/*   tick calls alive() then video_driver_cached_frame(), so the       */
/*   cached frame is presented from the video thread while the runloop */
/*   thread is pushing frames of its own.                              */
/*                                                                     */
/*   The invariant this guards is that the driver's frame() only ever  */
/*   runs on the video thread. A reentrancy check keyed on a shared    */
/*   flag rather than on thread identity breaks it here: the runloop   */
/*   thread reads the flag the video thread set and renders from the   */
/*   wrong thread.                                                     */
/* ------------------------------------------------------------------ */

static video_driver_t       wintick_driver;
static const video_driver_t *wintick_inner;
static uint64_t             wintick_frame_thread;
static unsigned             wintick_frames;
static unsigned             wintick_thread_mismatch;
static unsigned             wintick_alive_calls;
static bool                 wintick_redraw;
static const char          *wintick_stats;
static unsigned             wintick_reused;
static uint64_t             wintick_main_thread;

static bool wintick_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   uint64_t self = (uint64_t)sthread_get_current_thread_id();

   if (!wintick_frames)
      wintick_frame_thread = self;
   else if (self != wintick_frame_thread)
      wintick_thread_mismatch++;
   if (self == wintick_main_thread)
      wintick_thread_mismatch++;
   if (!wintick_redraw)
      wintick_stats = video_info->stat_text_len ? video_info->stat_text : NULL;
   else if (wintick_stats)
   {
      CHECK(video_info->stat_text == wintick_stats && video_info->stat_text_len,
            "cached redraw keeps the displayed statistics");
      wintick_reused++;
   }
   wintick_frames++;

   return wintick_inner->frame(data, frame, dims,
         frame_count, pitch, msg, video_info);
}

/* Stands in for win32_sizemove_tick(): alive() is handled on the video
 * thread, so a cached-frame present issued from here is issued from
 * exactly where the modal loop issues it. */
static bool wintick_alive(void *data)
{
   wintick_alive_calls++;
   if ((wintick_alive_calls % 4) == 0)
   {
      wintick_redraw = true;
      video_driver_cached_frame();
      wintick_redraw = false;
   }
   return wintick_inner->alive(data);
}

static void lane_window_thread_present(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;
   settings_t *settings = config_get_ptr();
   bool show = settings->bools.video_statistics_show;
   bool hide = settings->bools.video_statistics_hide_in_menu;
   unsigned i;

   wintick_main_thread     = (uint64_t)sthread_get_current_thread_id();
   wintick_frames          = 0;
   wintick_thread_mismatch = 0;
   wintick_alive_calls     = 0;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "window-thread present lane");
   thr = (thread_video_t*)video_st->data;

   video_thread_wait_idle();
   settings->bools.video_statistics_show = true;
   settings->bools.video_statistics_hide_in_menu = false;
   wintick_stats = NULL;
   wintick_reused = 0;
   wintick_inner          = thr->driver;
   wintick_driver         = *thr->driver;
   wintick_driver.frame   = wintick_frame;
   wintick_driver.alive   = wintick_alive;
   set_driver(thr, &wintick_driver);

   /* Frames from the runloop thread while alive() -- on the video
    * thread -- presents cached frames underneath them. */
   for (i = 0; i < 80; i++)
      run_frames(1);
   video_thread_wait_idle();

   settings->bools.video_statistics_show = show;
   settings->bools.video_statistics_hide_in_menu = hide;
   CHECK(wintick_reused > 0, "window tick redrew a statistics panel");
   CHECK(wintick_frames > 0, "driver frame() never ran");
   CHECK(wintick_alive_calls > 0,
         "alive() never reached the video thread, so no cached frame "
         "was presented from there");
   CHECK(wintick_thread_mismatch == 0,
         "driver frame() ran on %u call(s) from a thread other than "
         "the video thread", wintick_thread_mismatch);

   set_driver(thr, wintick_inner);
   set_threaded_via_setting(false);

   if (failures == had)
      fprintf(stderr, "[pass] window-thread present lane (%u frames, "
            "%u ticks)\n", wintick_frames, wintick_alive_calls);
}

/* ------------------------------------------------------------------ */
/* Lane: focus follows the window while paused                         */
/*   A pause draws no frames, and the frames are what publish focus.   */
/*   The alive() the paused runloop asks each pass has to carry it:    */
/*   a pause entered unfocused otherwise reads unfocused until a frame */
/*   is drawn, and x11/udev drop the keys that would unpause it.       */
/* ------------------------------------------------------------------ */

static video_driver_t        pfocus_driver;
static const video_driver_t *pfocus_inner;
static retro_atomic_int_t    pfocus_focused;

static bool pfocus_focus(void *data)
{
   (void)data;
   return retro_atomic_load_acquire_int(&pfocus_focused) != 0;
}

static uintptr_t pfocus_flush(void *data)
{
   (void)data;
   return 0;
}

/* One paused pass: the alive() query, then a command behind it, which
 * the video thread takes only after the deferred query has run. */
static bool pfocus_paused_pass(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   (void)video_st->current_video->alive(video_st->data);
   video_thread_run_blocking(pfocus_flush, NULL);
   return video_driver_has_focus();
}

static void lane_paused_focus(void)
{
   unsigned had                   = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
   thread_video_t *thr;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "paused focus lane");
   thr = (thread_video_t*)video_st->data;

   video_thread_wait_idle();
   pfocus_inner         = thr->driver;
   pfocus_driver        = *thr->driver;
   pfocus_driver.focus  = pfocus_focus;
   retro_atomic_int_init(&pfocus_focused, 0);
   set_driver(thr, &pfocus_driver);

   /* The last frames are drawn unfocused */
   run_frames(2);
   video_thread_wait_idle();
   CHECK(!video_driver_has_focus(),
         "paused focus lane: unfocused frames published focus");

   runloop_st->flags |= RUNLOOP_FLAG_PAUSED;

   retro_atomic_store_release_int(&pfocus_focused, 1);
   CHECK(pfocus_paused_pass(),
         "paused focus lane: focus regained while paused was not seen");

   retro_atomic_store_release_int(&pfocus_focused, 0);
   CHECK(!pfocus_paused_pass(),
         "paused focus lane: focus lost while paused was not seen");

   runloop_st->flags &= ~RUNLOOP_FLAG_PAUSED;

   set_driver(thr, pfocus_inner);
   set_threaded_via_setting(false);

   if (failures == had)
      fprintf(stderr, "[pass] paused focus lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: a paused alive() never waits                                  */
/*   Paused, alive() asks the video thread to look at the window and   */
/*   reads the answer a pass later. With the video thread held up in   */
/*   the driver, asks keep coming every pass: none may wait for it,    */
/*   none may queue a packet, and they come to one look once it is     */
/*   free. A queued ask per pass filled the deferred ring, and the one */
/*   after it waited out the whole stall.                              */
/* ------------------------------------------------------------------ */

#define PALIVE_ASKS     300
#define PALIVE_STALL_MS 2000

static video_driver_t        palive_driver;
static const video_driver_t *palive_inner;
static retro_atomic_int_t    palive_hold;
static retro_atomic_int_t    palive_calls;

static bool palive_alive(void *data)
{
   retro_atomic_inc_int(&palive_calls);
   while (retro_atomic_load_acquire_int(&palive_hold))
      retro_sleep(1);
   return palive_inner->alive(data);
}

static void palive_release(void *data)
{
   (void)data;
   retro_sleep(PALIVE_STALL_MS);
   retro_atomic_store_release_int(&palive_hold, 0);
}

static uintptr_t palive_flush(void *data)
{
   (void)data;
   return 0;
}

static void lane_paused_alive_nowait(void)
{
   unsigned had                   = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
   thread_video_t *thr;
   sthread_t *releaser;
   retro_time_t t0, took;
   int queued, calls;
   unsigned i;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "paused alive lane");
   thr = (thread_video_t*)video_st->data;

   video_thread_wait_idle();
   palive_inner        = thr->driver;
   palive_driver       = *thr->driver;
   palive_driver.alive = palive_alive;
   retro_atomic_int_init(&palive_calls, 0);
   retro_atomic_int_init(&palive_hold, 1);
   set_driver(thr, &palive_driver);

   runloop_st->flags |= RUNLOOP_FLAG_PAUSED;
   releaser = sthread_create(palive_release, NULL);
   CHECK(releaser != NULL, "paused alive lane: no releaser thread");

   /* The video thread held up in the driver's alive() first */
   (void)video_st->current_video->alive(video_st->data);
   for (i = 0; i < 1000 && !retro_atomic_load_acquire_int(&palive_calls); i++)
      retro_sleep(1);
   CHECK(retro_atomic_load_acquire_int(&palive_calls) == 1,
         "paused alive lane: the first ask never reached the driver");

   t0 = cpu_features_get_time_usec();
   for (i = 0; i < PALIVE_ASKS; i++)
      (void)video_st->current_video->alive(video_st->data);
   took   = cpu_features_get_time_usec() - t0;
   queued = retro_atomic_load_acquire_int(&thr->deferred_head)
      - retro_atomic_load_acquire_int(&thr->deferred_tail);

   CHECK(retro_atomic_load_acquire_int(&palive_hold),
         "paused alive lane: %u asks took %lld ms, waiting on a video "
         "thread held for %d ms", PALIVE_ASKS, (long long)(took / 1000),
         PALIVE_STALL_MS);
   CHECK(queued == 0, "paused alive lane: the asks queued %d packets",
         queued);

   if (releaser)
      sthread_join(releaser);
   retro_atomic_store_release_int(&palive_hold, 0);
   video_thread_run_blocking(palive_flush, NULL);
   calls = retro_atomic_load_acquire_int(&palive_calls);
   CHECK(calls == 2,
         "paused alive lane: %u asks made %d looks at the window",
         PALIVE_ASKS, calls);

   runloop_st->flags &= ~RUNLOOP_FLAG_PAUSED;
   set_driver(thr, palive_inner);
   set_threaded_via_setting(false);

   if (failures == had)
      fprintf(stderr, "[pass] paused alive lane (%u asks in %lld us, "
            "%d looks)\n", PALIVE_ASKS, (long long)took, calls);
}

/* ------------------------------------------------------------------ */
/* Lane: async completions stay on the main thread while the window    */
/*   thread presents                                                   */
/*   A cached-frame present issued from the video thread re-enters     */
/*   video_thread_frame() there. The uploads the worker finished are   */
/*   delivered to their owners from that function too, and the owners  */
/*   are main-thread code: gfx_display's registered loads, the icon    */
/*   slots of the menu drivers. With alive() presenting from the video */
/*   thread every few frames and a load posted every frame, every      */
/*   done() still has to run on the thread that pushes frames.         */
/* ------------------------------------------------------------------ */

static video_driver_t        asyncwin_driver;
static const video_driver_t *asyncwin_inner;
static video_poke_interface_t asyncwin_poke;
static const video_poke_interface_t *asyncwin_inner_poke;
static unsigned  asyncwin_alive_calls;
static unsigned  asyncwin_uploads;
static unsigned  asyncwin_done;
static unsigned  asyncwin_done_off_main;
static uintptr_t asyncwin_main_thread;

/* A load posted the way gfx_surface posts one: a node the caller owns,
 * filled in full, handed to the video thread and back through done(). */
static bool async_post_kind(video_thread_async_load_t *n, void *img,
      video_thread_async_done_t done, void *user,
      video_thread_async_release_t release, enum video_thread_async_kind kind)
{
   memset(n, 0, sizeof(*n));
   n->img         = img;
   n->user        = user;
   n->done        = done;
   n->release     = release;
   n->filter      = TEXTURE_FILTER_LINEAR;
   n->kind        = kind;
   n->lent_idx[0] = n->lent_idx[1] = -1;
   return video_thread_async_post(n);
}

static bool async_post_load(video_thread_async_load_t *n, void *img,
      video_thread_async_done_t done, void *user,
      video_thread_async_release_t release)
{
   return async_post_kind(n, img, done, user, release, VIDEO_THREAD_ASYNC_LOAD);
}

static uintptr_t asyncwin_load(void *data, void *img, bool threaded,
      enum texture_filter_type filter)
{
   (void)data; (void)img; (void)threaded; (void)filter;
   return 0x2000 + ++asyncwin_uploads;
}

static void asyncwin_unload(void *data, bool threaded, uintptr_t id)
{
   if (id > 0x2000 && id <= 0x2000 + 4096)
      return;
   if (asyncwin_inner_poke && asyncwin_inner_poke->unload_texture)
      asyncwin_inner_poke->unload_texture(data, threaded, id);
}

static void asyncwin_get_poke(void *data, const video_poke_interface_t **iface)
{
   asyncwin_inner->poke_interface(data, &asyncwin_inner_poke);
   asyncwin_poke = *asyncwin_inner_poke;
   asyncwin_poke.load_texture   = asyncwin_load;
   asyncwin_poke.unload_texture = asyncwin_unload;
   *iface = &asyncwin_poke;
}

static bool asyncwin_alive(void *data)
{
   asyncwin_alive_calls++;
   if ((asyncwin_alive_calls % 3) == 0)
      video_driver_cached_frame();
   return asyncwin_inner->alive(data);
}

static void asyncwin_done_cb(void *user, uintptr_t handle)
{
   (void)user; (void)handle;
   asyncwin_done++;
   if (sthread_get_current_thread_id() != asyncwin_main_thread)
      asyncwin_done_off_main++;
}

static void asyncwin_release_cb(void *img) { (void)img; }

static void lane_async_done_main_thread(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;
   static struct texture_image img;
   static video_thread_async_load_t nodes[120];
   unsigned i, posted = 0;

   asyncwin_main_thread   = sthread_get_current_thread_id();
   asyncwin_alive_calls   = 0;
   asyncwin_uploads       = 0;
   asyncwin_done          = 0;
   asyncwin_done_off_main = 0;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "async done main-thread lane");
   thr = (thread_video_t*)video_st->data;

   video_thread_wait_idle();
   asyncwin_inner                = thr->driver;
   asyncwin_driver               = *thr->driver;
   asyncwin_driver.alive         = asyncwin_alive;
   asyncwin_driver.poke_interface = asyncwin_get_poke;
   set_driver(thr, &asyncwin_driver);
   set_poke_from(thr, &asyncwin_driver);

   img.width = img.height = 4;
   img.pixels = (uint32_t*)&img;

   for (i = 0; i < 120; i++)
   {
      if (async_post_load(&nodes[i], &img,
               asyncwin_done_cb, NULL, asyncwin_release_cb))
         posted++;
      run_frames(1);
   }
   video_thread_wait_idle();
   run_frames(3);
   video_thread_wait_idle();

   CHECK(asyncwin_alive_calls >= 3,
         "alive() never presented a cached frame from the video thread");
   CHECK(asyncwin_done == posted, "%u of %u loads answered",
         asyncwin_done, posted);
   CHECK(asyncwin_done_off_main == 0,
         "%u done() call(s) ran off the main thread", asyncwin_done_off_main);

   set_driver(thr, asyncwin_inner);
   set_poke_from(thr, asyncwin_inner);
   set_threaded_via_setting(false);
   run_frames(2);

   if (failures == had)
      fprintf(stderr, "[pass] async done main-thread lane (%u loads, "
            "%u ticks)\n", posted, asyncwin_alive_calls);
}

/* ------------------------------------------------------------------ */
/* Lane: async load of a compressed payload                            */
/*   A still posted with only its GPU-native blocks (a DDS overlay     */
/*   image) is loaded through load_texture_compressed on the video     */
/*   thread. A format the driver does not sample comes back 0, for the */
/*   poster to decode - never load_texture with no pixels to read.     */
/* ------------------------------------------------------------------ */

static video_driver_t        bcnload_driver;
static const video_driver_t *bcnload_inner;
static video_poke_interface_t bcnload_poke;
static const video_poke_interface_t *bcnload_inner_poke;
static unsigned  bcnload_plain;
static unsigned  bcnload_compressed;
static unsigned  bcnload_done;
static uintptr_t bcnload_handle[3];

static uintptr_t bcnload_load(void *data, void *img, bool threaded,
      enum texture_filter_type filter)
{
   (void)data; (void)img; (void)threaded; (void)filter;
   return 0x4000 + ++bcnload_plain;
}

static uintptr_t bcnload_load_compressed(void *data,
      const struct texture_compressed *tc, bool threaded,
      enum texture_filter_type filter)
{
   (void)data; (void)tc; (void)threaded; (void)filter;
   return 0x5000 + ++bcnload_compressed;
}

static bool bcnload_supports(void *data, enum texture_gpu_format fmt)
{
   (void)data;
   return fmt == TEXTURE_GPU_FORMAT_BC1;
}

static void bcnload_unload(void *data, bool threaded, uintptr_t id)
{
   if (id > 0x4000 && id <= 0x6000)
      return;
   if (bcnload_inner_poke && bcnload_inner_poke->unload_texture)
      bcnload_inner_poke->unload_texture(data, threaded, id);
}

static void bcnload_get_poke(void *data, const video_poke_interface_t **iface)
{
   bcnload_inner->poke_interface(data, &bcnload_inner_poke);
   bcnload_poke = *bcnload_inner_poke;
   bcnload_poke.load_texture            = bcnload_load;
   bcnload_poke.load_texture_compressed = bcnload_load_compressed;
   bcnload_poke.supports_texture_format = bcnload_supports;
   bcnload_poke.unload_texture          = bcnload_unload;
   *iface = &bcnload_poke;
}

static void bcnload_done_cb(void *user, uintptr_t handle)
{
   bcnload_handle[(uintptr_t)user] = handle;
   bcnload_done++;
}

static void lane_async_compressed_load(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;
   static struct texture_image img[3];
   static struct texture_compressed tc[2];
   static video_thread_async_load_t nodes[3];
   static uint32_t px[16];
   unsigned i, posted = 0;

   bcnload_plain = bcnload_compressed = bcnload_done = 0;
   memset(bcnload_handle, 0, sizeof(bcnload_handle));
   memset(img, 0, sizeof(img));
   memset(tc, 0, sizeof(tc));
   tc[0].format      = TEXTURE_GPU_FORMAT_BC1;
   tc[1].format      = TEXTURE_GPU_FORMAT_BC7;
   for (i = 0; i < 3; i++)
      img[i].width = img[i].height = 4;
   img[0].compressed = &tc[0];
   img[1].compressed = &tc[1];
   img[2].pixels     = px;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "async compressed load lane");
   thr = (thread_video_t*)video_st->data;

   video_thread_wait_idle();
   bcnload_inner                  = thr->driver;
   bcnload_driver                 = *thr->driver;
   bcnload_driver.poke_interface  = bcnload_get_poke;
   set_driver(thr, &bcnload_driver);
   set_poke_from(thr, &bcnload_driver);

   for (i = 0; i < 3; i++)
      if (async_post_load(&nodes[i], &img[i], bcnload_done_cb,
               (void*)(uintptr_t)i, NULL))
         posted++;
   run_frames(2);
   video_thread_wait_idle();
   run_frames(2);

   CHECK(posted == 3 && bcnload_done == 3, "%u of %u loads answered",
         bcnload_done, posted);
   CHECK(bcnload_compressed == 1 && bcnload_handle[0] > 0x5000,
         "a sampled payload did not go through load_texture_compressed "
         "(%u calls)", bcnload_compressed);
   CHECK(bcnload_handle[1] == 0,
         "a payload the driver does not sample made a texture");
   CHECK(bcnload_plain == 1 && bcnload_handle[2] > 0x4000
         && bcnload_handle[2] <= 0x5000,
         "load_texture ran %u times; only the pixel still takes it",
         bcnload_plain);

   set_driver(thr, bcnload_inner);
   set_poke_from(thr, bcnload_inner);
   set_threaded_via_setting(false);
   run_frames(2);

   if (failures == had)
      fprintf(stderr, "[pass] async compressed load lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: display-phase scheduling with a stale report                  */
/*   The presenter schedules the next repeat from the driver's display */
/*   timestamp. A driver whose report lags well behind the clock must  */
/*   not make repeats fire back-to-back: the deadline is advanced past */
/*   now in whole periods, so the cadence holds.                       */
/* ------------------------------------------------------------------ */

static video_driver_t phase_driver;
static const video_driver_t *phase_inner;
static video_poke_interface_t phase_poke;
static const video_poke_interface_t *phase_inner_poke;

static retro_time_t phase_stale_present_time(void *data)
{
   (void)data;
   return cpu_features_get_time_usec() - 50000; /* three periods late */
}

static void phase_get_poke(void *data, const video_poke_interface_t **iface)
{
   phase_inner->poke_interface(data, &phase_inner_poke);
   phase_poke = *phase_inner_poke;
   phase_poke.get_last_present_time = phase_stale_present_time;
   *iface = &phase_poke;
}

static void lane_display_phase(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   thread_video_t *thr;
   uint64_t rep0, rep1;

   settings->bools.video_threaded_present_repeat = true;
   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "phase lane");
   thr = (thread_video_t*)video_st->data;

   video_thread_wait_idle();
   phase_inner  = thr->driver;
   phase_driver = *thr->driver;
   phase_driver.poke_interface = phase_get_poke;
   set_driver(thr, &phase_driver);
   /* The wrapper caches its poke at init; refresh it through the
    * swapped driver so the stale report is what the worker reads. */
   set_poke_from(thr, &phase_driver);

   run_frames(10);
   video_thread_wait_idle();
   { worker_truth_t wt; worker_truth(thr, &wt); rep0 = wt.repeats; }
   retro_sleep(70);
   video_thread_wait_idle();
   { worker_truth_t wt; worker_truth(thr, &wt); rep1 = wt.repeats; }
   CHECK(rep1 > rep0, "no repeats with a stale display report");
   CHECK(rep1 - rep0 <= 8,
         "%llu repeats over 70 ms: a stale display report piled them up",
         (unsigned long long)(rep1 - rep0));

   /* The stale report is still in place and it is in the past, so the
    * presenter's phase - and the latency's source with it - came from
    * the display here. Those two bits of the snapshot's flags word are
    * clear in every other lane. */
   stats_snapshot_check("display-phase lane");

   set_driver(thr, phase_inner);
   set_poke(thr, phase_inner_poke);
   settings->bools.video_threaded_present_repeat = false;
   set_threaded_via_setting(false);

   if (failures == had)
      fprintf(stderr, "[pass] display-phase lane (%llu repeats)\n",
            (unsigned long long)(rep1 - rep0));
}

/* ------------------------------------------------------------------ */
/* Lane: the menu texture handoff and the drain that protects it       */
/*   RGUI pushes a menu texture through the wrapper on every frame the */
/*   software menu is up, and the worker hands the newest one to the    */
/*   driver from thread_update_driver_state(), taken from a triple      */
/*   buffer. video_thread_frame() waits for the ring to drain whenever  */
/*   the menu texture is enabled, so the menu frame on screen is the    */
/*   one just pushed; that wait is pinned here.                         */
/*                                                                     */
/*   Two things are asserted, neither of which the null driver can show */
/*   on its own because it has no set_texture_frame at all - so this    */
/*   lane supplies one, and a slow frame() to make the drain visible:   */
/*                                                                     */
/*   1. With the menu texture enabled, video_driver_frame() returns     */
/*      with the ring drained - nothing pending, nothing being          */
/*      rendered. Checked right after the push returns.                 */
/*   2. The driver is handed one push's pixels, never a mixture. Every  */
/*      push fills the buffer with its own generation, so a staging     */
/*      buffer rewritten under the driver shows up as two values in one */
/*      texture.                                                        */
/* ------------------------------------------------------------------ */

#define MENUTEX_W          32
#define MENUTEX_H          24
#define MENUTEX_RENDER_MS  30
#define MENUTEX_PUSHES     12
/* Marks this lane's own pushes apart from the menu's framebuffer. */
#define MENUTEX_MARK       0xA500
#define MENUTEX_MARK_MASK  0xFF00

static video_driver_t                 menutex_driver;
static const video_driver_t          *menutex_inner;
static video_poke_interface_t          menutex_poke;
static const video_poke_interface_t  *menutex_inner_poke;

static retro_atomic_int_t menutex_seen;
static retro_atomic_int_t menutex_torn;
static retro_atomic_int_t menutex_frames;
static bool               menutex_slow;

static bool menutex_frame(void *data, const void *frame,
      unsigned dims, uint64_t count, unsigned pitch, const char *msg,
      video_frame_info_t *info)
{
   if (menutex_slow)
   {
      retro_atomic_fetch_add_int(&menutex_frames, 1);
      retro_sleep(MENUTEX_RENDER_MS);
   }
   if (menutex_inner->frame)
      return menutex_inner->frame(data, frame, dims, count,
            pitch, msg, info);
   return true;
}

/* Check one immutable publication. RGUI also publishes here, so only
 * this lane's dimensions and pixel marker identify a checked image. */
static void menutex_set_texture_frame(void *data, const void *frame,
      bool rgb32, unsigned dims, float alpha)
{
   const uint16_t *px = (const uint16_t*)frame;
   unsigned i, n      = VIDEO_SCALE_AREA(dims);

   (void)data; (void)alpha;

   if (!px || !n)
      return;
   /* Not one of ours: the menu's own framebuffer. */
   if (rgb32 || dims != VIDEO_SCALE_PACK(MENUTEX_W, MENUTEX_H))
      return;
   if ((px[0] & MENUTEX_MARK_MASK) != MENUTEX_MARK)
      return;

   for (i = 1; i < n; i++)
   {
      if (px[i] != px[0])
      {
         retro_atomic_store_release_int(&menutex_torn, 1);
         break;
      }
   }

   retro_atomic_fetch_add_int(&menutex_seen, 1);
}

/* The menu, as this lane runs it: it composes and publishes nothing.
 * RGUI renders every frame here and publishes from render(), ahead of
 * the frame, so its texture would be the newest when the worker draws
 * and the lane's pushes would never reach the driver. */
static menu_ctx_driver_t        menutex_menu;
static const menu_ctx_driver_t *menutex_menu_inner;

static void menutex_get_poke(void *data, const video_poke_interface_t **iface)
{
   menutex_inner->poke_interface(data, &menutex_inner_poke);
   menutex_poke                   = *menutex_inner_poke;
   menutex_poke.set_texture_frame = menutex_set_texture_frame;
   *iface                         = &menutex_poke;
}

static void lane_menu_texture(void)
{
   unsigned had                   = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;
   static uint16_t buf[MENUTEX_W * MENUTEX_H];
   unsigned gen, i, not_drained = 0;
   struct menu_state *menu_st     = menu_state_get_ptr();

   /* Swapped only while no video thread exists, as the past-top lane
    * does: the thread's creation and join order it against the frames
    * that read it. */
   set_threaded_via_setting(false);
   menutex_menu_inner      = menu_st->driver_ctx;
   if (menutex_menu_inner)
   {
      menutex_menu             = *menutex_menu_inner;
      menutex_menu.render      = NULL;
      menutex_menu.set_texture = NULL;
      menu_st->driver_ctx      = &menutex_menu;
      /* The runloop renders through the handle's own copy */
      if (menu_st->driver_data)
         menu_st->driver_data->driver_ctx = &menutex_menu;
   }

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "menu texture lane");
   thr = (thread_video_t*)video_st->data;

   video_thread_wait_idle();
   menutex_inner                 = thr->driver;
   menutex_driver                = *thr->driver;
   menutex_driver.frame          = menutex_frame;
   menutex_driver.poke_interface = menutex_get_poke;
   set_driver(thr, &menutex_driver);
   /* The wrapper caches its poke at init; refresh it through the
    * swapped driver so the worker hands the texture to ours. */
   set_poke_from(thr, &menutex_driver);

   retro_atomic_store_release_int(&menutex_seen,   0);
   retro_atomic_store_release_int(&menutex_torn,   0);
   retro_atomic_store_release_int(&menutex_frames, 0);
   menutex_slow = true;

   CHECK(!video_thread_get_menu_framebuffer(0, false, NULL),
         "empty menu framebuffer was lent");

   for (gen = 1; gen <= MENUTEX_PUSHES; gen++)
   {
      unsigned pending;
      bool     busy;
      uint16_t *pixels = buf;

      if (gen & 1)
      {
         pixels = (uint16_t*)video_thread_get_menu_framebuffer(
               VIDEO_SCALE_PACK(MENUTEX_W, MENUTEX_H), false, NULL);
         CHECK(pixels != NULL, "menu framebuffer loan refused");
         if (!pixels)
            pixels = buf;
      }

      for (i = 0; i < MENUTEX_W * MENUTEX_H; i++)
         pixels[i] = (uint16_t)(MENUTEX_MARK | gen);

      video_st->poke->set_texture_frame(video_st->data, pixels, false,
            VIDEO_SCALE_PACK(MENUTEX_W, MENUTEX_H), 1.0f);

      /* One frame through the real path, then the drain the menu
       * texture asks for must have happened: the worker holds no slot
       * and has none waiting, so the next push meets no render. */
      run_frames(1);

      {
         int st  = retro_atomic_load_acquire_int(&thr->frame.state);
         pending = VIDEO_THREAD_RING_PENDING_OF(st);
         busy    = VIDEO_THREAD_RING_BUSY_OF(st);
      }

      if (pending || busy)
         not_drained++;
   }

   video_thread_wait_idle();
   {
      static uint16_t driver_pixels[MENUTEX_W * MENUTEX_H];
      struct video_thread_menu_texture *back =
         (struct video_thread_menu_texture*)retro_triple_buffer_back(&thr->texture.frames);
      struct video_thread_menu_mem *m = &thr->texture.mem[0];
      uint16_t *pixels;
      if (m->ptr)
      {
         bool borrowed = false;
         free(back->frame);
         back->frame = NULL;
         back->frame_cap = 0;
         pixels = (uint16_t*)video_thread_get_menu_framebuffer(
               VIDEO_SCALE_PACK(MENUTEX_W, MENUTEX_H), false, NULL);
         for (i = 0; i < VIDEO_THREAD_MENU_MEM; i++)
            if (pixels && pixels == thr->texture.mem[i].ptr)
               borrowed = true;
         CHECK(borrowed, "menu did not use the backend's existing loan");
         if (borrowed)
         {
            for (i = 0; i < MENUTEX_W * MENUTEX_H; i++)
               pixels[i] = MENUTEX_MARK | 0x40;
            video_st->poke->set_texture_frame(video_st->data, pixels, false,
                  VIDEO_SCALE_PACK(MENUTEX_W, MENUTEX_H), 1.0f);
            CHECK(back->mem && !back->frame,
                  "backend menu loan acquired host staging storage");
            run_frames(1);
            video_thread_wait_idle();
         }
      }
      else
      {
         /* Only the producer can touch the back slot. */
         free(back->frame);
         back->frame = NULL;
         back->frame_cap = 0;
         m->ptr = driver_pixels;
         m->size = sizeof(driver_pixels);
         m->pitch_align = 1;
         retro_atomic_store_release_int(&m->state, VIDEO_THREAD_MENU_READY);
         pixels = (uint16_t*)video_thread_get_menu_framebuffer(
               VIDEO_SCALE_PACK(MENUTEX_W, MENUTEX_H), false, NULL);
         CHECK(pixels == driver_pixels, "menu did not use driver-lent pixels");
         CHECK(!back->frame && !back->frame_cap,
               "driver-lent menu allocated unused host storage");
         if (pixels)
         {
            for (i = 0; i < MENUTEX_W * MENUTEX_H; i++)
               pixels[i] = MENUTEX_MARK | 0x40;
            video_st->poke->set_texture_frame(video_st->data, pixels, false,
                  VIDEO_SCALE_PACK(MENUTEX_W, MENUTEX_H), 1.0f);
            CHECK(!back->frame && !back->frame_cap,
                  "publishing a driver-lent menu allocated host storage");
            run_frames(1);
            video_thread_wait_idle();
         }
         back = (struct video_thread_menu_texture*)
            retro_triple_buffer_back(&thr->texture.frames);
         free(back->frame);
         back->frame = NULL;
         back->frame_cap = 0;
         retro_atomic_store_release_int(&m->state, VIDEO_THREAD_MENU_READY);
         pixels = (uint16_t*)video_thread_get_menu_framebuffer(
               VIDEO_SCALE_PACK(MENUTEX_W, MENUTEX_H), false, NULL);
         CHECK(pixels == driver_pixels, "second driver menu loan was refused");
         for (i = 0; i < MENUTEX_W * MENUTEX_H; i++)
            buf[i] = MENUTEX_MARK | 0x41;
         video_st->poke->set_texture_frame(video_st->data, buf, false,
               VIDEO_SCALE_PACK(MENUTEX_W, MENUTEX_H), 1.0f);
         CHECK(back->frame && back->frame_cap >= sizeof(buf) && !back->mem,
               "foreign menu pixels did not acquire host fallback storage");
         if (back->frame)
            CHECK(!memcmp(back->frame, buf, sizeof(buf)), "foreign menu copy differs");
         CHECK(retro_atomic_load_acquire_int(&m->state) == VIDEO_THREAD_MENU_READY,
               "foreign menu publication retained an unused driver loan");
         run_frames(1);
         video_thread_wait_idle();
         m->ptr = NULL;
         m->size = 0;
         retro_atomic_store_release_int(&m->state, VIDEO_THREAD_MENU_EMPTY);
      }
   }
   menutex_slow = false;
   video_thread_wait_idle();

   CHECK(retro_atomic_load_acquire_int(&menutex_frames) > 0,
         "the slow render never ran, so the drain was never worth checking");
   CHECK(retro_atomic_load_acquire_int(&menutex_seen) > 0,
         "the driver was handed no menu texture: the lane proved nothing");
   CHECK(!retro_atomic_load_acquire_int(&menutex_torn),
         "the driver saw pixels from more than one push: the staging "
         "buffer was rewritten while it was being read");
   CHECK(not_drained == 0,
         "%u of %d menu frames returned with the ring still busy: the "
         "drain video_thread_frame() does for an enabled menu texture is "
         "what keeps the handoff lock uncontended",
         not_drained, MENUTEX_PUSHES);

   set_driver(thr, menutex_inner);
   set_poke(thr, menutex_inner_poke);
   set_threaded_via_setting(false);
   if (menutex_menu_inner)
   {
      CHECK(menu_st->driver_ctx == &menutex_menu,
            "menu texture lane: a reinit replaced the menu driver");
      menu_st->driver_ctx = menutex_menu_inner;
      if (menu_st->driver_data)
         menu_st->driver_data->driver_ctx = menutex_menu_inner;
   }

   CHECK(!video_thread_get_menu_framebuffer(
            VIDEO_SCALE_PACK(MENUTEX_W, MENUTEX_H), false, NULL),
         "inactive wrapper lent a menu framebuffer");

   if (failures == had)
      fprintf(stderr, "[pass] menu-texture handoff lane (%d handed over, "
            "%d slow renders, all drained)\n",
            retro_atomic_load_acquire_int(&menutex_seen),
            retro_atomic_load_acquire_int(&menutex_frames));
}

/* ------------------------------------------------------------------ */
/* Lane: a command runs once while the presenter is repeating          */
/*   The worker wakes on its own for repeats. A command whose reply    */
/*   the main thread has not yet consumed must not be run again on    */
/*   such a wake: for a texture unload that is a double free.          */
/* ------------------------------------------------------------------ */

static unsigned once_runs;
static uintptr_t once_command(void *p)
{
   (void)p;
   once_runs++;
   /* Long enough that the repeat deadline is past when this returns,
    * so the very next wake is a repeat wake with the reply still in
    * the mailbox. */
   retro_sleep(25);
   return 7;
}

static void lane_command_runs_once(void)
{
   unsigned had = failures;
   settings_t *settings = config_get_ptr();
   unsigned i;

   settings->bools.video_threaded_present_repeat = true;
   set_threaded_via_setting(true);
   run_frames(10);
   expect_wrapper(true, "runs-once lane");
   video_thread_wait_idle();

   once_runs = 0;
   for (i = 0; i < 20; i++)
   {
      uintptr_t r = video_thread_texture_handle(NULL, once_command);
      CHECK(r == 7, "command %u returned %lu", i, (unsigned long)r);
      /* Let a few repeats fire between commands. */
      retro_sleep(40);
   }
   video_thread_wait_idle();
   CHECK(once_runs == 20, "commands ran %u times for 20 sends", once_runs);

   settings->bools.video_threaded_present_repeat = false;
   set_threaded_via_setting(false);

   if (failures == had)
      fprintf(stderr, "[pass] command-runs-once lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: two threads post commands at once                            */
/*   The main thread and another both send blocking commands, as an   */
/*   achievement badge upload and the screenshot the same unlock asks */
/*   for do. Each must get its own reply: the poster slot keeps them  */
/*   to the mailbox one at a time, and a reply that went to the other */
/*   thread, or a command run twice or not at all, shows here.        */
/* ------------------------------------------------------------------ */

#define POSTLANE_SENDS 2000

static retro_atomic_int_t postlane_runs;
static retro_atomic_int_t postlane_off_thread;
static uintptr_t          postlane_video_thread;

static uintptr_t postlane_echo(void *data)
{
   if (sthread_get_current_thread_id() != postlane_video_thread)
      retro_atomic_fetch_add_int(&postlane_off_thread, 1);
   retro_atomic_fetch_add_int(&postlane_runs, 1);
   return (uintptr_t)data;
}

static retro_atomic_int_t postlane_crossed;

static void postlane_poster(void *data)
{
   uintptr_t base = (uintptr_t)data;
   unsigned  i;
   for (i = 0; i < POSTLANE_SENDS; i++)
   {
      uintptr_t tag = base + 2 * (uintptr_t)i;
      if (video_thread_texture_handle((void*)tag, postlane_echo) != tag)
         retro_atomic_fetch_add_int(&postlane_crossed, 1);
   }
}

static void lane_concurrent_posters(void)
{
   unsigned had = failures;
   thread_video_t *thr;
   sthread_t *other;

   set_threaded_via_setting(true);
   run_frames(4);
   expect_wrapper(true, "concurrent-posters lane");
   video_thread_wait_idle();
   thr = (thread_video_t*)video_state_get_ptr()->data;
   postlane_video_thread = sthread_get_thread_id(thr->thread);
   retro_atomic_store_release_int(&postlane_runs, 0);
   retro_atomic_store_release_int(&postlane_crossed, 0);
   retro_atomic_store_release_int(&postlane_off_thread, 0);

   if (!(other = sthread_create(postlane_poster, (void*)(uintptr_t)1)))
      CHECK(false, "could not start the second poster");
   else
   {
      postlane_poster((void*)(uintptr_t)1000000);
      sthread_join(other);
   }

   CHECK(!retro_atomic_load_acquire_int(&postlane_crossed),
         "%d replies went to the wrong poster or were wrong",
         retro_atomic_load_acquire_int(&postlane_crossed));
   CHECK(retro_atomic_load_acquire_int(&postlane_runs) == 2 * POSTLANE_SENDS,
         "%d commands ran for %d sends",
         retro_atomic_load_acquire_int(&postlane_runs), 2 * POSTLANE_SENDS);
   CHECK(!retro_atomic_load_acquire_int(&postlane_off_thread),
         "%d commands ran off the video thread",
         retro_atomic_load_acquire_int(&postlane_off_thread));

   set_threaded_via_setting(false);
   run_frames(2);

   if (failures == had)
      fprintf(stderr, "[pass] concurrent-posters lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: font init and free reach the video thread as context-local   */
/*   A renderer's is_threaded argument means "you are not on the      */
/*   context thread, bind it yourself"; the GL renderers answer it    */
/*   with make_current(), and on free that unbinds the context from   */
/*   the calling thread. The font driver marshals both calls to the   */
/*   video thread under the wrapper, so they must arrive there with   */
/*   is_threaded false - otherwise the deferred free unbinds the      */
/*   worker's own context and every frame after it goes nowhere.      */
/*   This renderer keeps a context flag the way GLX does: is_threaded */
/*   on init binds it, is_threaded on free releases it.               */
/* ------------------------------------------------------------------ */

static bool      fontlane_context_bound;
static uintptr_t fontlane_init_thread;
static uintptr_t fontlane_free_thread;
static int       fontlane_init_threaded;
static int       fontlane_free_threaded;
static unsigned  fontlane_frees;

static void *fontlane_renderer_init(void *data, const char *font_path,
      float font_size, bool is_threaded)
{
   (void)data; (void)font_path; (void)font_size;
   fontlane_init_thread   = sthread_get_current_thread_id();
   fontlane_init_threaded = is_threaded;
   if (is_threaded)
      fontlane_context_bound = true;
   return malloc(1);
}

static void fontlane_renderer_free(void *data, bool is_threaded)
{
   fontlane_free_thread   = sthread_get_current_thread_id();
   fontlane_free_threaded = is_threaded;
   fontlane_frees++;
   if (is_threaded)
      fontlane_context_bound = false;
   free(data);
}

static const font_renderer_t fontlane_renderer = {
   fontlane_renderer_init,
   fontlane_renderer_free,
   NULL,
   "harness",
   NULL,
   NULL,
   NULL,
   NULL,
   NULL
};

static void lane_font_marshal(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;
   uintptr_t worker;
   font_data_t *font;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "font lane");
   thr    = (thread_video_t*)video_st->data;
   worker = sthread_get_thread_id(thr->thread);

   /* The worker owns its context throughout. */
   fontlane_context_bound = true;

   /* Built from the main thread as the menu drivers do it. */
   fontlane_init_threaded = -1;
   font = font_driver_init_first(video_st->data, NULL, 12.0f,
         true, true, &fontlane_renderer);
   CHECK(font != NULL, "font init failed");
   CHECK(fontlane_init_thread == worker,
         "renderer init did not run on the video thread");
   CHECK(fontlane_init_threaded == 0,
         "renderer init reached the video thread with is_threaded set");

   /* Retired from a render path, released after the frames that
    * could still read it have gone out - the path 0e45cec310 added. */
   fontlane_free_threaded = -1;
   fontlane_frees         = 0;
   font_driver_free_deferred(font);
   run_frames(4);
   video_thread_wait_idle();
   CHECK(fontlane_frees == 1, "deferred free ran %u times", fontlane_frees);
   CHECK(fontlane_free_thread == worker,
         "deferred free did not run on the video thread");
   CHECK(fontlane_free_threaded == 0,
         "deferred free reached the video thread with is_threaded set");
   CHECK(fontlane_context_bound,
         "the video thread lost its context to a font free");

   /* The immediate path, as teardown and the queue-full fallback use. */
   font = font_driver_init_first(video_st->data, NULL, 12.0f,
         true, true, &fontlane_renderer);
   CHECK(font != NULL, "second font init failed");
   fontlane_free_threaded = -1;
   font_driver_free(font);
   CHECK(fontlane_free_thread == worker,
         "immediate free did not run on the video thread");
   CHECK(fontlane_free_threaded == 0,
         "immediate free reached the video thread with is_threaded set");
   CHECK(fontlane_context_bound,
         "the video thread lost its context to an immediate font free");

   set_threaded_via_setting(false);

   if (failures == had)
      fprintf(stderr, "[pass] font-marshal lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: a present that waits for the vertical blank                   */
/*   An OpenGL swap with a swap interval set returns when the vblank   */
/*   has passed and the frame is out. The presenter timed the whole    */
/*   frame call as drawing and took the frame to go out on the vblank  */
/*   after the call returned: so the hold started the core a wait      */
/*   earlier every frame, and the latency read a period and more for   */
/*   a frame that went out on time. A driver that says how long it     */
/*   waited, and that the frame is out, is held to its drawing time    */
/*   and measured to the vblank it met.                                */
/* ------------------------------------------------------------------ */

#define BLK_PERIOD 16667

static video_driver_t blk_driver;
static const video_driver_t *blk_inner;
static video_poke_interface_t blk_poke;
static const video_poke_interface_t *blk_inner_poke;
static retro_time_t blk_origin;
static retro_time_t blk_vblank;
static retro_time_t blk_wait;
static retro_time_t blk_wait_sum;
static unsigned blk_frames;
static unsigned blk_missed;
static bool blk_tells;
static unsigned blk_post_delay;
static bool blk_zero_wait;

static bool blk_frame(void *data, const void *frame, unsigned dims,
      uint64_t frame_count, unsigned pitch, const char *msg,
      video_frame_info_t *video_info)
{
   retro_time_t at, now, v;
   bool ret = blk_inner->frame(data, frame, dims, frame_count, pitch,
         msg, video_info);
   /* the swap: to the next vblank of a 60 Hz display */
   at  = cpu_features_get_time_usec();
   v   = blk_origin + ((at - blk_origin) / BLK_PERIOD + 1) * BLK_PERIOD;
   for (now = at; now < v; now = cpu_features_get_time_usec())
      if (v - now > 2500)
         retro_sleep(1);
   blk_wait      = now - at;
   blk_wait_sum += blk_wait;
   blk_frames++;
   if (blk_wait > BLK_PERIOD / 2)
      blk_missed++;
   blk_vblank    = v;
   if (blk_post_delay)
      retro_sleep(blk_post_delay);
   return ret;
}

static retro_time_t blk_present_time(void *data)
{
   (void)data;
   return blk_vblank;
}

static retro_time_t blk_present_wait(void *data, bool *shown)
{
   (void)data;
   *shown = blk_tells;
   return blk_tells && !blk_zero_wait ? blk_wait : 0;
}

static void blk_get_poke(void *data, const video_poke_interface_t **iface)
{
   blk_inner->poke_interface(data, &blk_inner_poke);
   blk_poke = *blk_inner_poke;
   blk_poke.get_last_present_time = blk_present_time;
   blk_poke.get_last_present_wait = blk_present_wait;
   *iface = &blk_poke;
}

static void lane_blocking_present(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   bool  saved_pacing = settings->bools.video_threaded_display_pacing;
   float saved_hz     = settings->floats.video_refresh_rate;
   bool  menu_was_up;
   thread_video_t *thr;
   retro_time_t lat_untold, lat_told, render_untold, render_told;
   retro_time_t off_untold;
   unsigned i, met = 0;
   unsigned missed_first, missed_after;

   settings->bools.video_threaded_display_pacing = true;
   settings->floats.video_refresh_rate           = 60.0f;
   set_threaded_via_setting(true);
   run_frames(10);
   expect_wrapper(true, "blocking-present lane");
   thr = (thread_video_t*)video_st->data;
   menu_was_up = menu_is_up();
   if (menu_was_up)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(3);
   video_thread_wait_idle();

   blk_origin = cpu_features_get_time_usec();
   blk_vblank = blk_origin;
   blk_inner  = thr->driver;
   blk_driver = *thr->driver;
   blk_driver.frame          = blk_frame;
   blk_driver.poke_interface = blk_get_poke;
   set_driver(thr, &blk_driver);
   set_poke_from(thr, &blk_driver);

   /* as a driver that says nothing of its wait */
   blk_tells = false;
   run_frames(120);
   video_thread_wait_idle();
   lat_untold    = thr->latency_avg;
   render_untold = thr->render_time;
   off_untold    = thr->last_present_end - blk_vblank;

   /* and one that does. Told the waits, the presenter learns what
    * margin this machine wants (video_thread_margin_learn()): a frame
    * that misses its vblank adds to it. Time to learn, then a count. */
   blk_tells    = true;
   blk_missed   = 0;
   blk_frames   = 0;
   run_frames(60);
   video_thread_wait_idle();
   missed_first = blk_missed;
   run_frames(240);
   video_thread_wait_idle();
   blk_wait_sum = 0;
   blk_frames   = 0;
   blk_missed   = 0;
   run_frames(120);
   video_thread_wait_idle();
   missed_after = blk_missed;
   lat_told    = thr->latency_avg;
   render_told = thr->render_time;
   fprintf(stderr, "   blocking present, told: %u of the first 60 frames missed their vblank;"
         " after learning, %u of 120, the swap waiting %.2f ms on average,"
         " with %.2f ms added to the margin\n",
         missed_first, missed_after,
         blk_frames ? blk_wait_sum / 1000.0 / blk_frames : 0.0,
         retro_atomic_load_acquire_int(&thr->margin_extra_us) / 1000.0);
   /* a machine that keeps missing has learned nothing */
   CHECK(missed_after <= 30,
         "blocking present: %u frames of 120 still miss their vblank after"
         " the margin was learned", missed_after);

   /* What is checked is the accounting, frame by frame, not where the
    * frames landed. The hold aims a frame half a millisecond ahead of
    * its vblank; on a loaded machine some arrive after it and wait for
    * the next, a whole period, and an average over those says how the
    * machine was scheduled. Whichever vblank a frame met:
    * - it is counted to that vblank, the one the swap came back on,
    *   not to the one after;
    * - the wait for it is not drawing time, however long it was. */
   for (i = 0; i < 8; i++)
   {
      retro_time_t off;
      run_frames(1);
      video_thread_wait_idle();
      off = thr->last_present_end - blk_vblank;
      if (off > -BLK_PERIOD / 2 && off < BLK_PERIOD / 2)
         met++;
      if (thr->render_time < render_told)
         render_told = thr->render_time;
   }
   CHECK(met >= 6,
         "blocking present: %u frames of 8 were counted to the vblank their"
         " swap came back on", met);
   {
      retro_time_t shown_wait = 0;
      CHECK(video_thread_present_wait_stats(&shown_wait) && shown_wait > 0,
            "blocking present: the wait is not in the statistics");
   }
   CHECK(render_told < 4000,
         "blocking present: the wait for the vblank is still counted as drawing"
         " (render time %.2f ms)", render_told / 1000.0);
   fprintf(stderr, "   blocking present at 60 Hz: untold, latency %.2f ms,"
         " render %.2f ms, counted %.2f ms past the swap's vblank; told,"
         " latency %.2f ms, render %.2f ms, %u of 8 counted to it\n",
         lat_untold / 1000.0, render_untold / 1000.0, off_untold / 1000.0,
         lat_told / 1000.0, render_told / 1000.0, met);

   blk_post_delay = 5;
   run_frames(1);
   video_thread_wait_idle();
   CHECK(thr->last_present_end == blk_vblank,
         "completed present must exclude the next-buffer wait");
   blk_zero_wait = true;
   run_frames(1);
   video_thread_wait_idle();
   CHECK(thr->last_present_end == blk_vblank,
         "completed present feedback must work without a measured wait");
   blk_post_delay = 0;
   blk_zero_wait = false;

   video_thread_wait_idle();
   set_driver(thr, blk_inner);
   set_poke(thr, blk_inner_poke);
   if (menu_was_up && !menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(3);
   settings->floats.video_refresh_rate           = saved_hz;
   settings->bools.video_threaded_display_pacing = saved_pacing;
   set_threaded_via_setting(false);

   if (failures == had)
      fprintf(stderr, "[pass] blocking-present lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: display pacing holds the runloop to the display's cadence     */
/*   With the null driver, core and render both take ~0, so the pacer  */
/*   should release each frame just under a period after the last one  */
/*   and nothing should be dropped: N frames take about N periods.     */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* Lane: display pacing on the display's vblank events                */
/*   With its setting on, vsync off, fullscreen and a driver whose    */
/*   present tears, the hold releases each frame on a vblank the      */
/*   display server counted, at the content's rate whatever the       */
/*   display's is. It stands aside wherever one of those is missing,  */
/*   and stands down when the vblanks stop or keep no fixed rate.     */
/* ------------------------------------------------------------------ */

static video_poke_interface_t        vblane_poke;
static const video_poke_interface_t *vblane_inner_poke;
static retro_atomic_int_t            vblane_immediate;
/* The display server's clock: a display at vblane_period from
 * vblane_origin, stopped at vblane_stop. The hold's thread only. */
static retro_time_t vblane_origin;
static retro_time_t vblane_period;
static retro_time_t vblane_stop;
/* stop as the next wait starts: no vblank comes for it */
static bool         vblane_stop_armed;
static unsigned     vblane_asks;
static unsigned     vblane_waits;

static bool vblane_present_immediate(void *data)
{
   (void)data;
   return retro_atomic_load_acquire_int(&vblane_immediate) != 0;
}

static unsigned vblane_count(retro_time_t now, retro_time_t *at)
{
   unsigned n;
   if (vblane_stop && now > vblane_stop)
      now = vblane_stop;
   n   = (unsigned)((now - vblane_origin) / vblane_period);
   *at = vblane_origin + (retro_time_t)n * vblane_period;
   return n + 1;
}

static unsigned vblane_wait(unsigned seen, unsigned timeout_us,
      retro_time_t *at)
{
   retro_time_t now = cpu_features_get_time_usec();
   retro_time_t end = now + timeout_us;
   unsigned n;
   if (vblane_stop_armed && timeout_us)
   {
      vblane_stop       = now;
      vblane_stop_armed = false;
   }
   n = vblane_count(now, at);
   vblane_asks++;
   if (n == seen && now < end)
      vblane_waits++;
   while (n == seen && now < end)
   {
      retro_time_t next = *at + vblane_period;
      if (next > end || (vblane_stop && next > vblane_stop))
         next = end;
      if (next - now > 2500)
         retro_sleep(1);
      now = cpu_features_get_time_usec();
      n   = vblane_count(now, at);
   }
   return n;
}

static void display_pacing_measure(float display_hz, unsigned n,
      float expect_fps, const char *what);

/* The hold as a driver just up has it */
static void vblane_reset(thread_video_t *thr, float stub_hz)
{
   thr->vblank_off  = 0;
   thr->vblank_held = 256;
   thr->vblank_late = 0;
   thr->vblank_due  = 0;
   vblane_origin    = cpu_features_get_time_usec();
   vblane_period    = (retro_time_t)(1000000.0f / stub_hz);
   vblane_stop      = 0;
   vblane_stop_armed = false;
   vblane_asks      = 0;
   vblane_waits     = 0;
}

static void lane_vblank_pacing(void)
{
   unsigned had                   = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   bool saved_pacing     = settings->bools.video_threaded_display_pacing;
   bool saved_vblank     = settings->bools.video_threaded_pacing_vblank;
   bool saved_fullscreen = settings->bools.video_fullscreen;
   bool saved_vrr        = settings->bools.vrr_runloop_enable;
   float saved_hz        = settings->floats.video_refresh_rate;
   unsigned (*saved_wait)(unsigned, unsigned, retro_time_t*);
   thread_video_t *thr;
   unsigned i;

   settings->bools.video_threaded_display_pacing = true;
   settings->bools.video_threaded_pacing_vblank  = true;
   settings->bools.video_fullscreen              = true;
   settings->bools.vrr_runloop_enable            = false;
   set_threaded_via_setting(true);
   run_frames(10);
   expect_wrapper(true, "vblank-pacing lane");
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(3);
   video_thread_wait_idle();

   thr = (thread_video_t*)video_st->data;
   CHECK(thr->nonblock, "vblank-pacing lane: the harness runs with vsync off");
   thr->driver->poke_interface(thr->driver_data, &vblane_inner_poke);
   vblane_poke                   = *vblane_inner_poke;
   vblane_poke.present_immediate = vblane_present_immediate;
   retro_atomic_store_release_int(&vblane_immediate, 1);
   set_poke(thr, &vblane_poke);
   saved_wait       = thr->vblank_wait;
   thr->vblank_wait = vblane_wait;

   /* On the display's vblanks, at the content's rate: 60 fps on 60 Hz,
    * on 120 Hz every other one, and on 144 Hz two and three in turn */
   {
      static const float hz[] = { 60.0f, 120.0f, 144.0f };
      for (i = 0; i < ARRAY_SIZE(hz); i++)
      {
         vblane_reset(thr, hz[i]);
         display_pacing_measure(hz[i], 60, 60.0f, "on vblank events");
         CHECK(vblane_waits >= 40,
               "vblank pacing at %.0f Hz: %u frames of 66 waited on a vblank",
               hz[i], vblane_waits);
         CHECK(!thr->vblank_off && thr->vblank_held == 256,
               "vblank pacing at %.0f Hz stood down (off %u, late %u)",
               hz[i], thr->vblank_off, thr->vblank_late);
      }
   }

   /* Content faster than the display is due between its vblanks: the
    * timer's to place */
   settings->floats.video_refresh_rate = 30.0f;
   run_frames(6);
   video_thread_wait_idle();
   run_frames(2);
   vblane_reset(thr, 30.0f);
   display_pacing_measure(30.0f, 30, 60.0f, "display slower than the content");
   CHECK(!vblane_asks, "display slower than the content: the vblank clock was asked %u times",
         vblane_asks);
   settings->floats.video_refresh_rate = saved_hz;

   /* A driver with no answer of its own - the GL drivers - leaves it
    * to its context */
   {
      bool (*saved_ctx)(void*) =
         video_st->current_video_context.present_immediate;
      set_poke(thr, vblane_inner_poke);
      CHECK(!vblane_inner_poke->present_immediate,
            "vblank pacing: the harness driver has a present_immediate of its own");
      video_thread_wait_idle();
      video_st->current_video_context.present_immediate =
         vblane_present_immediate;
      run_frames(3);
      video_thread_wait_idle();
      vblane_reset(thr, 60.0f);
      display_pacing_measure(60.0f, 30, 60.0f, "the context's present tears");
      CHECK(vblane_waits >= 20,
            "vblank pacing, the context's answer: %u frames of 36 waited on a vblank",
            vblane_waits);
      video_thread_wait_idle();
      video_st->current_video_context.present_immediate = saved_ctx;
      run_frames(3);
      video_thread_wait_idle();
      vblane_reset(thr, 60.0f);
      display_pacing_measure(60.0f, 30, 60.0f, "neither driver nor context says");
      CHECK(!vblane_asks,
            "vblank pacing, no answer: the vblank clock was asked %u times",
            vblane_asks);
      set_poke(thr, &vblane_poke);
      run_frames(3);
      video_thread_wait_idle();
   }

   /* Wherever a present does not go straight out, or the setting is
    * off, windowed, or a variable refresh rate is in use, the timer
    * paces and the vblank clock is not asked */
   for (i = 0; i < 4; i++)
   {
      static const char *const what[] = {
         "present waits", "setting off", "windowed", "variable refresh" };
      if (i == 0)
         retro_atomic_store_release_int(&vblane_immediate, 0);
      else if (i == 1)
         settings->bools.video_threaded_pacing_vblank = false;
      else if (i == 2)
         settings->bools.video_fullscreen             = false;
      else
         settings->bools.vrr_runloop_enable           = true;
      run_frames(3);
      video_thread_wait_idle();
      vblane_reset(thr, 60.0f);
      display_pacing_measure(60.0f, 30, 60.0f, what[i]);
      CHECK(!vblane_asks, "vblank pacing, %s: the vblank clock was asked %u times",
            what[i], vblane_asks);
      retro_atomic_store_release_int(&vblane_immediate, 1);
      settings->bools.video_threaded_pacing_vblank = true;
      settings->bools.video_fullscreen             = true;
      settings->bools.vrr_runloop_enable           = false;
   }
   run_frames(3);
   video_thread_wait_idle();

   /* KMS shows nothing but fullscreen, whatever the setting says */
   {
      enum rarch_display_type saved_type = video_driver_display_type_get();
      settings->bools.video_fullscreen   = false;
      video_driver_display_type_set(RARCH_DISPLAY_KMS);
      run_frames(3);
      video_thread_wait_idle();
      vblane_reset(thr, 60.0f);
      display_pacing_measure(60.0f, 30, 60.0f, "KMS, fullscreen off");
      CHECK(vblane_waits >= 20,
            "vblank pacing on KMS: %u frames of 36 waited on a vblank",
            vblane_waits);
      video_driver_display_type_set(saved_type);
      settings->bools.video_fullscreen   = true;
      run_frames(3);
      video_thread_wait_idle();
   }

   /* The vblanks stop - the display went to sleep: the wait is bounded,
    * the hold stands down and the timer keeps the rate. Stopped again
    * before it has held long, it stands down for good. */
   vblane_reset(thr, 60.0f);
   run_frames(10);
   vblane_stop_armed = true;
   display_pacing_measure(60.0f, 60, 60.0f, "vblanks stopped");
   CHECK(vblane_stop && thr->vblank_off && thr->vblank_off != ~0u,
         "vblanks stopped: the hold did not stand down (off %u)",
         thr->vblank_off);
   vblane_stop     = 0;
   thr->vblank_off = 0;
   run_frames(10);
   CHECK(!thr->vblank_off, "vblanks back: the hold did not take them (off %u)",
         thr->vblank_off);
   vblane_stop_armed = true;
   display_pacing_measure(60.0f, 30, 60.0f, "vblanks stopped again");
   CHECK(vblane_stop && thr->vblank_off == ~0u,
         "vblanks stopped twice: the hold is to stand down for good (off %u)",
         thr->vblank_off);

   /* Stopped before the hold asks - the display asleep all along - it
    * neither waits nor releases frames on a vblank long past */
   vblane_reset(thr, 60.0f);
   vblane_stop = vblane_origin;
   retro_sleep(100);
   display_pacing_measure(60.0f, 30, 60.0f, "vblanks long stopped");
   CHECK(!vblane_waits && thr->vblank_off != ~0u,
         "vblanks long stopped: %u waits, off %u", vblane_waits,
         thr->vblank_off);

   /* Vblanks that keep no fixed rate - a variable refresh rate, where
    * one comes only with a present: here 40 a second on what is said
    * to be a 120 Hz display, each inside the wait's bound and late
    * for its frame. The content's rate is kept by the timer once the
    * hold has stood down. */
   vblane_reset(thr, 40.0f);
   settings->floats.video_refresh_rate = 120.0f;
   run_frames(40);
   CHECK(thr->vblank_off,
         "vblanks off the display's grid: the hold did not stand down (late %u)",
         thr->vblank_late);
   display_pacing_measure(120.0f, 60, 60.0f, "vblanks off the grid");

   video_thread_wait_idle();
   thr->vblank_wait = saved_wait;
   vblane_reset(thr, 60.0f);
   set_poke(thr, vblane_inner_poke);
   run_frames(3);
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   settings->bools.video_threaded_display_pacing = saved_pacing;
   settings->bools.video_threaded_pacing_vblank  = saved_vblank;
   settings->bools.video_fullscreen              = saved_fullscreen;
   settings->bools.vrr_runloop_enable            = saved_vrr;
   settings->floats.video_refresh_rate           = saved_hz;
   if (failures == had)
      fprintf(stderr, "[pass] vblank-pacing lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: display pacing before the first present                      */
/*   With vsync off the present holds nothing, and until the video    */
/*   thread's first completion the hold has no period from it: the    */
/*   core ran every frame it could, thousands before a driver was up. */
/* ------------------------------------------------------------------ */

static video_driver_t        fplane_driver;
static const video_driver_t *fplane_inner;
static geometry_gate_t       fplane_gate;

static bool fplane_frame(void *data, const void *frame, unsigned dims,
      uint64_t frame_count, unsigned pitch, const char *msg,
      video_frame_info_t *video_info)
{
   /* the first frame, still being drawn */
   if (!retro_atomic_load_acquire_int(&fplane_gate.done))
      geometry_park(&fplane_gate);
   return fplane_inner->frame(data, frame, dims, frame_count, pitch,
         msg, video_info);
}

static void lane_first_present_hold(void)
{
   unsigned had                   = failures;
   const unsigned n               = 30;
   int flags                      = DRIVER_VIDEO_MASK | DRIVER_INPUT_MASK;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   bool saved_pacing = settings->bools.video_threaded_display_pacing;
   retro_time_t t0, took, expect;
   thread_video_t *thr;

   settings->bools.video_threaded_display_pacing = true;
   set_threaded_via_setting(true);
   run_frames(10);
   expect_wrapper(true, "first-present lane");
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(3);

   /* A driver just made, its first frame not out yet */
   command_event(CMD_EVENT_REINIT, &flags);
   thr = (thread_video_t*)video_st->data;
   memset(&fplane_gate, 0, sizeof(fplane_gate));
   retro_eventcount_init(&fplane_gate.event);
   fplane_inner        = thr->driver;
   fplane_driver       = *thr->driver;
   fplane_driver.frame = fplane_frame;
   set_driver(thr, &fplane_driver);

   t0     = cpu_features_get_time_usec();
   run_frames(n);
   took   = cpu_features_get_time_usec() - t0;
   expect = (retro_time_t)n * 1000000 / 60;
   CHECK(retro_atomic_load_acquire_int(&fplane_gate.held),
         "first-present lane: no frame reached the driver");
   CHECK(took > expect * 3 / 4,
         "before the first present the hold did not hold: %u frames in %.1f ms, expected ~%.1f",
         n, took / 1000.0, expect / 1000.0);
   CHECK(took < expect * 3 / 2,
         "before the first present the runloop stalled: %u frames in %.1f ms, expected ~%.1f",
         n, took / 1000.0, expect / 1000.0);
   fprintf(stderr, "   before the first present: %u frames in %.1f ms\n",
         n, took / 1000.0);

   retro_atomic_store_release_int(&fplane_gate.done, 1);
   retro_eventcount_notify(&fplane_gate.event);
   video_thread_wait_idle();
   set_driver(thr, fplane_inner);
   retro_eventcount_free(&fplane_gate.event);
   run_frames(3);

   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   settings->bools.video_threaded_display_pacing = saved_pacing;
   if (failures == had)
      fprintf(stderr, "[pass] first-present hold lane\n");
}

/* One measurement of the hold: n core frames with the display at
 * display_hz and the core at its own 60. The hold must pace to the
 * core's period on the display's grid: at 120 Hz a 60 fps core is due
 * every other vblank, and a hold that released it every vblank ran it
 * at four times speed on a real 120 Hz panel. */
static void display_pacing_measure(float display_hz, unsigned n,
      float expect_fps, const char *what)
{
   settings_t *settings = config_get_ptr();
   thread_video_t *thr  = (thread_video_t*)video_state_get_ptr()->data;
   retro_time_t t0, took, expect;
   unsigned dropped_before, dropped_after;
   float saved = settings->floats.video_refresh_rate;

   settings->floats.video_refresh_rate = display_hz;
   run_frames(6);
   video_thread_wait_idle();
   dropped_before = thr->miss_count;
   t0 = cpu_features_get_time_usec();
   run_frames(n);
   took = cpu_features_get_time_usec() - t0;
   video_thread_wait_idle();
   dropped_after = thr->miss_count;
   settings->floats.video_refresh_rate = saved;

   expect = (retro_time_t)(1000000.0 * n / expect_fps);
   CHECK(took > expect * 3 / 4,
         "display pacing, %s at %.0f Hz, did not hold the runloop: %u frames in %.1f ms, expected ~%.1f",
         what, display_hz, n, took / 1000.0, expect / 1000.0);
   CHECK(took < expect * 3 / 2,
         "display pacing, %s at %.0f Hz, held the runloop too long: %u frames in %.1f ms, expected ~%.1f",
         what, display_hz, n, took / 1000.0, expect / 1000.0);
   CHECK(dropped_after - dropped_before <= 2,
         "display pacing, %s at %.0f Hz, dropped %u frames", what, display_hz,
         dropped_after - dropped_before);
   fprintf(stderr, "   display pacing, %s at %.0f Hz: %u frames in %.1f ms\n",
         what, display_hz, n, took / 1000.0);
}

static void lane_display_pacing(void)
{
   unsigned had = failures;
   settings_t *settings = config_get_ptr();
   bool saved_pacing = settings->bools.video_threaded_display_pacing;

   settings->bools.video_threaded_display_pacing = true;
   set_threaded_via_setting(true);
   run_frames(10);
   expect_wrapper(true, "display-pacing lane");
   /* The hold is for gameplay: it stands down while the menu is up,
    * where the command drain already serialises, and the menu driver
    * re-enables its texture every iteration it is alive. Close it for
    * the measurement. Until the runloop's gap limiter was told to stay
    * out under display pacing, the limiter paced these frames and this
    * lane passed without the hold ever running. */
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   CHECK(!menu_is_up(), "display-pacing lane: menu still up");
   run_frames(3);
   video_thread_wait_idle();

   /* The core is 60 fps whatever the display does. */
   display_pacing_measure(60.0f, 60, 60.0f, "content");
   display_pacing_measure(120.0f, 60, 60.0f, "content");

   /* Back to the menu for the lanes that follow - and the menu is
    * paced too, to the display's rate: with the gap limiter standing
    * aside for display pacing, the hold is the only thing between the
    * menu and running unthrottled. */
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   CHECK(menu_is_up(), "display-pacing lane: menu did not reopen");
#ifdef HAVE_MENU
   /* A core running under the menu is still content and keeps the
    * content's period; at the display's it ran at twice the speed on
    * a 120 Hz panel. At Menu Frame Rate 'Content Rate' the menu goes at
    * the core's pace; at 'Display Rate' the menu's frames go out at
    * the display's rate and the core keeps its own clock behind them,
    * so it runs on half of them at 120 Hz. */
   {
      bool saved_pause      = settings->bools.menu_pause_libretro;
      unsigned saved_rate   = settings->uints.menu_frame_rate;
      dylib_t lib           = runloop_state_get_ptr()->lib_handle;
      unsigned (*core_runs)(void) = lib
         ? (unsigned (*)(void))dylib_proc(lib, "harness_core_runs") : NULL;
      unsigned before;

      settings->bools.menu_pause_libretro = false;

      settings->uints.menu_frame_rate = MENU_FRAME_RATE_CONTENT;
      display_pacing_measure(120.0f, 60, 60.0f,
            "menu at content rate, core running");

      settings->uints.menu_frame_rate = MENU_FRAME_RATE_DISPLAY;
      CHECK(core_runs != NULL, "display-pacing lane: harness core has no run count");
      before = core_runs ? core_runs() : 0;
      display_pacing_measure(120.0f, 120, 120.0f,
            "menu at display rate, core running");
      if (core_runs)
      {
         /* 120 menu frames at 120 Hz is a second, with the six settle
          * frames before it: the core's 60 a second, give or take the
          * frames either side of the window */
         unsigned ran = core_runs() - before;
         CHECK(ran >= 50 && ran <= 75,
               "menu at display rate: the core ran %u times in 126 menu "
               "frames at 120 Hz, not ~63", ran);
      }

      /* The menu over a paused core: at 'Content Rate' the hold is
       * the one clock holding it to the content's period - the frame
       * limiter's timer stands aside for it, as two clocks at nearly
       * the same period beat - and at 'Display Rate' it runs at the
       * display's. */
      settings->bools.menu_pause_libretro = true;
      settings->uints.menu_frame_rate     = MENU_FRAME_RATE_CONTENT;
      display_pacing_measure(120.0f, 60, 60.0f,
            "menu at content rate, core paused");
      settings->uints.menu_frame_rate     = MENU_FRAME_RATE_DISPLAY;
      display_pacing_measure(120.0f, 120, 120.0f,
            "menu at display rate, core paused");

      settings->uints.menu_frame_rate     = saved_rate;
      settings->bools.menu_pause_libretro = saved_pause;
   }
   /* The quick menu over a paused core is the common case, and takes
    * a different path through the runloop: the cached frame, with no
    * core run before it. */
   {
      bool saved_pause = settings->bools.menu_pause_libretro;
      settings->bools.menu_pause_libretro = true;
      display_pacing_measure(120.0f, 60, 120.0f, "menu, core paused");
      settings->bools.menu_pause_libretro = saved_pause;
   }
#endif
   /* Pacing is still on here, so the snapshot's pacing bit and the core
    * and render times it carries are all non-trivial. */
   stats_snapshot_check("display-pacing lane");
   settings->bools.video_threaded_display_pacing = saved_pacing;

   if (failures == had)
      fprintf(stderr, "[pass] display-pacing lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: display pacing must not latch behind a queued frame            */
/*   A driver that presents like a vsynced two-deep swapchain: a frame  */
/*   goes out on the next vblank after the one before it, and a third   */
/*   frame in flight blocks until the first has gone out. Run the loop  */
/*   unpaced for a moment so a frame queues behind another, then turn   */
/*   the hold on: latency must come back under a period and a half and  */
/*   stay there, and the reserve must not grow to a whole period.       */
/* ------------------------------------------------------------------ */

static video_driver_t                vslane_driver;
static const video_driver_t         *vslane_inner;
static video_poke_interface_t        vslane_poke;
static const video_poke_interface_t *vslane_inner_poke;
static retro_time_t                  vslane_period;
static retro_time_t                  vslane_base;      /* vblank grid */
static retro_time_t                  vslane_next_slot; /* next free vblank */
static retro_time_t                  vslane_last_out;  /* last vblank a frame went out on */
static unsigned                      vslane_presents;

static retro_time_t vslane_grid_after(retro_time_t t)
{
   retro_time_t k = (t - vslane_base) / vslane_period + 1;
   return vslane_base + k * vslane_period;
}

static bool vslane_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   retro_time_t now  = cpu_features_get_time_usec();
   retro_time_t slot = vslane_grid_after(now);
   if (slot < vslane_next_slot)
      slot = vslane_next_slot;
   /* Two in flight: this one waits until the earlier has gone out */
   if (slot - now > vslane_period)
   {
      retro_sleep((unsigned)((slot - vslane_period - now) / 1000));
      now = cpu_features_get_time_usec();
      while (now < slot - vslane_period)
         now = cpu_features_get_time_usec();
   }
   vslane_next_slot = slot + vslane_period;
   vslane_last_out  = slot;
   vslane_presents++;
   return vslane_inner->frame(data, frame, dims, frame_count,
         pitch, msg, video_info);
}

static retro_time_t vslane_last_present(void *data)
{
   retro_time_t now = cpu_features_get_time_usec();
   (void)data;
   /* The last vblank that has passed */
   return vslane_last_out <= now ? vslane_last_out
      : vslane_last_out - vslane_period;
}

static void lane_pacing_queue_drain(void)
{
   unsigned had = failures;
   settings_t *settings = config_get_ptr();
   thread_video_t *thr;
   bool  saved_pacing  = settings->bools.video_threaded_display_pacing;
   bool  saved_ask     = settings->bools.video_present_timing_from_display;
   float saved_refresh = settings->floats.video_refresh_rate;
   retro_time_t avg, worst, render;
   bool from_display;
   unsigned latched = 0, settled = 0, i;
   unsigned hits0, misses0, presents0, hits, misses, presents;
   uint64_t frames0, frames;

   /* Display at the core's own 60 Hz: one content frame per vblank */
   settings->floats.video_refresh_rate               = 60.0f;
   settings->bools.video_present_timing_from_display = true;
   settings->bools.video_threaded_display_pacing     = false;
   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "pacing-drain lane");
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   CHECK(!menu_is_up(), "pacing-drain lane: menu still up");
   run_frames(3);
   video_thread_wait_idle();

   thr               = (thread_video_t*)video_state_get_ptr()->data;
   vslane_period     = 1000000 / 60;
   vslane_base       = cpu_features_get_time_usec();
   vslane_next_slot  = vslane_base;
   vslane_last_out   = vslane_base;
   vslane_inner      = thr->driver;
   vslane_driver     = *thr->driver;
   vslane_driver.frame = vslane_frame;
   vslane_inner_poke = thr->poke;
   vslane_poke       = *thr->poke;
   vslane_poke.get_last_present_time = vslane_last_present;
   set_driver(thr, &vslane_driver);
   set_poke(thr, &vslane_poke);
   hits0     = thr->hit_count;
   misses0   = thr->miss_count;
   presents0 = vslane_presents;
   frames0   = core_frames();

   /* Unpaced, the loop runs ahead of the display and a frame queues
    * behind another: every swap now waits a vblank. */
   run_frames(12);
   video_thread_wait_idle();

   /* The hold comes on with the queue full. It must drain the queue
    * and settle with the frame going out on its own vblank. */
   settings->bools.video_threaded_display_pacing = true;
   for (i = 0; i < 90; i++)
   {
      run_frames(1);
      video_thread_latency_stats(&avg, &worst, &from_display);
      { bool p; retro_time_t c; video_thread_pacing_stats(&p, &c, &render); }
      if (i >= 30)
      {
         if (avg >= vslane_period * 3 / 2)
            latched++;
         else
            settled++;
      }
   }
   video_thread_wait_idle();
   video_thread_latency_stats(&avg, &worst, &from_display);
   { bool p; retro_time_t c; video_thread_pacing_stats(&p, &c, &render); }
   CHECK(settled > latched,
         "pacing-drain lane: latched behind the queued frame: %u of %u "
         "frames at %.1f ms latency, render reserve %.1f ms",
         latched, latched + settled, avg / 1000.0, render / 1000.0);
   /* Every frame reached the display, but for the ones the wrapper
    * replaced in the ring because the display was late - with vsync
    * off that is its job, and a busy machine makes the display late
    * on its own schedule.  Counted, not timed: each push either took
    * a free slot (a hit, drawn) or replaced an undrawn frame (a miss,
    * one frame lost). */
   hits     = thr->hit_count  - hits0;
   misses   = thr->miss_count - misses0;
   presents = vslane_presents - presents0;
   frames   = core_frames()   - frames0;
   CHECK(hits + misses == frames,
         "pacing-drain lane: %u of %llu frames reached the wrapper",
         hits + misses, (unsigned long long)frames);
   CHECK(presents == hits,
         "pacing-drain lane: the vsync driver saw %u presents of %u frames "
         "the wrapper kept (%u replaced)", presents, hits, misses);
   /* The statistics overlay's Pushed line reads the same count. */
   {
      video_thread_handoff_stats_t ho;
      CHECK(video_thread_get_handoff_stats(&ho) && ho.pushed == thr->hit_count,
            "pacing-drain lane: handoff stats report %u pushed, wrapper %u",
            ho.pushed, thr->hit_count);
   }
   CHECK(render < vslane_period / 2,
         "pacing-drain lane: render reserve grew to %.1f ms of a %.1f ms period",
         render / 1000.0, vslane_period / 1000.0);
   /* The input's age: how old the input a presented frame was made
    * from is, poll to present. Polls are stamped only while the
    * statistics are shown, so there is no figure before that, there
    * is one while they are, and it goes again after. It starts at the
    * poll, which is before the handover the latency starts at, and the
    * worst is no better than the average. */
   {
      retro_time_t in_avg = 0, in_max = 0;
      bool before, during, after;

      before = video_thread_input_age_stats(&in_avg, &in_max);
      settings->bools.video_statistics_show = true;
      run_frames(40);
      video_thread_wait_idle();
      during = video_thread_input_age_stats(&in_avg, &in_max);
      video_thread_latency_stats(&avg, &worst, &from_display);
      CHECK(!before, "input-age lane: a figure with the statistics off");
      CHECK(during && in_avg > 0 && in_avg < 1000000 && in_max >= in_avg,
            "input-age lane: with the statistics on: %s, %.2f ms, worst %.2f ms",
            during ? "a figure" : "no figure", in_avg / 1000.0, in_max / 1000.0);
      CHECK(!during || in_avg + avg / 4 >= avg,
            "input-age lane: %.2f ms from the poll, yet %.2f ms from the handover",
            in_avg / 1000.0, avg / 1000.0);
      fprintf(stderr, "   input age: %.2f ms poll to present (worst %.2f), latency %.2f ms\n",
            in_avg / 1000.0, in_max / 1000.0, avg / 1000.0);
      settings->bools.video_statistics_show = false;
      run_frames(4);
      video_thread_wait_idle();
      after = video_thread_input_age_stats(&in_avg, &in_max);
      CHECK(!after, "input-age lane: a figure left after the statistics went off");
   }
   fprintf(stderr, "   pacing drain: latency %.1f ms, render reserve %.1f ms, %u/%u settled, %u presents, %u replaced\n",
         avg / 1000.0, render / 1000.0, settled, settled + latched, presents, misses);

   set_driver(thr, vslane_inner);
   set_poke(thr, vslane_inner_poke);
   settings->bools.video_threaded_display_pacing     = saved_pacing;
   settings->bools.video_present_timing_from_display = saved_ask;
   settings->floats.video_refresh_rate               = saved_refresh;
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   set_threaded_via_setting(false);

   if (failures == had)
      fprintf(stderr, "[pass] pacing-drain lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: a frame due every other vblank is not a queued one            */
/*   A presenter on a 120 Hz vblank grid with the core at 60 fps, whose */
/*   render alternates 2 and 7 ms, as a hardware core's does when the   */
/*   video thread waits out the frame's GPU work before presenting.     */
/*   A frame is due every other vblank; from its push to the vblank it  */
/*   goes out on is a render plus up to a vblank, which against the     */
/*   display's period and a half reads as queued behind another, and    */
/*   the hold then skips a content period to drain a queue that is not  */
/*   there. Against the content's period nothing is drained, and the    */
/*   core keeps its 60 frames a second.                                 */
/* ------------------------------------------------------------------ */

static video_driver_t                rvlane_driver;
static const video_driver_t         *rvlane_inner;
static video_poke_interface_t        rvlane_poke;
static const video_poke_interface_t *rvlane_inner_poke;
static retro_time_t                  rvlane_period;
static retro_time_t                  rvlane_base;
static retro_time_t                  rvlane_last_out;
static unsigned                      rvlane_presents;
/* The vblank each new content frame went out on, while logging */
#define RVLANE_LOG_MAX 128
static retro_time_t                  rvlane_log[RVLANE_LOG_MAX];
static uint64_t                      rvlane_log_frame[RVLANE_LOG_MAX];
static unsigned                      rvlane_log_n;
static bool                          rvlane_logging;
static uint64_t                      rvlane_log_count;

static retro_time_t rvlane_grid_after(retro_time_t t)
{
   retro_time_t k = (t - rvlane_base) / rvlane_period + 1;
   return rvlane_base + k * rvlane_period;
}

static bool rvlane_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   retro_time_t in   = cpu_features_get_time_usec();
   /* The render: short, then long, as the GPU frame varies. Slept to
    * a millisecond short and spun the rest, so a sleep's granularity
    * is not the variance measured. */
   retro_time_t took = (rvlane_presents & 1) ? 7000 : 2000;
   retro_time_t now  = in;
   retro_time_t slot;
   if (took > 1500)
      retro_sleep((unsigned)((took - 1000) / 1000));
   now = cpu_features_get_time_usec();
   while (now < in + took)
      now = cpu_features_get_time_usec();
   /* Out on the first vblank after the render, as a vsynced present */
   slot = rvlane_grid_after(now);
   if (slot <= rvlane_last_out)
      slot = rvlane_last_out + rvlane_period;
   rvlane_last_out = slot;
   rvlane_presents++;
   if (     rvlane_logging && frame_count != rvlane_log_count
         && rvlane_log_n < RVLANE_LOG_MAX)
   {
      rvlane_log_frame[rvlane_log_n] = frame_count;
      rvlane_log[rvlane_log_n++]     = slot;
      rvlane_log_count               = frame_count;
   }
   return rvlane_inner->frame(data, frame, dims, frame_count,
         pitch, msg, video_info);
}

static retro_time_t rvlane_last_present(void *data)
{
   retro_time_t now = cpu_features_get_time_usec();
   (void)data;
   return rvlane_last_out <= now ? rvlane_last_out
      : rvlane_last_out - rvlane_period;
}

static void lane_pacing_fast_display(void)
{
   unsigned had = failures;
   settings_t *settings = config_get_ptr();
   thread_video_t *thr;
   bool  saved_pacing  = settings->bools.video_threaded_display_pacing;
   bool  saved_ask     = settings->bools.video_present_timing_from_display;
   float saved_refresh = settings->floats.video_refresh_rate;
   unsigned drains_before, drains;
   uint64_t frames_before;
   retro_time_t t0, took;
   double fps;
   unsigned n, intervals = 0, on_cadence = 0;

   /* Display at twice the core's rate: a content frame every other vblank */
   settings->floats.video_refresh_rate               = 120.0f;
   settings->bools.video_present_timing_from_display = true;
   settings->bools.video_threaded_display_pacing     = true;
   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "fast-display lane");
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   CHECK(!menu_is_up(), "fast-display lane: menu still up");
   run_frames(3);
   video_thread_wait_idle();

   thr                 = (thread_video_t*)video_state_get_ptr()->data;
   rvlane_period       = 1000000 / 120;
   rvlane_base         = cpu_features_get_time_usec();
   rvlane_last_out     = rvlane_base;
   rvlane_presents     = 0;
   rvlane_inner        = thr->driver;
   rvlane_driver       = *thr->driver;
   rvlane_driver.frame = rvlane_frame;
   rvlane_inner_poke   = thr->poke;
   rvlane_poke         = *thr->poke;
   rvlane_poke.get_last_present_time = rvlane_last_present;
   set_driver(thr, &rvlane_driver);
   set_poke(thr, &rvlane_poke);

   /* Let the hold settle on the measured times, then count. */
   run_frames(60);
   video_thread_wait_idle();
   drains_before = thr->handoff.drains;   /* the worker is idle */
   frames_before = core_frames();
   rvlane_log_n     = 0;
   rvlane_log_count = 0;
   rvlane_logging   = true;
   t0 = cpu_features_get_time_usec();
   run_frames(120);
   took = cpu_features_get_time_usec() - t0;
   video_thread_wait_idle();
   rvlane_logging   = false;
   /* Content frames are due every other vblank.  The render here
    * alternates short and long, and a long one misses its vblank and
    * goes out on the next: one interval of three, the next of one.
    * Two intervals together always make four. */
   for (n = 2; n < rvlane_log_n; n++)
   {
      retro_time_t gap;
      if (rvlane_log_frame[n] != rvlane_log_frame[n - 2] + 2)
         continue;
      gap = rvlane_log[n] - rvlane_log[n - 2];
      intervals++;
      if ((gap + rvlane_period / 2) / rvlane_period == 4)
         on_cadence++;
   }
   drains = thr->handoff.drains - drains_before;   /* idle again */
   fps = took > 0 ? (double)(core_frames() - frames_before) * 1000000.0 / (double)took : 0.0;

   /* Counted, not timed.  The render and its wait for the vblank
    * mistaken for a queue drain every fifth frame (the cooldown's
    * ceiling), 24 of 120; a machine that stalls both threads makes a
    * frame late for real and drains once per stall. */
   CHECK(drains <= 6,
         "fast-display lane: %u drains over 120 frames due every other vblank "
         "(%.1f fps, render reserve %.1f ms)",
         drains, fps, thr->render_time / 1000.0);
   /* A hold too long spaces frames wider, one that releases early
    * closer; either moves every pair, where a stall moves a few. */
   CHECK(intervals >= 60 && on_cadence * 4 >= intervals * 3,
         "fast-display lane: %u of %u frames went out four vblanks after the "
         "one two before (%.1f fps)", on_cadence, intervals, fps);
   fprintf(stderr, "   fast display: %u drains of 120, %u/%u on cadence, %.1f fps, render reserve %.1f ms, %u presents\n",
         drains, on_cadence, intervals, fps, thr->render_time / 1000.0, rvlane_presents);

   set_driver(thr, rvlane_inner);
   set_poke(thr, rvlane_inner_poke);
   settings->bools.video_threaded_display_pacing     = saved_pacing;
   settings->bools.video_present_timing_from_display = saved_ask;
   settings->floats.video_refresh_rate               = saved_refresh;
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   set_threaded_via_setting(false);

   if (failures == had)
      fprintf(stderr, "[pass] fast-display lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: no catch-up after a stall                                     */
/* ------------------------------------------------------------------ */

/* The hold measures from the vblank the video thread expected when it
 * last presented.  After the loop has stalled that vblank has passed,
 * and a hold measured from it released every frame at once: the core
 * ran at the display's rate, a 60 fps game at 120 on this display,
 * until the presenter caught up.  Counted on the display's grid, not
 * timed: content frames are due two vblanks apart, so the frames from
 * the first shown to the last must span twice as many vblanks as the
 * frame counter advanced.  A frame the wrapper replaced (vsync off)
 * still counts: it was due all the same.  Ten vblanks are allowed
 * for the restart: the first frame is pushed before any hold has run,
 * and the restart costs about four here.  Lateness after that only
 * widens the span.  The catch-up fell short by thirty to sixty. */
static void lane_pacing_after_stall(void)
{
   unsigned had = failures;
   settings_t *settings = config_get_ptr();
   thread_video_t *thr;
   bool  saved_pacing  = settings->bools.video_threaded_display_pacing;
   bool  saved_ask     = settings->bools.video_present_timing_from_display;
   float saved_refresh = settings->floats.video_refresh_rate;
   unsigned frames     = 60;
   retro_time_t span;
   unsigned vblanks, want, advanced;

   settings->floats.video_refresh_rate               = 120.0f;
   settings->bools.video_present_timing_from_display = true;
   settings->bools.video_threaded_display_pacing     = true;
   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "after-stall lane");
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   CHECK(!menu_is_up(), "after-stall lane: menu still up");
   run_frames(3);
   video_thread_wait_idle();

   thr                 = (thread_video_t*)video_state_get_ptr()->data;
   rvlane_period       = 1000000 / 120;
   rvlane_base         = cpu_features_get_time_usec();
   rvlane_last_out     = rvlane_base;
   rvlane_presents     = 0;
   rvlane_inner        = thr->driver;
   rvlane_driver       = *thr->driver;
   rvlane_driver.frame = rvlane_frame;
   rvlane_inner_poke   = thr->poke;
   rvlane_poke         = *thr->poke;
   rvlane_poke.get_last_present_time = rvlane_last_present;
   set_driver(thr, &rvlane_driver);
   set_poke(thr, &rvlane_poke);

   run_frames(60);
   video_thread_wait_idle();

   /* The loop stalls, as a descheduled process does, then resumes. */
   retro_sleep(300);
   rvlane_log_n     = 0;
   rvlane_log_count = 0;
   rvlane_logging   = true;
   run_frames(frames);
   video_thread_wait_idle();
   rvlane_logging   = false;

   CHECK(rvlane_log_n >= frames / 2, "after-stall lane: %u of %u frames presented",
         rvlane_log_n, frames);
   if (rvlane_log_n > 1)
   {
      advanced = (unsigned)(rvlane_log_frame[rvlane_log_n - 1] - rvlane_log_frame[0]);
      span     = rvlane_log[rvlane_log_n - 1] - rvlane_log[0];
      vblanks  = (unsigned)((span + rvlane_period / 2) / rvlane_period);
      want     = 2 * advanced;
      CHECK(vblanks + 10 >= want,
            "after-stall lane: %u frames went out over %u vblanks, not %u: "
            "the core caught up at the display's rate",
            advanced, vblanks, want);
      fprintf(stderr, "   after stall: %u frames over %u vblanks (%u due), %u shown\n",
            advanced, vblanks, want, rvlane_log_n);
   }

   set_driver(thr, rvlane_inner);
   set_poke(thr, rvlane_inner_poke);
   settings->bools.video_threaded_display_pacing     = saved_pacing;
   settings->bools.video_present_timing_from_display = saved_ask;
   settings->floats.video_refresh_rate               = saved_refresh;
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   set_threaded_via_setting(false);

   if (failures == had)
      fprintf(stderr, "[pass] after-stall lane\n");
}


/* ------------------------------------------------------------------ */
/* Lane: the paced loop keeps the content's rate                       */
/*   Frames counted over two seconds under display pacing, for every   */
/*   pairing of content and display rate that ships, with and without  */
/*   the driver reporting when its presents reach the display (vsync   */
/*   off reports nothing, and the hold lays its own grid from the      */
/*   clock).  The render takes 0.6-2.1 ms, varying frame to frame.     */
/*   The loop must hold within 2% of the rate it is due at: a hold     */
/*   that picks a vblank one past the frame's due time sleeps out a    */
/*   whole period, and a 120 fps core on a 120 Hz display then runs    */
/*   at 103.  The core takes 1.3 ms a frame: the hold's cap counts     */
/*   from the push, so a core that takes nothing hides a hold that     */
/*   sleeps out a whole period.  Rate is the count over the window,    */
/*   not per-frame timing, and each case gets three tries: a busy      */
/*   runner costs a try, a hold that misses its slot fails all three.  */
/* ------------------------------------------------------------------ */

static video_driver_t                prlane_driver;
static const video_driver_t         *prlane_inner;
static video_poke_interface_t        prlane_poke;
static const video_poke_interface_t *prlane_inner_poke;
static retro_time_t                  prlane_period;   /* the panel's real period */
static retro_time_t                  prlane_base;
static retro_time_t                  prlane_last_out;
static unsigned                      prlane_seed;

static bool prlane_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   retro_time_t now  = cpu_features_get_time_usec();
   retro_time_t done;
   prlane_seed = prlane_seed * 1103515245u + 12345u;
   /* 0.6 ms, plus up to 1.5 ms more on some frames */
   done = now + 600 + ((prlane_seed >> 16) % 4 == 0
         ? (retro_time_t)((prlane_seed >> 8) % 1500) : 0);
   while (cpu_features_get_time_usec() < done) { }
   /* Vsync off: out on the next scanout, the present does not wait */
   now = cpu_features_get_time_usec();
   prlane_last_out = prlane_base
      + ((now - prlane_base) / prlane_period + 1) * prlane_period;
   return prlane_inner->frame(data, frame, dims, frame_count,
         pitch, msg, video_info);
}

static retro_time_t prlane_last_present(void *data)
{
   retro_time_t now = cpu_features_get_time_usec();
   (void)data;
   return prlane_last_out <= now ? prlane_last_out
      : prlane_last_out - prlane_period;
}

/* The paced rate, from the gaps between the core's frames. A gap of two
 * periods or more is the box taking the CPU away (a busy CI runner),
 * which no pacing can make up; it is left out with its frames, and
 * counted in @stalls. Every hold pattern a case has (120 on 144 is one
 * or two panel periods) stays under it, so a wrong period still shows. */
static double pacing_rate_measure(thread_video_t *thr, float display_hz,
      double panel_hz, double content_fps, bool timestamps,
      unsigned *stalls)
{
   settings_t *settings = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   /* Half a second settles, half a second measures: a 2% bound needs no
    * longer, and a miss is measured again */
   unsigned n = (unsigned)(content_fps * 0.5);
   retro_time_t stall_us = (retro_time_t)(2000000.0 / content_fps);
   retro_time_t took     = 0;
   uint64_t frames       = 0;
   uint64_t f_last;
   retro_time_t t_last;
   unsigned i;

   /* The fake driver reads the panel's timing on the video thread:
    * changed only with that thread idle, as the frame handed over next
    * orders it after these writes. */
   video_thread_wait_idle();
   settings->floats.video_refresh_rate               = display_hz;
   settings->bools.video_present_timing_from_display = timestamps;
   video_st->av_info.timing.fps                      = content_fps;
   prlane_period     = (retro_time_t)(1000000.0 / panel_hz);
   prlane_base       = cpu_features_get_time_usec();
   prlane_last_out   = prlane_base;
   prlane_poke.get_last_present_time = timestamps ? prlane_last_present : NULL;
   set_poke(thr, &prlane_poke);
   /* Settle: the period, render and core estimates */
   run_frames(n);
   video_thread_wait_idle();
   *stalls = 0;
   f_last  = core_frames();
   t_last  = cpu_features_get_time_usec();
   for (i = 0; i < n; i++)
   {
      uint64_t f;
      retro_time_t t, gap;
      run_frames(1);
      f   = core_frames();
      t   = cpu_features_get_time_usec();
      gap = t - t_last;
      if (f == f_last)
         continue;
      if (gap >= stall_us * (retro_time_t)(f - f_last))
         (*stalls)++;
      else
      {
         took   += gap;
         frames += f - f_last;
      }
      f_last = f;
      t_last = t;
   }
   return took > 0 ? (double)frames * 1000000.0 / (double)took : 0.0;
}

/* Frame time sampled from the display, from a driver whose reports of
 * its presents come late and several at a time, as a device's own
 * presentation timing does: every third frame brings none and the next
 * one two frames' worth. Such a driver says which frame a report is
 * of, and each sample is the display's time for one frame whatever the
 * number of frames between two reports. */
static retro_time_t dftlane_at;
static uint32_t dftlane_frame;

static retro_time_t dftlane_last_present(void *data)
{
   (void)data;
   return dftlane_at;
}

static uint32_t dftlane_last_frame(void *data)
{
   (void)data;
   return dftlane_frame;
}

static void lane_display_frame_time(void)
{
   static video_poke_interface_t poke;
   unsigned had                         = failures;
   settings_t *settings                 = config_get_ptr();
   video_driver_state_t *video_st       = video_state_get_ptr();
   const video_poke_interface_t *saved  = NULL;
   bool saved_sample                    =
      settings->bools.video_frame_time_sample_from_display;
   bool saved_gated                     =
      settings->bools.video_frame_time_sample_gated;
   const retro_time_t period            = 16667;
   unsigned n, sampled = 0, exact = 0;
   retro_time_t worst                   = 0;

   set_threaded_via_setting(false);
   run_frames(3);
   expect_wrapper(false, "display frame time lane");
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   CHECK(!menu_is_up(), "display frame time lane: menu still up");
   run_frames(8);

   video_st = video_state_get_ptr();
   saved    = video_st->poke;
   if (saved)
      poke  = *saved;
   else
      memset(&poke, 0, sizeof(poke));
   poke.get_last_present_time  = dftlane_last_present;
   poke.get_last_present_frame = dftlane_last_frame;
   dftlane_at                  = 0;
   dftlane_frame               = 0;
   video_st->poke              = &poke;
   settings->bools.video_frame_time_sample_from_display = true;
   settings->bools.video_frame_time_sample_gated        = false;

   for (n = 1; n <= 90; n++)
   {
      /* The report of the frame two back, but none on every third */
      if (n > 2 && n % 3)
      {
         dftlane_frame = n - 2;
         dftlane_at    = 1000000 + (retro_time_t)dftlane_frame * period;
      }
      run_frames(1);
      if (video_st->frame_time_from_display)
      {
         retro_time_t sample = video_st->frame_time_samples[
            (video_st->frame_time_count - 1)
               & (MEASURE_FRAME_TIME_SAMPLES_COUNT - 1)];
         sampled++;
         if (sample == period)
            exact++;
         else
            worst = sample;
      }
   }

   video_st->poke = saved;
   settings->bools.video_frame_time_sample_from_display = saved_sample;
   settings->bools.video_frame_time_sample_gated        = saved_gated;
   run_frames(2);

   CHECK(sampled >= 50 && exact == sampled,
         "display frame time lane: %u of %u samples from the display were "
         "one frame's %ld us (one was %ld)", exact, sampled,
         (long)period, (long)worst);
   fprintf(stderr, "   display frame time: %u samples from reports up to two "
         "frames apart, %u of them %ld us\n", sampled, exact, (long)period);
   if (failures == had)
      fprintf(stderr, "[pass] display frame time lane\n");
}

static void lane_pacing_rate(void)
{
   static const struct
   {
      float  display_hz;  /* what the driver reports */
      double panel_hz;    /* what the panel runs at */
      double content_fps;
      double expect;
   } cases[] = {
      { 120.0f, 120.0,   120.0, 120.0 },
      { 120.0f, 119.982, 120.0, 120.0 },   /* a real panel, a hair slow */
      { 120.0f, 120.018, 120.0, 120.0 },   /* and a hair fast */
      { 120.0f, 120.0,    60.0,  60.0 },
      {  60.0f,  60.0,    60.0,  60.0 },
      {  60.0f,  59.94,   60.0,  60.0 },
      { 144.0f, 144.0,    60.0,  60.0 },
      { 144.0f, 144.0,   120.0, 120.0 },
   };
   unsigned had = failures;
   settings_t *settings = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;
   bool   saved_pacing  = settings->bools.video_threaded_display_pacing;
   bool   saved_ask     = settings->bools.video_present_timing_from_display;
   float  saved_refresh = settings->floats.video_refresh_rate;
   double saved_fps     = video_st->av_info.timing.fps;
   dylib_t lib = runloop_state_get_ptr()->lib_handle;
   void (*run_us)(unsigned) = lib
      ? (void (*)(unsigned))dylib_proc(lib, "harness_core_set_run_us") : NULL;
   unsigned c, ts;

   CHECK(run_us != NULL, "pacing-rate lane: harness core has no run time");
   if (!run_us)
      return;
   settings->bools.video_threaded_display_pacing = true;
   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "pacing-rate lane");
   /* The core takes 1.3 ms, as prboom does at 2560x1600: the loop has
    * that to spend inside every period on top of the hold. */
   run_us(1300);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   CHECK(!menu_is_up(), "pacing-rate lane: menu still up");
   run_frames(3);
   video_thread_wait_idle();

   thr                 = (thread_video_t*)video_state_get_ptr()->data;
   prlane_seed         = 1;
   prlane_inner        = thr->driver;
   prlane_driver       = *thr->driver;
   prlane_driver.frame = prlane_frame;
   prlane_inner_poke   = thr->poke;
   prlane_poke         = *thr->poke;
   set_driver(thr, &prlane_driver);

   for (c = 0; c < ARRAY_SIZE(cases); c++)
      for (ts = 0; ts < 2; ts++)
      {
         double best = 0.0, fps;
         unsigned t, stalls = 0;
         for (t = 0; t < 3; t++)
         {
            fps = pacing_rate_measure(thr, cases[c].display_hz,
                  cases[c].panel_hz, cases[c].content_fps, ts != 0, &stalls);
            if (fabs(fps - cases[c].expect) < fabs(best - cases[c].expect))
               best = fps;
            if (fabs(best - cases[c].expect) <= cases[c].expect * 0.02)
               break;
         }
         CHECK(fabs(best - cases[c].expect) <= cases[c].expect * 0.02,
               "pacing-rate lane: %.0f fps content on a %.3f Hz panel "
               "(reported %.0f Hz), %s: ran at %.2f fps, not %.0f",
               cases[c].content_fps, cases[c].panel_hz,
               cases[c].display_hz,
               ts ? "present timestamps" : "no timestamps (vsync off)",
               best, cases[c].expect);
         fprintf(stderr, "   pacing rate: %5.1f fps on %8.3f Hz, %-13s %.2f fps"
               " (%u stalls left out)\n",
               cases[c].content_fps, cases[c].panel_hz,
               ts ? "timestamps:" : "clock grid:", best, stalls);
      }

   run_us(0);
   set_driver(thr, prlane_inner);
   set_poke(thr, prlane_inner_poke);
   video_st->av_info.timing.fps                      = saved_fps;
   settings->bools.video_threaded_display_pacing     = saved_pacing;
   settings->bools.video_present_timing_from_display = saved_ask;
   settings->floats.video_refresh_rate               = saved_refresh;
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   set_threaded_via_setting(false);

   if (failures == had)
      fprintf(stderr, "[pass] pacing-rate lane\n");
}

/* ------------------------------------------------------------------ */
/* The window's answers reach the main thread, each as itself          */
/*                                                                    */
/*   alive, focus, has_windowed and presentable are published by the  */
/*   video thread after each frame, together. Each is driven on its   */
/*   own here and read back through the wrapper on the main thread,   */
/*   so one answer landing in another's place, or an answer that does */
/*   not move, fails.                                                  */
/* ------------------------------------------------------------------ */

static video_driver_t        winlane_driver;
static bool                  winlane_alive;
static bool                  winlane_focus;
static bool                  winlane_windowed;

static bool winlane_alive_cb(void *data)    { (void)data; return winlane_alive; }
static bool winlane_focus_cb(void *data)    { (void)data; return winlane_focus; }
static bool winlane_windowed_cb(void *data) { (void)data; return winlane_windowed; }

static void lane_window_answers(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st;
   const video_driver_t *inner, *wrap;
   thread_video_t *thr;
   bool presentable;
   int saved, i;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "window answers lane");
   video_st    = video_state_get_ptr();
   thr         = (thread_video_t*)video_st->data;
   wrap        = video_st->current_video;
   video_thread_wait_idle();
   presentable = video_context_driver_presentable();

   inner                       = thr->driver;
   winlane_driver              = *thr->driver;
   winlane_driver.alive        = winlane_alive_cb;
   winlane_driver.focus        = winlane_focus_cb;
   winlane_driver.has_windowed = winlane_windowed_cb;
   set_driver(thr, &winlane_driver);

   /* Every focus/windowed pairing, the window alive. */
   winlane_alive = true;
   for (i = 0; i < 4; i++)
   {
      winlane_focus    = (i & 1) != 0;
      winlane_windowed = (i & 2) != 0;
      run_frames(2);
      video_thread_wait_idle();
      CHECK(wrap->alive(video_st->data),
            "window answers lane: alive read false (focus %d, windowed %d)",
            winlane_focus, winlane_windowed);
      CHECK(wrap->focus(video_st->data) == winlane_focus,
            "window answers lane: focus read %d, the driver said %d",
            !winlane_focus, winlane_focus);
      CHECK(wrap->has_windowed(video_st->data) == winlane_windowed,
            "window answers lane: has_windowed read %d, the driver said %d",
            !winlane_windowed, winlane_windowed);
      CHECK(video_context_driver_presentable() == presentable,
            "window answers lane: presentable moved with focus %d, "
            "windowed %d", winlane_focus, winlane_windowed);
   }

   /* The window gone, the others held. One frame publishes it; the
    * runloop would act on it at the next iterate, so the word is put
    * back by hand while the video thread is idle. */
   saved            = retro_atomic_load_acquire_int(&thr->win_flags);
   winlane_alive    = false;
   winlane_focus    = true;
   winlane_windowed = true;
   run_frames(1);
   video_thread_wait_idle();
   CHECK(!wrap->alive(video_st->data),
         "window answers lane: alive read true after the driver said false");
   CHECK(wrap->focus(video_st->data) && wrap->has_windowed(video_st->data),
         "window answers lane: focus or has_windowed fell with alive");
   CHECK(video_context_driver_presentable() == presentable,
         "window answers lane: presentable moved with alive");

   set_driver(thr, inner);
   retro_atomic_store_release_int(&thr->win_flags, saved);
   run_frames(2);

   if (failures == had)
      fprintf(stderr, "[pass] window answers lane\n");
}

/* ------------------------------------------------------------------ */
/* "Nothing to present to" is asked again without a frame              */
/*                                                                    */
/*   The runloop reads presentable from the word the video thread     */
/*   published after its last frame, and on false sleeps a content    */
/*   frame ("Pacing: NoWindow"). A presenter rebuilt, or a window     */
/*   shown again, after that frame was not seen until another frame   */
/*   came - and with none coming the loop sat in NoWindow for good.   */
/*   Here the context says false for a frame, then true, and no frame */
/*   is run: the runloop's read alone has to bring the true answer.   */
/* ------------------------------------------------------------------ */

static retro_atomic_int_t prlane_presentable;

static bool prlane_presentable_cb(void *data)
{
   (void)data;
   return retro_atomic_load_acquire_int(&prlane_presentable) != 0;
}

/* Before driver init, model switching from a destroyed swapchain to
 * a driver such as D3D12 that supplies no context driver of its own. */
static void lane_presentable_teardown(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   gfx_ctx_driver_t saved = video_st->current_video_context;
   unsigned had = failures;

   retro_atomic_store_release_int(&prlane_presentable, 0);
   video_st->current_video_context.presentable = prlane_presentable_cb;
   CHECK(!video_context_driver_presentable_direct(),
         "presentable teardown: active context ignored");
   video_context_driver_destroy(&video_st->current_video_context);
   CHECK(video_context_driver_presentable_direct(),
         "presentable teardown: inherited a dead swapchain");
   CHECK(video_st->current_video_context.get_metrics != NULL,
         "presentable teardown: lost metrics fallback");
   video_st->current_video_context = saved;
   if (failures == had)
      fprintf(stderr, "[pass] presentable teardown lane\n");
}

static void lane_presentable_refresh(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st;
   bool (*saved)(void *);
   uint64_t frames;
   int i;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "presentable refresh lane");
   video_st = video_state_get_ptr();
   video_thread_wait_idle();
   saved    = video_st->current_video_context.presentable;

   /* The context goes away for a frame, which publishes it. */
   retro_atomic_store_release_int(&prlane_presentable, 0);
   video_st->current_video_context.presentable = prlane_presentable_cb;
   run_frames(2);
   video_thread_wait_idle();
   CHECK(!video_context_driver_presentable(),
         "presentable refresh lane: a context that said false read true");

   /* It is back, and no frame comes. */
   retro_atomic_store_release_int(&prlane_presentable, 1);
   frames = core_frames();
   for (i = 0; i < 1000 && !video_context_driver_presentable(); i++)
      retro_sleep(1);
   CHECK(video_context_driver_presentable(),
         "presentable refresh lane: still not presentable %d ms after "
         "the context came back, with no frame to refresh it", i);
   CHECK(core_frames() == frames,
         "presentable refresh lane: a frame ran during the no-frame wait");

   video_thread_wait_idle();
   video_st->current_video_context.presentable = saved;
   run_frames(2);

   if (failures == had)
      fprintf(stderr, "[pass] presentable refresh lane\n");
}

/* ------------------------------------------------------------------ */
/* suppress_screensaver under the wrapper reaches the driver           */
/*                                                                    */
/*   The screensaver inhibit is the window's, so it has to reach the  */
/*   wrapped driver, on the thread that owns the window, with the     */
/*   caller's enable - and the driver's answer has to come back.      */
/* ------------------------------------------------------------------ */

static video_driver_t        sslane_driver;
static int                   sslane_calls;
static int                   sslane_last_enable;
static uintptr_t             sslane_thread;

static bool sslane_suppress(void *data, bool enable)
{
   (void)data;
   sslane_calls++;
   sslane_last_enable = enable ? 1 : 0;
   sslane_thread      = sthread_get_current_thread_id();
   /* An answer the wrapper could not make up: the opposite of what
    * it was asked, so a constant true or an echo both fail. */
   return !enable;
}

static void lane_suppress_screensaver(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st;
   const video_driver_t *inner;
   thread_video_t *thr;
   bool ret;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "screensaver lane");
   video_st = video_state_get_ptr();
   thr      = (thread_video_t*)video_st->data;
   video_thread_wait_idle();

   inner                              = thr->driver;
   sslane_driver                      = *thr->driver;
   sslane_driver.suppress_screensaver = sslane_suppress;
   set_driver(thr, &sslane_driver);
   sslane_calls                       = 0;

   ret = video_st->current_video->suppress_screensaver(video_st->data, true);
   CHECK(sslane_calls == 1 && sslane_last_enable == 1,
         "screensaver lane: suppress(true) reached the driver %d times "
         "(enable %d)", sslane_calls, sslane_last_enable);
   CHECK(sslane_thread == sthread_get_thread_id(thr->thread),
         "screensaver lane: the driver was called off the video thread");
   CHECK(!ret, "screensaver lane: the driver's answer did not come back");

   ret = video_st->current_video->suppress_screensaver(video_st->data, false);
   CHECK(sslane_calls == 2 && sslane_last_enable == 0,
         "screensaver lane: suppress(false) reached the driver %d times "
         "(enable %d)", sslane_calls, sslane_last_enable);
   CHECK(ret, "screensaver lane: the driver's answer did not come back");

   video_thread_wait_idle();
   set_driver(thr, inner);
   run_frames(2);

   if (failures == had)
      fprintf(stderr, "[pass] suppress-screensaver lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: zero-copy lends a slot and publishes it without a copy         */
/*   The harness core asks for a framebuffer each frame; with the       */
/*   setting on the wrapper should grant most asks and publish those    */
/*   frames from the lent slot. With it off, no ask is granted.         */
/* ------------------------------------------------------------------ */

/* A driver answering a synchronous command on the video thread can ask
 * for a call on the thread that is waiting for the reply - the core's
 * thread, which holds the core's GL context under the hardware ring.
 * The gl driver uses it to rebuild the core's framebuffers on a shader
 * change. Modelled here: the driver's set_shader asks for one and the
 * lane checks the call ran on the main thread, before the reply, and
 * exactly once. */
static video_driver_t        wclane_driver;
static const video_driver_t *wclane_inner;
static uintptr_t             wclane_call_thread;
static unsigned              wclane_calls;
static bool                  wclane_before_reply;

static void wclane_cb(void *data)
{
   (void)data;
   wclane_call_thread = sthread_get_current_thread_id();
   wclane_calls++;
}

static bool wclane_set_shader(void *data, enum rarch_shader_type type, const char *path)
{
   bool ret;
   video_thread_call_on_waiter(wclane_cb, NULL);
   wclane_before_reply = (wclane_calls == 1);
   (void)path;
   ret = wclane_inner->set_shader ? wclane_inner->set_shader(data, type, NULL) : true;
   return ret;
}

/* A window resize under the wrapper. The driver notices it on the
 * video thread, in alive() between frames, and records the new output
 * size; a frame already pushed carries the size known when it was
 * built on the main thread. A driver that sizes its swapchain and
 * viewport from the frame info then rebuilt them at the old size and
 * laid the menu out for it - Windows, Vulkan, windowed, going back into
 * the menu. The ordering is forced here: frame K is held on the video
 * thread until the main thread has pushed K+1, then the resize is
 * reported, then K+1 is drawn - and the size K+1 is drawn at must be
 * the reported one, not the one it was pushed with. */
static video_driver_t        rslane_driver;
static const video_driver_t *rslane_inner;
static unsigned              rslane_report_w, rslane_report_h;
static unsigned              rslane_seen_w,   rslane_seen_h;
static bool                  rslane_seen;
/* 0 idle, 1 hold K, 2 K+1 pushed, 3 reported. Written by the main
 * thread, read on the video thread: an atomic, so TSan sees the
 * handoff it is. */
static retro_atomic_size_t   rslane_stage;
#define RSLANE_GET()   retro_atomic_load_acquire_size(&rslane_stage)
#define RSLANE_SET(v)  retro_atomic_store_release_size(&rslane_stage, (v))

static bool rslane_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   if (RSLANE_GET() == 1)
   {
      /* Frame K: wait for the main thread to push K+1, then report the
       * resize as a context driver's check_window would. */
      unsigned spins = 0;
      while (RSLANE_GET() == 1 && spins++ < 2000)
         retro_sleep(1);
      video_driver_set_output_dims(VIDEO_SCALE_PACK(rslane_report_w, rslane_report_h));
      RSLANE_SET(3);
   }
   else if (RSLANE_GET() == 3 && !rslane_seen)
   {
      /* Frame K+1: what size is this drawn at? The size before the
       * report may be zero in the harness, so a flag, not the value. */
      rslane_seen_w = VIDEO_SCALE_W(video_info->dims);
      rslane_seen_h = VIDEO_SCALE_H(video_info->dims);
      rslane_seen   = true;
   }
   return rslane_inner->frame(data, frame, dims, frame_count,
         pitch, msg, video_info);
}

static void lane_resize_under_wrapper(void)
{
   unsigned out_dims;
   unsigned had = failures;
   thread_video_t *thr;
   unsigned before_w = 0, before_h = 0;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "resize lane");
   thr = (thread_video_t*)video_state_get_ptr()->data;
   /* In game: a menu-frame push drains the video thread first, which
    * would serialise the push after the report. */
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   CHECK(!menu_is_up(), "resize lane: menu still up");
   run_frames(2);
   video_thread_wait_idle();

   rslane_inner  = thr->driver;
   rslane_driver = *thr->driver;
   rslane_driver.frame = rslane_frame;
   set_driver(thr, &rslane_driver);

   out_dims = video_driver_get_output_dims();
   before_w = VIDEO_SCALE_W(out_dims);
   before_h = VIDEO_SCALE_H(out_dims);
   rslane_report_w = before_w + 320;
   rslane_report_h = before_h + 200;
   rslane_seen_w   = rslane_seen_h = 0;
   rslane_seen     = false;

   /* K: pushed, and held on the video thread. */
   RSLANE_SET(1);
   video_driver_cached_frame();
   retro_sleep(5);
   /* K+1: pushed while K is held, built with the size known now. */
   video_driver_cached_frame();
   RSLANE_SET(2);
   /* K reports and returns; K+1 is drawn. */
   video_thread_wait_idle();
   run_frames(2);
   video_thread_wait_idle();

   CHECK(RSLANE_GET() == 3, "resize lane: frame K never ran on the video thread");
   CHECK(rslane_seen, "resize lane: frame K+1 never ran");
   CHECK(rslane_seen_w == rslane_report_w && rslane_seen_h == rslane_report_h,
         "frame after a resize was drawn at %ux%u, the driver had reported %ux%u",
         rslane_seen_w, rslane_seen_h, rslane_report_w, rslane_report_h);

   video_thread_wait_idle();
   set_driver(thr, rslane_inner);
   RSLANE_SET(0);
   /* Put the size and the menu back for the lanes that follow. */
   video_driver_set_output_dims(VIDEO_SCALE_PACK(before_w, before_h));
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] resize lane (frame after resize drawn at %ux%u)\n",
            rslane_seen_w, rslane_seen_h);
}

/* A duped frame under the wrapper.
 *
 * A core that has nothing new calls video_refresh with NULL, and the
 * driver repeats what it has. The wrapper's push picked a ring slot for
 * that push like any other, put nothing in it, and the video thread
 * then handed the driver the slot's buffer as the frame: whatever frame
 * had last been copied there, two or more pushes old, or the 0x80 the
 * slots are born with. A core that dupes every other frame - the ffmpeg
 * core playing 30 fps at 60 Hz does - alternated each new frame with an
 * old one: ghosting on Vulkan and D3D12, fades to grey on D3D11.
 *
 * So: real frame, dupe, real frame, dupe, and the driver must see
 * exactly that - pixels, NULL, pixels, NULL. */
#define DUPLANE_PUSHES 6
static video_driver_t        duplane_driver;
static const video_driver_t *duplane_inner;
static int                   duplane_seen[DUPLANE_PUSHES * 4];
static retro_atomic_size_t   duplane_count;
static retro_atomic_size_t   duplane_on;

static bool duplane_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   if (retro_atomic_load_acquire_size(&duplane_on))
   {
      size_t n = retro_atomic_load_acquire_size(&duplane_count);
      if (n < sizeof(duplane_seen) / sizeof(duplane_seen[0]))
      {
         duplane_seen[n] = frame ? (int)*(const uint8_t*)frame : -1;
         retro_atomic_store_release_size(&duplane_count, n + 1);
      }
   }
   /* The inner driver is not given the test pattern to draw. */
   return duplane_inner->frame(data, NULL, dims, frame_count,
         pitch, msg, video_info);
}

static void lane_dupe_under_wrapper(void)
{
   unsigned had = failures;
   unsigned i;
   size_t seen;
   thread_video_t *thr;
   /* Static, and never freed: video_driver_frame() keeps the pointer
    * it is given as the cached frame, borrowed, the way it keeps a
    * core's - and the menu comes back for it on the next frame it
    * draws. A buffer freed at the end of this lane was read after it
    * was freed by the run_frames() that follows. */
   static uint8_t pix[32 * 32 * sizeof(uint32_t)];
   const unsigned w = 32, h = 32;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "dupe lane");
   thr = (thread_video_t*)video_state_get_ptr()->data;
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   CHECK(!menu_is_up(), "dupe lane: menu still up");
   run_frames(2);
   video_thread_wait_idle();

   duplane_inner        = thr->driver;
   duplane_driver       = *thr->driver;
   duplane_driver.frame = duplane_frame;
   set_driver(thr, &duplane_driver);
   retro_atomic_store_release_size(&duplane_count, 0);
   retro_atomic_store_release_size(&duplane_on, 1);

   for (i = 0; i < DUPLANE_PUSHES; i++)
   {
      if (i & 1)
         video_driver_frame(NULL, w, h, w * sizeof(uint32_t));
      else
      {
         /* 0x10, 0x20, 0x30: never 0x80, never each other. */
         memset(pix, 0x10 * (int)(i / 2 + 1), sizeof(pix));
         video_driver_frame(pix, w, h, w * sizeof(uint32_t));
      }
      /* One at a time, so no push replaces another in the ring. */
      video_thread_wait_idle();
   }

   retro_atomic_store_release_size(&duplane_on, 0);
   video_thread_wait_idle();
   set_driver(thr, duplane_inner);

   seen = retro_atomic_load_acquire_size(&duplane_count);
   CHECK(seen == DUPLANE_PUSHES,
         "dupe lane: %u pushes reached the driver as %u frames",
         (unsigned)DUPLANE_PUSHES, (unsigned)seen);
   for (i = 0; i < DUPLANE_PUSHES && i < seen; i++)
   {
      if (i & 1)
         CHECK(duplane_seen[i] == -1,
               "push %u was a dupe (NULL) and the driver was given pixels (0x%02x): "
               "a stale ring slot shown as a new frame", i, duplane_seen[i]);
      else
         CHECK(duplane_seen[i] == 0x10 * (int)(i / 2 + 1),
               "push %u: the driver saw 0x%02x, the core sent 0x%02x",
               i, duplane_seen[i], 0x10 * (int)(i / 2 + 1));
   }

   /* The test pattern is not a frame the lanes after this one should
    * find in the cache. */
   video_driver_cached_frame_invalidate();
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] dupe lane (NULL reaches the driver as NULL)\n");
}

/* Skip Duplicate Frames.
 *
 * With the setting on, a repeat the core sends (NULL) is not handed to
 * the driver at all, so the display gets the content's own rate, and
 * the hold that tells the runloop to pace those iterations is armed.
 * Where the presents are the point - Black Frame Insertion, the menu -
 * or with the setting off, the repeat still reaches the driver as NULL,
 * and frames that are presented wind the hold down to nothing. Threaded
 * and not: the decision is made before the wrapper is reached. */
#define SKIPLANE_LOG 16
static video_driver_t        skiplane_driver;
static const video_driver_t *skiplane_inner;
static int                   skiplane_seen[SKIPLANE_LOG];
static retro_atomic_size_t   skiplane_count;

static bool skiplane_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   size_t n = retro_atomic_load_acquire_size(&skiplane_count);
   if (n < SKIPLANE_LOG)
      skiplane_seen[n] = frame ? (int)*(const uint8_t*)frame : -1;
   retro_atomic_store_release_size(&skiplane_count, n + 1);
   return skiplane_inner->frame(data, NULL, dims, frame_count,
         pitch, msg, video_info);
}

static void skiplane_push(const void *pix, bool threaded)
{
   video_driver_frame(pix, 32, 32, 32 * sizeof(uint32_t));
   if (threaded)
      video_thread_wait_idle();
}

#ifdef HARNESS_WRAP_CLOCK
/* The FPS counter over real, repeat pairs, the clock moved one period
 * per push: enough pushes that the last window the counter closed lies
 * wholly inside them. Read from the window title, where the counter
 * puts it. */
#define SKIPLANE_FPS_INTERVAL 8
#define SKIPLANE_FPS_PERIOD   5000
static double skiplane_fps(const void *pix, bool threaded)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   const char *fps;
   unsigned i;

   for (i = 0; i < 3 * SKIPLANE_FPS_INTERVAL; i++)
   {
      harness_clock_now += SKIPLANE_FPS_PERIOD;
      skiplane_push((i & 1) ? NULL : pix, threaded);
   }
   /* The title last published, read on the thread that builds it */
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_HAS_PTR)
   fps = strstr(video_st->window_title_slot_buf[
         video_st->window_title_last_slot], "FPS:");
#else
   fps = strstr(video_st->window_title, "FPS:");
#endif
   return fps ? strtod(fps + 4, NULL) : -1.0;
}
#endif

#if defined(__linux__) && !defined(ANDROID)
#include <sys/prctl.h>
/* The frontend's thread sleeps without the default timer slack, which
 * the frame limiter would otherwise spin through every frame */
static void lane_timer_slack(void)
{
#ifdef PR_GET_TIMERSLACK
   int slack = prctl(PR_GET_TIMERSLACK, 0UL, 0UL, 0UL, 0UL);
   CHECK(slack == 1, "timer slack lane: the frontend's thread has %d ns "
         "of timer slack, want 1", slack);
   if (slack == 1)
      fprintf(stderr, "[pass] timer slack lane\n");
#endif
}
#endif

#ifdef HARNESS_WRAP_CLOCK
/* The clock reads one frame's push makes on the main thread, with the
 * video thread idle before it so the push neither waits for the ring
 * nor holds for the display. */
#define HANDOFF_CLOCK_PUSHES 16
static unsigned handoff_clock_reads(bool threaded)
{
   static uint8_t pix[32 * 32 * sizeof(uint32_t)];
   unsigned reads = 0;
   unsigned i;

   set_threaded_via_setting(threaded);
   run_frames(3);
   expect_wrapper(threaded, "handoff clock lane");
   if (threaded)
      video_thread_wait_idle();
   harness_clock_now   = __real_cpu_features_get_time_usec();
   harness_clock_owner = sthread_get_current_thread_id();
   for (i = 0; i < HANDOFF_CLOCK_PUSHES; i++)
   {
      memset(pix, (int)i, sizeof(pix));
      harness_clock_now  += 16667;
      harness_clock_reads = 0;
      retro_atomic_store_release_int(&harness_clock_armed, 1);
      video_driver_frame(pix, 32, 32, 32 * sizeof(uint32_t));
      retro_atomic_store_release_int(&harness_clock_armed, 0);
      reads += harness_clock_reads;
      if (threaded)
         video_thread_wait_idle();
   }
   return reads;
}

/* The clock reads the main thread makes over @n runloop iterations,
 * the clock left running */
static unsigned runloop_clock_reads(unsigned n, bool vsync)
{
   settings_t *settings = config_get_ptr();
   bool saved_vsync     = settings->bools.video_vsync;
   unsigned reads;
   /* With vsync on the display paces; with it off the runloop's own
    * frame limiter does, sleeping and then spinning to its deadline.
    * The frames before the count let the perf counter's rate settle. */
   settings->bools.video_vsync = vsync;
   run_frames(8);
   harness_clock_owner = sthread_get_current_thread_id();
   harness_clock_reads = 0;
   retro_atomic_store_release_int(&harness_clock_armed, 2);
   run_frames(n);
   retro_atomic_store_release_int(&harness_clock_armed, 0);
   reads = harness_clock_reads;
   settings->bools.video_vsync = saved_vsync;
   return reads;
}

/* A frame pushed inside an iteration reads no clock, and the handover
 * to the video thread none either: what they want of "now" is the
 * iteration's own reading moved on by the perf counter */
static void lane_handoff_clock(void)
{
   unsigned had           = failures;
   settings_t *settings   = config_get_ptr();
   bool saved_pacing      = settings->bools.video_threaded_display_pacing;
   unsigned direct, handed;

   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   settings->bools.video_threaded_display_pacing = false;
   direct = handoff_clock_reads(false);
   handed = handoff_clock_reads(true);
   settings->bools.video_threaded_display_pacing = saved_pacing;
   video_driver_cached_frame_invalidate();
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   CHECK(handed == 0 && direct == 0,
         "handoff clock lane: %u pushes read the clock %u times threaded "
         "and %u times direct, want none", HANDOFF_CLOCK_PUSHES,
         handed, direct);
   {
      /* A whole iteration reads the clock once, for the runloop's
       * anchor; the audio sink estimate, where it is on, once a window
       * on top */
      unsigned iter_reads;
      set_threaded_via_setting(false);
      run_frames(3);
      iter_reads = runloop_clock_reads(HANDOFF_CLOCK_PUSHES, true);
      CHECK(iter_reads <= HANDOFF_CLOCK_PUSHES + 2,
            "handoff clock lane: %u iterations read the clock %u times, "
            "want at most %u", HANDOFF_CLOCK_PUSHES, iter_reads,
            HANDOFF_CLOCK_PUSHES + 2);
      {
         /* Automatic frame delay times each iteration's leftover from
          * the iteration's own reading, moved on by a mark */
         settings_t *st        = config_get_ptr();
         bool saved_auto       = st->bools.video_frame_delay_auto;
         unsigned saved_delay  = st->uints.video_frame_delay;
         st->bools.video_frame_delay_auto = true;
         st->uints.video_frame_delay      = 0;
         iter_reads = runloop_clock_reads(HANDOFF_CLOCK_PUSHES, true);
         st->bools.video_frame_delay_auto = saved_auto;
         st->uints.video_frame_delay      = saved_delay;
         CHECK(iter_reads <= HANDOFF_CLOCK_PUSHES + 2,
               "handoff clock lane: %u iterations under automatic frame "
               "delay read the clock %u times, want at most %u",
               HANDOFF_CLOCK_PUSHES, iter_reads, HANDOFF_CLOCK_PUSHES + 2);
      }
#ifdef CPU_FEATURES_PERF_COUNTER_CHEAP
      /* The frame limiter spins to its deadline on the perf counter:
       * the clock is read for the sleep's own use at most (Windows and
       * Darwin read it to arm the sleep), never once a turn of the spin */
      iter_reads = runloop_clock_reads(HANDOFF_CLOCK_PUSHES, false);
      CHECK(iter_reads <= 6 * HANDOFF_CLOCK_PUSHES,
            "handoff clock lane: %u iterations paced by the frame limiter "
            "read the clock %u times, want at most %u",
            HANDOFF_CLOCK_PUSHES, iter_reads, 6 * HANDOFF_CLOCK_PUSHES);
#endif
   }
   if (failures == had)
      fprintf(stderr, "[pass] handoff clock lane (no clock read in %u "
            "pushes, threaded or direct; one per iteration for the "
            "runloop)\n", HANDOFF_CLOCK_PUSHES);
}
#endif

#if defined(HARNESS_WRAP_CLOCK) && defined(CPU_FEATURES_PERF_COUNTER_CHEAP)
/* Display pacing's hold and the presenter's repeat deadline pace on the
 * clock without a reading of their own: the hold tells "now" from the
 * frame's reading, the video thread from the one it takes at each
 * present. */
#define PACING_CLOCK_FRAMES 60
static void lane_pacing_clock(void)
{
   unsigned had         = failures;
   settings_t *settings = config_get_ptr();
   bool saved_pacing    = settings->bools.video_threaded_display_pacing;
   bool saved_repeat    = settings->bools.video_threaded_present_repeat;
   int repeat;

   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   settings->bools.video_threaded_display_pacing = true;
   for (repeat = 0; repeat < 2; repeat++)
   {
      unsigned main_reads;
      int other_reads;
      settings->bools.video_threaded_present_repeat = repeat != 0;
      set_threaded_via_setting(true);
      run_frames(30);
      expect_wrapper(true, "pacing clock lane");
      retro_atomic_store_release_int(&harness_clock_reads_off, 0);
      main_reads  = runloop_clock_reads(PACING_CLOCK_FRAMES, true);
      other_reads = retro_atomic_load_acquire_int(&harness_clock_reads_off);
      CHECK(main_reads <= PACING_CLOCK_FRAMES + 2,
            "pacing clock lane (repeat %d): %u held iterations read the "
            "clock %u times on the main thread, want at most %u", repeat,
            PACING_CLOCK_FRAMES, main_reads, PACING_CLOCK_FRAMES + 2);
      /* The video thread reads it once a present, to hold the display's
       * timestamp against, and tells its other instants from that: a
       * frame and its repeats, not a reading at each wake besides */
      CHECK(other_reads <= PACING_CLOCK_FRAMES * 5 / 2,
            "pacing clock lane (repeat %d): the other threads read the "
            "clock %d times over %u frames, want at most %u", repeat,
            other_reads, PACING_CLOCK_FRAMES, PACING_CLOCK_FRAMES * 5 / 2);
   }
   settings->bools.video_threaded_display_pacing = saved_pacing;
   settings->bools.video_threaded_present_repeat = saved_repeat;
   video_driver_cached_frame_invalidate();
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] pacing clock lane\n");
}
#endif

static void lane_dupe_skip(bool threaded)
{
   unsigned had                   = failures;
   const char *mode               = threaded ? "threaded" : "unthreaded";
   settings_t *settings           = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   bool saved_skip                = settings->bools.video_skip_dupe_frames;
   bool saved_repeat              = settings->bools.video_threaded_present_repeat;
   unsigned saved_bfi             = settings->uints.video_black_frame_insertion;
   /* Static, as in the dupe lane: the cached frame borrows it */
   static uint8_t pix_a[32 * 32 * sizeof(uint32_t)];
   static uint8_t pix_b[32 * 32 * sizeof(uint32_t)];
   size_t seen;
   unsigned i;

   memset(pix_a, 0x10, sizeof(pix_a));
   memset(pix_b, 0x20, sizeof(pix_b));
   set_threaded_via_setting(threaded);
   run_frames(3);
   expect_wrapper(threaded, "dupe skip lane");
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   CHECK(!menu_is_up(), "dupe skip lane: menu still up");
   run_frames(2);
   if (threaded)
      video_thread_wait_idle();

   settings->bools.video_threaded_present_repeat = false;
   settings->uints.video_black_frame_insertion   = 0;
   if (threaded)
   {
      thread_video_t *thr  = (thread_video_t*)video_st->data;
      skiplane_inner       = thr->driver;
      skiplane_driver      = *thr->driver;
      skiplane_driver.frame = skiplane_frame;
      set_driver(thr, &skiplane_driver);
   }
   else
   {
      skiplane_inner          = video_st->current_video;
      skiplane_driver         = *video_st->current_video;
      skiplane_driver.frame   = skiplane_frame;
      video_st->current_video = &skiplane_driver;
   }

   /* On: real, repeat, real, repeat reaches the driver as two frames */
   settings->bools.video_skip_dupe_frames = true;
   video_st->dupe_skip_hold               = 0;
   retro_atomic_store_release_size(&skiplane_count, 0);
   skiplane_push(pix_a, threaded);
   skiplane_push(NULL,  threaded);
   skiplane_push(pix_b, threaded);
   skiplane_push(NULL,  threaded);
   seen = retro_atomic_load_acquire_size(&skiplane_count);
   CHECK(seen == 2,
         "dupe skip lane (%s): 2 frames and 2 repeats reached the driver "
         "as %u presents, want the 2 frames alone", mode, (unsigned)seen);
   if (seen == 2)
      CHECK(skiplane_seen[0] == 0x10 && skiplane_seen[1] == 0x20,
            "dupe skip lane (%s): the driver saw 0x%02x, 0x%02x", mode,
            skiplane_seen[0], skiplane_seen[1]);
   CHECK(video_st->dupe_skip_hold == VIDEO_DUPE_SKIP_HOLD,
         "dupe skip lane (%s): a skipped repeat left the hold at %u, "
         "the runloop would not pace it", mode,
         (unsigned)video_st->dupe_skip_hold);

#ifdef HARNESS_WRAP_CLOCK
   /* The FPS counter counts what was shown: half the pushes when every
    * other one is a skipped repeat, all of them with the setting off */
   {
      bool saved_fps_show     = settings->bools.video_fps_show;
      unsigned saved_interval = settings->uints.fps_update_interval;
      double on, off;
      runloop_state_t *runloop_st = runloop_state_get_ptr();
      retro_time_t saved_iter     = runloop_st->iter_time;
      settings->bools.video_fps_show      = true;
      settings->uints.fps_update_interval = SKIPLANE_FPS_INTERVAL;
      /* Outside an iteration: video_driver_frame() reads the clock the
       * lane moves for the frame's time */
      runloop_st->iter_time = 0;
      harness_clock_now   = __real_cpu_features_get_time_usec();
      harness_clock_owner = sthread_get_current_thread_id();
      retro_atomic_store_release_int(&harness_clock_armed, 1);
      on  = skiplane_fps(pix_a, threaded);
      settings->bools.video_skip_dupe_frames = false;
      off = skiplane_fps(pix_a, threaded);
      retro_atomic_store_release_int(&harness_clock_armed, 0);
      runloop_st->iter_time = saved_iter;
      settings->bools.video_skip_dupe_frames = true;
      settings->bools.video_fps_show      = saved_fps_show;
      settings->uints.fps_update_interval = saved_interval;
      video_st->dupe_skip_hold            = 0;
      CHECK(on == 100.0 && off == 200.0,
            "dupe skip lane (%s): FPS counter read %.2f with repeats "
            "skipped and %.2f with them shown, want 100.00 and 200.00",
            mode, on, off);
   }
#endif

   /* Black Frame Insertion: the presents are the effect */
   settings->uints.video_black_frame_insertion = 1;
   retro_atomic_store_release_size(&skiplane_count, 0);
   skiplane_push(NULL, threaded);
   settings->uints.video_black_frame_insertion = 0;
   seen = retro_atomic_load_acquire_size(&skiplane_count);
   CHECK(seen == 1 && skiplane_seen[0] == -1,
         "dupe skip lane (%s): under BFI a repeat reached the driver %u "
         "times, want once as NULL", mode, (unsigned)seen);

   /* Off: the repeat is presented, and presented frames wind the hold
    * down to nothing */
   settings->bools.video_skip_dupe_frames = false;
   retro_atomic_store_release_size(&skiplane_count, 0);
   for (i = 0; i < VIDEO_DUPE_SKIP_HOLD; i++)
      skiplane_push(NULL, threaded);
   seen = retro_atomic_load_acquire_size(&skiplane_count);
   CHECK(seen == VIDEO_DUPE_SKIP_HOLD,
         "dupe skip lane (%s): setting off, %u repeats reached the driver "
         "as %u presents", mode, (unsigned)VIDEO_DUPE_SKIP_HOLD,
         (unsigned)seen);
   CHECK(video_st->dupe_skip_hold == 0,
         "dupe skip lane (%s): the hold stayed at %u after %u presented "
         "frames", mode, (unsigned)video_st->dupe_skip_hold,
         (unsigned)VIDEO_DUPE_SKIP_HOLD);

   if (threaded)
      set_driver((thread_video_t*)video_st->data, skiplane_inner);
   else
      video_st->current_video = (video_driver_t*)skiplane_inner;

   settings->bools.video_skip_dupe_frames        = saved_skip;
   settings->bools.video_threaded_present_repeat = saved_repeat;
   settings->uints.video_black_frame_insertion   = saved_bfi;
   video_st->dupe_skip_hold                      = 0;
   video_driver_cached_frame_invalidate();
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] dupe skip lane (%s: repeats unpresented, "
            "FPS counts what was shown, BFI and setting off present "
            "them)\n", mode);
}

/* ------------------------------------------------------------------ */
/* Lane: a view count shrink behind queued frames                     */
/*   A frame queued before the count shrinks draws with the views its */
/*   map names, as it would have without the wrapper: the driver      */
/*   takes the smaller count after that frame, and set_view_count     */
/*   answers without waiting for it. A grow reaches the driver at     */
/*   once, or, where the driver builds nothing for it, before the     */
/*   next frame and without the main thread waiting.                  */
/* ------------------------------------------------------------------ */

#define VSHRINK_FRAME 7000
#define VSHRINK_LOG   16
/* A pass never takes this long, even under a sanitizer on a busy host */
#define VSHRINK_HOLD_USEC 10000000

typedef struct
{
   char     kind;  /* 'F' a frame drawn, 'S' a count set */
   unsigned value; /* the frame's count, or the count set */
   unsigned views; /* the frame's map */
   unsigned count; /* the driver's count as the frame drew */
} vshrink_event_t;

static video_driver_t                vshrink_driver;
static const video_driver_t         *vshrink_inner;
static video_poke_interface_t        vshrink_poke;
static const video_poke_interface_t *vshrink_inner_poke;
static thread_video_t               *vshrink_thr;
static vshrink_event_t               vshrink_log[VSHRINK_LOG];
static retro_atomic_int_t            vshrink_logged;
static unsigned                      vshrink_count; /* the video thread's */
/* The frame that holds until a count is in the mailbox, and the one
 * that holds until vshrink_release; the count plus one whose set raises
 * vshrink_set_held when it reaches the driver. VSHRINK_HOLD_USEC at
 * most. */
static retro_atomic_int_t            vshrink_hold_cmd;
static retro_atomic_int_t            vshrink_hold_release;
static retro_atomic_int_t            vshrink_release;
static retro_atomic_int_t            vshrink_held;
static retro_atomic_int_t            vshrink_hold_set;
static retro_atomic_int_t            vshrink_set_held;
static retro_atomic_int_t            vshrink_between;

static void vshrink_note(char kind, unsigned value, unsigned views)
{
   int n = retro_atomic_load_acquire_int(&vshrink_logged);
   if (n >= VSHRINK_LOG)
      return;
   vshrink_log[n].kind  = kind;
   vshrink_log[n].value = value;
   vshrink_log[n].views = views;
   vshrink_log[n].count = vshrink_count;
   retro_atomic_store_release_int(&vshrink_logged, n + 1);
}

static void vshrink_wait_cmd(void)
{
   retro_time_t until = cpu_features_get_time_usec() + VSHRINK_HOLD_USEC;
   while (     retro_atomic_load_acquire_int(&vshrink_thr->send_cmd)
               != CMD_POKE_SET_VIEW_COUNT
         && cpu_features_get_time_usec() < until)
      retro_sleep(1);
}

/* Main thread: whether the flag went up within VSHRINK_HOLD_USEC */
static bool vshrink_wait_flag(retro_atomic_int_t *flag)
{
   retro_time_t until = cpu_features_get_time_usec() + VSHRINK_HOLD_USEC;
   while (     !retro_atomic_load_acquire_int(flag)
         && cpu_features_get_time_usec() < until)
      retro_sleep(1);
   return retro_atomic_load_acquire_int(flag) != 0;
}

static void vshrink_set_view_count(void *data, unsigned count)
{
   (void)data;
   if ((int)count + 1 == retro_atomic_load_acquire_int(&vshrink_hold_set))
   {
      retro_atomic_store_release_int(&vshrink_hold_set, 0);
      retro_atomic_store_release_int(&vshrink_set_held, 1);
   }
   vshrink_count = count;
   /* Whether a frame's slot was still held when it reached the driver */
   vshrink_note('S', count, VIDEO_THREAD_RING_BUSY_OF(
            retro_atomic_load_acquire_int(&vshrink_thr->frame.state)));
}

static void vshrink_get_poke(void *data, const video_poke_interface_t **iface)
{
   vshrink_inner->poke_interface(data, &vshrink_inner_poke);
   vshrink_poke                = *vshrink_inner_poke;
   vshrink_poke.set_view_count = vshrink_set_view_count;
   *iface                      = &vshrink_poke;
}

static bool vshrink_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   if ((int)frame_count == retro_atomic_load_acquire_int(&vshrink_hold_cmd))
   {
      retro_atomic_store_release_int(&vshrink_held, 1);
      vshrink_wait_cmd();
   }
   else if ((int)frame_count
         == retro_atomic_load_acquire_int(&vshrink_hold_release))
   {
      retro_time_t until = cpu_features_get_time_usec() + VSHRINK_HOLD_USEC;
      retro_atomic_store_release_int(&vshrink_held, 1);
      while (     !retro_atomic_load_acquire_int(&vshrink_release)
            && cpu_features_get_time_usec() < until)
         retro_sleep(1);
   }
   vshrink_note('F', (unsigned)frame_count,
         video_info ? video_info->views.num_views : 0);
   return vshrink_inner->frame(data, NULL, dims, frame_count, pitch, msg,
         video_info);
}

static uintptr_t vshrink_noop(void *data) { (void)data; return 0; }

/* Video thread, queued: holds a pass between frames - its ring free,
 * nothing claimed - until a count is in the mailbox. The pass read the
 * mailbox before it ran this, so the count is taken on the next pass,
 * after that pass claims the oldest frame pushed meanwhile. */
static uintptr_t vshrink_hold_between(void *data)
{
   (void)data;
   retro_atomic_store_release_int(&vshrink_between, 1);
   vshrink_wait_cmd();
   return 0;
}

/* The log's index of an event, or -1 */
static int vshrink_find(char kind, unsigned value)
{
   int i;
   int n = retro_atomic_load_acquire_int(&vshrink_logged);
   for (i = 0; i < n; i++)
      if (vshrink_log[i].kind == kind && vshrink_log[i].value == value)
         return i;
   return -1;
}

/* What video_driver_frame() stamps on the info it builds: the frame's
 * time and its mark, which the handoff takes "now" from. A lane that
 * pushes its own info takes them too. */
static void harness_frame_stamp(video_frame_info_t *info)
{
   info->frame_time = cpu_features_get_time_usec();
   info->frame_mark = CPU_FEATURES_MARK_WITH(info->frame_time);
}

static void vshrink_push(video_frame_info_t *info, uint32_t *pixels,
      unsigned frame, unsigned views)
{
   video_driver_state_t *video = video_state_get_ptr();
   info->views.num_views = views;
   harness_frame_stamp(info);
   video->current_video->frame(video->data, pixels,
         VIDEO_SCALE_PACK(8, 8), frame, 32, NULL, info);
}

/* Frame 'first' draws and holds, 'queued' frames are pushed behind it
 * (a third push takes back the second), then the count goes 'from' to
 * 'to', and one frame follows. A grow reaches the driver before the
 * queued frame, which then draws at the larger count. */
static void vshrink_case(const char *name, video_frame_info_t *info,
      uint32_t *pixels, unsigned first, unsigned queued,
      unsigned from, unsigned to)
{
   video_driver_state_t *video = video_state_get_ptr();
   unsigned last = first + queued;
   unsigned want = to > from ? to : from;
   unsigned i;
   int s, f;

   video->poke->set_view_count(video->data, from);
   video_thread_run_blocking(vshrink_noop, NULL);
   CHECK(vshrink_count == from,
         "%s: a grow to %u with nothing queued reached the driver as %u",
         name, from, vshrink_count);

   retro_atomic_store_release_int(&vshrink_logged, 0);
   retro_atomic_store_release_int(&vshrink_held, 0);
   retro_atomic_store_release_int(&vshrink_release, 0);
   retro_atomic_store_release_int(&vshrink_hold_cmd, (int)first);
   retro_atomic_store_release_int(&vshrink_hold_release, (int)last);
   vshrink_push(info, pixels, first, from);
   CHECK(vshrink_wait_flag(&vshrink_held),
         "%s: the first frame never drew", name);
   for (i = 1; i <= queued; i++)
      vshrink_push(info, pixels, first + i, from);

   video->poke->set_view_count(video->data, to);
   CHECK(vshrink_find('F', last) < 0,
         "%s: set_view_count waited for the frame queued before it", name);
   if (to > from)
      CHECK(vshrink_find('S', to) >= 0,
            "%s: set_view_count returned before the grow to %u reached "
            "the driver", name, to);
   retro_atomic_store_release_int(&vshrink_release, 1);
   video_thread_wait_idle();
   vshrink_push(info, pixels, last + 1, to);
   video_thread_wait_idle();
   video_thread_run_blocking(vshrink_noop, NULL);
   retro_atomic_store_release_int(&vshrink_hold_cmd, 0);
   retro_atomic_store_release_int(&vshrink_hold_release, 0);

   s = vshrink_find('S', to);
   f = vshrink_find('F', last);
   CHECK(f >= 0 && vshrink_log[f].views == from
         && vshrink_log[f].count == want,
         "%s: the frame queued before the count changed drew %u views "
         "at count %u, wanted %u at %u", name,
         f >= 0 ? vshrink_log[f].views : 0,
         f >= 0 ? vshrink_log[f].count : 0, from, want);
   if (to > from)
      CHECK(s >= 0 && s < f, "%s: the grow to %u reached the driver at "
            "%d, after the frame queued ahead of it (%d)", name, to, s, f);
   else
   {
      CHECK(s > f, "%s: the shrink to %u reached the driver at %d, "
            "before the frame queued ahead of it (%d)", name, to, s, f);
      CHECK(s >= 0 && vshrink_log[s].views,
            "%s: the shrink to %u reached the driver after its frame's "
            "slot was released, with the ring already reading idle",
            name, to);
   }
   f = vshrink_find('F', last + 1);
   CHECK(f >= 0 && vshrink_log[f].count == to,
         "%s: the frame after the count change drew at count %u, wanted %u",
         name, f >= 0 ? vshrink_log[f].count : 0, to);
   if (queued > 1)
      CHECK(vshrink_find('F', first + 1) < 0,
            "%s: the frame taken back was drawn", name);
}

/* A shrink 3 -> 1 handled with one frame claimed and one pending:
 * once the shrink 3 -> 2 that waits for 'first + 1' has reached the
 * driver, a pass between frames holds until 'first + 2' and
 * 'first + 3' fill the ring and the count is in the mailbox. The shrink
 * reaches the driver before 'first + 1' gives back its slot, so the
 * hold cannot be there: the ring would have room for only one of the
 * two. With 'grow', 'first + 2' holds until a grow to 3 is in
 * the mailbox, which cancels the shrink still waiting for 'first + 3'. */
static void vshrink_older_case(const char *name, video_frame_info_t *info,
      uint32_t *pixels, unsigned first, bool grow)
{
   video_driver_state_t *video = video_state_get_ptr();
   unsigned p1   = first + 2;
   unsigned p2   = first + 3;
   unsigned next = first + 4;
   unsigned end  = grow ? 3 : 1;
   int s, f;

   video->poke->set_view_count(video->data, 3);
   video_thread_run_blocking(vshrink_noop, NULL);
   CHECK(vshrink_count == 3,
         "%s: a grow to 3 with nothing queued reached the driver as %u",
         name, vshrink_count);

   retro_atomic_store_release_int(&vshrink_logged, 0);
   retro_atomic_store_release_int(&vshrink_held, 0);
   retro_atomic_store_release_int(&vshrink_set_held, 0);
   retro_atomic_store_release_int(&vshrink_between, 0);
   retro_atomic_store_release_int(&vshrink_release, 0);
   retro_atomic_store_release_int(&vshrink_hold_cmd, (int)first);
   retro_atomic_store_release_int(&vshrink_hold_release,
         grow ? 0 : (int)p2);
   retro_atomic_store_release_int(&vshrink_hold_set, 2 + 1);
   vshrink_push(info, pixels, first, 3);
   CHECK(vshrink_wait_flag(&vshrink_held),
         "%s: the first frame never drew", name);
   if (grow)
      retro_atomic_store_release_int(&vshrink_hold_cmd, (int)p1);
   vshrink_push(info, pixels, first + 1, 3);
   video->poke->set_view_count(video->data, 2);
   CHECK(vshrink_wait_flag(&vshrink_set_held),
         "%s: the shrink to 2 never reached the driver", name);
   video_thread_wait_idle();
   CHECK(video_thread_run_queued(vshrink_hold_between, NULL)
         && vshrink_wait_flag(&vshrink_between),
         "%s: the video thread never held between frames", name);
   vshrink_push(info, pixels, p1, 2);
   vshrink_push(info, pixels, p2, 2);
   video->poke->set_view_count(video->data, 1);
   if (grow)
   {
      video->poke->set_view_count(video->data, 3);
      CHECK(vshrink_find('S', 3) >= 0,
            "%s: set_view_count returned before the grow to 3 reached "
            "the driver", name);
   }
   else
      CHECK(vshrink_find('F', p2) < 0,
            "%s: set_view_count waited for the frames queued before it",
            name);
   retro_atomic_store_release_int(&vshrink_release, 1);
   video_thread_wait_idle();
   vshrink_push(info, pixels, next, end);
   video_thread_wait_idle();
   video_thread_run_blocking(vshrink_noop, NULL);
   retro_atomic_store_release_int(&vshrink_hold_cmd, 0);
   retro_atomic_store_release_int(&vshrink_hold_release, 0);
   retro_atomic_store_release_int(&vshrink_hold_set, 0);

   f = vshrink_find('F', p1);
   CHECK(f >= 0 && vshrink_log[f].views == 2 && vshrink_log[f].count == 2,
         "%s: the first frame queued before the shrink drew %u views at "
         "count %u, wanted 2 at 2", name,
         f >= 0 ? vshrink_log[f].views : 0,
         f >= 0 ? vshrink_log[f].count : 0);
   f = vshrink_find('F', p2);
   CHECK(f >= 0 && vshrink_log[f].views == 2
         && vshrink_log[f].count == (grow ? 3u : 2u),
         "%s: the second frame queued before the shrink drew %u views at "
         "count %u, wanted 2 at %u", name,
         f >= 0 ? vshrink_log[f].views : 0,
         f >= 0 ? vshrink_log[f].count : 0, grow ? 3 : 2);
   s = vshrink_find('S', 1);
   if (grow)
      CHECK(s < 0, "%s: the shrink to 1 reached the driver after the "
            "grow cancelled it (%d)", name, s);
   else
      CHECK(s > f, "%s: the shrink to 1 reached the driver at %d, before "
            "the second frame queued ahead of it (%d)", name, s, f);
   f = vshrink_find('F', next);
   CHECK(f >= 0 && vshrink_log[f].count == end,
         "%s: the frame after the count changed drew at count %u, wanted "
         "%u", name, f >= 0 ? vshrink_log[f].count : 0, end);
   CHECK(vshrink_count == end, "%s: the driver ended at count %u, wanted "
         "%u", name, vshrink_count, end);
}

static bool vshrink_grow_view_count(void *data, unsigned count)
{
   (void)data;
   vshrink_count = count;
   vshrink_note('G', count, 0);
   return true;
}

/* A grow 1 -> 2 that a frame's draw does not hold up, then a shrink. With
 * 'flag' the driver says that a larger count is nothing to wait for
 * (views_grow_posts). */
static void vshrink_posted_case(video_frame_info_t *info, uint32_t *pixels,
      unsigned first, bool flag)
{
   video_driver_state_t *video = video_state_get_ptr();
   int f;

   vshrink_poke.grow_view_count = NULL;
   CHECK(!video->poke->grow_view_count(video->data, 2),
         "view count lane, posted: a grow the driver cannot take was");
   vshrink_poke.grow_view_count = vshrink_grow_view_count;
   video->poke->set_view_count(video->data, 1);
   video_thread_run_blocking(vshrink_noop, NULL);

   retro_atomic_store_release_int(&vshrink_logged, 0);
   retro_atomic_store_release_int(&vshrink_held, 0);
   retro_atomic_store_release_int(&vshrink_release, 0);
   retro_atomic_store_release_int(&vshrink_hold_release, (int)first);
   vshrink_push(info, pixels, first, 1);
   CHECK(vshrink_wait_flag(&vshrink_held),
         "view count lane, posted: the first frame never drew");
   if (flag)
   {
      vshrink_poke.views_grow_posts = true;
      video->poke->set_view_count(video->data, 2);
   }
   else
      CHECK(video->poke->grow_view_count(video->data, 2),
            "view count lane, posted: the grow was refused");
   CHECK(vshrink_find('F', first) < 0,
         "view count lane, posted: the grow waited for a frame");
   vshrink_push(info, pixels, first + 1, 2);
   retro_atomic_store_release_int(&vshrink_release, 1);
   video_thread_wait_idle();
   video->poke->set_view_count(video->data, 1);
   if (flag)
      CHECK(vshrink_find('S', 2) >= 0 && vshrink_find('G', 2) < 0,
            "view count lane, posted: the grow came another way");
   video_thread_run_blocking(vshrink_noop, NULL);
   vshrink_poke.views_grow_posts = vshrink_inner_poke->views_grow_posts;
   retro_atomic_store_release_int(&vshrink_hold_release, 0);

   f = vshrink_find('F', first + 1);
   CHECK(f >= 0 && vshrink_log[f].count == 2,
         "view count lane, posted: the frame after the grow drew at "
         "count %u, wanted 2", f >= 0 ? vshrink_log[f].count : 0);
   CHECK(vshrink_count == 1, "view count lane, posted: the driver ended "
         "at count %u, wanted 1", vshrink_count);
}

static struct video_shader vshrink_shader;

static struct video_shader *vshrink_get_shader(void *data)
{
   (void)data;
   return &vshrink_shader;
}

static bool vshrink_set_shader(void *data, enum rarch_shader_type type,
      const char *path)
{
   (void)data;
   (void)type;
   vshrink_note('O', path ? 1 : 0, 0);
   return true;
}

/* No shader asked for while a frame draws: nobody waits for the frame,
 * there is no preset to read from then on, and the driver is told before
 * the frame after. One that says it needs the main thread is waited for. */
static void vshrink_off_case(video_frame_info_t *info, uint32_t *pixels,
      unsigned first)
{
   video_driver_state_t *video = video_state_get_ptr();
   int o, f;

   vshrink_driver.set_shader       = vshrink_set_shader;
   vshrink_poke.get_current_shader = vshrink_get_shader;
   vshrink_poke.shader_off_posts   = true;
   retro_atomic_store_release_int(&vshrink_logged, 0);
   retro_atomic_store_release_int(&vshrink_held, 0);
   retro_atomic_store_release_int(&vshrink_release, 0);
   retro_atomic_store_release_int(&vshrink_hold_release, (int)first);
   CHECK(video->poke->get_current_shader(video->data) == &vshrink_shader,
         "shader off: no preset to read with nothing asked for");
   vshrink_push(info, pixels, first, 0);
   CHECK(vshrink_wait_flag(&vshrink_held),
         "shader off: the first frame never drew");
   CHECK(video->current_video->set_shader(video->data, RARCH_SHADER_NONE,
            NULL), "shader off: refused");
   CHECK(vshrink_find('F', first) < 0,
         "shader off: it waited for the frame being drawn");
   CHECK(!video->poke->get_current_shader(video->data),
         "shader off: the preset that goes could still be read");
   vshrink_push(info, pixels, first + 1, 0);
   retro_atomic_store_release_int(&vshrink_release, 1);
   video_thread_wait_idle();
   video_thread_run_blocking(vshrink_noop, NULL);
   o = vshrink_find('O', 0);
   f = vshrink_find('F', first + 1);
   CHECK(o >= 0 && f > o, "shader off: the driver was told at %d, the "
         "frame after drew at %d", o, f);
   CHECK(video->poke->get_current_shader(video->data) == &vshrink_shader,
         "shader off: the driver's answer is not read once it is through");

   vshrink_poke.shader_off_posts = false;
   retro_atomic_store_release_int(&vshrink_logged, 0);
   video->current_video->set_shader(video->data, RARCH_SHADER_NONE, NULL);
   CHECK(vshrink_find('O', 0) >= 0,
         "shader off: a driver that needs the main thread was not waited for");
   retro_atomic_store_release_int(&vshrink_hold_release, 0);
   vshrink_driver.set_shader       = vshrink_inner->set_shader;
   vshrink_poke.get_current_shader = vshrink_inner_poke->get_current_shader;
   vshrink_poke.shader_off_posts   = vshrink_inner_poke->shader_off_posts;
}

static void lane_view_count_shrink(void)
{
   video_driver_state_t *video = video_state_get_ptr();
   thread_video_t *thr;
   video_frame_info_t info;
   uint32_t pixels[64];
   unsigned had = failures;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "view count lane");
   if (!(thr = (thread_video_t*)video->data))
      return;
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   video_thread_wait_idle();

   vshrink_thr                   = thr;
   vshrink_inner                 = thr->driver;
   vshrink_driver                = *thr->driver;
   vshrink_driver.frame          = vshrink_frame;
   vshrink_driver.poke_interface = vshrink_get_poke;
   vshrink_count                 = 0;
   set_driver(thr, &vshrink_driver);
   set_poke_from(thr, &vshrink_driver);

   memset(pixels, 0, sizeof(pixels));
   memset(&info, 0, sizeof(info));
   video_driver_build_info(&info);
   info.threaded_display_pacing     = false;
   info.input_driver_nonblock_state = true;
   info.views.views[0].width        = 8;
   info.views.views[0].height       = 4;
   info.views.views[1]              = info.views.views[0];
   info.views.views[1].y            = 4;
   info.views.views[1].screen       = 1;

   /* A core closing: two screens to none */
   vshrink_case("view count lane, close", &info, pixels,
         VSHRINK_FRAME, 1, 2, 0);
   /* A core's map shrinking, with a frame taken back from the ring */
   vshrink_case("view count lane, take-back", &info, pixels,
         VSHRINK_FRAME + 10, 2, 2, 1);
   /* A grow behind a queued frame: at once, while main waits */
   vshrink_case("view count lane, grow", &info, pixels,
         VSHRINK_FRAME + 20, 1, 1, 2);
   vshrink_posted_case(&info, pixels, VSHRINK_FRAME + 50, false);
   vshrink_posted_case(&info, pixels, VSHRINK_FRAME + 70, true);
   vshrink_off_case(&info, pixels, VSHRINK_FRAME + 60);
   /* A shrink behind a claimed frame and a pending one */
   vshrink_older_case("view count lane, two queued", &info, pixels,
         VSHRINK_FRAME + 30, false);
   /* A grow while a shrink still waits for a frame cancels it */
   vshrink_older_case("view count lane, shrink then grow", &info, pixels,
         VSHRINK_FRAME + 40, true);

   video->poke->set_view_count(video->data, 0);
   video_thread_wait_idle();
   set_driver(thr, vshrink_inner);
   set_poke_from(thr, vshrink_inner);
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] view count lane (a shrink waits for the frames queued before it)\n");
}

/* ------------------------------------------------------------------ */
/* Lane: a frame's views are laid out again only when something       */
/*   changed                                                          */
/*   video_driver_frame() keeps the map's snapshot and the layout      */
/*   from the last frame while the map, the frame's size and the      */
/*   layout's settings stay the same, and does both again when any    */
/*   of them changes. A sentinel left in the kept layout survives an  */
/*   unchanged frame and is gone after each change.                   */
/* ------------------------------------------------------------------ */

static uint32_t vkept_flags(void *data)
{
   (void)data;
   return 1u << GFX_CTX_FLAGS_VIDEO_VIEWS;
}

/* Two screens of w x 32 side by side in a frame of (2 * w) x 32. */
static void vkept_map(unsigned w)
{
   struct retro_video_view v[2];
   struct retro_video_views views;
   memset(v, 0, sizeof(v));
   v[0].width     = w;
   v[0].height    = 32;
   v[1]           = v[0];
   v[1].x         = w;
   v[1].screen    = 1;
   memset(&views, 0, sizeof(views));
   views.views     = v;
   views.num_views = 2;
   video_driver_set_views(&views);
}

/* Another place, swap or emphasis, @change 0 to 2, in @map */
static void vkept_rearrange(video_views_map_t *map, unsigned change)
{
   switch (change)
   {
      case 0:  map->place    ^= 0x33; break;
      case 1:  map->swap     ^= 0x12; break;
      default: map->emphasis ^= 0x2;  break;
   }
}

static bool vkept_arranged_same(const video_views_map_t *a,
      const video_views_map_t *b)
{
   return a->place == b->place && a->swap == b->swap
      && a->emphasis == b->emphasis;
}

#define VKEPT_SENTINEL 0x5a5a5a5au

/* One frame of (2 * w) x 32; whether the kept layout was laid out
 * again (the sentinel is gone), and it has the map's two screens. */
static bool vkept_frame(const char *what, uint32_t *pixels, unsigned w)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   bool again;
   video_st->views_layout.areas[1].dims = VKEPT_SENTINEL;
   video_driver_frame(pixels, 2 * w, 32, 2 * w * sizeof(uint32_t));
   again = video_st->views_layout.areas[1].dims != VKEPT_SENTINEL;
   CHECK(video_st->views_presented && video_st->views_layout.num_placements == 2,
         "views kept lane, %s: %u placements, presented %d", what,
         video_st->views_layout.num_placements,
         (int)video_st->views_presented);
   return again;
}

static void lane_views_layout_kept(void)
{
   static const char *const changes[] = {
      "Large Screen Ratio", "Screen Gap", "Small Screen Position",
      "Small Screen Size", "Rotation", "place", "swap", "emphasis" };
   static uint32_t pixels[128 * 32];
   settings_t *settings           = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   uint32_t (*get_flags)(void*)   = video_st->current_video_context.get_flags;
   unsigned layout                = settings->uints.video_screen_layout;
   unsigned out_dims              = video_driver_get_output_dims();
   unsigned gen, i;
   uint32_t row0, row1;
   unsigned had = failures;

   set_threaded_via_setting(false);
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   memset(pixels, 0, sizeof(pixels));
   video_driver_set_output_dims(VIDEO_SCALE_PACK(640, 480));
   video_st->current_video_context.get_flags = vkept_flags;
   settings->uints.video_screen_layout       = VIDEO_SCREEN_LAYOUT_VERTICAL;

   vkept_map(32);
   CHECK(vkept_frame("first", pixels, 32),
         "views kept lane: the first frame kept a stale layout");
   gen  = video_st->views_core_gen;
   row0 = video_st->views_layout.placements[1].dst.pos;
   CHECK(!vkept_frame("unchanged", pixels, 32),
         "views kept lane: an unchanged frame was laid out again");
   CHECK(video_st->views_core_gen == gen,
         "views kept lane: an unchanged frame snapshotted the map again");
   vkept_map(32);
   CHECK(!vkept_frame("map sent again", pixels, 32),
         "views kept lane: the same map sent again was laid out again");

   /* A layout setting */
   settings->uints.video_screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   CHECK(vkept_frame("layout setting", pixels, 32),
         "views kept lane: Screen Layout's change kept the old layout");
   row1 = video_st->views_layout.placements[1].dst.pos;
   CHECK(row1 != row0,
         "views kept lane: Horizontal placed screen 1 where Vertical did");
   CHECK(video_st->views_core_gen == gen,
         "views kept lane: a setting snapshotted the map again");

   /* Each on a frame drawn and on a paused one. The other value goes
    * into the last frame's copy, so the frame differs from it whatever
    * the settings are. */
   for (i = 0; i < 2 * ARRAY_SIZE(changes); i++)
   {
      video_views_layout_params_t *key = &video_st->views_layout_key;
      unsigned change                  = i % ARRAY_SIZE(changes);
      bool paused                      = i >= ARRAY_SIZE(changes);
      uint32_t *frame                  = paused ? NULL : pixels;
      gen = video_st->views_core_gen;
      switch (change)
      {
         case 0:  key->ratio          += 1.0f; break;
         case 1:  key->gap            += 8;    break;
         case 2:  key->small_position += 1;    break;
         case 3:  key->small_size     += 50;   break;
         case 4:  key->layout_rotation = (key->layout_rotation + 1) & 3u;
            break;
         default:
            vkept_rearrange(&video_st->views_frame, change - 5);
            vkept_rearrange(&video_st->views_published.core, change - 5);
            break;
      }
      CHECK(vkept_frame(changes[change], frame, 32),
            "views kept lane: another %s kept the old layout (paused %d)",
            changes[change], (int)paused);
      CHECK((video_st->views_core_gen != gen) == (change >= 5),
            "views kept lane: another %s moved the map's generation by %u",
            changes[change], video_st->views_core_gen - gen);
      CHECK(video_st->views_published.core_gen == video_st->views_core_gen
            && vkept_arranged_same(&video_st->views_published.core,
               &video_st->views_core),
            "views kept lane: a redraw was left the old %s (paused %d)",
            changes[change], (int)paused);
      CHECK(!vkept_frame(changes[change], frame, 32),
            "views kept lane: the same %s was laid out again (paused %d)",
            changes[change], (int)paused);
   }

   /* A new map */
   gen = video_st->views_core_gen;
   vkept_map(16);
   CHECK(vkept_frame("new map", pixels, 16),
         "views kept lane: a new map kept the old layout");
   CHECK(video_st->views_core_gen != gen,
         "views kept lane: a new map was not snapshotted");
   gen = video_st->views_core_gen;

   /* A new frame size the map still fits */
   video_driver_frame(pixels, 64, 32, 64 * sizeof(uint32_t));
   CHECK(video_st->views_core_gen != gen
         && video_st->views_frame_dims == VIDEO_SCALE_PACK(64, 32),
         "views kept lane: a new frame size was not snapshotted");

   /* A new window size */
   video_driver_set_output_dims(VIDEO_SCALE_PACK(320, 480));
   CHECK(vkept_frame("window size", pixels, 32),
         "views kept lane: a new window size kept the old layout");

   settings->uints.video_screen_layout       = layout;
   video_st->current_video_context.get_flags = get_flags;
   video_driver_set_output_dims(out_dims);
   vkept_map(0);
   video_driver_clear_views();
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] views kept lane (a frame lays its views out again only on a change)\n");
}

#ifdef HAVE_VIDEO_WINDOWS
/* ------------------------------------------------------------------ */
/* Lane: a screen window's lent slot is laid out again only on a      */
/*   change                                                           */
/*   video_driver_window_layout_lent() hands back a slot laid out     */
/*   from the same frame parameters, screens, size and core map as   */
/*   it is, and holds the frame's core map so the publish copies     */
/*   none. A sentinel left in each slot survives that, and is gone   */
/*   after a change, a plain lend or a blank.                         */
/* ------------------------------------------------------------------ */

#define WLENT_SENTINEL 0x5a5a5a5au

/* One frame's lend and publish of window 1; whether the slot was laid
 * out again (its sentinel gone), and whether its core map was copied
 * again (the map's sentinel gone). */
static void wlent_round(const video_windows_frame_t *f, unsigned screens,
      unsigned dims, bool *laid, bool *copied)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   video_window_layouts_t *box    = &video_st->window_layouts[0];
   video_window_layout_t *slot    = &box->slot[box->next];
   video_views_layout_t *l        = video_driver_window_layout_lent(f,
         &wlent_settings, 1, screens, dims);
   *laid   = l->areas[1].dims != WLENT_SENTINEL;
   *copied = slot->core_map.views[RETRO_VIDEO_VIEWS_MAX - 1].x
      != WLENT_SENTINEL;
   l->areas[1].dims = WLENT_SENTINEL;
   video_driver_publish_window_layout(1, 1, 0, l, &f->core, f->core_dims,
         dims);
   *copied = *copied
      || slot->core_map.views[RETRO_VIDEO_VIEWS_MAX - 1].x != WLENT_SENTINEL;
   slot->core_map.views[RETRO_VIDEO_VIEWS_MAX - 1].x = WLENT_SENTINEL;
}

/* Three rounds, one a slot: whether any slot was laid out (copied)
 * again. */
static void wlent_rounds(const video_windows_frame_t *f, unsigned screens,
      unsigned dims, bool *laid, bool *copied)
{
   unsigned i;
   *laid   = false;
   *copied = false;
   for (i = 0; i < 3; i++)
   {
      bool l, c;
      wlent_round(f, screens, dims, &l, &c);
      *laid   = *laid   || l;
      *copied = *copied || c;
   }
}

static void lane_window_layout_lent(void)
{
   static video_windows_frame_t f;
   struct retro_video_view v[2];
   unsigned dims = VIDEO_SCALE_PACK(640, 480);
   unsigned had  = failures;
   unsigned i;
   bool laid, copied;

   memset(v, 0, sizeof(v));
   v[0].width  = 32;
   v[0].height = 32;
   v[1]        = v[0];
   v[1].x      = 32;
   v[1].screen = 1;
   memset(&f, 0, sizeof(f));
   video_views_validate(v, 2, &f.core);
   f.core_dims   = VIDEO_SCALE_PACK(64, 32);
   f.core_gen    = 1;
   memset(&wlent_settings, 0, sizeof(wlent_settings));
   wlent_settings.stereo_mode = VIDEO_STEREO_MODE_2D;

   /* Every slot laid out once, and the map taken into each */
   wlent_rounds(&f, 3, dims, &laid, &copied);
   wlent_rounds(&f, 3, dims, &laid, &copied);
   wlent_rounds(&f, 3, dims, &laid, &copied);
   CHECK(!laid, "window lent lane: an unchanged frame was laid out again");
   CHECK(!copied, "window lent lane: an unchanged map was copied again");

   wlent_rounds(&f, 2, dims, &laid, &copied);
   CHECK(laid, "window lent lane: other screens kept the old layout");
   wlent_rounds(&f, 2, VIDEO_SCALE_PACK(320, 480), &laid, &copied);
   CHECK(laid, "window lent lane: another size kept the old layout");
   wlent_settings.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   wlent_rounds(&f, 3, dims, &laid, &copied);
   wlent_rounds(&f, 3, dims, &laid, &copied);
   CHECK(!laid && !copied,
         "window lent lane: a settled frame was laid out again");
   wlent_settings.screen_layout = VIDEO_SCREEN_LAYOUT_AUTO;
   wlent_rounds(&f, 3, dims, &laid, &copied);
   CHECK(laid && !copied,
         "window lent lane: Screen Layout's change (laid %d, copied %d)",
         (int)laid, (int)copied);
   for (i = 0; i < 4; i++)
   {
      switch (i)
      {
         case 0:  wlent_settings.ratio          = 3.0f; break;
         case 1:  wlent_settings.gap            = 8;    break;
         case 2:  wlent_settings.small_position = VIDEO_SMALL_POSITION_LEFT; break;
         default: wlent_settings.small_size     = 50;   break;
      }
      wlent_rounds(&f, 3, dims, &laid, &copied);
      CHECK(laid && !copied,
            "window lent lane: layout setting %u's change (laid %d, copied %d)",
            i, (int)laid, (int)copied);
      wlent_rounds(&f, 3, dims, &laid, &copied);
      CHECK(!laid && !copied,
            "window lent lane: layout setting %u unchanged was laid out again", i);
   }

   /* A new core map: laid out and copied */
   f.core.views[1].width = 16;
   f.core_gen++;
   wlent_rounds(&f, 3, dims, &laid, &copied);
   CHECK(laid && copied,
         "window lent lane: a new map (laid %d, copied %d)",
         (int)laid, (int)copied);

   /* A plain lend and a blank are written as their caller likes: the
    * next lent lays the slot out again */
   wlent_rounds(&f, 3, dims, &laid, &copied);
   video_driver_lend_window_layout(1)->areas[1].dims = WLENT_SENTINEL;
   video_driver_publish_window_layout(1, 1, 0,
         video_driver_lend_window_layout(1), &f.core, f.core_dims, dims);
   video_driver_window_layout_blank(1, dims)->areas[1].dims =
      WLENT_SENTINEL;
   video_driver_publish_window_layout(1, 1, 0,
         video_driver_lend_window_layout(1), &f.core, f.core_dims, dims);
   wlent_rounds(&f, 3, dims, &laid, &copied);
   CHECK(laid, "window lent lane: a lent slot's layout was trusted");

   /* Changing only a retained bezel layer's rect at the same core_gen
    * invalidates the lent slot, and pointer translation follows the
    * published layout while rejecting a stale generation. */
   f.core.num_screens            = 3;
   f.core.layer                  = 0x4u;
   f.core.image                  = 0x4u;
   f.core.image_tex[2]           = 1;
   f.core.stack.caps             = VIDEO_VIEWS_CAP_BLENDS;
   f.core.stack.bounds           = 0x4u;
   f.core.stack.count            = 1;
   f.core.stack.order[0]         = 2;
   f.core.stack.layers[2].root   = 1;
   f.core.stack.layers[2].blend  = RETRO_VIDEO_SCREEN_BLEND_NONE;
   f.core.stack.layers[2].opacity = 1.0f;
   f.core.stack.layers[2].x      = -1.0f;
   f.core.stack.layers[2].y      = 0.0f;
   f.core.stack.layers[2].width  = 1.0f;
   f.core.stack.layers[2].height = 1.0f;
   wlent_rounds(&f, 0x2u, dims, &laid, &copied);
   CHECK(laid && copied,
         "window lent lane: stack bezel added (laid %d, copied %d)",
         (int)laid, (int)copied);
   wlent_rounds(&f, 0x2u, dims, &laid, &copied);
   CHECK(!laid && !copied,
         "window lent lane: settled stack laid out again");
   f.core.stack.layers[2].width = 0.5f;
   wlent_rounds(&f, 0x2u, dims, &laid, &copied);
   CHECK(laid && copied,
         "window lent lane: retained bezel rect change kept old layout");
   {
      uint32_t pt  = 0;
      uint32_t oob = VIDEO_POS_PACK(-0x8000, -0x8000);
      /* Published with generation 1: center of root (right 2/3 of 640px)
       * maps inside screen 1; bezel on left maps off-screen; stale
       * generation 2 is rejected. */
      CHECK(video_driver_translate_window_point(1, 1, 480, 240, true, &pt)
               && pt != oob,
            "window lent lane: stack root pointer miss (%d,%d)",
            (int)VIDEO_POS_X(pt), (int)VIDEO_POS_Y(pt));
      CHECK(video_driver_translate_window_point(1, 1, 80, 240, true, &pt)
               && pt == oob,
            "window lent lane: stack bezel pointer hit (%d,%d)",
            (int)VIDEO_POS_X(pt), (int)VIDEO_POS_Y(pt));
      CHECK(!video_driver_translate_window_point(1, 2, 480, 240, true, &pt),
            "window lent lane: stale generation accepted");
   }

   video_driver_publish_window_layout(1, 0, 0, NULL, NULL, 0, 0);
   if (failures == had)
      fprintf(stderr, "[pass] window lent lane (a window's slot is laid out again only on a change)\n");
}

static uint32_t wlent_redraw_flags(void *unused)
{
   return vkept_flags(unused) | (1u << GFX_CTX_FLAGS_VIDEO_WINDOWS);
}

static void test_window_redraw_restriction(void)
{
   static video_views_redraw_t retained;
   static video_frame_info_t frame;
   static video_windows_frame_t window;
   static video_views_screens_t screens;
   static const unsigned turns[] = { 0, 1, 3, 0 };
   struct retro_video_view views[2];
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings = config_get_ptr();
   uint32_t (*get_flags)(void*) = video_st->current_video_context.get_flags;
   bool saved_windows = settings->bools.video_windows_enable;
   bool saved_images  = video_st->views_images;
   unsigned dims      = VIDEO_SCALE_PACK(640, 480);
   unsigned add       = RETRO_VIDEO_VIEWS_STATUS_BLEND_ADD;
   unsigned had       = failures;
   unsigned state, step;

   video_thread_wait_idle();
   settings->bools.video_windows_enable       = true;
   video_st->views_images                    = true;
   video_st->current_video_context.get_flags = wlent_redraw_flags;
   video_driver_views_publish_caps(add);
   memset(views, 0, sizeof(views));
   views[0].width = views[0].height = 32;
   views[1]        = views[0];
   views[1].x      = 32;
   views[1].screen = 1;
   memset(&retained, 0, sizeof(retained));
   retained.core_dims = VIDEO_SCALE_PACK(64, 32);
   retained.core_gen  = video_st->windows_redraw.core_gen + 1;
   retained.presented = true;
   retained.settings.stereo_mode = VIDEO_STEREO_MODE_2D;
   memcpy(retained.scaled, views, sizeof(views));
   memset(&screens, 0, sizeof(screens));
   screens.count = 2;
   screens.screens[1].blend = RETRO_VIDEO_SCREEN_BLEND_ADD;
   screens.screens[1].x = 1.0f;
   screens.screens[1].width = screens.screens[1].height = 1.0f;

   for (state = RETRO_VIDEO_SCREEN_STATE_ACTIVE;
         state <= RETRO_VIDEO_SCREEN_STATE_ABSENT;
         state += RETRO_VIDEO_SCREEN_STATE_ABSENT - RETRO_VIDEO_SCREEN_STATE_ACTIVE)
   {
      screens.screens[1].state = state;
      CHECK(video_views_validate(views, 2, &retained.core),
            "window restriction: invalid packed fixture");
      retained.core.layer = retained.core.upright = 2;
      retained.core_gen++;
      video_views_stack_resolve(&retained.core, &screens,
            add | VIDEO_VIEWS_CAP_UPRIGHT);
      for (step = 0; step < ARRAY_SIZE(turns); step++)
      {
         unsigned bounds = turns[step] ? 0 : 2;
         unsigned left_out = !bounds || state == RETRO_VIDEO_SCREEN_STATE_ABSENT
            ? 2 : 0;
         bool laid, copied;
         const video_window_layout_t *published;
         retained.settings.core_rotation = retained.settings.rotation = turns[step];
         memset(&frame, 0, sizeof(frame));
         frame.dims = dims;
         video_driver_redraw_views(&frame, retained.core_dims, &retained);
         CHECK(frame.views.stack.caps == add && frame.views.stack.bounds == bounds
               && frame.views.left_out == left_out,
               "window restriction: wrong frame eligibility at state %u step %u", state, step);
         CHECK(frame.windows && frame.windows->core_gen == retained.core_gen
               && frame.windows->core.stack.caps == add
               && frame.windows->core.stack.bounds == bounds
               && frame.windows->core.left_out == left_out,
               "window restriction: stale redraw map at state %u step %u", state, step);

         /* Exercise the lent cache independently of the redraw cache. */
         window.core = frame.views;
         window.core_gen = retained.core_gen;
         window.core_dims = retained.core_dims;
         wlent_settings = retained.settings;
         wlent_rounds(&window, 1, dims, &laid, &copied);
         published = video_driver_published_window_layout(1);
         CHECK(published && published->core_map.stack.bounds == bounds
               && published->core_map.left_out == left_out
               && copied == (step != 2),
               "window restriction: stale lent map or extra copy at state %u step %u",
               state, step);
         wlent_rounds(&window, 1, dims, &laid, &copied);
         CHECK(!laid && !copied,
               "window restriction: unchanged lend rebuilt at state %u step %u",
               state, step);
      }
   }
   CHECK(retained.core.stack.bounds == 2
         && retained.core.stack.caps == (add | VIDEO_VIEWS_CAP_UPRIGHT),
         "window restriction: the retained snapshot was modified");
   video_driver_publish_window_layout(1, 0, 0, NULL, NULL, 0, 0);
   video_driver_views_publish_caps(0);
   video_st->current_video_context.get_flags = get_flags;
   video_st->views_images                   = saved_images;
   settings->bools.video_windows_enable    = saved_windows;
   if (failures == had)
      fprintf(stderr, "[pass] window redraw restriction (both caches follow eligibility and restore)\n");
}

/* Another arrangement of the same screens reaches the windows' copy of
 * the map, a redraw's, and each window's layout, on a frame drawn and
 * on a paused one. */
static void test_window_rearranged(void)
{
   static const char *const changes[] = { "place", "swap", "emphasis" };
   static uint32_t pixels[64 * 32];
   static video_frame_info_t info;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   uint32_t (*get_flags)(void*)   = video_st->current_video_context.get_flags;
   const video_views_redraw_t *rd = &video_st->views_published;
   bool saved_windows             = settings->bools.video_windows_enable;
   unsigned dims                  = VIDEO_SCALE_PACK(640, 480);
   unsigned had                   = failures;
   unsigned i;
   bool laid, copied;

   settings->bools.video_windows_enable      = true;
   video_st->current_video_context.get_flags = wlent_redraw_flags;
   vkept_map(32);
   for (i = 0; i < 2 + 2 * ARRAY_SIZE(changes); i++)
   {
      /* Two rounds first fill the copies: the main thread holds one of a
       * window's three slots, and its next frame hands it back */
      bool fill        = i < 2;
      unsigned change  = fill ? 0 : (i - 2) % ARRAY_SIZE(changes);
      const char *what = fill ? "map" : changes[change];
      bool paused      = i >= 2 + ARRAY_SIZE(changes);
      if (!fill)
      {
         vkept_rearrange(&video_st->views_frame, change);
         vkept_rearrange(&video_st->views_published.core, change);
         vkept_rearrange(&video_st->windows.core, change);
         vkept_rearrange(&video_st->windows_redraw.core, change);
      }
      video_driver_frame(paused ? NULL : pixels, 64, 32,
            64 * sizeof(uint32_t));
      CHECK(video_st->views_presented
            && video_st->windows.core_gen == video_st->views_core_gen
            && vkept_arranged_same(&video_st->windows.core,
               &video_st->views_core),
            "window rearranged: the windows kept the old %s (paused %d)",
            what, (int)paused);
      wlent_settings = rd->settings;
      wlent_rounds(&video_st->windows, 2, dims, &laid, &copied);
      CHECK(fill || (laid && copied),
            "window rearranged: another %s (paused %d, laid %d, copied %d)",
            what, (int)paused, (int)laid, (int)copied);
      wlent_rounds(&video_st->windows, 2, dims, &laid, &copied);
      CHECK(!laid && !copied,
            "window rearranged: the same %s was laid out again", what);

      memset(&info, 0, sizeof(info));
      info.dims = dims;
      video_driver_redraw_views(&info, rd->core_dims, rd);
      CHECK(info.windows && info.windows->core_gen == video_st->views_core_gen
            && vkept_arranged_same(&info.windows->core, &video_st->views_core),
            "window rearranged: a redraw kept the old %s (paused %d)",
            what, (int)paused);
   }

   video_driver_publish_window_layout(1, 0, 0, NULL, NULL, 0, 0);
   settings->bools.video_windows_enable      = saved_windows;
   video_st->current_video_context.get_flags = get_flags;
   vkept_map(0);
   video_driver_clear_views();
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] window rearranged (each window and a redraw follow the screens' places)\n");
}
#endif

/* ------------------------------------------------------------------ */
/* Lane: a size pair survives its packed word                         */
/*   Several width/height pairs travel as one machine word in         */
/*   VIDEO_SCALE_PACK's layout. A store and a load that disagree on   */
/*   which half holds which axis give every consumer a transposed     */
/*   frame, and nothing else in the suite notices: the values are     */
/*   both there, both plausible, and every other lane passes. So      */
/*   each pair with a public accessor is round-tripped here at        */
/*   dimensions no square frame can hide, and the clamp is checked    */
/*   at the top of the range, where a mask would wrap an axis to a    */
/*   small number instead of pinning it.                              */
/* ------------------------------------------------------------------ */

static void lane_size_pair_round_trip(void)
{
   unsigned out_dims;
   unsigned had = failures;
   unsigned w, h;
   size_t   pitch;
   bool     has_pixels;
   static uint8_t pix[320 * 200 * sizeof(uint32_t)];

   /* The output size. */
   video_driver_set_output_dims(VIDEO_SCALE_PACK(1280, 720));
   out_dims = video_driver_get_output_dims();
   w = VIDEO_SCALE_W(out_dims);
   h = VIDEO_SCALE_H(out_dims);
   CHECK(w == 1280 && h == 720,
         "the output size came back %ux%u, not 1280x720", w, h);

   video_driver_set_output_dims(VIDEO_SCALE_PACK(VIDEO_SCALE_DIM_MAX + 1, 720));
   out_dims = video_driver_get_output_dims();
   w = VIDEO_SCALE_W(out_dims);
   h = VIDEO_SCALE_H(out_dims);
   CHECK(w == VIDEO_SCALE_DIM_MAX && h == 720,
         "an out-of-range output width came back as %u, not clamped to %u",
         w, VIDEO_SCALE_DIM_MAX);

   /* The cached frame's dimensions, through the seqlock the replay and
    * screenshot paths read them from. */
   memset(pix, 0x40, sizeof(pix));
   video_driver_cached_frame_publish(pix, VIDEO_SCALE_PACK(320, 200),
         320 * sizeof(uint32_t));
   CHECK(video_driver_cached_frame_info(&out_dims, &pitch, &has_pixels),
         "nothing was cached by a publish of a 320x200 frame");
   CHECK(out_dims == VIDEO_SCALE_PACK(320, 200),
         "the cached frame came back %ux%u, not 320x200",
         VIDEO_SCALE_W(out_dims), VIDEO_SCALE_H(out_dims));
   CHECK(pitch == 320 * sizeof(uint32_t),
         "the cached pitch came back %u", (unsigned)pitch);

   /* Not a frame the lanes after this one should find in the cache. */
   video_driver_cached_frame_invalidate();
   run_frames(2);

   if (failures == had)
      fprintf(stderr, "[pass] size-pair round-trip lane\n");
}

/* Heap traffic on the frame path.
 *
 * The emulation frame path makes no general-purpose heap calls today -
 * not unthreaded, not under the wrapper - and that is a property worth
 * keeping rather than a target to aim at: an allocation per frame is a
 * lock, a possible syscall and a fragmentation source on the one path
 * that must not have any. So this lane counts them, over sixty
 * frames of each configuration, and fails if any appear.
 *
 * The counting is glibc's malloc hooks by interposition: the harness
 * defines malloc/free/calloc/realloc, forwards to __libc_*, and counts.
 * Only where that interposition works and no allocator sanitizer is in
 * the way - ASan and TSan replace these symbols themselves, and their
 * own bookkeeping would be counted - so the lane runs on SAN=none and
 * says so otherwise. The menu is not the frame path and is not counted:
 * its lists allocate when they are built, by design. */
#if defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
#define HARNESS_COUNT_HEAP 1
#endif

/* A block a lane watches for: set when it is freed, where the heap
 * is counted. */
static void *heap_watch;
static bool  heap_watch_freed;

#ifdef HARNESS_COUNT_HEAP
extern void *__libc_malloc(size_t);
extern void  __libc_free(void*);
extern void *__libc_calloc(size_t, size_t);
extern void *__libc_realloc(void*, size_t);

static unsigned long heap_calls;
static bool          heap_counting;
/* Counts only calls made from this binary - the frontend - and not
 * the ICD's or a layer's, which allocate on their own submit paths. */
static bool          heap_own_only;
extern char          __executable_start, etext;
#define HEAP_COUNTS(ra) (heap_counting && (!heap_own_only \
      || ((const char*)(ra) >= &__executable_start \
         && (const char*)(ra) < &etext)))
/* Fault injection: the first realloc of nothing to exactly this many
 * bytes fails, once. 0 when unarmed. */
static size_t        heap_fail_realloc_new;

void *malloc(size_t n)
{
   if (HEAP_COUNTS(__builtin_return_address(0)))
      heap_calls++;
   return __libc_malloc(n);
}

void free(void *p)
{
   if (p && p == heap_watch)
      heap_watch_freed = true;
   __libc_free(p);
}

void *calloc(size_t a, size_t b)
{
   if (HEAP_COUNTS(__builtin_return_address(0)))
      heap_calls++;
   return __libc_calloc(a, b);
}

void *realloc(void *p, size_t n)
{
   if (HEAP_COUNTS(__builtin_return_address(0)))
      heap_calls++;
   if (!p && heap_fail_realloc_new && n == heap_fail_realloc_new)
   {
      heap_fail_realloc_new = 0;
      return NULL;
   }
   return __libc_realloc(p, n);
}

/* The GL drivers keep the names of their half-float textures in a set,
 * and draw the rest as SDR: a texture the set cannot hold must not be
 * handed out to be drawn wrong. Right after a video reinit the set is
 * empty, so the half-float load's first growth of it is made to fail:
 * the load must come back refused. */
static void lane_gl_fp16_set_full(void)
{
   static uint16_t px[4 * 4 * 4];
   struct texture_image img;
   uintptr_t tex = 1;
   unsigned had  = failures;

   if (!video_driver_supports_texture_format(TEXTURE_GPU_FORMAT_RGBA16F))
   {
      fprintf(stderr, "[skip] fp16 set lane (no half-float textures)\n");
      return;
   }
   set_threaded_via_setting(true);
   run_frames(2);
   set_threaded_via_setting(false);
   run_frames(2);
   memset(&img, 0, sizeof(img));
   img.width  = 4;
   img.height = 4;
   img.pixels = (uint32_t*)px;
   img.fp16   = true;
   heap_fail_realloc_new = 32 * sizeof(unsigned);
   if (!video_driver_texture_load(&img, TEXTURE_FILTER_LINEAR, &tex))
      tex = 0;
   CHECK(heap_fail_realloc_new == 0,
         "fp16 set lane: the load never grew the set");
   heap_fail_realloc_new = 0;
   CHECK(tex == 0, "fp16 set lane: a half-float texture the set could "
         "not hold was handed out (%lx)", (unsigned long)tex);
   if (tex)
      video_driver_texture_unload(&tex);
   /* and with room, it loads */
   tex = 0;
   video_driver_texture_load(&img, TEXTURE_FILTER_LINEAR, &tex);
   CHECK(tex != 0, "fp16 set lane: no half-float texture with room");
   if (tex)
      video_driver_texture_unload(&tex);
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] fp16 set lane (refused when the set cannot "
            "grow)\n");
}

static unsigned long heap_calls_over(unsigned frames)
{
   /* Settle first: the first frames after a driver change still build
    * things. What is measured is the steady state. */
   run_frames(30);
   heap_calls    = 0;
   heap_counting = true;
   run_frames(frames);
   heap_counting = false;
   return heap_calls;
}

static void lane_frame_path_heap(void)
{
   unsigned had = failures;
   unsigned long unthreaded, threaded;

   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   CHECK(!menu_is_up(), "heap lane: menu still up");

   set_threaded_via_setting(false);
   run_frames(10);
   unthreaded = heap_calls_over(60);

   set_threaded_via_setting(true);
   run_frames(10);
   expect_wrapper(true, "heap lane");
   threaded   = heap_calls_over(60);

   CHECK(unthreaded == 0,
         "unthreaded frame path made %lu heap calls over 60 frames", unthreaded);
   CHECK(threaded == 0,
         "threaded frame path made %lu heap calls over 60 frames", threaded);

   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] frame-path heap lane (0 heap calls in 60 frames, threaded and not)\n");
}
#else
static void lane_frame_path_heap(void)
{
   fprintf(stderr, "[skip] frame-path heap lane (needs glibc, no allocator sanitizer)\n");
}

static void lane_gl_fp16_set_full(void)
{
   fprintf(stderr, "[skip] fp16 set lane (needs glibc, no allocator sanitizer)\n");
}
#endif

/* Lane: the driver's rebuild paths under the wrapper, with a core
 * running. A shader-chain rebuild (set_shader), a font reload and a
 * viewport churn each used to drain the whole queue - every one from
 * under queue_lock on Vulkan - before destroying what a frame in flight
 * still referenced. They now wait on the driver's own fences or park
 * the objects on a deferred list. Frames keep flowing through each,
 * nothing is torn down while a frame still reads it (the validation
 * layer says so on the CI Vulkan lane), and the wrapper comes back
 * intact. */
static void lane_driver_reloads(void)
{
   unsigned had = failures;
   unsigned i;
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned long long f0;
   unsigned long long ran;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "reload lane");
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(3);
   f0 = core_frames();

   for (i = 0; i < 6; i++)
   {
      /* Chain rebuild between two frames, with the previous frame
       * possibly still on the GPU. */
      if (video_st->current_video->set_shader)
         video_st->current_video->set_shader(video_st->data,
               RARCH_SHADER_NONE, NULL);
      run_frames(2);

      /* Font reload: rebuild the OSD font at a new size, as a
       * font-size change does, with the atlas of the old one possibly
       * still bound by a frame in flight. */
      font_driver_reinit_osd(NULL, 12.0f + (float)(i & 1));
      run_frames(2);

      /* Viewport churn: the size change is what tears the swapchain
       * down on a real driver. */
      if (video_st->current_video->set_viewport)
         video_st->current_video->set_viewport(video_st->data,
               VIDEO_SCALE_PACK(320 + 64 * (i & 1), 240 + 48 * (i & 1)), true, true);
      run_frames(2);
   }
   video_thread_wait_idle();
   expect_wrapper(true, "after reloads");
   ran = core_frames() - f0;
   CHECK(ran > 0, "reload lane: the frontend accepted no frames");

   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   set_threaded_via_setting(false);
   run_frames(2);

   if (failures == had)
      fprintf(stderr, "[pass] driver-reload lane (%llu frames through 6 rebuilds)\n",
            ran);
}

static void lane_waiter_call(void)
{
   thread_video_t *thr;
   uintptr_t self;
   video_driver_state_t *video_st = video_state_get_ptr();

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "waiter-call lane");
   thr           = (thread_video_t*)video_st->data;
   video_thread_wait_idle();
   wclane_inner  = thr->driver;
   wclane_driver = *thr->driver;
   wclane_driver.set_shader = wclane_set_shader;
   set_driver(thr, &wclane_driver);
   wclane_calls  = 0;
   wclane_call_thread = 0;
   self          = sthread_get_current_thread_id();

   /* Through the wrapper: the main thread sends set_shader and waits,
    * as it does for a preset; the video thread's driver asks for the
    * call. */
   video_st->current_video->set_shader(video_st->data, RARCH_SHADER_NONE,
         "any");

   CHECK(wclane_calls == 1, "waiter call ran %u times, expected 1", wclane_calls);
   CHECK(wclane_call_thread == self,
         "waiter call ran on the wrong thread (not the one waiting for the reply)");
   CHECK(wclane_before_reply, "waiter call had not run when the command continued");

   /* With no waiter - called outside a command, from the video thread's
    * own frame - it must run on the caller rather than hang: the driver
    * asks from inside frame() here. */
   video_thread_wait_idle();
   set_driver(thr, wclane_inner);
   run_frames(2);
   printf("   waiter-call lane: call ran on the waiting thread, before the reply\n");
}

/* Shared by the two zero-copy lanes: mode 1 pushes the loan's start,
 * mode 2 a cropped window inside it (an offset pointer, the loan's
 * pitch). Both must be published from the lent slot, no copy. */
static void lane_zero_copy_mode(int mode, const char *name)
{
   unsigned had = failures;
   dylib_t lib = runloop_state_get_ptr()->lib_handle;
   void (*use_fb)(int) = lib ? (void (*)(int))dylib_proc(lib, "harness_core_use_framebuffer") : NULL;
   unsigned (*granted)(void) = lib ? (unsigned (*)(void))dylib_proc(lib, "harness_core_fb_granted") : NULL;
   thread_video_t *thr;
   unsigned g0, g1, zc0, zc1;

   CHECK(use_fb && granted, "harness core lacks the framebuffer exports");
   if (!use_fb || !granted)
      return;

   /* The core only runs with the menu closed, so close it for the lane
    * and reopen it after. */
   set_threaded_via_setting(true);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(10);
   expect_wrapper(true, name);
   use_fb(mode);

   /* Most asks granted, and those frames published from the lent slot.
    * Dupes (every third frame) ask and then push NULL, so the loan
    * lapses; oversize frames are declined. */
   run_frames(2);
   thr = (thread_video_t*)video_state_get_ptr()->data;
   g0  = granted();
   zc0 = (unsigned)thr->frame.zero_copy_count;
   run_frames(60);
   video_thread_wait_idle();
   g1  = granted();
   zc1 = (unsigned)thr->frame.zero_copy_count;
   CHECK(g1 - g0 >= 30, "%s: zero-copy on but only %u of 60 asks granted", name, g1 - g0);
   CHECK(zc1 - zc0 >= 20, "%s: only %u frames published zero-copy for %u grants", name, zc1 - zc0, g1 - g0);
   CHECK(zc1 - zc0 <= g1 - g0, "%s: %u zero-copy frames for %u grants", name, zc1 - zc0, g1 - g0);

   use_fb(0);
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   set_threaded_via_setting(false);

   if (failures == had)
      fprintf(stderr, "[pass] %s (%u grants, %u zero-copy frames)\n",
            name, g1 - g0, zc1 - zc0);
}

/* ------------------------------------------------------------------ */
/* Lane: the cached frame redrawn while paused                         */
/*   Each paused redraw pushes the cached frame again; every one has   */
/*   to reach the driver as the frame pushed, and none is copied once  */
/*   the wrapper has it. A cropped window into a lent slot is already  */
/*   in the wrapper's memory: copied, it was copied over itself. The   */
/*   core's own buffer is copied by the first redraw only.             */
/* ------------------------------------------------------------------ */

#define PLREP_W      320
#define PLREP_CROP_X 8
#define PLREP_CROP_Y 4

static video_driver_t        plrep_driver;
static const video_driver_t *plrep_inner;
static uint32_t              plrep_want_first;
static uint32_t              plrep_want_last;
static unsigned              plrep_frames;
static unsigned              plrep_bad;
static bool                  plrep_rgb32;

static uint32_t plrep_px(const uint8_t *p)
{
   return plrep_rgb32 ? *(const uint32_t*)p : *(const uint16_t*)p;
}

static bool plrep_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   if (     frame && frame != RETRO_HW_FRAME_BUFFER_VALID
         && video_info && video_info->frame_repeat)
   {
      const uint8_t *f = (const uint8_t*)frame;
      unsigned w       = VIDEO_SCALE_W(dims);
      unsigned h       = VIDEO_SCALE_H(dims);
      plrep_frames++;
      if (     !w || !h
            || plrep_px(f) != plrep_want_first
            || plrep_px(f + (size_t)(h - 1) * pitch
               + (size_t)(w - 1) * (plrep_rgb32 ? 4 : 2)) != plrep_want_last)
         plrep_bad++;
   }
   return plrep_inner->frame(data, frame, dims, frame_count, pitch,
         msg, video_info);
}

static void lane_paused_repeat_mode(int mode, const char *name)
{
   unsigned had = failures;
   dylib_t lib = runloop_state_get_ptr()->lib_handle;
   void (*use_fb)(int) = lib ? (void (*)(int))dylib_proc(lib, "harness_core_use_framebuffer") : NULL;
   unsigned (*last)(void) = lib ? (unsigned (*)(void))dylib_proc(lib, "harness_core_last_pushed") : NULL;
   unsigned (*written)(void) = lib ? (unsigned (*)(void))dylib_proc(lib, "harness_core_last_written") : NULL;
   unsigned (*lent)(void) = lib ? (unsigned (*)(void))dylib_proc(lib, "harness_core_last_lent") : NULL;
   unsigned (*oversize)(void) = lib ? (unsigned (*)(void))dylib_proc(lib, "harness_core_last_oversize") : NULL;
   thread_video_t *thr;
   unsigned n, out_w, out_h, crop_x, crop_y, i;
   uint64_t zc;

   CHECK(use_fb && last && written && lent && oversize,
         "harness core lacks the framebuffer exports");
   if (!use_fb || !last || !written || !lent || !oversize)
      return;

   set_threaded_via_setting(true);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(10);
   expect_wrapper(true, name);
   thr = (thread_video_t*)video_state_get_ptr()->data;

   video_thread_wait_idle();
   plrep_inner        = thr->driver;
   plrep_driver       = *thr->driver;
   plrep_driver.frame = plrep_frame;
   set_driver(thr, &plrep_driver);

   use_fb(mode);
   run_frames(8);
   /* The cached frame has to be a loan's: the core's oversize frame,
    * and one whose loan was declined, are pushed from its own buffer.
    * Nor may it be the oversize one from its own: how many frames ran
    * before this lane hangs on the machine, and that is no 240 rows. */
   for (i = 0; (oversize() || (mode && !lent())) && i < 64; i++)
      run_frames(1);
   CHECK(!mode || lent(), "%s: no frame pushed from a loan", name);
   video_thread_wait_idle();

   /* The pattern the core wrote: pixel i of the loan is run + i. Its
    * own buffer holds the last run's, a dupe's too: the cached frame
    * points there. */
   plrep_rgb32      = thr->info.rgb32;
   n                = mode == 0 ? written() : last();
   crop_x           = mode == 2 ? PLREP_CROP_X : 0;
   crop_y           = mode == 2 ? PLREP_CROP_Y : 0;
   out_w            = PLREP_W - 2 * crop_x;
   out_h            = 240 - 2 * crop_y;
   plrep_want_first = n + crop_y * PLREP_W + crop_x;
   plrep_want_last  = n + (crop_y + out_h - 1) * PLREP_W
      + crop_x + out_w - 1;
   if (!plrep_rgb32)
   {
      plrep_want_first &= 0xffff;
      plrep_want_last  &= 0xffff;
   }
   plrep_frames     = 0;
   plrep_bad        = 0;
   zc               = thr->frame.zero_copy_count;

   command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   CHECK(menu_is_up(), "%s: menu did not open", name);
   run_frames(24);
   video_thread_wait_idle();
   zc               = thr->frame.zero_copy_count - zc;

   CHECK(plrep_frames >= 8, "%s: only %u redraws reached the driver",
         name, plrep_frames);
   CHECK(plrep_bad == 0, "%s: %u of %u redraws differ from the frame "
         "pushed", name, plrep_bad, plrep_frames);
   CHECK(zc + (mode == 2 ? 0 : 1) >= plrep_frames,
         "%s: %u of %u redraws copied the frame", name,
         plrep_frames - (unsigned)zc, plrep_frames);

   use_fb(0);
   command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   set_driver(thr, plrep_inner);
   set_threaded_via_setting(false);
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);

   if (failures == had)
      fprintf(stderr, "[pass] %s (%u redraws, %u in place)\n",
            name, plrep_frames, (unsigned)zc);
}

static void lane_paused_lent_repeat(void)
{
   lane_paused_repeat_mode(2, "paused repeat lane, cropped loan");
   lane_paused_repeat_mode(0, "paused repeat lane, core's own buffer");
}

static bool capacity_accept_format;

static bool capacity_set_format(void *data, bool rgb32, unsigned scale)
{
   (void)data; (void)rgb32; (void)scale;
   return capacity_accept_format;
}

static void framebuffer_capacity_updates(video_driver_state_t *video_st,
      thread_video_t *thr)
{
   const video_poke_interface_t *saved_poke = thr->poke;
   video_poke_interface_t poke = *saved_poke;
   bool rgb32 = thr->info.rgb32;
   unsigned scale = thr->info.input_scale;
   size_t bytes = thr->frame.buffer_size;

   poke.set_frame_format = capacity_set_format;
   set_poke(thr, &poke);
   capacity_accept_format = false;
   CHECK(!video_st->poke->set_frame_format(video_st->data, !rgb32, scale * 2),
         "rejected framebuffer format reported success");
   CHECK(thr->frame.buffer_size > bytes && thr->info.rgb32 == rgb32
         && thr->frame.pixel_capacity == thr->frame.buffer_size /
            (thr->info.source_fp16 ? 8 : (rgb32 ? 4 : 2)),
         "growth followed by format refusal left a stale pixel capacity");
   capacity_accept_format = true;
   CHECK(video_st->poke->set_frame_format(video_st->data, !rgb32, scale * 2),
         "new framebuffer format was refused");
   CHECK(thr->frame.pixel_capacity == thr->frame.buffer_size /
         (thr->info.source_fp16 ? 8 : (!rgb32 ? 4 : 2)),
         "format change left a stale pixel capacity");
   CHECK(video_st->poke->set_frame_format(video_st->data, rgb32, scale),
         "original framebuffer format was not restored");
   CHECK(thr->frame.pixel_capacity == thr->frame.buffer_size /
         (thr->info.source_fp16 ? 8 : (rgb32 ? 4 : 2)),
         "restored framebuffer format left a stale pixel capacity");
   /* A worker redraw holding the stock loan: a format that fits the
    * buffers is taken, one that must replace them is not. */
   retro_atomic_store_release_int(&thr->frame.stock_loan, -1);
   CHECK(video_st->poke->set_frame_format(video_st->data, rgb32, scale),
         "a format that fits was refused while a redraw held the stock loan");
   bytes = thr->frame.buffer_size;
   CHECK(!video_st->poke->set_frame_format(video_st->data, rgb32, scale * 4)
         && thr->frame.buffer_size == bytes,
         "buffers held by a redraw's stock loan were replaced");
   CHECK(retro_atomic_load_acquire_int(&thr->frame.stock_loan) == -1,
         "a format change took the stock loan from the redraw");
   retro_atomic_store_release_int(&thr->frame.stock_loan, 0);
   set_poke(thr, saved_poke);
}

static void framebuffer_capacity_cases(video_driver_state_t *video_st,
      thread_video_t *thr)
{
   static const unsigned heights[] = {32, 16, 8};
   static const size_t capacities[] = {512, 256, 128};
   static const size_t pitches[] = {32, 64, 128};
   struct retro_framebuffer fb;
   size_t saved_size = thr->frame.buffer_size;
   size_t saved_capacity = thr->frame.pixel_capacity;
   bool saved_rgb32 = thr->info.rgb32;
   bool saved_fp16 = thr->info.source_fp16;
   unsigned fmt;

   thr->frame.buffer_size = 1025;
   for (fmt = 0; fmt < 3; fmt++)
   {
      thr->info.rgb32 = fmt == 1;
      thr->info.source_fp16 = fmt == 2;
      thr->frame.pixel_capacity = capacities[fmt];
      memset(&fb, 0, sizeof(fb));
      fb.width = 16;
      fb.height = heights[fmt];
      fb.access_flags = RETRO_MEMORY_ACCESS_WRITE;
      CHECK(video_st->poke->get_current_software_framebuffer(video_st->data, &fb),
            "exact-capacity framebuffer refused for format %u", fmt);
      CHECK(fb.pitch == pitches[fmt], "framebuffer pitch differs for format %u", fmt);
      fb.height++;
      CHECK(!video_st->poke->get_current_software_framebuffer(video_st->data, &fb),
            "oversized framebuffer accepted for format %u", fmt);
      fb.width = 0;
      CHECK(!video_st->poke->get_current_software_framebuffer(video_st->data, &fb),
            "zero-width framebuffer accepted");
      fb.width = 16;
      fb.height = 0;
      CHECK(!video_st->poke->get_current_software_framebuffer(video_st->data, &fb),
            "zero-height framebuffer accepted");
      fb.width = fb.height = 65536;
      CHECK(!video_st->poke->get_current_software_framebuffer(video_st->data, &fb),
            "32-bit byte-count overflow accepted for format %u", fmt);
      fb.width = fb.height = 1u << 31;
      CHECK(!video_st->poke->get_current_software_framebuffer(video_st->data, &fb),
            "64-bit byte-count overflow accepted for format %u", fmt);
      fb.width = fb.height = UINT_MAX;
      CHECK(!video_st->poke->get_current_software_framebuffer(video_st->data, &fb),
            "maximum unsigned dimensions accepted for format %u", fmt);
   }
   thr->frame.buffer_size = 0;
   thr->frame.pixel_capacity = 0;
   fb.width = fb.height = 1;
   CHECK(!video_st->poke->get_current_software_framebuffer(video_st->data, &fb),
         "empty framebuffer capacity accepted pixels");
   thr->info.rgb32 = saved_rgb32;
   thr->info.source_fp16 = saved_fp16;
   thr->frame.buffer_size = saved_size;
   thr->frame.pixel_capacity = saved_capacity;
}


/* The slot a loan goes to holds mem[@m]; the other one a buffer of its
 * own, busy, so it is never a candidate. Both on one buffer would be a
 * buffer they share, which is never lent. */
static void pool_slots(thread_video_t *thr, int m, void *buffer)
{
   /* Where the loan goes, as thread_get_current_software_framebuffer()
    * picks it: the ring is idle here */
   int st        = retro_atomic_load_acquire_int(&thr->frame.state);
   unsigned tail = VIDEO_THREAD_RING_TAIL_OF(st);
   int other     = VIDEO_THREAD_FRAME_MEM - 1;
   if (VIDEO_THREAD_RING_PENDING_OF(st) == 1 && !VIDEO_THREAD_RING_BUSY_OF(st))
      tail ^= 1;
   thr->frame.slot[tail].mem        = m;
   thr->frame.slot[tail].buffer     = (uint8_t*)buffer;
   thr->frame.slot[tail ^ 1].mem    = other;
   thr->frame.slot[tail ^ 1].buffer = thr->frame.mem[other].ptr;
   retro_atomic_store_release_int(&thr->frame.mem[other].busy, 1);
}

/* Capture the actual worker input for a crop that ends on the last
 * byte of a host loan. The source pitch includes one skipped pixel. */
static struct
{
   unsigned calls, bpp;
   const uint8_t *last_row;
   const uint8_t *pitched;
   const uint8_t *pack_source;
   unsigned pack_pitch, pack_rows;
   bool matched;
} crop_tail;

static bool crop_tail_frame(void *data, const void *frame,
      unsigned dims, uint64_t count, unsigned pitch, const char *msg,
      video_frame_info_t *info)
{
   unsigned i;
   const uint8_t *pixels = (const uint8_t*)frame;
   if (!pixels || count != 12345)
      return true;
   crop_tail.calls++;
   if (crop_tail.pack_source)
   {
      crop_tail.matched = dims == VIDEO_SCALE_PACK(3, crop_tail.pack_rows)
         && pitch == 3 * crop_tail.bpp && pixels != crop_tail.pack_source;
      for (i = 0; crop_tail.matched && i < crop_tail.pack_rows; i++)
         crop_tail.matched = !memcmp(pixels + i * pitch,
               crop_tail.pack_source + i * crop_tail.pack_pitch, pitch);
      return true;
   }
   if (crop_tail.pitched)
   {
      crop_tail.matched = dims == VIDEO_SCALE_PACK(3, 4)
         && pitch == 4 * crop_tail.bpp && pixels == crop_tail.pitched;
      return true;
   }
   if (crop_tail.last_row)
   {
      crop_tail.matched = dims == VIDEO_SCALE_PACK(3, 1)
         && pitch == 3 * crop_tail.bpp && pixels == crop_tail.last_row;
      return true;
   }
   crop_tail.matched = dims == VIDEO_SCALE_PACK(3, 4)
      && pitch == 3 * crop_tail.bpp;
   for (i = 0; crop_tail.matched && i < 4 * pitch; i++)
      if (pixels[i] != (uint8_t)((i / pitch * 4 + 1) * crop_tail.bpp + i % pitch))
         crop_tail.matched = false;
   return true;
}

static void framebuffer_crop_tail(video_driver_state_t *video, thread_video_t *thr)
{
   const video_driver_t *saved = thr->driver;
   video_driver_t probe = *saved;
   video_frame_info_t info;
   struct retro_framebuffer fb;
   size_t size = thr->frame.buffer_size;
   size_t capacity = thr->frame.pixel_capacity;
   unsigned i, pass;
   bool granted;

   /* The null driver exercises host loans without device-specific maps. */
   if (strcmp(saved->ident, "null") != 0)
      return;
   if (saved->frame == video_null_frame)
   {
      uint32_t core_pixels[32];
      unsigned slot = VIDEO_THREAD_RING_TAIL_OF(
            retro_atomic_load_acquire_int(&thr->frame.state));
      uint8_t before = thr->frame.slot[slot].buffer[0];
      memset(core_pixels, before ^ 0xff, sizeof(core_pixels));
      memset(&info, 0, sizeof(info));
      video_driver_build_info(&info);
      harness_frame_stamp(&info);
      video->current_video->frame(thr, core_pixels, VIDEO_SCALE_PACK(4, 4),
            12344, sizeof(core_pixels) / 4, NULL, &info);
      video_thread_wait_idle();
      CHECK(thr->frame.slot[slot].count == 12344 && !thr->frame.slot[slot].dupe,
            "null driver lost the real frame submission");
      CHECK(thr->frame.slot[slot].buffer[0] == before,
            "null driver copied unused core pixels");
   }
   crop_tail.bpp = thr->info.source_fp16 ? 8 : (thr->info.rgb32 ? 4 : 2);
   thr->frame.pixel_capacity = 16;
   thr->frame.buffer_size = 16 * crop_tail.bpp;
   memset(&fb, 0, sizeof(fb));
   fb.width = fb.height = 4;
   fb.access_flags = RETRO_MEMORY_ACCESS_WRITE;
   granted = video->poke->get_current_software_framebuffer(thr, &fb);
   CHECK(granted && fb.pitch == 4 * crop_tail.bpp,
         "cropped host frame: 4x4 loan unavailable");
   if (granted && fb.pitch == 4 * crop_tail.bpp)
   {
      uint8_t *loan = (uint8_t*)fb.data;
      for (i = 0; i < thr->frame.buffer_size; i++)
         loan[i] = (uint8_t)i;
      probe.frame = crop_tail_frame;
      probe.unpadded_tail_alignment = 0;
      set_driver(thr, &probe);
      memset(&info, 0, sizeof(info));
      video_driver_build_info(&info);
      info.threaded_display_pacing = false;
      for (pass = 0; pass < 2; pass++)
      {
         crop_tail.calls = 0;
         crop_tail.matched = false;
         info.frame_repeat = pass != 0;
         harness_frame_stamp(&info);
         video->current_video->frame(thr, loan + crop_tail.bpp,
               VIDEO_SCALE_PACK(3, 4), 12345, (unsigned)fb.pitch, NULL, &info);
         video_thread_wait_idle();
         CHECK(crop_tail.calls && crop_tail.matched,
               "cropped host frame: wrong worker pixels or layout on pass %u", pass);
      }
      for (i = 0; i < thr->frame.buffer_size; i++)
         CHECK(loan[i] == (uint8_t)i, "cropped host frame: loan byte %u changed", i);
      crop_tail.last_row = loan + 13 * crop_tail.bpp;
      crop_tail.matched = false;
      harness_frame_stamp(&info);
      video->current_video->frame(thr, crop_tail.last_row, VIDEO_SCALE_PACK(3, 1),
            12345, (unsigned)fb.pitch, NULL, &info);
      video_thread_wait_idle();
      CHECK(crop_tail.matched, "cropped host frame: single row copied or truncated");
      crop_tail.last_row = NULL;
      for (pass = 0; pass < 2; pass++)
      {
         probe.unpadded_tail_alignment = pass ? crop_tail.bpp : saved->unpadded_tail_alignment;
         crop_tail.pitched = loan + crop_tail.bpp - (pass ? 0 : 1);
         crop_tail.matched = false;
         harness_frame_stamp(&info);
         video->current_video->frame(thr, crop_tail.pitched, VIDEO_SCALE_PACK(3, 4),
               12345, (unsigned)fb.pitch, NULL, &info);
         video_thread_wait_idle();
         CHECK(crop_tail.matched, "cropped host frame: pitched rows copied or truncated");
      }
      crop_tail.pitched = NULL;
      /* Misalign only the start, then only the stride. */
      for (pass = 0; pass < 2; pass++)
      {
         crop_tail.pack_source = loan + (pass ? 2 * crop_tail.bpp : crop_tail.bpp - 1);
         crop_tail.pack_pitch  = pass ? 5 * crop_tail.bpp + 1 : (unsigned)fb.pitch;
         crop_tail.pack_rows   = pass ? 3 : 4;
         crop_tail.matched = false;
         harness_frame_stamp(&info);
         video->current_video->frame(thr, crop_tail.pack_source,
               VIDEO_SCALE_PACK(3, crop_tail.pack_rows), 12345,
               crop_tail.pack_pitch, NULL, &info);
         video_thread_wait_idle();
         CHECK(crop_tail.matched, "cropped host frame: misaligned layout %u", pass);
      }
      crop_tail.pack_source = NULL;
      set_driver(thr, saved);
   }
   thr->frame.buffer_size = size;
   thr->frame.pixel_capacity = capacity;
}

static void lane_cached_framebuffer(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;
   unsigned had = failures, i;
   unsigned char saved_mem[sizeof(((thread_video_t*)0)->frame.mem)];
   uint8_t *saved_buffer[2], *saved_spare;
   int saved_index[2], saved_spare_mem, saved_lent;
   static uint8_t uncached, cached, host;
   struct retro_framebuffer fb;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "cached framebuffer preference");
   thr = (thread_video_t*)video_st->data;
   video_thread_wait_idle();
   CHECK(thr->frame.pixel_capacity == thr->frame.buffer_size /
         (thr->info.source_fp16 ? 8 : (thr->info.rgb32 ? 4 : 2)),
         "initial framebuffer pixel capacity is stale");
   CHECK(!thr->frame.mem_busy, "synthetic framebuffer pool needs an idle driver");
   if (thr->frame.mem_busy)
      return;
   framebuffer_crop_tail(video_st, thr);
   memcpy(saved_mem, thr->frame.mem, sizeof(saved_mem));
   saved_spare = thr->frame.spare;
   saved_spare_mem = thr->frame.spare_mem;
   saved_lent = thr->frame.lent;
   for (i = 0; i < 2; i++)
   {
      saved_buffer[i] = thr->frame.slot[i].buffer;
      saved_index[i] = thr->frame.slot[i].mem;
   }
   pool_slots(thr, 0, &uncached);
   thr->frame.spare_mem = -1;
   thr->frame.spare = NULL;
   for (i = 0; i < VIDEO_THREAD_FRAME_MEM; i++)
   {
      thr->frame.mem[i].ptr = &host;
      thr->frame.mem[i].size = thr->frame.buffer_size;
      thr->frame.mem[i].id = 0;
      thr->frame.mem[i].cached = true;
      retro_atomic_store_release_int(&thr->frame.mem[i].busy, 1);
   }
   thr->frame.mem[0].ptr = &uncached;
   thr->frame.mem[0].id = 1;
   thr->frame.mem[0].cached = false;
   retro_atomic_store_release_int(&thr->frame.mem[0].busy, 0);
   thr->frame.mem[1].ptr = &cached;
   thr->frame.mem[1].id = 2;
   retro_atomic_store_release_int(&thr->frame.mem[1].busy, 0);

   retro_atomic_store_release_int(&thr->frame.mem[3].busy, 0);
   memset(&fb, 0, sizeof(fb));
   fb.width = fb.height = 16;
   fb.access_flags = RETRO_MEMORY_ACCESS_WRITE | RETRO_MEMORY_ACCESS_READ;
   CHECK(video_st->poke->get_current_software_framebuffer(video_st->data, &fb),
         "read/write framebuffer was declined");
   CHECK(fb.data == &cached && (fb.memory_flags & RETRO_MEMORY_TYPE_CACHED),
         "read/write loan ignored available cached driver memory");

   pool_slots(thr, 2, &host);
   retro_atomic_store_release_int(&thr->frame.mem[2].busy, 0);
   retro_atomic_store_release_int(&thr->frame.mem[3].busy, 1);
   thr->frame.mem[1].cached = false;
   CHECK(video_st->poke->get_current_software_framebuffer(video_st->data, &fb),
         "cached current framebuffer was declined");
   CHECK(fb.data == &host && (fb.memory_flags & RETRO_MEMORY_TYPE_CACHED),
         "read/write loan displaced writable cached host memory");

   thr->frame.mem[1].cached = true;
   CHECK(video_st->poke->get_current_software_framebuffer(video_st->data, &fb),
         "cached driver upgrade was declined");
   CHECK(fb.data == &cached, "cached driver memory lost its zero-copy preference");
   pool_slots(thr, 2, &host);
   fb.access_flags = RETRO_MEMORY_ACCESS_WRITE;
   CHECK(video_st->poke->get_current_software_framebuffer(video_st->data, &fb),
         "write-only framebuffer was declined");
   CHECK(fb.data == &uncached, "write-only loan lost driver-memory preference");
   pool_slots(thr, 0, &uncached);
   thr->frame.mem[1].cached = false;
   retro_atomic_store_release_int(&thr->frame.mem[2].busy, 1);
   fb.access_flags |= RETRO_MEMORY_ACCESS_READ;
   CHECK(video_st->poke->get_current_software_framebuffer(video_st->data, &fb),
         "read/write uncached fallback was declined");
   CHECK(fb.data == &uncached && !(fb.memory_flags & RETRO_MEMORY_TYPE_CACHED),
         "uncached fallback was misreported");

   framebuffer_capacity_cases(video_st, thr);

   /* No pixels were submitted; all synthetic storage stays test-owned. */
   memcpy(thr->frame.mem, saved_mem, sizeof(saved_mem));
   for (i = 0; i < 2; i++)
   {
      thr->frame.slot[i].buffer = saved_buffer[i];
      thr->frame.slot[i].mem = saved_index[i];
   }
   thr->frame.spare = saved_spare;
   thr->frame.spare_mem = saved_spare_mem;
   thr->frame.lent = saved_lent;
   framebuffer_capacity_updates(video_st, thr);
   set_threaded_via_setting(false);
   if (failures == had)
      fprintf(stderr, "[pass] cached framebuffer preference, fallback and capacity bounds\n");
}

static void lane_zero_copy(void)
{
   lane_zero_copy_mode(1, "zero-copy lane");
   /* The offset push used to lapse the loan (the wrapper matched the
    * pointer to the slot's start) and copy every frame. */
   lane_zero_copy_mode(2, "zero-copy lane, cropped window");
}

/* ------------------------------------------------------------------ */
/* Lane: a window into the driver's own loan, then a paused redraw      */
/*   With threaded video off the driver lends its own texture through   */
/*   GET_CURRENT_SOFTWARE_FRAMEBUFFER, and a core that crops overscan   */
/*   by offset pushes a pointer partway into that loan (beetle-psx      */
/*   does). The Vulkan driver used to see only a frame of another size  */
/*   than its texture: it recreated the texture every frame, parked the */
/*   loan on its deferred list and copied out of it - and the cached    */
/*   frame kept naming the parked mapping. Open the menu, so the core   */
/*   stops and every iteration redraws the cached frame, and after the  */
/*   deferral window the redraw read freed memory (RetroArch #19652).   */
/*   The run must survive the paused redraws, and with the tree built   */
/*   GFX_INSTRUMENT=1 the window frames must be read out of the loan    */
/*   itself: no host copy, no texture created per frame.               */
/* ------------------------------------------------------------------ */

/* The Vulkan swapchain image cap, without the driver's header. */
#define LENT_LANE_MAX_IMAGES 16

/* The GL drivers keep frame memory, and lend it as the framebuffer,
 * where buffers can be mapped for good: GL 4.4 or ARB_buffer_storage,
 * GLES 3 with EXT_buffer_storage, both of which llvmpipe has. There a
 * lane that finds none fails rather than skips, so a GL that stops
 * offering it - or a build that compiles it out - shows. Not the
 * macOS GL, which has neither. */
static bool driver_must_have_frame_mem(const char *drv)
{
#if defined(HAVE_GL_FRAME_MEM) && !defined(__APPLE__)
   return drv && (!strcmp(drv, "gl") || !strcmp(drv, "glcore"));
#else
   (void)drv;
   return false;
#endif
}

static void lane_lent_window_paused(void)
{
   unsigned had = failures;
   dylib_t lib = runloop_state_get_ptr()->lib_handle;
   void (*use_fb)(int) = lib ? (void (*)(int))dylib_proc(lib, "harness_core_use_framebuffer") : NULL;
   unsigned (*granted)(void) = lib ? (unsigned (*)(void))dylib_proc(lib, "harness_core_fb_granted") : NULL;
   unsigned (*uncached)(void) = lib ? (unsigned (*)(void))dylib_proc(lib, "harness_core_fb_uncached") : NULL;
   void (*fb_access)(unsigned) = lib ? (void (*)(unsigned))dylib_proc(lib, "harness_core_fb_access") : NULL;
   unsigned (*declined)(void) = lib ? (unsigned (*)(void))dylib_proc(lib, "harness_core_fb_declined_pushes") : NULL;
   const char *drv = getenv("HARNESS_VIDEO_DRIVER");
   /* GL's loan is a persistent mapping the GL may keep write-combined:
    * lent only to a core that does not read its frame */
   bool write_only = drv && (!strcmp(drv, "gl") || !strcmp(drv, "glcore"));
   unsigned g0, g1, d0, d1, u0 = 0;
   uint64_t f0, f1;

   CHECK(use_fb && granted && fb_access && declined,
         "harness core lacks the framebuffer exports");
   if (!use_fb || !granted || !fb_access || !declined)
      return;

   set_threaded_via_setting(false);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(5);
   expect_wrapper(false, "lent-window lane");

   /* The loan comes from the driver now, and the core pushes its
    * window into it. Let the swapchain go round a few times. */
   use_fb(2);
   if (write_only)
   {
      g0 = granted();
      run_frames(3);
      CHECK(granted() == g0,
            "lent-window lane: %s lent its framebuffer to a core that reads it",
            drv);
      fb_access(RETRO_MEMORY_ACCESS_WRITE);
   }
   run_frames(3);
#ifdef HAVE_GFX_INSTRUMENT
   gfx_instrument_reset();
#endif
   g0 = granted();
   d0 = declined();
   if (uncached)
      u0 = uncached();
   f0 = core_frames();
   run_frames(60);
   g1 = granted();
   d1 = declined();
   f1 = core_frames();
   /* Uncached loans are a device's own choice where it has no cached
    * host memory, so this is reported, not judged; check-vulkan-rebar
    * holds it to zero on a device that has both. */
   if (uncached && g1 != g0)
      fprintf(stderr, "[info] lent-window lane: %u of %u grants in uncached memory\n",
            uncached() - u0, g1 - g0);
   /* A driver that declines this loan (d3d12 lends only a row pitch
    * on a 256-byte boundary, which RGB565 at 320 wide is not) has no
    * loan to push a window into: nothing here to test. */
   if (g1 == g0)
   {
      CHECK(!driver_must_have_frame_mem(drv),
            "lent-window lane: %s lent no framebuffer", drv);
      fprintf(stderr, "[skip] lent-window lane (driver lent no framebuffer)\n");
      use_fb(0);
      fb_access(RETRO_MEMORY_ACCESS_WRITE | RETRO_MEMORY_ACCESS_READ);
      if (!menu_is_up())
         command_event(CMD_EVENT_MENU_TOGGLE, NULL);
      return;
   }
   CHECK(g1 - g0 >= 30,
         "lent-window lane: driver granted only %u of 60 asks with threaded video off",
         g1 - g0);
#ifdef HAVE_GFX_INSTRUMENT
   {
      int creates = gfx_instrument_get(GFX_INSTR_FRAME_TEX_CREATE);
      int copies  = gfx_instrument_get(GFX_INSTR_FRAME_COPY_HOST);
      /* Read out of a loan: a window into a lent texture, or (GL,
       * Metal) an upload from the lent frame memory */
      int windows = gfx_instrument_get(GFX_INSTR_FRAME_LENT_WINDOW)
                  + gfx_instrument_get(GFX_INSTR_FRAME_MEM);
      /* The core asks every frame and pushes a window on two of
       * three (the third is a dupe); the oversize frame it pushes
       * every 61st is its own buffer and is copied, as it should be. */
      CHECK(windows >= (int)((g1 - g0) * 2 / 3) - 4,
            "lent-window lane: %u grants but only %d frames read out of the loan",
            g1 - g0, windows);
      /* A loan declined because the GPU still reads every slot (d3d11
       * maps without waiting) leaves the core its own buffer, copied
       * as the oversize frame is. */
      CHECK(copies <= 2 + (int)(d1 - d0),
            "lent-window lane: %d frames copied by the host out of a loan (%u pushed after a declined loan)",
            copies, d1 - d0);
      /* One loan-sized texture and one window-sized target per
       * swapchain image, once; not one per frame. */
      CHECK(creates <= 2 * LENT_LANE_MAX_IMAGES,
            "lent-window lane: %d frame textures created over %llu frames",
            creates, (unsigned long long)(f1 - f0));
      fprintf(stderr, "[baseline] lent-window lane: %u grants, %u pushed after a decline, %d windows, %d host copies, %d textures created over %llu frames\n",
            g1 - g0, d1 - d0, windows, copies, creates,
            (unsigned long long)(f1 - f0));
   }
#else
   (void)f0; (void)f1; (void)d0; (void)d1;
#endif

   /* Pause: the menu over a paused core redraws the cached frame,
    * which is the last window pushed, every iteration. Well past the
    * deferral window of any texture the frames above retired. */
   command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   CHECK(menu_is_up(), "lent-window lane: menu did not open");
   run_frames(4 * LENT_LANE_MAX_IMAGES + 20);
   use_fb(0);
   fb_access(RETRO_MEMORY_ACCESS_WRITE | RETRO_MEMORY_ACCESS_READ);

   if (failures == had)
      fprintf(stderr, "[pass] lent-window lane, paused redraw\n");
}

/* ------------------------------------------------------------------ */
/* Lane: the wrapper's frame buffers are the driver's frame memory     */
/*   A driver with frame_mem_alloc gives the threaded wrapper the       */
/*   buffers its ring slots and spare are made of, and uploads a frame  */
/*   from where it lies in one: the push copies the core's frame in,    */
/*   or the core renders into the loan, and the video thread copies     */
/*   nothing. Each of the core's three ways of pushing - its own        */
/*   buffer, the loan, a window cropped out of the loan - must reach    */
/*   the screen exactly as it does with threaded video off, and with    */
/*   the tree built GFX_INSTRUMENT=1 by that path: every frame drawn    */
/*   from frame memory, none copied by the CPU on the video thread -    */
/*   but a loan at a pitch the driver reads only copied (D3D12 takes    */
/*   rows in place at 256 bytes; a copied frame is padded to that).     */
/* ------------------------------------------------------------------ */

static uint8_t *frame_mem_lane_read(unsigned *dims)
{
   struct video_viewport vp;
   video_driver_state_t *video_st = video_state_get_ptr();
   uint8_t *buf;
   size_t len;

   /* The read draws the cached frame again first, from wherever it
    * lies, which for a frame the core pushed from its own buffer is
    * not the path under test: with none cached, the read draws again
    * what the last frame put in the driver's texture. */
   video_driver_cached_frame_invalidate();
   memset(&vp, 0, sizeof(vp));
   video_driver_get_viewport_info(&vp);
   *dims = vp.dims;
   len   = (size_t)VIDEO_SCALE_W(vp.dims) * VIDEO_SCALE_H(vp.dims) * 3;
   if (     !len || !video_st->current_video->read_viewport
         || !(buf = (uint8_t*)malloc(len)))
      return NULL;
   if (!video_st->current_video->read_viewport(video_st->data, buf, false))
   {
      free(buf);
      return NULL;
   }
   return buf;
}

/* ------------------------------------------------------------------ */
/* Lane: a paused redraw is drawn from the texture that holds it        */
/*   Without the wrapper, each paused pass hands the driver the cached  */
/*   frame again, out of the core's own buffer. The texture the frame   */
/*   went to still holds it: Vulkan, GL and D3D draw redraws from       */
/*   there, no copy, no upload, and they look as the frame did while    */
/*   it ran. The other textures of a driver with a ring of them hold    */
/*   earlier frames, so drawn from the wrong one they would not.        */
/* ------------------------------------------------------------------ */

static void lane_paused_kept_frame(void)
{
   unsigned had = failures;
   dylib_t lib = runloop_state_get_ptr()->lib_handle;
   void (*freeze)(unsigned) = lib ? (void (*)(unsigned))dylib_proc(lib, "harness_core_freeze") : NULL;
   void (*use_fb)(int) = lib ? (void (*)(int))dylib_proc(lib, "harness_core_use_framebuffer") : NULL;
   unsigned (*last)(void) = lib ? (unsigned (*)(void))dylib_proc(lib, "harness_core_last_pushed") : NULL;
   unsigned ref_dims = 0, got_dims = 0, i;
   uint8_t *ref, *got;
   settings_t *settings = config_get_ptr();
   const char *driver   = getenv("HARNESS_VIDEO_DRIVER");
   bool widgets         = settings->bools.menu_enable_widgets;
   bool gdi             = driver && !strcmp(driver, "gdi");

   CHECK(freeze && use_fb && last, "kept frame lane: harness core lacks its exports");
   if (!freeze || !use_fb || !last)
      return;

   /* GDI draws the paused widget over the frame on the CPU, the whole
    * window with it: its frame is kept with nothing over it */
   if (gdi)
      settings->bools.menu_enable_widgets = false;
   set_threaded_via_setting(false);
   if (gdi)
      command_event(CMD_EVENT_REINIT, NULL);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   use_fb(0);
   freeze(0);
   run_frames(8);
   expect_wrapper(false, "kept frame lane");

   /* One frame of its own, the last pushed: only its texture holds it */
   freeze(77777);
   for (i = 0; i < 3 && last() != 77777; i++)
      run_frames(1);
   CHECK(last() == 77777, "kept frame lane: the core pushed no frame");

   command_event(CMD_EVENT_PAUSE, NULL);
   CHECK(runloop_state_get_ptr()->flags & RUNLOOP_FLAG_PAUSED,
         "kept frame lane: did not pause");
#ifdef HAVE_GFX_INSTRUMENT
   gfx_instrument_reset();
#endif
   run_frames(30);
#ifdef HAVE_GFX_INSTRUMENT
   {
      int kept   = gfx_instrument_get(GFX_INSTR_FRAME_KEPT);
      int copies = gfx_instrument_get(GFX_INSTR_FRAME_COPY_HOST);
      CHECK(copies == 0,
            "kept frame lane: %d of 30 paused redraws copied the frame", copies);
      CHECK(kept >= 25,
            "kept frame lane: only %d of 30 paused redraws kept the texture", kept);
      fprintf(stderr, "[baseline] kept frame lane: %d kept, %d copied\n",
            kept, copies);
   }
#endif

   got = frame_mem_lane_read(&got_dims);
   CHECK(got != NULL, "kept frame lane: no read while paused");

   /* The same frame as drawn while the core runs, in every texture */
   command_event(CMD_EVENT_UNPAUSE, NULL);
   run_frames(8);
   ref = frame_mem_lane_read(&ref_dims);
   CHECK(ref != NULL, "kept frame lane: no reference read");
   if (ref && got)
   {
      /* Bottom-up rows; the top quarter, where the paused indicator
       * draws, is left out */
      size_t len = (size_t)VIDEO_SCALE_W(ref_dims)
         * (VIDEO_SCALE_H(ref_dims) * 3 / 4) * 3;
      CHECK(got_dims == ref_dims && len && !memcmp(ref, got, len),
            "kept frame lane: the paused redraws do not look like the frame");
   }
   free(ref);
   free(got);

   freeze(0);
   if (gdi)
   {
      settings->bools.menu_enable_widgets = widgets;
      command_event(CMD_EVENT_REINIT, NULL);
   }
   run_frames(2);
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);

   if (failures == had)
      fprintf(stderr, "[pass] kept frame lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: a frame is kept under the wrapper, and only the right one      */
/*   The wrapper fills its buffers again, so a driver goes by the id    */
/*   that comes with the pixels. Paused redraws keep the frame, and a   */
/*   frame shown before never shows for a later one in its buffer.      */
/* ------------------------------------------------------------------ */

#define KEPT_IDS 5

static void lane_threaded_kept_frame(void)
{
   unsigned had = failures;
   dylib_t lib = runloop_state_get_ptr()->lib_handle;
   void (*freeze)(unsigned) = lib ? (void (*)(unsigned))dylib_proc(lib, "harness_core_freeze") : NULL;
   unsigned (*last)(void) = lib ? (unsigned (*)(void))dylib_proc(lib, "harness_core_last_pushed") : NULL;
   settings_t *settings = config_get_ptr();
   const char *driver   = getenv("HARNESS_VIDEO_DRIVER");
   bool widgets         = settings->bools.menu_enable_widgets;
   uint8_t *shot[KEPT_IDS];
   unsigned dims[KEPT_IDS];
   unsigned i, k, n;

   memset(shot, 0, sizeof(shot));
   memset(dims, 0, sizeof(dims));
   if (!freeze || !last)
      return;
   /* As in the lane above, GDI's widgets take the whole window */
   if (driver && !strcmp(driver, "gdi"))
      settings->bools.menu_enable_widgets = false;
   set_threaded_via_setting(true);
   if (settings->bools.menu_enable_widgets != widgets)
      command_event(CMD_EVENT_REINIT, NULL);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(8);
   expect_wrapper(true, "threaded kept frame lane");

   /* There and back: each frame shown twice, after different ones */
   for (i = 0; i < 2 * KEPT_IDS; i++)
   {
      unsigned got_dims = 0;
      uint8_t *got;
      n = i < KEPT_IDS ? i : 2 * KEPT_IDS - 1 - i;
      freeze(70001 + n * 1111);
      for (k = 0; k < 4 && last() != 70001 + n * 1111; k++)
         run_frames(1);
      command_event(CMD_EVENT_PAUSE, NULL);
      run_frames(4);
#ifdef HAVE_GFX_INSTRUMENT
      /* Count completed redraws. A slow worker can still be drawing the
       * warmup frames or coalesce queued redraws before seeing them. */
      video_thread_wait_idle();
      gfx_instrument_reset();
      for (k = 0; k < 20; k++)
      {
         run_frames(1);
         video_thread_wait_idle();
      }
#else
      run_frames(20);
#endif
#ifdef HAVE_GFX_INSTRUMENT
      {
         int kept = gfx_instrument_get(GFX_INSTR_FRAME_KEPT);
         CHECK(kept >= 15, "threaded kept frame lane: frame %u, only %d of 20"
               " redraws kept it", n, kept);
      }
#endif
      got = frame_mem_lane_read(&got_dims);
      CHECK(got != NULL, "threaded kept frame lane: no read");
      if (got && !shot[n])
      {
         shot[n] = got;
         dims[n] = got_dims;
         CHECK(!n || !shot[n - 1] || memcmp(shot[n], shot[n - 1],
                  VIDEO_SCALE_AREA(got_dims) * 3),
               "threaded kept frame lane: frame %u shows the one before", n);
      }
      else if (got)
      {
         size_t len = (size_t)VIDEO_SCALE_W(got_dims)
            * (VIDEO_SCALE_H(got_dims) * 3 / 4) * 3;
         CHECK(got_dims == dims[n] && !memcmp(got, shot[n], len),
               "threaded kept frame lane: frame %u shows another", n);
         free(got);
      }
      command_event(CMD_EVENT_UNPAUSE, NULL);
      run_frames(1 + (i & 1));
   }
   for (i = 0; i < KEPT_IDS; i++)
      free(shot[i]);
   freeze(0);
   settings->bools.menu_enable_widgets = widgets;
   set_threaded_via_setting(false);
   if (driver && !strcmp(driver, "gdi"))
      command_event(CMD_EVENT_REINIT, NULL);
   run_frames(2);
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   if (failures == had)
      fprintf(stderr, "[pass] threaded kept frame lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: an idle software menu over a paused game costs nothing         */
/*   XShm and XVideo blend RGUI into the window's image on the CPU. The */
/*   image shown holds both while neither changes; a menu frame         */
/*   published again is drawn again, to the same picture.               */
/* ------------------------------------------------------------------ */

/* What the window shows, the cached frame left as it is */
static uint8_t *idle_menu_read(unsigned *dims)
{
   struct video_viewport vp;
   video_driver_state_t *video_st = video_state_get_ptr();
   uint8_t *buf;
   memset(&vp, 0, sizeof(vp));
   video_driver_get_viewport_info(&vp);
   *dims = vp.dims;
   if (!vp.dims || !(buf = (uint8_t*)malloc(VIDEO_SCALE_AREA(vp.dims) * 3)))
      return NULL;
   if (video_st->current_video->read_viewport(video_st->data, buf, false))
      return buf;
   free(buf);
   return NULL;
}

static void lane_idle_menu_kept(void)
{
   unsigned had          = failures;
   unsigned dims[3]      = { 0, 0, 0 };
   uint8_t *shot[3]      = { NULL, NULL, NULL };
   gfx_display_t *p_disp = disp_get_ptr();
   unsigned i;

   set_threaded_via_setting(false);
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(20);
#ifdef HAVE_GFX_INSTRUMENT
   gfx_instrument_reset();
#endif
   run_frames(30);
#ifdef HAVE_GFX_INSTRUMENT
   {
      int kept = gfx_instrument_get(GFX_INSTR_FRAME_KEPT);
      CHECK(kept >= 25, "idle menu lane: only %d of 30 redraws kept the image",
            kept);
      fprintf(stderr, "[baseline] idle menu lane: %d kept\n", kept);
   }
#endif
   shot[0] = idle_menu_read(&dims[0]);
   /* Published again: drawn again into both images */
   for (i = 0; i < 2; i++)
   {
      p_disp->flags |= GFX_DISP_FLAG_FB_DIRTY;
      run_frames(1);
   }
   shot[1] = idle_menu_read(&dims[1]);
   /* Under the wrapper, composed in the driver's own menu memory */
   set_threaded_via_setting(true);
   run_frames(20);
   expect_wrapper(true, "idle menu lane");
#ifdef HAVE_GFX_INSTRUMENT
   gfx_instrument_reset();
   run_frames(30);
   {
      int kept = gfx_instrument_get(GFX_INSTR_FRAME_KEPT);
      CHECK(kept >= 20, "idle menu lane: only %d of 30 redraws kept the image"
            " under the wrapper", kept);
      fprintf(stderr, "[baseline] idle menu lane: %d kept, threaded\n", kept);
   }
#endif
   shot[2] = idle_menu_read(&dims[2]);
   for (i = 1; i < 3; i++)
      CHECK(shot[0] && shot[i] && dims[0] == dims[i]
            && !memcmp(shot[0], shot[i], VIDEO_SCALE_AREA(dims[0]) * 3),
            "idle menu lane: %s is not the picture kept",
            i == 1 ? "the menu drawn again" : "the menu under the wrapper");
   for (i = 0; i < 3; i++)
      free(shot[i]);
   set_threaded_via_setting(false);
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] idle menu lane\n");
}

static const char *const frame_mem_lane_names[3] = {
   "frame memory lane, copied frames",
   "frame memory lane, lent frames",
   "frame memory lane, cropped window"
};

/* Mode @mode with the wrapper up: drawn from frame memory, and on screen
 * as @ref, read with threaded video off */
static void lane_frame_mem_mode(int mode, const uint8_t *ref,
      unsigned ref_dims, void (*use_fb)(int))
{
   const char *name = frame_mem_lane_names[mode];
   unsigned had     = failures;
   unsigned got_dims = 0;
   uint8_t *got;
   size_t differ = 0, len, i;
#ifdef HAVE_GFX_INSTRUMENT
   thread_video_t *thr = (thread_video_t*)video_state_get_ptr()->data;
   /* A loan is lent at the core's own pitch, which a driver that reads
    * frame memory only at a wider multiple (D3D12's 256 bytes) copies
    * out on the CPU instead; a copied frame is padded to it */
   unsigned lent_pitch = 320 * (thr->info.rgb32 ? 4 : 2);
   bool in_place       = !mode || !thr->frame.pitch_align
      || !(lent_pitch % thr->frame.pitch_align);
#endif

   use_fb(mode);
   run_frames(10);
   video_thread_wait_idle();
#ifdef HAVE_GFX_INSTRUMENT
   gfx_instrument_reset();
#endif
   /* Measure frame storage without replacing queued frames, a display
    * period apart. The video thread hands a buffer back on the pass
    * after the GPU is done with it, so frames pushed back to back on
    * a slow GPU (the macOS runners' paravirtual one) find every one of
    * the driver's in flight and are copied from host memory: that is
    * the GPU's latency, not the path under test. */
   for (i = 0; i < 60; i++)
   {
      run_frames(1);
      video_thread_wait_idle();
      retro_sleep(17);
   }
#ifdef HAVE_GFX_INSTRUMENT
   {
      int fm     = gfx_instrument_get(GFX_INSTR_FRAME_MEM);
      int copies = gfx_instrument_get(GFX_INSTR_FRAME_COPY_HOST);
      /* Every third frame is a dupe. A frame buffer still in flight
       * is swapped for a host one, which is copied, but not often. */
      if (in_place)
      {
         CHECK(fm >= 20, "%s: only %d of 60 frames drawn from frame memory",
               name, fm);
         CHECK(copies <= fm / 4,
               "%s: %d frames copied by the CPU, %d from frame memory",
               name, copies, fm);
      }
      fprintf(stderr, "[baseline] %s: %d frames from frame memory, %d host copies\n",
            name, fm, copies);
   }
#endif

   got = frame_mem_lane_read(&got_dims);
   CHECK(ref && got, "%s: the viewport could not be read back", name);
   CHECK(ref_dims == got_dims, "%s: viewport %ux%u threaded, %ux%u not",
         name, VIDEO_SCALE_W(got_dims), VIDEO_SCALE_H(got_dims),
         VIDEO_SCALE_W(ref_dims), VIDEO_SCALE_H(ref_dims));
   if (ref && got && ref_dims == got_dims)
   {
      len = (size_t)VIDEO_SCALE_W(ref_dims) * VIDEO_SCALE_H(ref_dims) * 3;
      for (i = 0; i < len; i++)
         if (ref[i] != got[i])
            differ++;
      CHECK(!differ, "%s: %lu of %lu bytes on screen differ from the frame drawn unthreaded",
            name, (unsigned long)differ, (unsigned long)len);
   }
   free(got);

   if (failures == had)
      fprintf(stderr, "[pass] %s\n", name);
}

static void lane_frame_mem(void)
{
   dylib_t lib = runloop_state_get_ptr()->lib_handle;
   void (*use_fb)(int) = lib ? (void (*)(int))dylib_proc(lib, "harness_core_use_framebuffer") : NULL;
   void (*freeze)(unsigned) = lib ? (void (*)(unsigned))dylib_proc(lib, "harness_core_freeze") : NULL;
   void (*fb_access)(unsigned) = lib ? (void (*)(unsigned))dylib_proc(lib, "harness_core_fb_access") : NULL;
   unsigned (*uncached)(void) = lib ? (unsigned (*)(void))dylib_proc(lib, "harness_core_fb_uncached") : NULL;
   uint8_t *ref[3] = { NULL, NULL, NULL };
   unsigned ref_dims[3] = { 0, 0, 0 };
   unsigned driver_mem = 0, i;
   thread_video_t *thr;
   int mode;

   CHECK(use_fb && freeze && fb_access && uncached,
         "harness core lacks the framebuffer exports");
   if (!use_fb || !freeze || !fb_access || !uncached)
      return;

   /* The same frame every run, drawn each way with threaded video off,
    * by a core that only draws into a loan: one that reads it back is
    * lent cached memory, which driver frame memory need not be */
   fb_access(RETRO_MEMORY_ACCESS_WRITE);
   freeze(0x1234);
   set_threaded_via_setting(false);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   for (mode = 0; mode < 3; mode++)
   {
      use_fb(mode);
      run_frames(8);
      ref[mode] = frame_mem_lane_read(&ref_dims[mode]);
   }

   set_threaded_via_setting(true);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(10);
   expect_wrapper(true, "frame memory lane");
   video_thread_wait_idle();
   thr = (thread_video_t*)video_state_get_ptr()->data;
   for (i = 0; i < VIDEO_THREAD_FRAME_MEM; i++)
      if (thr->frame.mem[i].id)
         driver_mem++;
   if (!driver_mem)
   {
      CHECK(!driver_must_have_frame_mem(getenv("HARNESS_VIDEO_DRIVER")),
            "frame memory lane: %s has no frame memory",
            getenv("HARNESS_VIDEO_DRIVER"));
      fprintf(stderr, "[skip] frame memory lane (driver has no frame memory)\n");
   }
   else
   {
      CHECK(thr->frame.mem[thr->frame.slot[0].mem].id
            && thr->frame.mem[thr->frame.slot[1].mem].id,
            "frame memory lane: the ring slots are not in the driver's frame memory");
      /* A core that reads its frame back gets cached memory under the
       * wrapper, whatever the driver's frame memory is */
      {
         unsigned u0 = uncached();
         fb_access(RETRO_MEMORY_ACCESS_WRITE | RETRO_MEMORY_ACCESS_READ);
         use_fb(1);
         run_frames(30);
         CHECK(uncached() == u0,
               "frame memory lane: %u loans to a core that reads them in uncached memory",
               uncached() - u0);
         fb_access(RETRO_MEMORY_ACCESS_WRITE);
      }
      for (mode = 0; mode < 3; mode++)
         lane_frame_mem_mode(mode, ref[mode], ref_dims[mode], use_fb);
   }

   for (mode = 0; mode < 3; mode++)
      free(ref[mode]);
   freeze(0);
   use_fb(0);
   fb_access(RETRO_MEMORY_ACCESS_WRITE | RETRO_MEMORY_ACCESS_READ);
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   set_threaded_via_setting(false);
}

/* ------------------------------------------------------------------ */
/* Lane: the frame on screen is the core's newest                       */
/*   The core stamps each frame with its number, in bands that survive  */
/*   scaling and filtering, and the lane reads back what the driver     */
/*   draws, copied, lent and lent as a cropped window. With threaded    */
/*   video off that must be the frame the core pushed last, and so must */
/*   it be with the wrapper idle; with frames still in its ring, at     */
/*   most one pushed frame behind. A path that draws a buffer the core  */
/*   has since written again, or one that holds a frame back, shows.    */
/* ------------------------------------------------------------------ */

/* The number a frame read back carries, or -1 where a band is neither
 * set nor clear */
static int frame_lag_stamp(const uint8_t *buf, unsigned dims, bool cropped)
{
   unsigned w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   unsigned b, v = 0;
   const uint8_t *row;
   if (!buf || !w || !h)
      return -1;
   /* Mid-height, clear of anything drawn over the frame */
   row = buf + (size_t)(h / 2) * w * 3;
   for (b = 0; b < 8; b++)
   {
      /* The band's middle in the core's 320, or in the 304 the cropped
       * window starts 8 into */
      unsigned sx = 40 * b + 20;
      unsigned x  = cropped ? (sx - 8) * w / 304 : sx * w / 320;
      unsigned g  = row[(size_t)x * 3 + 1];
      if (g >= 192)
         v |= 1u << b;
      else if (g > 64)
         return -1;
   }
   return (int)v;
}

/* Frames pushed after @stamp up to @last, the newest: every third run
 * is a dupe */
static unsigned frame_lag_pushes(unsigned last, int stamp)
{
   unsigned n = 0, k;
   unsigned from = last - ((last - (unsigned)stamp) & 0xff);
   for (k = from + 1; k != last + 1; k++)
      if (k % 3)
         n++;
   return n;
}

static const char *const frame_lag_modes[3] = {
   "copied", "lent", "lent, cropped"
};

static void lane_frame_lag(void)
{
   unsigned had = failures;
   dylib_t lib  = runloop_state_get_ptr()->lib_handle;
   void (*use_fb)(int) = lib ? (void (*)(int))dylib_proc(lib, "harness_core_use_framebuffer") : NULL;
   void (*stamp)(unsigned) = lib ? (void (*)(unsigned))dylib_proc(lib, "harness_core_stamp") : NULL;
   unsigned (*last_pushed)(void) = lib ? (unsigned (*)(void))dylib_proc(lib, "harness_core_last_pushed") : NULL;
   void (*fb_access)(unsigned) = lib ? (void (*)(unsigned))dylib_proc(lib, "harness_core_fb_access") : NULL;
   unsigned worst[2][3];
   int threaded, mode, i;

   CHECK(use_fb && stamp && last_pushed && fb_access,
         "harness core lacks the stamp exports");
   if (!use_fb || !stamp || !last_pushed || !fb_access)
      return;
   memset(worst, 0, sizeof(worst));

   /* Write-only, so every driver that lends does */
   fb_access(RETRO_MEMORY_ACCESS_WRITE);
   stamp(1);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   for (threaded = 0; threaded < 2; threaded++)
   {
      set_threaded_via_setting(threaded != 0);
      run_frames(6);
      expect_wrapper(threaded != 0, "frame lag lane");
      for (mode = 0; mode < 3; mode++)
      {
         use_fb(mode);
         run_frames(6);
         for (i = 0; i < 30; i++)
         {
            unsigned dims = 0, lag;
            uint8_t *buf;
            int s;
            /* Half the reads with the wrapper idle, so its ring is
             * empty, half with frames still in it */
            bool idle = !threaded || (i & 1);
            run_frames(1);
            if (threaded && idle)
               video_thread_wait_idle();
            buf = frame_mem_lane_read(&dims);
            s   = frame_lag_stamp(buf, dims, mode == 2);
            free(buf);
            CHECK(s >= 0, "frame lag lane (%s, %s): read %d back no frame "
                  "number", threaded ? "threaded" : "unthreaded",
                  frame_lag_modes[mode], i);
            if (s < 0)
               break;
            lag = frame_lag_pushes(last_pushed(), s);
            if (idle)
            {
               CHECK(!lag, "frame lag lane (%s, %s): %u pushed frames "
                     "behind the core's newest, with nothing in flight",
                     threaded ? "threaded" : "unthreaded",
                     frame_lag_modes[mode], lag);
               if (lag)
                  break;
            }
            else if (lag > worst[threaded][mode])
               worst[threaded][mode] = lag;
         }
         if (threaded)
            CHECK(worst[threaded][mode] <= 1,
                  "frame lag lane (threaded, %s): %u pushed frames behind "
                  "the core's newest", frame_lag_modes[mode],
                  worst[threaded][mode]);
      }
   }
   fprintf(stderr, "[baseline] frame lag lane: threaded, frames in flight: "
         "copied %u, lent %u, cropped %u pushed frames behind at worst\n",
         worst[1][0], worst[1][1], worst[1][2]);

   stamp(0);
   use_fb(0);
   fb_access(RETRO_MEMORY_ACCESS_WRITE | RETRO_MEMORY_ACCESS_READ);
   set_threaded_via_setting(false);
   run_frames(2);
   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   if (failures == had)
      fprintf(stderr, "[pass] frame lag lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: the pacing flag a driver sees follows the presenter            */
/*   video_frame_info_t::threaded_display_pacing tells a driver its     */
/*   pushes are being held to the display's vblank; Metal takes its     */
/*   next drawable late on it. Set with the setting on only while the  */
/*   wrapper runs - with threaded video off nothing holds the push, and */
/*   a driver relying on its own blocking present must be told so.     */
/* ------------------------------------------------------------------ */

static void lane_pacing_flag_follows_wrapper(void)
{
   unsigned had         = failures;
   settings_t *settings = config_get_ptr();
   bool saved           = settings->bools.video_threaded_display_pacing;
   video_frame_info_t info;

   settings->bools.video_threaded_display_pacing = true;

   set_threaded_via_setting(false);
   run_frames(2);
   expect_wrapper(false, "pacing-flag lane");
   memset(&info, 0, sizeof(info));
   video_driver_build_info(&info);
   CHECK(!info.threaded_display_pacing,
         "pacing-flag lane: set with threaded video off");

   set_threaded_via_setting(true);
   run_frames(2);
   expect_wrapper(true, "pacing-flag lane");
   memset(&info, 0, sizeof(info));
   video_driver_build_info(&info);
   CHECK(info.threaded_display_pacing,
         "pacing-flag lane: clear with the wrapper running and the setting on");

   settings->bools.video_threaded_display_pacing = false;
   memset(&info, 0, sizeof(info));
   video_driver_build_info(&info);
   CHECK(!info.threaded_display_pacing,
         "pacing-flag lane: set with the setting off");

   settings->bools.video_threaded_display_pacing = saved;
   set_threaded_via_setting(false);

   if (failures == had)
      fprintf(stderr, "[pass] pacing-flag lane\n");
}

#if defined(HAVE_OPENGL) && defined(HAVE_GLSL)
/* gl2 reports views from its init as its frames do: a frame laid out
 * before its first draw took views and windows for gone */
static void lane_gl2_views_from_init(void)
{
   unsigned had = failures;
   gfx_ctx_flags_t flags;
   bool at_init;

   set_threaded_via_setting(false);
   run_frames(2);
   expect_wrapper(false, "gl2 views lane");
   video_driver_reinit(DRIVER_VIDEO_MASK | DRIVER_INPUT_MASK);
   flags.flags = 0;
   video_context_driver_get_flags(&flags);
   at_init     = BIT32_GET(flags.flags, GFX_CTX_FLAGS_VIDEO_VIEWS) != 0;
   run_frames(2);
   flags.flags = 0;
   video_context_driver_get_flags(&flags);
   CHECK(at_init == (BIT32_GET(flags.flags, GFX_CTX_FLAGS_VIDEO_VIEWS) != 0),
         "gl2 views lane: views %d from init, %d after a frame",
         at_init ? 1 : 0,
         (int)BIT32_GET(flags.flags, GFX_CTX_FLAGS_VIDEO_VIEWS));

   if (failures == had)
      fprintf(stderr, "[pass] gl2 views-from-init lane\n");
}
#endif

/* ------------------------------------------------------------------ */
/* Lane: zero-copy with the ring full                                  */
/*   A driver whose present blocks for longer than a display period -  */
/*   a Metal drawable or a FIFO swapchain acquire waiting on vblank -   */
/*   keeps the ring two-deep: one frame queued, one being rendered,     */
/*   every time the core asks. The loan must still be granted and the   */
/*   frames published without a copy, and every frame the driver draws */
/*   must be the one the core pushed, never an older buffer.            */
/* ------------------------------------------------------------------ */

static video_driver_t        fulllane_driver;
static const video_driver_t *fulllane_inner;
static uint16_t              fulllane_prev;
static bool                  fulllane_have_prev;
static unsigned              fulllane_drawn;
static unsigned              fulllane_stale;

static bool fulllane_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   if (frame && VIDEO_SCALE_H(dims) == 240)
   {
      /* The harness core writes (run + i): the first pixel is the
       * core's run number, which must move forward frame to frame */
      uint16_t cur = ((const uint16_t*)frame)[0];
      if (fulllane_have_prev)
      {
         uint16_t step = (uint16_t)(cur - fulllane_prev);
         if (!step || step >= 0x8000)
            fulllane_stale++;
      }
      fulllane_prev      = cur;
      fulllane_have_prev = true;
      fulllane_drawn++;
   }
   /* The present that waits on vblank */
   retro_sleep(30);
   return fulllane_inner->frame(data, frame, dims, frame_count,
         pitch, msg, video_info);
}

static void lane_zero_copy_ring_full(void)
{
   const char *name = "zero-copy lane, ring full";
   unsigned had = failures;
   dylib_t lib = runloop_state_get_ptr()->lib_handle;
   void (*use_fb)(int) = lib ? (void (*)(int))dylib_proc(lib, "harness_core_use_framebuffer") : NULL;
   unsigned (*granted)(void) = lib ? (unsigned (*)(void))dylib_proc(lib, "harness_core_fb_granted") : NULL;
   thread_video_t *thr;
   unsigned g0, g1, zc0, zc1;

   CHECK(use_fb && granted, "harness core lacks the framebuffer exports");
   if (!use_fb || !granted)
      return;

   set_threaded_via_setting(true);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(10);
   expect_wrapper(true, name);
   video_thread_wait_idle();

   thr                     = (thread_video_t*)video_state_get_ptr()->data;
   fulllane_inner          = thr->driver;
   fulllane_driver         = *thr->driver;
   fulllane_driver.frame   = fulllane_frame;
   fulllane_have_prev      = false;
   fulllane_drawn          = 0;
   fulllane_stale          = 0;
   set_driver(thr, &fulllane_driver);

   use_fb(1);
   /* Let the queue fill behind the slow present first */
   run_frames(6);
   g0  = granted();
   zc0 = (unsigned)thr->frame.zero_copy_count;
   run_frames(60);
   video_thread_wait_idle();
   g1  = granted();
   zc1 = (unsigned)thr->frame.zero_copy_count;

   /* The staleness check wants a fair number of draws behind the
    * slow present, and how many of the 60 frames above the video
    * thread drew is a race between this thread and a 30 ms present
    * on that GPU - 32 on an M1, 8 on the CI runner's paravirtual
    * device. Keep the core pushing until the driver has drawn its
    * ten; a driver that never gets there is the failure, not a slow
    * one. The grant counts are taken over the 60 frames above. */
   {
      unsigned extra = 0;
      while (fulllane_drawn < 10 && extra < 600)
      {
         run_frames(10);
         extra += 10;
         /* Read the worker's draw count only after the batch drains. */
         video_thread_wait_idle();
      }
   }
   use_fb(0);

   set_driver(thr, fulllane_inner);

   /* Every ask is granted but the oversize frame's, which does not
    * ask; every third frame is a dupe whose loan lapses. */
   CHECK(g1 - g0 >= 55, "%s: only %u of 60 asks granted", name, g1 - g0);
   CHECK(zc1 - zc0 >= 35, "%s: only %u frames published zero-copy for %u grants",
         name, zc1 - zc0, g1 - g0);
   CHECK(zc1 - zc0 <= g1 - g0, "%s: %u zero-copy frames for %u grants",
         name, zc1 - zc0, g1 - g0);
   CHECK(fulllane_drawn >= 10, "%s: the driver drew only %u frames in 660", name, fulllane_drawn);
   CHECK(!fulllane_stale, "%s: %u of %u drawn frames were not newer than the one before",
         name, fulllane_stale, fulllane_drawn);

   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   set_threaded_via_setting(false);

   if (failures == had)
      fprintf(stderr, "[pass] %s (%u grants, %u zero-copy frames, %u drawn)\n",
            name, g1 - g0, zc1 - zc0, fulllane_drawn);
}

/* ------------------------------------------------------------------ */


/* ------------------------------------------------------------------ */
/* Lane: asynchronous texture uploads                                  */
/*   video_thread_async_post() of a caller-owned node must return at   */
/*   once, upload on the video thread, deliver done() on the main      */
/*   thread in post order with the driver's handle, release the image  */
/*   exactly once, and hand every in-flight load a 0 when the wrapper  */
/*   is torn down. Without the wrapper it takes nothing.               */
/* ------------------------------------------------------------------ */

static video_driver_t async_driver;
static const video_driver_t *async_inner;
static video_poke_interface_t async_poke;
static const video_poke_interface_t *async_inner_poke;
static uintptr_t async_upload_thread;
static unsigned  async_uploads;

/* Held inside the upload, which the worker runs with no lock held and
 * with nothing on the main thread waiting on it: the posts below are
 * made while the video thread is provably busy with one of them, and
 * whether they came back before it got out is the whole test. A wall
 * clock would answer a different question on a loaded runner. */
static retro_atomic_int_t async_hold_arm;
static retro_atomic_int_t async_hold_release;
static retro_atomic_int_t async_in_upload;

/* One upload only: the arm is spent on entry, so a load posted behind
 * this one cannot re-enter the hold and hide a post that waited for
 * it. The wait is bounded so that a post which does wait fails the
 * lane rather than hanging it. */
static void async_hold_upload(void)
{
   unsigned spun;
   if (!retro_atomic_load_acquire_int(&async_hold_arm))
      return;
   retro_atomic_store_release_int(&async_hold_arm, 0);
   retro_atomic_store_release_int(&async_in_upload, 1);
   for (spun = 0; spun < 2000
         && !retro_atomic_load_acquire_int(&async_hold_release); spun++)
      retro_sleep(1);
   retro_atomic_store_release_int(&async_in_upload, 0);
}

#include "../../../gfx/gfx_surface.h"

static unsigned async_compact, async_expanded, async_wrong_pixels;

static uintptr_t async_fake_load(void *data, void *img, bool threaded,
      enum texture_filter_type filter)
{
   (void)data; (void)img; (void)threaded; (void)filter;
   if (img && ((struct texture_image*)img)->width == 7)
   {
      unsigned j;
      const uint32_t *p = ((struct texture_image*)img)->pixels;
      for (j = 0; j < 49; j++)
         if (p[j] != ((j << 24) | 0xffffffu))
            async_wrong_pixels++;
      async_expanded++;
   }
   async_upload_thread = sthread_get_current_thread_id();
   async_hold_upload();
   return 0x1000 + ++async_uploads;
}

static void async_fake_unload(void *data, bool threaded, uintptr_t id)
{
   /* The fake handles are not the driver's; everything else (the
    * menu's white texture, unloaded while this poke is installed) is,
    * and goes through, or the driver tears down with it still alive -
    * which the Vulkan lane's validation layer reports as a leak. */
   if (id > 0x1000 && id <= 0x1000 + 64)
      return;
   if (async_inner_poke && async_inner_poke->unload_texture)
      async_inner_poke->unload_texture(data, threaded, id);
}

static unsigned async_mask_calls, async_mask_count;

static bool async_fake_masks(void *data, const struct texture_image *imgs,
      unsigned count, enum texture_filter_type filter, uintptr_t *ids, bool r8)
{
   unsigned i;
   (void)data;
   (void)imgs;
   (void)filter;
   if (r8)
   {
      unsigned j;
      for (i = 0; i < count; i++)
      {
         const uint8_t *p = (const uint8_t*)imgs[i].pixels;
         for (j = 0; j < 49; j++)
            if (p[j] != j)
               async_wrong_pixels++;
      }
      async_compact += count;
      if (filter != TEXTURE_FILTER_LINEAR)
         return false;
      for (i = 0; i < count; i++)
         ids[i] = 0x1000 + ++async_uploads;
      return true;
   }
   /* Accept the first pair and force the second down the ordinary path. */
   async_mask_count += count;
   if (++async_mask_calls != 1)
      return false;
   for (i = 0; i < count; i++)
      ids[i] = 0x1000 + ++async_uploads;
   return true;
}

static void async_get_poke(void *data, const video_poke_interface_t **iface)
{
   async_inner->poke_interface(data, &async_inner_poke);
   async_poke = *async_inner_poke;
   async_poke.load_menu_masks = async_fake_masks;
   async_poke.load_texture   = async_fake_load;
   async_poke.unload_texture = async_fake_unload;
   *iface = &async_poke;
}

#define ASYNC_N 6
static unsigned  async_done_order[ASYNC_N];
static uintptr_t async_done_handle[ASYNC_N];
static unsigned  async_done_count;
static unsigned  async_released;
static uintptr_t async_done_thread;

static void async_done_cb(void *user, uintptr_t handle)
{
   unsigned idx = (unsigned)(uintptr_t)user;
   if (async_done_count < ASYNC_N)
   {
      async_done_order[async_done_count]  = idx;
      async_done_handle[async_done_count] = handle;
   }
   async_done_count++;
   async_done_thread = sthread_get_current_thread_id();
}

static void async_release_cb(void *img)
{
   (void)img;
   async_released++;
}

static retro_atomic_int_t retire_job_runs, retire_job_bad_owner;
static unsigned retire_job_done;
static uintptr_t retire_job_main;
static uintptr_t retire_job_run(void *data, const video_poke_interface_t *poke, void *user)
{
   (void)data; (void)poke;
   if (user != &retire_job_runs || sthread_get_current_thread_id() == retire_job_main)
      retro_atomic_store_release_int(&retire_job_bad_owner, 1);
   retro_atomic_fetch_add_int(&retire_job_runs, 1);
   return 1;
}
static void retire_job_completed(void *user, uintptr_t result)
{
   (void)result;
   CHECK(user == &retire_job_runs && sthread_get_current_thread_id() == retire_job_main,
         "retired job completion returns to the main owner");
   retire_job_done++;
}
static void lane_retire_job(void)
{
   video_thread_async_load_t node;
   video_thread_async_job_t job;
   unsigned i, had = failures;
   set_threaded_via_setting(true);
   run_frames(2);
   retire_job_main = sthread_get_current_thread_id();
   retire_job_done = 0;
   retro_atomic_int_init(&retire_job_runs, 0);
   retro_atomic_int_init(&retire_job_bad_owner, 0);
   memset(&node, 0, sizeof(node));
   job.run = retire_job_run; job.user = &retire_job_runs;
   node.img = &job; node.user = &retire_job_runs;
   node.kind = VIDEO_THREAD_ASYNC_JOB; node.done = retire_job_completed;
   CHECK(video_thread_async_retire(&node), "retirement accepts an owner job");
   video_thread_async_poll();
   CHECK(!retro_atomic_load_acquire_int(&retire_job_runs),
         "retirement cannot run before a handed-over frame carries it");
   for (i = 0; i < 120 && !retire_job_done; i++) run_frames(1);
   CHECK(retire_job_done == 1 && retro_atomic_load_acquire_int(&retire_job_runs) == 1,
         "a handed-over frame retires a job exactly once");
   node.img = &job;
   CHECK(video_thread_async_retire(&node), "a second job waits for teardown");
   set_threaded_via_setting(false);
   CHECK(retire_job_done == 2 && retro_atomic_load_acquire_int(&retire_job_runs) == 2,
         "teardown runs retirement with no subsequent frame");
   CHECK(!video_thread_async_retire(&node), "an absent wrapper declines retirement");
   CHECK(!retro_atomic_load_acquire_int(&retire_job_bad_owner), "retirement runs on its render owner");
   if (failures == had) fprintf(stderr, "[pass] frame-carried render-owner job retirement\n");
}

static void lane_async_texture_load(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;
   static struct texture_image imgs[ASYNC_N];
   static video_thread_async_load_t nodes[ASYNC_N];
   unsigned i;
   retro_time_t t0, t1;
   uintptr_t main_thread = sthread_get_current_thread_id();

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "async lane");
   thr = (thread_video_t*)video_st->data;

   video_thread_wait_idle();
   async_inner  = thr->driver;
   async_driver = *thr->driver;
   async_driver.poke_interface = async_get_poke;
   set_driver(thr, &async_driver);
   set_poke_from(thr, &async_driver);
   /* video_st->poke stays the wrapper's own table: the upload reaches
    * the fake through thr->poke on the worker. Pointing video_st->poke
    * at the inner driver's table while video_st->data is the wrapper
    * had every poke the runloop makes between frames - set_texture_enable
    * from runloop_check_state, for one - land on the wrapper struct as
    * if it were the driver's; the null driver has no such poke, so
    * only a real driver showed it, as a write past the wrapper. */

   async_mask_calls = async_mask_count = 0;
   async_uploads = async_done_count = async_released = 0;
   for (i = 0; i < ASYNC_N; i++)
   {
      imgs[i].width = imgs[i].height = 4;
      imgs[i].pixels = (uint32_t*)&imgs[i];
   }

   /* The first load parks the worker inside the upload; the rest are
    * posted into a video thread that is provably busy with it. */
   retro_atomic_store_release_int(&async_in_upload, 0);
   retro_atomic_store_release_int(&async_hold_release, 0);
   retro_atomic_store_release_int(&async_hold_arm, 1);
   CHECK(async_post_load(&nodes[0], &imgs[0],
            async_done_cb, (void*)(uintptr_t)0, async_release_cb),
         "async load 0 refused");
   for (i = 0; i < 2000
         && !retro_atomic_load_acquire_int(&async_in_upload); i++)
      retro_sleep(1);
   CHECK(retro_atomic_load_acquire_int(&async_in_upload),
         "the worker never reached the held upload");

   t0 = cpu_features_get_time_usec();
   for (i = 1; i < ASYNC_N; i++)
      CHECK(async_post_kind(&nodes[i], &imgs[i],
               async_done_cb, (void*)(uintptr_t)i, async_release_cb,
               i == 3 ? VIDEO_THREAD_ASYNC_LOAD : VIDEO_THREAD_ASYNC_MASK),
            "async load %u refused", i);
   t1 = cpu_features_get_time_usec();
   CHECK(retro_atomic_load_acquire_int(&async_in_upload),
         "posting %u async loads took %lld us and outlasted the held upload: it blocked",
         ASYNC_N - 1, (long long)(t1 - t0));
   CHECK(async_done_count == 0, "done() ran before any frame was pushed");
   retro_atomic_store_release_int(&async_hold_release, 1);

   run_frames(5);
   video_thread_wait_idle();
   run_frames(1);

   CHECK(async_mask_calls == 2 && async_mask_count == 4,
         "ordinary load must separate two mask pairs, got %u calls for %u masks",
         async_mask_calls, async_mask_count);
   CHECK(async_uploads == ASYNC_N, "%u of %u uploads reached the driver",
         async_uploads, ASYNC_N);
   CHECK(async_upload_thread != main_thread,
         "upload ran on the main thread");
   CHECK(async_released == ASYNC_N, "%u of %u images released",
         async_released, ASYNC_N);
   CHECK(async_done_count == ASYNC_N, "%u of %u done() calls",
         async_done_count, ASYNC_N);
   CHECK(async_done_thread == main_thread, "done() ran off the main thread");
   for (i = 0; i < ASYNC_N && i < async_done_count; i++)
   {
      CHECK(async_done_order[i] == i, "done() order: slot %u got load %u",
            i, async_done_order[i]);
      CHECK(async_done_handle[i] == 0x1000 + i + 1,
            "load %u delivered handle %lx", i, (unsigned long)async_done_handle[i]);
   }

   /* Change the filter before the first completion. The retry must
    * still carry R8 bytes, then expand once when the driver declines. */
   {
      struct texture_image img = {0};
      gfx_surface_t *surface = gfx_surface_new_still(TEXTURE_FILTER_LINEAR);
      img.width = img.height = 7;
      img.pixels = (uint32_t*)malloc(49 * sizeof(uint32_t));
      async_compact = async_expanded = async_wrong_pixels = 0;
      if (surface && img.pixels)
      {
         for (i = 0; i < 49; i++)
            ((uint8_t*)img.pixels)[i] = (uint8_t)i;
         CHECK(gfx_surface_take_coverage(surface, &img) && !img.pixels
               && surface->inflight, "compact mask not posted");
         surface->filter = TEXTURE_FILTER_NEAREST;
         for (i = 0; i < 3 && surface->inflight; i++)
         {
            run_frames(2);
            video_thread_wait_idle();
            video_thread_async_poll();
         }
         CHECK(surface->handle && !surface->inflight && !surface->payload
               && async_compact == 2 && async_expanded == 1 && !async_wrong_pixels,
               "mask retry: %u compact, %u expanded, %u wrong pixels",
               async_compact, async_expanded, async_wrong_pixels);
      }
      else
         CHECK(false, "compact fixture allocation failed");
      free(img.pixels);
      gfx_surface_free(surface);
   }

   /* A single RGBA Home still should reach the mask hook even when
    * there is no adjacent upload in the drain. */
   {
      struct texture_image img = {0};
      gfx_surface_t *surface = gfx_surface_new_still(TEXTURE_FILTER_NEAREST);
      img.width = img.height = 4;
      img.pixels = (uint32_t*)malloc(16 * sizeof(uint32_t));
      async_mask_calls = async_mask_count = 0;
      if (surface && img.pixels)
      {
         memset(img.pixels, 0xff, 16 * sizeof(uint32_t));
         surface->menu_mask = 1;
         CHECK(gfx_surface_take_image(surface, &img) && !img.pixels,
               "single nearest mask not posted");
         for (i = 0; i < 3 && surface->inflight; i++)
         {
            run_frames(2);
            video_thread_wait_idle();
            video_thread_async_poll();
         }
         CHECK(surface->handle && !surface->inflight && async_mask_calls == 1
               && async_mask_count == 1, "single nearest mask bypassed mask hook");
      }
      else
         CHECK(false, "single mask fixture allocation failed");
      free(img.pixels);
      gfx_surface_free(surface);
   }

   /* Teardown with loads in flight: park the worker on a command so
    * the posts sit in the in-list, then drop threaded video. Every
    * one must be released and answered with 0, none twice. */
   async_done_count = async_released = 0;
   for (i = 0; i < ASYNC_N; i++)
      async_post_load(&nodes[i], &imgs[i],
            async_done_cb, (void*)(uintptr_t)i, async_release_cb);
   /* The fake poke stays in until the wrapper is gone: a post that the
    * worker already ran holds a handle the fake load made up, and at
    * CMD_FREE the worker hands every completed, undelivered upload
    * back to the driver through thr->poke - through the real driver
    * that would be a made-up handle to vulkan_unload_texture. The
    * copied vtable frees the driver exactly as the original does, and
    * the driver that comes up unthreaded is a fresh instance. */
   set_threaded_via_setting(false);
   run_frames(2);
   CHECK(async_released == ASYNC_N, "teardown released %u of %u images",
         async_released, ASYNC_N);
   CHECK(async_done_count == ASYNC_N, "teardown answered %u of %u loads",
         async_done_count, ASYNC_N);

   /* Without the wrapper there is nothing to hand off to: the post is
    * refused and nothing of it runs, so the caller loads directly. */
   async_done_count = async_released = 0;
   CHECK(!async_post_load(&nodes[0], &imgs[0],
            async_done_cb, (void*)0, async_release_cb),
         "a post was taken with no wrapper up");
   CHECK(async_released == 0 && async_done_count == 0,
         "a refused post ran: released %u, done %u",
         async_released, async_done_count);

   if (failures == had)
      fprintf(stderr, "[pass] async texture load lane (%u uploads)\n", ASYNC_N);
}

/* ------------------------------------------------------------------ */
/* Lane: texture uploads batched                                      */
/*   The static textures loaded between two frames go up on one       */
/*   queue submission ahead of the frame, not one each. Without the   */
/*   wrapper, on a real driver that counts its upload submissions     */
/*   (Vulkan, instrumented).                                          */
/* ------------------------------------------------------------------ */

#define UPLOAD_BATCH_N 8

static void lane_upload_batch(void)
{
#ifdef HAVE_GFX_INSTRUMENT
   unsigned had = failures;
   static struct texture_image imgs[UPLOAD_BATCH_N];
   uintptr_t handles[UPLOAD_BATCH_N];
   unsigned i;
   int before, during, after, blits;

   set_threaded_via_setting(false);
   run_frames(2);
   expect_wrapper(false, "upload batch lane");
   blits = gfx_instrument_get(GFX_INSTR_UPLOAD_MIP_BLIT);

   before = gfx_instrument_get(GFX_INSTR_UPLOAD_SUBMIT);
   for (i = 0; i < UPLOAD_BATCH_N; i++)
   {
      imgs[i].width = imgs[i].height = 4;
      imgs[i].pixels = (uint32_t*)&imgs[i];
      handles[i]     = 0;
      CHECK(video_driver_texture_load(&imgs[i], TEXTURE_FILTER_LINEAR,
               &handles[i]) && handles[i],
            "upload %u refused", i);
   }
   blits = gfx_instrument_get(GFX_INSTR_UPLOAD_MIP_BLIT) - blits;
   CHECK(blits == 0, "%d unused mip blits for %u linear uploads",
         blits, UPLOAD_BATCH_N);
   during = gfx_instrument_get(GFX_INSTR_UPLOAD_SUBMIT);
   if (during == before)
   {
      run_frames(1);
      after = gfx_instrument_get(GFX_INSTR_UPLOAD_SUBMIT);
      CHECK(after - before == 1,
            "%d submission(s) for %u uploads over one frame, wanted 1",
            after - before, UPLOAD_BATCH_N);
   }
   else
   {
      /* A driver that submits as it loads: not batched */
      CHECK(false, "%d submission(s) before any frame for %u uploads",
            during - before, UPLOAD_BATCH_N);
      run_frames(1);
   }
   for (i = 0; i < UPLOAD_BATCH_N; i++)
      video_driver_texture_unload(&handles[i]);
   run_frames(2);

   if (failures == had)
      fprintf(stderr, "[pass] upload batch lane (%u uploads, one submission)\n",
            UPLOAD_BATCH_N);
#else
   fprintf(stderr, "[skip] upload batch lane (not instrumented)\n");
#endif
}

/* ------------------------------------------------------------------ */
/* Lane: streaming surfaces through the real driver                    */
/*   A gfx_surface submits frames to whatever driver is up: under the  */
/*   wrapper a submit is QUEUED and the slot comes back through        */
/*   release() on a later frame, a second submit meanwhile is BUSY;    */
/*   without it a submit is DONE at once. On a driver with an in-place */
/*   update the texture handle never changes across frames; a surface  */
/*   freed with a frame in flight completes quietly. Under lavapipe    */
/*   and the validation layer this is what runs vulkan_update_texture  */
/*   and its stream state for real.                                    */
/* ------------------------------------------------------------------ */

#include "../../../input/input_overlay.h"
#ifdef HAVE_GL_TEXTURE_LEND
#include <glsym/glsym.h>
#ifndef GL_BGRA
#define GL_BGRA 0x80E1
#endif
#ifndef GL_UNSIGNED_INT_8_8_8_8_REV
#define GL_UNSIGNED_INT_8_8_8_8_REV 0x8367
#endif

/* What a GL driver holds in texture @id, read back in the words it was
 * uploaded as; direct video only, where the context is this thread's.
 * glcore uploads bytes R,G,B,A and swizzles at sampling, gl uploads
 * the words as BGRA unless the frontend asked for RGBA. */
static bool lend_gl_readback(const char *drv, uintptr_t id, bool rgba,
      unsigned width, unsigned height, uint32_t *out)
{
   bool core = !strcmp(drv, "glcore");
#ifdef HAVE_OPENGLES3
   GLint read_fbo, draw_fbo, pack_buffer;
   GLuint fbo;
   bool ok;
   size_t i;
   glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fbo);
   glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fbo);
   glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack_buffer);
   glGenFramebuffers(1, &fbo);
   glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
         GL_TEXTURE_2D, (GLuint)id, 0);
   glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
   glPixelStorei(GL_PACK_ALIGNMENT, 4);
   ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
   if (ok) glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, out);
   ok = glGetError() == GL_NO_ERROR && ok;
   glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pack_buffer);
   glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read_fbo);
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw_fbo);
   glDeleteFramebuffers(1, &fbo);
   if (ok && !core && !rgba)
      for (i = 0; i < (size_t)width * height; i++)
      {
         uint8_t *p = (uint8_t*)&out[i];
         uint8_t r = p[0]; p[0] = p[2]; p[2] = r;
      }
   return ok;
#else
   (void)width;
   (void)height;
   glBindTexture(GL_TEXTURE_2D, (GLuint)id);
   glPixelStorei(GL_PACK_ALIGNMENT, 4);
   glGetTexImage(GL_TEXTURE_2D, 0,
         (core || rgba) ? GL_RGBA : GL_BGRA,
         (core || rgba) ? GL_UNSIGNED_BYTE : GL_UNSIGNED_INT_8_8_8_8_REV,
         out);
   glBindTexture(GL_TEXTURE_2D, 0);
   return glGetError() == GL_NO_ERROR;
#endif
}
#endif

#if defined(HAVE_OPENGL) && defined(HAVE_GL_TEXTURE_LEND)
/* Planar handles may have no RGB storage until sampled. Exercise the
 * display consumer instead of attaching the producer handle to an FBO. */
static bool planar_gl_readback(unsigned width, unsigned height, uintptr_t image,
      uint32_t *out)
{
   static const float vertex[8] = { -1, -1, 1, -1, -1, 1, 1, 1 };
   static const float texcoord[8] = { 0, 0, 1, 0, 0, 1, 1, 1 };
   static const float colour[16] = {
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };
   math_matrix_4x4 matrix;
   video_driver_state_t *video = video_state_get_ptr();
   gfx_display_t *display = disp_get_ptr();
   gfx_display_ctx_draw_t draw;
   video_coords_t coords;
   GLint old_fbo, viewport[4], pack;
   GLuint texture, fbo;
   bool ok;
   GLboolean blend = glIsEnabled(GL_BLEND);
   GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
   glGetIntegerv(GL_FRAMEBUFFER_BINDING, &old_fbo);
   glGetIntegerv(GL_VIEWPORT, viewport);
   glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
   glGenTextures(1, &texture);
   glBindTexture(GL_TEXTURE_2D, texture);
   glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0,
         GL_RGBA, GL_UNSIGNED_BYTE, NULL);
   glGenFramebuffers(1, &fbo);
   glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
         GL_TEXTURE_2D, texture, 0);
   ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
   memset(&draw, 0, sizeof(draw));
   memset(&coords, 0, sizeof(coords));
   memset(&matrix, 0, sizeof(matrix));
   matrix.data[0] = matrix.data[5] = matrix.data[10] = matrix.data[15] = 1;
   coords.vertices = 4;
   coords.vertex = vertex;
   coords.tex_coord = texcoord;
   coords.color = colour;
   draw.coords = &coords;
   draw.matrix_data = &matrix;
   draw.texture = image;
   draw.dims = VIDEO_SCALE_PACK(width, height);
   glDisable(GL_BLEND);
   glDisable(GL_SCISSOR_TEST);
   if (ok)
      gfx_display_draw(display->dispctx, &draw, video->data, draw.dims);
   glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
   glPixelStorei(GL_PACK_ALIGNMENT, 4);
   if (ok)
      glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, out);
   ok = glGetError() == GL_NO_ERROR && ok;
   glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pack);
   glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)old_fbo);
   glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
   if (blend) glEnable(GL_BLEND);
   if (scissor) glEnable(GL_SCISSOR_TEST);
   glDeleteFramebuffers(1, &fbo);
   glDeleteTextures(1, &texture);
   return ok;
}
#endif

static unsigned surf_releases;
static unsigned surf_last_slot;

static void surf_release_cb(void *user, gfx_surface_t *s, unsigned slot)
{
   (void)user; (void)s;
   surf_releases++;
   surf_last_slot = slot;
}

static void surf_fill(gfx_surface_t *s, unsigned slot, unsigned seed)
{
   unsigned x, y;
   unsigned w = VIDEO_SCALE_W(s->dims), h = VIDEO_SCALE_H(s->dims);
   uint32_t *pixels;
   int64_t deadline = cpu_features_get_time_usec() + 2000000;
   bool writable = gfx_surface_slot_writable(s, slot);
   while (!writable && cpu_features_get_time_usec() < deadline)
   {
      run_frames(1);
      writable = gfx_surface_slot_writable(s, slot);
   }
   CHECK(writable, "surface fill: slot not writable within two seconds");
   if (!writable)
      return;
   pixels = gfx_surface_slot_begin(s, slot);
   for (y = 0; y < h; y++)
   {
      uint32_t *row = (uint32_t*)((uint8_t*)pixels + (size_t)y * s->pitch[slot]);
      for (x = 0; x < w; x++)
         row[x] = 0xff000000u | (((y * w + x) * 7u + seed * 31u) & 0xffffffu);
   }
   gfx_surface_slot_end(s, slot);
}

/* A texture back end for the null driver, which has none at all. Up to
 * now the lane below stopped at "driver made no texture" and never
 * reached what it is about: that a streaming surface loads ONE texture
 * and keeps it across every frame, that each queued submit is released
 * exactly once, and that freeing a surface - with a frame still on its
 * way - releases its texture rather than leaking it. Handles are tagged
 * and tracked individually, so the checks name the surface's own
 * texture and are not disturbed by whatever else the frontend uploads
 * through the same poke (the menu's own framebuffer comes through it).
 *
 * The back end has to be installed per video mode: each switch reinits
 * the driver, which rebuilds the poke from the real one and drops the
 * override. Threaded, it goes on the wrapped driver so the worker's
 * uploads run through it; direct, on the driver's own poke. */
#define SURFTEX_TAG   0x5000
#define SURFTEX_MAX   256

static video_driver_t                 surftex_driver;
static const video_driver_t          *surftex_inner;
static video_poke_interface_t          surftex_poke;
static const video_poke_interface_t  *surftex_inner_poke;
static const video_poke_interface_t  *surftex_saved_poke;
static unsigned char surftex_live[SURFTEX_MAX + 1];
static unsigned      surftex_loads;
static unsigned      surftex_updates;
static unsigned      surftex_unloads;
/* 0 down, 1 on the wrapped driver, 2 on the driver's own poke. */
static int           surftex_mode;

static bool surftex_ours(uintptr_t id)
{
   return id > SURFTEX_TAG && id <= SURFTEX_TAG + SURFTEX_MAX;
}

static bool surftex_is_live(uintptr_t id)
{
   return surftex_ours(id) && surftex_live[id - SURFTEX_TAG];
}

static unsigned surftex_live_count(void)
{
   unsigned i, n = 0;
   for (i = 1; i <= SURFTEX_MAX; i++)
      if (surftex_live[i])
         n++;
   return n;
}

static uintptr_t surftex_load(void *data, void *img, bool threaded,
      enum texture_filter_type filter)
{
   (void)data; (void)img; (void)threaded; (void)filter;
   if (surftex_loads >= SURFTEX_MAX)
      return 0;
   surftex_live[++surftex_loads] = 1;
   return SURFTEX_TAG + surftex_loads;
}

/* In place: the same handle comes back, which is what lets the lane
 * check that a driver with an update path is not reloading. */
static enum video_texture_update surftex_update(void *data, uintptr_t id,
      const struct texture_image *ti, bool threaded)
{
   (void)data; (void)ti; (void)threaded;
   if (!surftex_is_live(id))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   surftex_updates++;
   return VIDEO_TEXTURE_UPDATE_DONE;
}

static void surftex_unload(void *data, bool threaded, uintptr_t id)
{
   if (surftex_ours(id))
   {
      surftex_live[id - SURFTEX_TAG] = 0;
      surftex_unloads++;
      return;
   }
   if (surftex_inner_poke && surftex_inner_poke->unload_texture)
      surftex_inner_poke->unload_texture(data, threaded, id);
}

/* Builds the overriding poke over `base`, which the unload forwards
 * handles it did not issue to. */
static void surftex_build(const video_poke_interface_t *base)
{
   surftex_inner_poke = base;
   if (base)
      surftex_poke = *base;
   else
      memset(&surftex_poke, 0, sizeof(surftex_poke));
   surftex_poke.load_texture   = surftex_load;
   surftex_poke.unload_texture = surftex_unload;
   surftex_poke.update_texture = surftex_update;
}

static void surftex_get_poke(void *data, const video_poke_interface_t **iface)
{
   const video_poke_interface_t *base = NULL;
   if (surftex_inner && surftex_inner->poke_interface)
      surftex_inner->poke_interface(data, &base);
   surftex_build(base);
   *iface = &surftex_poke;
}

static void surftex_reset_counts(void)
{
   memset(surftex_live, 0, sizeof(surftex_live));
   surftex_loads   = 0;
   surftex_updates = 0;
   surftex_unloads = 0;
}

static bool surftex_install(void)
{
   video_driver_state_t *vst = video_state_get_ptr();
   if (surftex_mode || !vst->data)
      return false;
   surftex_reset_counts();
   if (vst->thread_wrapper_active)
   {
      thread_video_t *thr = (thread_video_t*)vst->data;
      if (!thr->driver)
         return false;
      video_thread_wait_idle();
      surftex_inner                 = thr->driver;
      surftex_driver                = *thr->driver;
      surftex_driver.poke_interface = surftex_get_poke;
      set_driver(thr, &surftex_driver);
      { const video_poke_interface_t *p = NULL; surftex_get_poke(thr->driver_data, &p); set_poke(thr, p); }
      surftex_mode                  = 1;
      return true;
   }
   surftex_saved_poke = vst->poke;
   surftex_inner      = NULL;
   surftex_build(vst->poke);
   vst->poke          = &surftex_poke;
   surftex_mode       = 2;
   return true;
}

static void surftex_remove(void)
{
   video_driver_state_t *vst = video_state_get_ptr();
   if (surftex_mode == 1)
   {
      thread_video_t *thr = (thread_video_t*)vst->data;
      video_thread_wait_idle();
      set_driver(thr, surftex_inner);
      set_poke(thr, surftex_inner_poke);
   }
   else if (surftex_mode == 2)
      vst->poke = surftex_saved_poke;
   surftex_mode  = 0;
   surftex_inner = NULL;
}

/* External (static) submits: what the surface was handed with a
 * QUEUED upload is freed at the completion even when the owner freed
 * the surface first and release() never runs, and nothing reaches the
 * driver in a layout it was not told about. */
static unsigned surf_payload_frees;

static bool surf_rgb10_yes(void *data, enum texture_gpu_format fmt)
{
   (void)data;
   return fmt == TEXTURE_GPU_FORMAT_RGB10A2;
}

static bool surf_rgb10_no(void *data, enum texture_gpu_format fmt)
{
   (void)data;
   (void)fmt;
   return false;
}

static void surf_payload_free(void *payload)
{
   free(payload);
   surf_payload_frees++;
}

static void lane_surface_external(void)
{
   unsigned had = failures;
   gfx_surface_t *s;
   gfx_surface_src_t src;
   enum gfx_surface_submit_result r;
   bool rgba = (video_driver_get_disp_flags() & VIDEO_FLAG_USE_RGBA) != 0;
   size_t n  = (size_t)64 * 48;
   uint32_t *px;
   size_t i;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "external surface lane");
   if (!real_driver())
      CHECK(surftex_install(), "external surface lane: no texture back end");

   /* 10-bit is offered to producers when the texture path takes it,
    * whatever the context says about core frames: a GL context takes
    * 10-bit frames and uploads textures as 8-bit. */
   if (surftex_mode)
   {
      bool (*saved)(void*, enum texture_gpu_format) =
            surftex_poke.supports_texture_format;
      gfx_surface_requirements_t req;
      surftex_poke.supports_texture_format = surf_rgb10_yes;
      gfx_surface_query_requirements(0, &req);
      CHECK(req.formats & IMAGE_PIXFMT_2101010,
            "2101010 not offered by a texture path that takes it");
      surftex_poke.supports_texture_format = surf_rgb10_no;
      gfx_surface_query_requirements(0, &req);
      CHECK(!(req.formats & IMAGE_PIXFMT_2101010),
            "2101010 offered by a texture path that reads it as 8-bit");
      surftex_poke.supports_texture_format = saved;
   }

   /* Freed with its upload in flight: release() must not run, the
    * payload must still be freed - once. */
   s  = gfx_surface_new_static(VIDEO_SCALE_PACK(64, 48),
         TEXTURE_FILTER_LINEAR);
   px = (uint32_t*)malloc(n * sizeof(uint32_t));
   CHECK(s && px, "external surface lane: allocation failed");
   if (!s || !px)
   {
      free(px);
      gfx_surface_free(s);
      surftex_remove();
      return;
   }
   for (i = 0; i < n; i++)
      px[i] = 0xff000000u | (uint32_t)(i * 13u);
   surf_releases      = 0;
   surf_payload_frees = 0;
   src.pixels         = px;
   src.payload        = px;
   src.payload_free   = surf_payload_free;
   src.pixfmt         = IMAGE_PIXFMT_8888;
   src.rgba           = rgba;
   r = gfx_surface_submit_external(s, &src, surf_release_cb, NULL);
   CHECK(r == GFX_SURFACE_SUBMIT_QUEUED,
         "threaded external submit returned %d, not QUEUED", r);
   if (r != GFX_SURFACE_SUBMIT_QUEUED)
      free(px);
   gfx_surface_free(s);
   run_frames(3);
   CHECK(surf_releases == 0,
         "release() ran %u times for a surface freed in flight",
         surf_releases);
   CHECK(surf_payload_frees == (r == GFX_SURFACE_SUBMIT_QUEUED ? 1u : 0u),
         "payload of an upload cancelled in flight freed %u times",
         surf_payload_frees);

   /* Formats the driver does not sample are refused, and the payload
    * stays the caller's. FP16 has no texture encoding yet; 2101010
    * only reaches a driver that takes it. A slotless surface has no
    * slot for submit_pixels to copy into. */
   s  = gfx_surface_new_static(VIDEO_SCALE_PACK(64, 48),
         TEXTURE_FILTER_LINEAR);
   px = (uint32_t*)calloc(n * 2, sizeof(uint32_t));
   CHECK(s && px, "external surface lane: second allocation failed");
   if (s && px)
   {
      gfx_surface_requirements_t req;
      surf_payload_frees = 0;
      src.pixels       = px;
      src.payload      = px;
      src.payload_free = surf_payload_free;
      /* Half floats to a texture path that would read them as 32-bit
       * texels; one that keeps them has the fp16 lane below. */
      if (!video_driver_supports_texture_format(TEXTURE_GPU_FORMAT_RGBA16F))
      {
         src.pixfmt    = IMAGE_PIXFMT_FP16;
         r = gfx_surface_submit_external(s, &src, surf_release_cb, NULL);
         CHECK(r == GFX_SURFACE_SUBMIT_FAILED,
               "FP16 external submit returned %d, not FAILED", r);
         CHECK(!s->payload_free && !s->inflight,
               "refused submit kept a payload or went in flight");
      }
      src.pixfmt       = IMAGE_PIXFMT_GX_RGBA8;
      r = gfx_surface_submit_external(s, &src, surf_release_cb, NULL);
#ifdef GEKKO
      (void)r;
#else
      CHECK(r == GFX_SURFACE_SUBMIT_FAILED,
            "GX-tiled external submit returned %d, not FAILED", r);
#endif
      memset(&req, 0, sizeof(req));
      gfx_surface_query_requirements(0, &req);
      if (!(req.formats & IMAGE_PIXFMT_2101010))
      {
         src.pixfmt    = IMAGE_PIXFMT_2101010;
         r = gfx_surface_submit_external(s, &src, surf_release_cb, NULL);
         CHECK(r == GFX_SURFACE_SUBMIT_FAILED,
               "2101010 submit to a driver without 10-bit returned %d", r);
      }
      CHECK(!!(req.formats & IMAGE_PIXFMT_FP16)
            == (     video_driver_supports_texture_format(
                        TEXTURE_GPU_FORMAT_RGBA16F)
                  && video_driver_supports_texture_format(
                        TEXTURE_GPU_FORMAT_SCRGB)),
            "FP16 offered without a path that shows it as linear scRGB, "
            "or withheld from one");
      r = gfx_surface_submit_pixels(s, px, rgba);
      CHECK(r == GFX_SURFACE_SUBMIT_FAILED,
            "submit_pixels on a slotless surface returned %d", r);
      CHECK(surf_payload_frees == 0,
            "a refused submit freed the caller's payload");
   }
   free(px);
   gfx_surface_free(s);
   run_frames(2);

   /* A driver that takes 2101010 gets it: loaded, updated in place,
    * and reloaded when the layout under the texture changes. Only a
    * real driver has a texture path for it; under a validating Vulkan
    * a copy into a texture of the other layout is an error. */
   {
      gfx_surface_requirements_t req;
      memset(&req, 0, sizeof(req));
      gfx_surface_query_requirements(0, &req);
      if (real_driver() && (req.formats & IMAGE_PIXFMT_2101010))
      {
         uint32_t *p10 = (uint32_t*)malloc(n * sizeof(uint32_t));
         uint32_t *p8  = (uint32_t*)malloc(n * sizeof(uint32_t));
         uintptr_t first = 0;
         unsigned  k, tries;
         s = gfx_surface_new_static(VIDEO_SCALE_PACK(64, 48),
               TEXTURE_FILTER_LINEAR);
         CHECK(s && p10 && p8, "10-bit lane: allocation failed");
         if (s && p10 && p8)
         {
            for (i = 0; i < n; i++)
            {
               p10[i] = 0xC0000000u | ((uint32_t)(i & 1023) << 20)
                      | ((uint32_t)((i * 7) & 1023) << 10)
                      | (uint32_t)((i * 13) & 1023);
               p8[i]  = 0xff000000u | (uint32_t)(i * 2654435761u >> 8);
            }
            src.payload      = NULL;
            src.payload_free = NULL;
            src.rgba         = rgba;
            for (k = 0; k < 3; k++)
            {
               src.pixels = (k < 2) ? (const void*)p10 : (const void*)p8;
               src.pixfmt = (k < 2) ? IMAGE_PIXFMT_2101010
                                    : IMAGE_PIXFMT_8888;
               for (tries = 0; tries < 8; tries++)
               {
                  r = gfx_surface_submit_external(s, &src, NULL, NULL);
                  if (r != GFX_SURFACE_SUBMIT_BUSY)
                     break;
                  run_frames(1);
               }
               CHECK(r == GFX_SURFACE_SUBMIT_QUEUED
                     || r == GFX_SURFACE_SUBMIT_DONE,
                     "10-bit lane: submit %u returned %d", k, r);
               for (tries = 0; tries < 8 && s->inflight; tries++)
                  run_frames(1);
               CHECK(s->handle != 0, "10-bit lane: submit %u left no "
                     "texture", k);
               if (k == 0)
                  first = s->handle;
               else if (k == 1 && video_driver_texture_can_update())
                  CHECK(s->handle == first, "10-bit lane: a second 10-bit "
                        "frame replaced the texture instead of updating it");
            }
         }
         free(p10);
         free(p8);
         gfx_surface_free(s);
         run_frames(2);
         if (failures == had)
            fprintf(stderr, "[pass] 10-bit surface lane (load, update, "
                  "reload as 8888)\n");
      }
   }

   /* Half floats, on a real driver whose texture path keeps them: an
    * FP16 still loads, updates in place and reloads as 8888, and an
    * FP16 stream updates the same texture - from the driver's upload
    * memory where it lends it. Under a validating Vulkan a copy of the
    * wrong size or layout is an error. */
   if (     real_driver()
         && video_driver_supports_texture_format(TEXTURE_GPU_FORMAT_RGBA16F))
   {
      uint16_t *ph  = (uint16_t*)malloc(n * 8);
      uint32_t *p8  = (uint32_t*)malloc(n * sizeof(uint32_t));
      uintptr_t first = 0;
      unsigned  k, tries;
#ifdef HAVE_GFX_INSTRUMENT
      gfx_instrument_reset();
#endif
      s = gfx_surface_new_static(VIDEO_SCALE_PACK(64, 48),
            TEXTURE_FILTER_LINEAR);
      CHECK(s && ph && p8, "fp16 lane: allocation failed");
      if (s && ph && p8)
      {
         for (i = 0; i < n; i++)
         {
            ph[i * 4 + 0] = (uint16_t)(0x3c00u + (i & 0x3ff)); /* 1.0.. */
            ph[i * 4 + 1] = 0x4500u;                            /* 5.0  */
            ph[i * 4 + 2] = 0xb800u;                            /* -0.5 */
            ph[i * 4 + 3] = 0x3c00u;
            p8[i]         = 0xff000000u | (uint32_t)(i * 2654435761u >> 8);
         }
         src.payload      = NULL;
         src.payload_free = NULL;
         src.rgba         = rgba;
         for (k = 0; k < 3; k++)
         {
            src.pixels = (k < 2) ? (const void*)ph : (const void*)p8;
            src.pixfmt = (k < 2) ? IMAGE_PIXFMT_FP16
                                 : IMAGE_PIXFMT_8888;
            for (tries = 0; tries < 8; tries++)
            {
               r = gfx_surface_submit_external(s, &src, NULL, NULL);
               if (r != GFX_SURFACE_SUBMIT_BUSY)
                  break;
               run_frames(1);
            }
            CHECK(r == GFX_SURFACE_SUBMIT_QUEUED
                  || r == GFX_SURFACE_SUBMIT_DONE,
                  "fp16 lane: submit %u returned %d", k, r);
            for (tries = 0; tries < 8 && s->inflight; tries++)
               run_frames(1);
            CHECK(s->handle != 0, "fp16 lane: submit %u left no texture", k);
            if (k == 0)
               first = s->handle;
            else if (k == 1 && video_driver_texture_can_update())
               CHECK(s->handle == first, "fp16 lane: a second FP16 frame "
                     "replaced the texture instead of updating it");
         }
      }
      free(ph);
      free(p8);
      gfx_surface_free(s);
      run_frames(2);

      /* A stream of half floats through two slots. */
      s = gfx_surface_new(VIDEO_SCALE_PACK(64, 48), 2,
            IMAGE_PIXFMT_FP16, TEXTURE_FILTER_LINEAR, NULL, NULL);
      CHECK(s != NULL, "fp16 lane: no stream surface");
      if (s)
      {
         for (k = 0; k < 6; k++)
         {
            unsigned slot = k & 1;
            uint16_t *dst;
            for (tries = 0; tries < 16
                  && (s->inflight || !gfx_surface_slot_writable(s, slot));
                  tries++)
               run_frames(1);
            dst = (uint16_t*)s->slots[slot];
            for (i = 0; i < n * 4; i++)
               dst[i] = (uint16_t)(0x3c00u + ((i + k) & 0xff));
            /* a dropped frame stays in its slot: sent again */
            for (tries = 0; tries < 16; tries++)
            {
               r = gfx_surface_submit(s, slot, rgba);
               if (r != GFX_SURFACE_SUBMIT_DROPPED)
                  break;
               run_frames(1);
            }
            CHECK(r == GFX_SURFACE_SUBMIT_DONE
                  || r == GFX_SURFACE_SUBMIT_QUEUED,
                  "fp16 lane: stream submit %u returned %d", k, r);
            for (tries = 0; tries < 16 && s->inflight; tries++)
               run_frames(1);
            if (k == 0)
               first = s->handle;
            else if (s->can_update)
               CHECK(s->handle == first, "fp16 lane: stream frame %u "
                     "replaced the texture", k);
         }
         gfx_surface_free(s);
         run_frames(2);
      }
#ifdef HAVE_GFX_INSTRUMENT
      /* A refused update loads a replacement, and GL hands the deleted
       * name straight back: the handle cannot tell, the count can. */
      if (video_driver_texture_can_update())
         CHECK(gfx_instrument_get(GFX_INSTR_TEX_UPDATE_REFUSED) == 0,
               "fp16 lane: the driver refused %d half-float updates",
               gfx_instrument_get(GFX_INSTR_TEX_UPDATE_REFUSED));
#endif
      if (failures == had)
         fprintf(stderr, "[pass] fp16 surface lane (still load, update, "
               "reload as 8888; stream in place)\n");
   }

   /* One slot surface per format bit: sized from the format. */
   s = gfx_surface_new(VIDEO_SCALE_PACK(64, 48), 1, IMAGE_PIXFMT_FP16,
         TEXTURE_FILTER_LINEAR, NULL, NULL);
   CHECK(s != NULL, "FP16 slot surface not made");
   if (s)
   {
      memset(s->slots[0], 0, n * IMAGE_PIXFMT_BPP(s->pixfmt));
      if (!video_driver_supports_texture_format(TEXTURE_GPU_FORMAT_RGBA16F))
         CHECK(gfx_surface_submit(s, 0, rgba) == GFX_SURFACE_SUBMIT_FAILED,
               "FP16 slot submit reached a driver with no FP16 path");
      gfx_surface_free(s);
   }
   CHECK(gfx_surface_new(VIDEO_SCALE_PACK(64, 48), 1,
         IMAGE_PIXFMT_8888 | IMAGE_PIXFMT_2101010,
         TEXTURE_FILTER_LINEAR, NULL, NULL) == NULL,
         "a surface of two formats at once was made");

   surftex_remove();
   set_threaded_via_setting(false);
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] external surface lane (cancelled payload "
            "freed, unsampled formats refused)\n");
}

/* Direct video lends a streaming surface's slots the driver's upload
 * memory: after a slot's first submit it points there, a frame written
 * into it updates the same texture with no copy into that memory, and
 * the surface's own memory is back before the texture goes. Threaded
 * video never lends. Only a driver with upload memory to lend
 * (texture_lend) is held to the direct half. */
#if defined(HAVE_OPENGL) && defined(HAVE_GL_TEXTURE_LEND)
#include "../../../gfx/common/gl2_common.h"

/* gl2 under HDR output draws a half-float texture, linear scRGB, into
 * an RGBA16F layer as the inverse of the encode at the menu nits. No
 * runner has an HDR backbuffer, so this lends the driver one in name:
 * scRGB marked active with no encode program, which leaves the frame
 * in the offscreen layers to be read. A flat texel drawn over the whole
 * layer must come out as the encode's inverse, for the plain gamut and
 * for the one that rotates through Rec.2020 - into the frame's layer
 * for an SDR source, into the UI's own for a PQ one. Direct video
 * only, where the context is this thread's. */
static void lane_gl2_linear(void)
{
   /* Red well above menu white: an 8-bit layer would clip it */
   static const uint16_t texel[4] = { 0x4800, 0x3800, 0x3400, 0x3c00 };
   static const double k709to2020[3][3] = {
      { 0.6274040, 0.3292820, 0.0433136 },
      { 0.0690970, 0.9195400, 0.0113612 },
      { 0.0163916, 0.0880132, 0.8955950 } };
   static const double lin[3] = { 8.0, 0.5, 0.25 };
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned had = failures, pass;
   uint16_t px[4 * 4 * 4];
   struct texture_image img;
   uintptr_t tex = 0;
   gl2_t *gl;
   bool was_active, was_ok, was_pq;
   unsigned i;

   set_threaded_via_setting(false);
   run_frames(2);
   gl = (gl2_t*)video_st->data;
   if (!gl || !gl->fp16_textures)
   {
      fprintf(stderr, "[skip] gl2 linear lane (no half-float textures)\n");
      return;
   }
   for (i = 0; i < 16; i++)
      memcpy(&px[i * 4], texel, sizeof(texel));
   memset(&img, 0, sizeof(img));
   img.width  = 4;
   img.height = 4;
   img.pixels = (uint32_t*)px;
   img.fp16   = true;
   CHECK(video_driver_texture_load(&img, TEXTURE_FILTER_NEAREST, &tex)
         && tex, "gl2 linear lane: no half-float texture");
   if (!tex)
      return;

   was_active          = gl->scrgb.active;
   was_ok              = gl->scrgb.fp16_ok;
   was_pq              = gl->video_info.source_hdr10;
   gl->scrgb.active    = true;
   gl->scrgb.fp16_ok   = true;
   run_frames(1);
   CHECK(gl->scrgb.fbo && gl->scrgb.tex_fp16,
         "gl2 linear lane: the layer is not RGBA16F after a linear load");

   for (pass = 0; pass < 4 && gl->scrgb.fbo; pass++)
   {
      unsigned  w, h;
      float    *out;
      GLuint    fbo, layer;
      double    want[3], t[3];
      gfx_display_ctx_draw_t draw;
      video_coords_t coords;
      unsigned  c;

      if (pass == 2)
      {
         /* A PQ source: the layers are made again, the UI its own */
         gl->video_info.source_hdr10 = true;
         gl->scrgb.dims              = 0;
         run_frames(1);
         CHECK(gl->scrgb.ui_fbo && gl->scrgb.tex_fp16,
               "gl2 linear lane: a PQ source's UI layer is not RGBA16F");
         if (!gl->scrgb.ui_fbo)
            break;
      }
      fbo   = pass >= 2 ? gl->scrgb.ui_fbo : gl->scrgb.fbo;
      layer = pass >= 2 ? gl->scrgb.ui_tex : gl->scrgb.tex;
      w     = VIDEO_SCALE_W(gl->scrgb.dims);
      h     = VIDEO_SCALE_H(gl->scrgb.dims);

      memset(&coords, 0, sizeof(coords));
      coords.vertices      = 4;
      memset(&draw, 0, sizeof(draw));
      draw.coords          = &coords;
      draw.texture         = tex;
      draw.dims            = gl->scrgb.dims;
      draw.pos             = VIDEO_POS_PACK(0, 0);
      gl->scrgb.menu_nits    = 200.0f;
      gl->scrgb.expand_gamut = (pass & 1) ? 3 : 0;

      glBindFramebuffer(GL_FRAMEBUFFER, fbo);
      gfx_display_ctx_gl.blend_begin(gl);
      gfx_display_ctx_gl.draw(&draw, gl, gl->scrgb.dims);
      gfx_display_ctx_gl.blend_end(gl);

      for (c = 0; c < 3; c++)
         t[c] = lin[c] * 80.0 / 200.0;
      for (c = 0; c < 3; c++)
         want[c] = (pass & 1)
            ? k709to2020[c][0] * t[0] + k709to2020[c][1] * t[1]
              + k709to2020[c][2] * t[2]
            : t[c];
      for (c = 0; c < 3; c++)
         want[c] = pow(want[c], 1.0 / 2.4);

      if (!(out = (float*)malloc((size_t)w * h * 4 * sizeof(float))))
         break;
#ifdef HAVE_OPENGLES3
      (void)layer;
      glReadPixels(0, 0, w, h, GL_RGBA, GL_FLOAT, out);
#else
      glBindTexture(GL_TEXTURE_2D, layer);
      glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, out);
      glBindTexture(GL_TEXTURE_2D, 0);
#endif
      glBindFramebuffer(GL_FRAMEBUFFER, 0);
      {
         const float *p = out + ((size_t)(h / 2) * w + w / 2) * 4;
         CHECK(   fabs(p[0] - want[0]) < 4e-3 && fabs(p[1] - want[1]) < 4e-3
               && fabs(p[2] - want[2]) < 4e-3 && fabs(p[3] - 1.0) < 4e-3,
               "gl2 linear lane: %s source, gamut %u drew (%.4f %.4f %.4f "
               "%.4f), the encode's inverse is (%.4f %.4f %.4f 1)",
               pass >= 2 ? "PQ" : "SDR", (pass & 1) ? 3u : 0u,
               p[0], p[1], p[2], p[3], want[0], want[1], want[2]);
      }
      free(out);
   }

   video_driver_texture_unload(&tex);
   gl->scrgb.active            = was_active;
   gl->scrgb.fp16_ok           = was_ok;
   gl->video_info.source_hdr10 = was_pq;
   gl->scrgb.dims              = 0;
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] gl2 linear lane (RGBA16F layers for SDR "
            "and PQ sources, the encode's inverse for two gamuts)\n");
}
#endif

/* Fence injection uses the desktop GL symbol table. */
#if defined(HAVE_GL_TEXTURE_LEND) && !defined(HAVE_OPENGLES)
static GLsync APIENTRY lend_fence_refused(GLenum cond, GLbitfield flags)
{
   (void)cond;
   (void)flags;
   return NULL;
}

/* A lent GL slot whose upload got no fence (glFenceSync can fail) is
 * not free: the upload may still be reading it. With fences refused,
 * the slot an upload just read from must stay unwritable; once fences
 * can be made again, it comes back. Direct video only, where the
 * context is this thread's. */
static void lane_gl_lend_fence_refused(void)
{
   bool rgba = (video_driver_get_disp_flags() & VIDEO_FLAG_USE_RGBA) != 0;
   size_t n  = (size_t)64 * 48;
   RGLSYMGLFENCESYNCPROC real = __rglgen_glFenceSync;
   gfx_surface_t *s;
   unsigned k, tries;
   bool came_back = false;

   set_threaded_via_setting(false);
   run_frames(2);
   s = gfx_surface_new(VIDEO_SCALE_PACK(64, 48), 2,
         IMAGE_PIXFMT_8888, TEXTURE_FILTER_LINEAR, NULL, NULL);
   CHECK(s != NULL, "lend fence lane: no surface");
   if (!s)
      return;
   /* Two frames per slot: the first lends it, the second is read from
    * the lent buffer */
   for (k = 0; k < 4; k++)
   {
      unsigned slot = k & 1;
      for (tries = 0; tries < 16 && !gfx_surface_slot_writable(s, slot);
            tries++)
         run_frames(1);
      memset(s->slots[slot], 0x40 + k, n * sizeof(uint32_t));
      gfx_surface_submit(s, slot, rgba);
      run_frames(1);
   }
   CHECK(s->lent == 3, "lend fence lane: the surface was lent %u",
         (unsigned)s->lent);
   if (s->lent == 3)
   {
      for (tries = 0; tries < 16 && !gfx_surface_slot_writable(s, 0);
            tries++)
         run_frames(1);
      memset(s->slots[0], 0x7f, n * sizeof(uint32_t));
      __rglgen_glFenceSync = lend_fence_refused;
      CHECK(gfx_surface_submit(s, 0, rgba) == GFX_SURFACE_SUBMIT_DONE,
            "lend fence lane: the upload was not taken");
      run_frames(2);
      CHECK(!gfx_surface_slot_writable(s, 0),
            "lend fence lane: a slot whose upload got no fence was handed "
            "back as free");
      __rglgen_glFenceSync = real;
      for (tries = 0; tries < 16 && !came_back; tries++)
      {
         run_frames(1);
         came_back = gfx_surface_slot_writable(s, 0);
      }
      CHECK(came_back, "lend fence lane: the slot never came back once "
            "fences could be made");
   }
   __rglgen_glFenceSync = real;
   gfx_surface_free(s);
   run_frames(2);
}
#endif

/* Whether the driver up makes textures at all: XShm and XVideo do not. Under
 * the wrapper, the wrapper's own poke has the call whether or not the
 * driver beneath it does. */
static bool driver_makes_textures(void)
{
   video_driver_state_t *video_st     = video_state_get_ptr();
   const video_poke_interface_t *poke = video_st->poke;
   if (video_driver_thread_wrapper_active())
      poke = ((thread_video_t*)video_st->data)->poke;
   return poke && poke->load_texture;
}

static void lane_surface_lend(void)
{
   unsigned had = failures;
   bool rgba    = (video_driver_get_disp_flags() & VIDEO_FLAG_USE_RGBA) != 0;
   size_t n     = (size_t)64 * 48;
   gfx_surface_t *s;
   unsigned pass, k, tries;
   bool lent_any = false, lent_single = false, flipped = false;
   bool lent_threaded = false, lent_threaded_single = false;
   bool flipped_threaded = false;

   if (!real_driver())
   {
      fprintf(stderr, "[skip] surface lend lane (no real driver)\n");
      return;
   }
   if (!driver_makes_textures())
   {
      fprintf(stderr, "[skip] surface lend lane (driver makes no textures)\n");
      return;
   }

   /* Passes: direct and threaded with two slots, then direct and
    * threaded with one, which borrows both driver slots and alternates
    * them itself. Under threaded video the video thread lends after an
    * update and says when the GPU is done reading a slot. */
   for (pass = 0; pass < 4; pass++)
   {
      bool threaded   = (pass & 1) != 0;
      unsigned nslots = pass >= 2 ? 1 : 2;
      uintptr_t first = 0;
      uint32_t *seen  = NULL;
      set_threaded_via_setting(threaded);
      run_frames(3);
      expect_wrapper(threaded, "surface lend lane");
      s = gfx_surface_new(VIDEO_SCALE_PACK(64, 48), nslots,
            IMAGE_PIXFMT_8888, TEXTURE_FILTER_LINEAR, NULL, NULL);
      CHECK(s != NULL, "surface lend lane: no surface");
      if (!s)
         continue;
      for (k = 0; k < 8; k++)
      {
         unsigned slot = (k & 1) % nslots;
         size_t i;
         enum gfx_surface_submit_result r;
         for (tries = 0; tries < 16
               && (s->inflight || !gfx_surface_slot_writable(s, slot));
               tries++)
            run_frames(1);
         CHECK(!s->inflight && gfx_surface_slot_writable(s, slot),
               "surface lend lane: slot %u never came back", slot);
         if (nslots == 1 && s->lent)
         {
            if (seen && s->slots[0] != seen)
            {
               if (threaded)
                  flipped_threaded = true;
               else
                  flipped = true;
            }
            seen = s->slots[0];
         }
         for (i = 0; i < n; i++)
            s->slots[slot][i] = 0xff000000u | (uint32_t)(i * 2654435761u
                  >> 8) | k;
         /* A driver with no staging free drops the frame, which stays
          * in the slot: submitted again a frame later, as a producer
          * does. */
         for (tries = 0; tries < 16; tries++)
         {
            r = gfx_surface_submit(s, slot, rgba);
            if (r != GFX_SURFACE_SUBMIT_DROPPED)
               break;
            run_frames(1);
         }
         CHECK(r == GFX_SURFACE_SUBMIT_DONE || r == GFX_SURFACE_SUBMIT_QUEUED,
               "surface lend lane: submit %u returned %d", k, r);
         for (tries = 0; tries < 16 && s->inflight; tries++)
            run_frames(1);
         if (k == 0)
            first = s->handle;
         else if (s->can_update)
            CHECK(s->handle == first, "surface lend lane: frame %u "
                  "replaced the texture", k);
#ifdef HAVE_GL_TEXTURE_LEND
         /* The last frame, uploaded from a lent buffer where the driver
          * lent one, is what the texture holds */
         if (k == 7 && !threaded && s->lent)
         {
            const char *drv = getenv("HARNESS_VIDEO_DRIVER");
            uint32_t   *got = (uint32_t*)malloc(n * sizeof(uint32_t));
            if (got && drv && (!strcmp(drv, "gl") || !strcmp(drv, "glcore")))
            {
               size_t bad = n;
               CHECK(lend_gl_readback(drv, s->handle, rgba, 64, 48, got),
                     "surface lend lane: texture read back failed");
               for (i = 0; i < n && bad == n; i++)
                  if (got[i] != (0xff000000u
                           | (uint32_t)(i * 2654435761u >> 8) | k))
                     bad = i;
               CHECK(bad == n, "surface lend lane: %s texture holds "
                     "%08x at pixel %u, not the lent frame",
                     drv, bad < n ? (unsigned)got[bad] : 0u, (unsigned)bad);
            }
            free(got);
         }
#endif
      }
      if (nslots == 1)
      {
         if (threaded)
            lent_threaded_single = s->lent == 3;
         else
            lent_single = s->lent == 3;
         if (s->lent)
            CHECK(     s->lent == 3 && s->lent_spare
                    && s->slots[0] != s->own_slots[0],
                  "surface lend lane: one slot borrowed %u, not both",
                  (unsigned)s->lent);
      }
      else
      {
         if (threaded)
            lent_threaded = s->lent == 3;
         else
            lent_any = s->lent != 0;
         if (s->lent)
            CHECK(     s->slots[0] != s->own_slots[0]
                    && s->slots[1] != s->own_slots[1],
                  "surface lend lane: lent bits without lent slots");
      }
      gfx_surface_free(s);
      run_frames(2);
   }
   set_threaded_via_setting(false);
   run_frames(2);
   {
      /* The drivers that lend: there the direct half must have. The
       * GL drivers lend where buffers can be mapped for good (GL 4.4
       * or ARB_buffer_storage), which llvmpipe has, and not in a GLES
       * build (gl_common.h). */
      const char *drv = getenv("HARNESS_VIDEO_DRIVER");
      if (drv && (     !strcmp(drv, "vulkan") || !strcmp(drv, "d3d12")
#ifdef HAVE_GL_TEXTURE_LEND
                    || !strcmp(drv, "gl")     || !strcmp(drv, "glcore")
#endif
                    || !strcmp(drv, "d3d11")
                    || !strcmp(drv, "metal")))
      {
         CHECK(lent_any, "surface lend lane: %s lent no slot", drv);
         CHECK(lent_single, "surface lend lane: %s lent a one-slot "
               "surface nothing", drv);
         CHECK(lent_threaded, "surface lend lane: %s lent nothing under "
               "threaded video", drv);
         CHECK(lent_threaded_single, "surface lend lane: %s lent a "
               "one-slot surface nothing under threaded video", drv);
      }
   }
#if defined(HAVE_GL_TEXTURE_LEND) && !defined(HAVE_OPENGLES)
   {
      const char *drv = getenv("HARNESS_VIDEO_DRIVER");
      if (drv && (!strcmp(drv, "gl") || !strcmp(drv, "glcore")))
         lane_gl_lend_fence_refused();
   }
#endif
   if (failures == had)
      fprintf(stderr, "[pass] surface lend lane (direct %s, one slot %s; "
            "threaded %s, one slot %s)\n",
            lent_any ? "lent both slots" : "lent nothing",
            lent_single ? (flipped ? "double buffered" : "borrowed two")
                        : "lent nothing",
            lent_threaded ? "lent both slots" : "lent nothing",
            lent_threaded_single
               ? (flipped_threaded ? "double buffered" : "borrowed two")
               : "lent nothing");
}

static void lane_surface_update(void)
{
   unsigned had = failures;
   gfx_surface_t *s;
   enum gfx_surface_submit_result r;
   bool rgba = (video_driver_get_disp_flags() & VIDEO_FLAG_USE_RGBA) != 0;
   unsigned i, tries;
   unsigned queued;
   uintptr_t first;

   /* Threaded: the descriptor goes to the video thread, the slot
    * stays the surface's until the frame after. */
   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "surface lane");

   /* Lend the null driver a texture back end, so the checks below run
    * instead of stopping at "driver made no texture". A real driver
    * brings its own. */
   if (!real_driver())
      CHECK(surftex_install(), "surface lane: no texture back end installed");

#ifdef HAVE_GFX_INSTRUMENT
   gfx_instrument_reset();
#endif
   s = gfx_surface_new(VIDEO_SCALE_PACK(64, 48), 2, IMAGE_PIXFMT_8888, TEXTURE_FILTER_LINEAR, surf_release_cb, NULL);
   CHECK(s != NULL, "surface allocation failed");
   if (!s)
   {
      surftex_remove();
      return;
   }
   surf_releases = 0;
   surf_fill(s, 0, 0);
   r = gfx_surface_submit(s, 0, rgba);
   CHECK(r == GFX_SURFACE_SUBMIT_QUEUED, "threaded submit returned %d, not QUEUED", r);
   surf_fill(s, 1, 1);
   r = gfx_surface_submit(s, 1, rgba);
   CHECK(r == GFX_SURFACE_SUBMIT_BUSY, "second submit in flight returned %d, not BUSY", r);
   run_frames(2);
   CHECK(surf_releases == 1 && surf_last_slot == 0,
         "first release: %u releases, slot %u", surf_releases, surf_last_slot);
   if (!s->handle)
   {
      /* A real driver that makes none: nothing more to see. */
      fprintf(stderr, "[skip] surface lane: driver made no texture\n");
      surftex_remove();
      gfx_surface_free(s);
      run_frames(2);
      set_threaded_via_setting(false);
      run_frames(2);
      return;
   }
   first = s->handle;

   /* The first submit above is queued and not yet released. */
   queued = 1;
   for (i = 0; i < 30; i++)
   {
      unsigned slot  = i & 1;
      unsigned tries;
      surf_fill(s, slot, i + 2);
      /* A queued submit is the video thread's until it has taken it,
       * and the slot reads BUSY until the release comes back. One
       * frame is enough on the null driver; a real one runs its own
       * schedule, so give the release the frames it needs. */
      for (tries = 0; tries < 8; tries++)
      {
         r = gfx_surface_submit(s, slot, rgba);
         if (r != GFX_SURFACE_SUBMIT_BUSY)
            break;
         run_frames(1);
      }
      CHECK(r == GFX_SURFACE_SUBMIT_QUEUED, "frame %u: submit returned %d", i, r);
      if (r == GFX_SURFACE_SUBMIT_QUEUED)
         queued++;
      run_frames(1);
   }
   run_frames(4);
   CHECK(surf_releases == queued, "%u releases for %u queued submits",
         surf_releases, queued);
   CHECK(!s->inflight, "a submit is still in flight after the frames");
   if (video_driver_texture_can_update())
      CHECK(s->handle == first,
            "in-place driver replaced the texture (%lx -> %lx)",
            (unsigned long)first, (unsigned long)s->handle);
   else
      fprintf(stderr, "[info] surface lane: driver has no in-place update; "
            "replacement loads exercised\n");

   /* Freed with a frame on its way: the completion frees it. */
   surf_fill(s, 0, 99);
   r = gfx_surface_submit(s, 0, rgba);
   CHECK(r == GFX_SURFACE_SUBMIT_QUEUED, "final submit returned %d", r);
   gfx_surface_free(s);
   run_frames(3);

   /* The free above had a frame in flight, so the completion is what
    * releases the texture. On the harness back end the handle can be
    * named: it is either still loaded or it is not. */
   if (surftex_mode)
   {
      video_thread_wait_idle();
      CHECK(!surftex_is_live(first),
            "surface freed with a frame in flight left its texture loaded");
      CHECK(surftex_live_count() == 0,
            "%u textures still loaded after the threaded half "
            "(%u loads, %u unloads)", surftex_live_count(),
            surftex_loads, surftex_unloads);
      CHECK(surftex_loads == 1, "%u texture loads for one streaming "
            "surface on the harness back end", surftex_loads);
   }

#ifdef HAVE_GFX_INSTRUMENT
   /* The threaded half on its own: one texture, then an update per
    * frame, each posted as a descriptor. Counted before the mode
    * switch below, whose video reinit loads the menu's own textures
    * through the same counters. */
   {
      int loads   = gfx_instrument_get(GFX_INSTR_TEX_LOAD);
      int updates = gfx_instrument_get(GFX_INSTR_TEX_UPDATE);
      int posts   = gfx_instrument_get(GFX_INSTR_ASYNC_POST);
      int copies  = gfx_instrument_get(GFX_INSTR_SUBMIT_COPY);
      fprintf(stderr, "[baseline] surface, threaded: %d loads, %d updates, "
            "%d posts, %d copies\n",
            loads, updates, posts, copies);
      CHECK(copies == 0, "%d submits copied into a slot", copies);
      if (video_driver_texture_can_update())
      {
         CHECK(loads == 1, "%d texture loads for one streaming surface", loads);
         CHECK(updates > 0, "no in-place update in 32 threaded submits");
      }
   }
#endif
   /* Direct: the submit runs the driver here and now. The mode switch
    * reinits video, so the back end comes off first and goes back on
    * the driver's own poke after. */
   surftex_remove();
   set_threaded_via_setting(false);
   run_frames(2);
#ifdef HAVE_GFX_INSTRUMENT
   gfx_instrument_reset();
#endif
   expect_wrapper(false, "surface lane, direct");
   if (!real_driver())
      CHECK(surftex_install(),
            "surface lane, direct: no texture back end installed");
   s = gfx_surface_new(VIDEO_SCALE_PACK(64, 48), 1, IMAGE_PIXFMT_8888, TEXTURE_FILTER_LINEAR, surf_release_cb, NULL);
   CHECK(s != NULL, "direct surface allocation failed");
   if (!s)
   {
      surftex_remove();
      return;
   }
   surf_fill(s, 0, 0);
   r = gfx_surface_submit(s, 0, rgba);
   CHECK(r == GFX_SURFACE_SUBMIT_DONE, "direct submit returned %d, not DONE", r);
   first = s->handle;
   CHECK(first != 0, "direct submit made no texture");
   for (i = 0; i < 10; i++)
   {
      surf_fill(s, 0, i + 1);
      /* A driver with no staging free drops the frame, which stays in
       * the slot: submitted again a frame later, as a producer does. */
      for (tries = 0; tries < 16; tries++)
      {
         r = gfx_surface_submit(s, 0, rgba);
         if (r != GFX_SURFACE_SUBMIT_DROPPED)
            break;
         run_frames(1);
      }
      CHECK(r == GFX_SURFACE_SUBMIT_DONE, "direct frame %u returned %d", i, r);
      run_frames(1);
   }
   if (video_driver_texture_can_update())
      CHECK(s->handle == first, "direct in-place driver replaced the texture");
   gfx_surface_free(s);
   run_frames(2);

   if (surftex_mode)
   {
      CHECK(!surftex_is_live(first),
            "direct free left the surface's texture loaded");
      CHECK(surftex_live_count() == 0,
            "%u textures still loaded after the direct half "
            "(%u loads, %u unloads)", surftex_live_count(),
            surftex_loads, surftex_unloads);
      CHECK(surftex_loads == 1, "%u texture loads for one direct surface "
            "on the harness back end", surftex_loads);
      CHECK(surftex_updates > 0, "no in-place update reached the harness "
            "back end in 11 direct submits");
   }

#ifdef HAVE_GFX_INSTRUMENT
   /* What those frames cost, on this driver, counted where it
    * happens: the plan's budget for a streaming surface is one
    * texture for the run, an update a frame where the driver can,
    * no allocation per post, and no canvas copy. */
   {
      int loads   = gfx_instrument_get(GFX_INSTR_TEX_LOAD);
      int updates = gfx_instrument_get(GFX_INSTR_TEX_UPDATE);
      int unloads = gfx_instrument_get(GFX_INSTR_TEX_UNLOAD);
      int posts   = gfx_instrument_get(GFX_INSTR_ASYNC_POST);
      int copies  = gfx_instrument_get(GFX_INSTR_SUBMIT_COPY);
      fprintf(stderr, "[baseline] surface, direct: %d loads, %d updates, "
            "%d unloads, %d posts, %d copies\n",
            loads, updates, unloads, posts, copies);
      CHECK(copies == 0, "%d submits copied into a slot", copies);
      if (video_driver_texture_can_update())
      {
         /* One texture for the surface, kept for every frame of it:
          * this is the budget the whole streaming path exists for. */
         CHECK(loads == 1, "%d texture loads for one direct surface",
               loads);
         /* Every accepted submit updates in place; a submit the
          * driver drops because its own staging is still in flight
          * (Vulkan's two-fence check, D3D11's DO_NOT_WAIT, D3D12's
          * fence tag) returns true without an update, which is the
          * latest-frame policy working, not a miss. What must never
          * happen is a submit that neither updates nor is dropped:
          * that would mean a replacement load, and loads are bounded
          * above. */
         CHECK(updates > 0, "no in-place update in %d submits on a "
               "driver that advertises them", 42);
      }
   }
#endif

   surftex_remove();

   if (failures == had)
      fprintf(stderr, "[pass] surface lane (31 threaded, 11 direct submits)\n");
}

/* ------------------------------------------------------------------ */
/* Lane: image screens across a driver restart                         */
/*   An image screen's update still out when the driver restarts -     */
/*   done but not delivered, or not yet taken by the video thread -    */
/*   leaves no texture of the old driver loaded.                       */
/* ------------------------------------------------------------------ */

/* Video thread: keeps the thread from the in-list until a command is
 * sent, and says which. Bounded, so a command that never comes fails
 * the lane rather than hanging it. */
static uintptr_t imgrst_hold(void *driver_data,
      const video_poke_interface_t *poke, void *user)
{
   thread_video_t *thr = (thread_video_t*)user;
   unsigned spun;
   (void)driver_data;
   (void)poke;
   retro_atomic_store_release_int(&imgrst_holding, 1);
   for (spun = 0; spun < 10000
         && retro_atomic_load_acquire_int(&thr->send_cmd) == CMD_VIDEO_NONE;
         spun++)
      retro_sleep(1);
   retro_atomic_store_release_int(&imgrst_cmd,
         retro_atomic_load_acquire_int(&thr->send_cmd));
   retro_atomic_store_release_int(&imgrst_holding, 0);
   return 0;
}

/* Screen 0's picture as SET_VIDEO_VIEWS hands it in, then a shown
 * frame's upload */
static bool imgrst_show(unsigned serial)
{
   static uint32_t                        pixels[16 * 16];
   static struct retro_video_screen_image im;
   static struct retro_video_screen       screen;
   static struct retro_video_views        in;
   static video_views_map_t               map;
   unsigned left_out = 0;
   memset(&in,  0, sizeof(in));
   memset(&map, 0, sizeof(map));
   memset(pixels, (int)serial, sizeof(pixels));
   im.data        = pixels;
   im.width       = 16;
   im.height      = 16;
   im.pitch       = 16 * sizeof(uint32_t);
   im.format      = RETRO_PIXEL_FORMAT_XRGB8888;
   im.serial      = serial;
   screen.image   = &im;
   in.screens     = &screen;
   in.num_screens = 1;
   map.image      = 1;
   if (!video_screen_images_set(&in, &map, 0, &left_out) || left_out)
      return false;
   video_screen_images_frame(&map, 1, 0);
   return true;
}

static void lane_screen_image_restart(void)
{
   static video_thread_async_job_t  job;
   static video_thread_async_load_t hold;
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned step, i;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "image restart lane");

   for (step = 0; step < 3; step++)
   {
      static const char *const hows[3] =
            { "not delivered", "not taken", "a load not taken" };
      const char *how     = hows[step];
      thread_video_t *thr = (thread_video_t*)video_st->data;
      CHECK(surftex_install(), "image restart lane: no texture back end");
      if (step < 2)
      {
         /* The first picture is a load, delivered at the next frame */
         CHECK(imgrst_show(step * 2 + 1),
               "image restart lane: picture refused");
         run_frames(2);
         video_thread_wait_idle();
         CHECK(surftex_loads == 1 && surftex_live_count() == 1,
               "image restart lane, %s: %u loads, %u live after the first "
               "picture", how, surftex_loads, surftex_live_count());
      }
      if (step)
      {
         memset(&hold, 0, sizeof(hold));
         job.run          = imgrst_hold;
         job.user         = thr;
         hold.img         = &job;
         hold.kind        = VIDEO_THREAD_ASYNC_JOB;
         hold.lent_idx[0] = hold.lent_idx[1] = -1;
         retro_atomic_store_release_int(&imgrst_cmd, CMD_VIDEO_NONE);
         CHECK(video_thread_async_post(&hold),
               "image restart lane: the hold was refused");
         for (i = 0; i < 2000
               && !retro_atomic_load_acquire_int(&imgrst_holding); i++)
            retro_sleep(1);
         CHECK(retro_atomic_load_acquire_int(&imgrst_holding),
               "image restart lane: the video thread never took the hold");
      }
      /* The next picture updates that texture in place, or is the
       * first on this driver */
      CHECK(imgrst_show(step * 2 + 2), "image restart lane: picture refused");
      if (!step)
      {
         /* No frame runs before the restart to deliver it */
         for (i = 0; i < 2000 && mpsc_stack_empty(&thr->async.out); i++)
            retro_sleep(1);
         CHECK(!mpsc_stack_empty(&thr->async.out),
               "image restart lane: the update never completed");
      }
      command_event(CMD_EVENT_REINIT, NULL);
      /* The back end went with the old driver */
      surftex_mode  = 0;
      surftex_inner = NULL;
      if (step)
         CHECK(retro_atomic_load_acquire_int(&imgrst_cmd) == CMD_FREE,
               "image restart lane: command %d reached the held thread "
               "before CMD_FREE", retro_atomic_load_acquire_int(&imgrst_cmd));
      CHECK(surftex_updates == (step ? 0u : 1u),
            "image restart lane, %s: the update ran %u times", how,
            surftex_updates);
      CHECK(surftex_live_count() == 0 && surftex_unloads == surftex_loads,
            "image restart lane, %s: %u textures of the old driver left "
            "loaded (%u loads, %u unloads)", how, surftex_live_count(),
            surftex_loads, surftex_unloads);
      expect_wrapper(true, "image restart lane, after the restart");
   }

   video_screen_images_clear();
   set_threaded_via_setting(false);
   run_frames(2);

   if (failures == had)
      fprintf(stderr, "[pass] image restart lane (an update undelivered, "
            "one not taken, and a load not taken)\n");
}

/* ------------------------------------------------------------------ */
/* Lanes: image screens under the wrapper                              */
/*   A core's picture goes up through gfx_surface's post alone: no     */
/*   texture call on the main thread, nothing waits. A slot an upload  */
/*   still reads is neither lent nor written; a texture replaced goes  */
/*   only after the frames that name it, and never while the redraw's  */
/*   box names it.                                                     */
/* ------------------------------------------------------------------ */

static bool imglane_ours(uintptr_t id)
{
   return id > IMGLANE_TAG && id <= IMGLANE_TAG + IMGLANE_MAX;
}

static void imglane_call(bool threaded)
{
   if (threaded || sthread_get_current_thread_id() == imglane_main)
      retro_atomic_fetch_add_int(&imglane_waits, 1);
}

/* A picture's serial is in every channel of every pixel, so either
 * channel order reads it back */
static void imglane_land(uintptr_t id, const struct texture_image *ti)
{
   int n = retro_atomic_load_acquire_int(&imglane_landings);
   imglane_content[id - IMGLANE_TAG] = ti->pixels[0] & 0xff;
   if (n < IMGLANE_FRAMES)
      imglane_landed[n] = ti->pixels[0] & 0xff;
   retro_atomic_store_release_int(&imglane_landings, n + 1);
}

static uintptr_t imglane_load(void *data, void *img, bool threaded,
      enum texture_filter_type filter)
{
   uintptr_t id;
   (void)data;
   (void)filter;
   imglane_call(threaded);
   if (((const struct texture_image*)img)->width
         == (unsigned)retro_atomic_load_relaxed_int(&imglane_refuse_width))
      return 0;
   if (imglane_loads >= IMGLANE_MAX)
      return 0;
   id = IMGLANE_TAG + ++imglane_loads;
   retro_atomic_store_release_int(&imglane_live[id - IMGLANE_TAG], 1);
   imglane_land(id, (const struct texture_image*)img);
   return id;
}

static enum video_texture_update imglane_update(void *data, uintptr_t id,
      const struct texture_image *ti, bool threaded)
{
   (void)data;
   imglane_call(threaded);
   if (!imglane_ours(id) || !retro_atomic_load_acquire_int(
         &imglane_live[id - IMGLANE_TAG]))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   imglane_land(id, ti);
   return VIDEO_TEXTURE_UPDATE_DONE;
}

static void imglane_unload(void *data, bool threaded, uintptr_t id)
{
   static video_views_redraw_t boxed;
   video_driver_state_t *video_st = video_state_get_ptr();
   if (!imglane_ours(id))
   {
      if (imglane_base && imglane_base->unload_texture)
         imglane_base->unload_texture(data, threaded, id);
      return;
   }
   imglane_call(threaded);
   if (sthread_get_current_thread_id() == imglane_main)
      retro_atomic_fetch_add_int(&imglane_unload_main, 1);
   video_views_redraw_read(&video_st->views_redraw_box, &boxed);
   if (boxed.core.image_tex[2] == id)
      retro_atomic_fetch_add_int(&imglane_boxed, 1);
   retro_atomic_store_release_int(&imglane_live[id - IMGLANE_TAG], 0);
   imglane_unload_drawn[id - IMGLANE_TAG] =
         retro_atomic_load_acquire_int(&imglane_drawn);
   retro_atomic_fetch_add_int(&imglane_unloads, 1);
}

static uint32_t imglane_flags(void *data)
{
   uint32_t flags = (imglane_base && imglane_base->get_flags)
         ? imglane_base->get_flags(data) : 0;
   return flags | (1u << GFX_CTX_FLAGS_VIDEO_VIEWS);
}

static void imglane_build(const video_poke_interface_t *base)
{
   imglane_base = base;
   if (base)
      imglane_poke = *base;
   else
      memset(&imglane_poke, 0, sizeof(imglane_poke));
   imglane_poke.load_texture   = imglane_load;
   imglane_poke.update_texture = imglane_update;
   imglane_poke.unload_texture = imglane_unload;
   imglane_poke.get_flags      = imglane_flags;
}

static void imglane_get_poke(void *data, const video_poke_interface_t **iface)
{
   const video_poke_interface_t *base = NULL;
   imglane_inner->poke_interface(data, &base);
   imglane_build(base);
   *iface = &imglane_poke;
}

/* Video thread: what each frame drawn names for screen 2 */
static bool imglane_frame(void *data, const void *frame, unsigned dims,
      uint64_t frame_count, unsigned pitch, const char *msg,
      video_frame_info_t *video_info)
{
   int n         = retro_atomic_load_acquire_int(&imglane_drawn);
   uintptr_t tex = video_info ? video_info->views.image_tex[2] : 0;
   if (n < IMGLANE_FRAMES)
   {
      imglane_drawn_tex[n]     = tex;
      imglane_drawn_gen[n]     = video_info ? video_info->views.image_gen[2] : 0;
      imglane_drawn_content[n] = imglane_ours(tex)
            ? imglane_content[tex - IMGLANE_TAG] : 0;
   }
   if (video_info)
   {
      imglane_layout = video_info->views_layout;
      imglane_stack  = video_info->views.stack;
      imglane_first_image      = video_info->views.image_tex[1];
      imglane_first_image_dims = video_info->views.image_dims[1];
      imglane_left_out         = video_info->views.left_out;
   }
   if (tex && (!imglane_ours(tex) || !retro_atomic_load_acquire_int(
         &imglane_live[tex - IMGLANE_TAG])))
      retro_atomic_fetch_add_int(&imglane_dead, 1);
   retro_atomic_store_release_int(&imglane_drawn, n + 1);
   return imglane_inner->frame(data, frame, dims, frame_count, pitch, msg,
         video_info);
}

/* The lane driver in place: the wrapped driver's copy under the
 * wrapper, else the driver's own poke. views_images is cached at init,
 * before the swap, so it is set here. */
static bool imglane_install(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned i;
   if (imglane_mode || !video_st->data)
      return false;
   for (i = 0; i <= IMGLANE_MAX; i++)
      retro_atomic_store_release_int(&imglane_live[i], 0);
   memset(imglane_content, 0, sizeof(imglane_content));
   memset(imglane_unload_drawn, 0, sizeof(imglane_unload_drawn));
   memset(imglane_landed, 0, sizeof(imglane_landed));
   memset(imglane_drawn_tex, 0, sizeof(imglane_drawn_tex));
   imglane_loads = 0;
   retro_atomic_store_release_int(&imglane_landings, 0);
   retro_atomic_store_release_int(&imglane_drawn, 0);
   retro_atomic_store_release_int(&imglane_unloads, 0);
   retro_atomic_store_release_int(&imglane_waits, 0);
   retro_atomic_store_release_int(&imglane_unload_main, 0);
   retro_atomic_store_release_int(&imglane_dead, 0);
   retro_atomic_store_release_int(&imglane_boxed, 0);
   imglane_main = sthread_get_current_thread_id();
   if (video_st->thread_wrapper_active)
   {
      thread_video_t *thr = (thread_video_t*)video_st->data;
      if (!thr->driver)
         return false;
      video_thread_wait_idle();
      imglane_inner                 = thr->driver;
      imglane_driver                = *thr->driver;
      imglane_driver.frame          = imglane_frame;
      imglane_driver.poke_interface = imglane_get_poke;
      imglane_driver.views_images   = true;
      set_driver(thr, &imglane_driver);
      set_poke_from(thr, &imglane_driver);
      imglane_mode = 1;
   }
   else
   {
      imglane_saved_poke = video_st->poke;
      imglane_build(video_st->poke);
      video_st->poke     = &imglane_poke;
      imglane_mode       = 2;
   }
   imglane_saved_images   = video_st->views_images;
   video_st->views_images = true;
   return true;
}

/* The map and the store gone, their textures unloaded, the driver back */
static void imglane_remove(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned i;
   video_driver_clear_views();
   run_frames(2);
   video_thread_wait_idle();
   for (i = 0; i < 2000 && retro_atomic_load_acquire_int(&imglane_unloads)
         < (int)imglane_loads; i++)
      retro_sleep(1);
   CHECK(retro_atomic_load_acquire_int(&imglane_unloads) == (int)imglane_loads,
         "image lane: %d of %u textures unloaded at the end",
         retro_atomic_load_acquire_int(&imglane_unloads), imglane_loads);
   if (imglane_mode == 1 && video_st->thread_wrapper_active)
   {
      thread_video_t *thr = (thread_video_t*)video_st->data;
      video_thread_wait_idle();
      set_driver(thr, imglane_inner);
      set_poke_from(thr, imglane_inner);
   }
   else if (imglane_mode == 2)
      video_st->poke = imglane_saved_poke;
   video_st->views_images = imglane_saved_images;
   imglane_mode           = 0;
}

static bool imglane_get(struct retro_video_screen_buffer *buf,
      unsigned width, unsigned height)
{
   memset(buf, 0, sizeof(*buf));
   buf->screen = 2;
   buf->width  = width;
   buf->height = height;
   buf->format = RETRO_PIXEL_FORMAT_XRGB8888;
   return runloop_environment_cb(RETRO_ENVIRONMENT_GET_VIDEO_SCREEN_BUFFER,
         buf);
}

static void imglane_fill(uint32_t *px, size_t n, unsigned serial)
{
   size_t i;
   for (i = 0; i < n; i++)
      px[i] = (serial & 0xff) * 0x00010101u;
}

/* "dsi" in the core's 320x240 frame: two stacked screens and screen 2's
 * picture, sent from the core's environment */
static bool imglane_set(const void *data, unsigned width, unsigned height,
      unsigned serial)
{
   static struct retro_video_view         views[2];
   static struct retro_video_screen       screens[3];
   static struct retro_video_screen_image im;
   struct retro_video_views map;
   memset(views, 0, sizeof(views));
   views[0].width  = views[1].width  = 320;
   views[0].height = views[1].height = 120;
   views[1].y      = 120;
   views[1].screen = 1;
   memset(screens, 0, sizeof(screens));
   screens[2].image = &im;
   memset(&im, 0, sizeof(im));
   im.data          = data;
   im.width         = width;
   im.height        = height;
   im.pitch         = width * sizeof(uint32_t);
   im.format        = RETRO_PIXEL_FORMAT_XRGB8888;
   im.serial        = serial;
   memset(&map, 0, sizeof(map));
   map.views        = views;
   map.num_views    = 2;
   map.flags        = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   map.screens      = screens;
   map.num_screens  = 3;
   return runloop_environment_cb(RETRO_ENVIRONMENT_SET_VIDEO_VIEWS, &map);
}

/* One frame, drawn before this returns; the texture it named */
static uintptr_t imglane_frame_drawn(void)
{
   int n;
   run_frames(1);
   video_thread_wait_idle();
   n = retro_atomic_load_acquire_int(&imglane_drawn);
   return (n > 0 && n <= IMGLANE_FRAMES) ? imglane_drawn_tex[n - 1] : 0;
}

/* The next core run sends a frame, not a dupe: the first one that
 * arranges a map */
static void imglane_align(void)
{
   dylib_t lib           = runloop_state_get_ptr()->lib_handle;
   unsigned (*runs)(void) = lib
      ? (unsigned (*)(void))dylib_proc(lib, "harness_core_runs") : NULL;
   if (runs && (runs() + 1) % 3 == 0)
      run_frames(1);
}

/* The next core run sends a dupe */
static void imglane_align_dupe(void)
{
   dylib_t lib           = runloop_state_get_ptr()->lib_handle;
   unsigned (*runs)(void) = lib
      ? (unsigned (*)(void))dylib_proc(lib, "harness_core_runs") : NULL;
   unsigned i;
   for (i = 0; runs && i < 3 && (runs() + 1) % 3 != 0; i++)
      run_frames(1);
}

/* imglane_set()'s map without screen 2's picture and with the views
 * moved */
static bool imglane_drop(void)
{
   static struct retro_video_view   views[2];
   static struct retro_video_screen screens[3];
   struct retro_video_views map;
   memset(views, 0, sizeof(views));
   views[0].width  = views[1].width = 320;
   views[0].height = 100;
   views[1].y      = 100;
   views[1].height = 140;
   views[1].screen = 1;
   memset(screens, 0, sizeof(screens));
   screens[2].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   memset(&map, 0, sizeof(map));
   map.views       = views;
   map.num_views   = 2;
   map.flags       = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   map.screens     = screens;
   map.num_screens = 3;
   return runloop_environment_cb(RETRO_ENVIRONMENT_SET_VIDEO_VIEWS, &map);
}

/* Video thread: keeps the thread from the in-list until let go */
static uintptr_t imglane_hold(void *driver_data,
      const video_poke_interface_t *poke, void *user)
{
   unsigned spun;
   (void)driver_data;
   (void)poke;
   (void)user;
   retro_atomic_store_release_int(&imglane_holding, 1);
   for (spun = 0; spun < 10000
         && !retro_atomic_load_acquire_int(&imglane_hold_go); spun++)
      retro_sleep(1);
   retro_atomic_store_release_int(&imglane_holding, 0);
   return 0;
}

static bool imglane_hold_begin(void)
{
   static video_thread_async_job_t  job;
   static video_thread_async_load_t hold;
   unsigned i;
   video_thread_wait_idle();
   memset(&hold, 0, sizeof(hold));
   job.run          = imglane_hold;
   job.user         = NULL;
   hold.img         = &job;
   hold.kind        = VIDEO_THREAD_ASYNC_JOB;
   hold.lent_idx[0] = hold.lent_idx[1] = -1;
   retro_atomic_store_release_int(&imglane_hold_go, 0);
   if (!video_thread_async_post(&hold))
      return false;
   for (i = 0; i < 2000 && !retro_atomic_load_acquire_int(&imglane_holding);
         i++)
      retro_sleep(1);
   return retro_atomic_load_acquire_int(&imglane_holding) != 0;
}

static uintptr_t imglane_sentinel(void *driver_data,
      const video_poke_interface_t *poke, void *user)
{
   (void)driver_data;
   (void)poke;
   (void)user;
   retro_atomic_store_release_int(&imglane_synced, 1);
   return 0;
}

static void imglane_sync_done(void *user, uintptr_t handle)
{
   (void)handle;
   *(bool*)user = false;
}

/* Lets a hold go first, if one is up */
static bool imglane_sync(void)
{
   unsigned i;
   for (i = 0; i < IMGLANE_SYNCS && imglane_sync_out[i]; i++) { }
   if (i == IMGLANE_SYNCS)
      return false;
   memset(&imglane_sync_node[i], 0, sizeof(imglane_sync_node[i]));
   imglane_sync_job.run              = imglane_sentinel;
   imglane_sync_job.user             = NULL;
   imglane_sync_node[i].img          = &imglane_sync_job;
   imglane_sync_node[i].kind         = VIDEO_THREAD_ASYNC_JOB;
   imglane_sync_node[i].lent_idx[0]  = -1;
   imglane_sync_node[i].lent_idx[1]  = -1;
   imglane_sync_node[i].done         = imglane_sync_done;
   imglane_sync_node[i].user         = &imglane_sync_out[i];
   retro_atomic_store_release_int(&imglane_synced, 0);
   if (!video_thread_async_post(&imglane_sync_node[i]))
      return false;
   imglane_sync_out[i] = true;
   retro_atomic_store_release_int(&imglane_hold_go, 1);
   for (i = 0; i < 2000 && !retro_atomic_load_acquire_int(&imglane_synced);
         i++)
      retro_sleep(1);
   return retro_atomic_load_acquire_int(&imglane_synced) != 0;
}

/* Each frame drawn with image_gen g draws the g-th picture landed or a
 * later one */
static void imglane_check_gens(const char *lane)
{
   int drawn    = retro_atomic_load_acquire_int(&imglane_drawn);
   int landings = retro_atomic_load_acquire_int(&imglane_landings);
   int i;
   for (i = 0; i < drawn && i < IMGLANE_FRAMES; i++)
   {
      unsigned g = imglane_drawn_gen[i];
      if (!imglane_drawn_tex[i])
         continue;
      CHECK(g >= 1 && (int)g <= landings && g <= IMGLANE_FRAMES
            && imglane_drawn_content[i] >= imglane_landed[g - 1],
            "%s: frame %d drew picture %u with image_gen %u (%d landed)",
            lane, i, imglane_drawn_content[i], g, landings);
   }
}

static uintptr_t stacklane_redraw(void *unused)
{
   (void)unused;
   if (!video_thread_is_video_thread())
      return 0;
   video_driver_cached_frame();
   return 1;
}

static uint32_t stacklane_fallback_flags(void *unused)
{
   return vkept_flags(unused) | (1u << GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);
}

static void test_stack_caps(void)
{
   static uint32_t pixels[320 * 240];
   static uint32_t replacement[4 * 2];
   static struct retro_video_screen screens[5];
   static video_views_layout_t both_layout;
   struct retro_video_screen_buffer buf;
   struct retro_video_screen_image image, root;
   struct retro_video_view views[3];
   struct retro_video_views map;
   settings_t *settings = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   uint32_t (*get_flags)(void*);
   unsigned had = failures;
   unsigned out = 0;
   unsigned saved_turn = runloop_state_get_ptr()->system.rotation;
   unsigned saved_rotation = settings->uints.video_rotation;
   unsigned saved_stereo = settings->uints.video_stereo_mode;
   bool saved_aspect = settings->bools.video_force_aspect;
   bool saved_dupe = settings->bools.video_skip_dupe_frames;
   unsigned saved_output;
   uintptr_t kept_image;
   bool images;
   const unsigned add = RETRO_VIDEO_VIEWS_STATUS_BLEND_ADD;
   const unsigned alpha = RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA;

   set_threaded_via_setting(true);
   run_frames(3);
   if (!imglane_install())
   {
      CHECK(false, "stack caps: no lane driver");
      return;
   }
   get_flags = video_st->current_video_context.get_flags;
   video_st->current_video_context.get_flags = vkept_flags;
   saved_output = video_driver_get_output_dims();
   video_driver_set_output_dims(VIDEO_SCALE_PACK(320, 240));
   settings->uints.video_rotation = 0;
   settings->uints.video_stereo_mode = VIDEO_STEREO_MODE_2D;
   settings->bools.video_force_aspect = false;
   settings->bools.video_skip_dupe_frames = false;
   CHECK(!(video_driver_views_status() & VIDEO_VIEWS_CAP_BLENDS),
         "stack caps: legacy init reported compositor support");
   video_driver_views_publish_caps(add | RETRO_VIDEO_VIEWS_STATUS_HMD);
   CHECK((video_driver_views_status() & (VIDEO_VIEWS_CAP_BLENDS
            | RETRO_VIDEO_VIEWS_STATUS_HMD)) == add,
         "stack caps: published ADD-only support missing or widened");
   video_st->views_images = false;
   CHECK(!(video_driver_views_status() & VIDEO_VIEWS_CAP_BLENDS),
         "stack caps: compositor reported support without images");
   video_st->views_images = true;
   video_st->current_video_context.get_flags = stacklane_fallback_flags;
   CHECK(!(video_driver_views_status() & (VIDEO_VIEWS_CAP_BLENDS
            | RETRO_VIDEO_VIEWS_STATUS_SCREENS | RETRO_VIDEO_VIEWS_STATUS_IMAGES)),
         "stack caps: fallback reported screens or blends");
   video_st->current_video_context.get_flags = vkept_flags;

   memset(&buf, 0, sizeof(buf));
   buf.screen = 1;
   buf.width = buf.height = 2;
   buf.format = RETRO_VIDEO_SCREEN_FORMAT_ARGB8888;
   if (!video_screen_images_lend(&buf, video_driver_views_status()))
   {
      CHECK(false, "stack caps: ADD-only production status refused ARGB lend");
      goto done;
   }
   memset(buf.data, 0x7f, buf.pitch * buf.height);
   memset(&image, 0, sizeof(image));
   image.data   = buf.data;
   image.width  = buf.width;
   image.height = buf.height;
   image.pitch  = buf.pitch;
   image.format = buf.format;
   image.serial = 1;
   memset(views, 0, sizeof(views));
   views[0].width = 320;
   views[0].height = 80;
   views[1] = views[2] = views[0];
   views[1].y = 80;
   views[1].screen = 2;
   views[2].y = 160;
   views[2].screen = 3;
   memset(screens, 0, sizeof(screens));
   screens[1].show = screens[2].show = screens[3].show = screens[4].show =
      RETRO_VIDEO_SCREEN_SHOW_LAYER;
   screens[1].blend = RETRO_VIDEO_SCREEN_BLEND_ADD;
   screens[1].image = &image;
   screens[2].blend = RETRO_VIDEO_SCREEN_BLEND_ADD;
   screens[2].flags = RETRO_VIDEO_SCREEN_FLAG_UPRIGHT;
   screens[3].blend = ~0u;
   screens[4].blend = RETRO_VIDEO_SCREEN_BLEND_MULTIPLY;
   screens[4].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   memset(&map, 0, sizeof(map));
   map.views = views;
   map.num_views = 3;
   map.flags = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   map.screens = screens;
   map.num_screens = 5;
   map.screens_left_out = &out;

   runloop_state_get_ptr()->system.rotation = 1;
   /* Simulate a configuration whose preset writes HDR. The open lend
    * and unrelated SCREENS/IMAGES support survive the change. */
   video_driver_views_publish_caps(0);
   CHECK((video_driver_views_status() & (VIDEO_VIEWS_CAP_BLENDS
            | RETRO_VIDEO_VIEWS_STATUS_SCREENS | RETRO_VIDEO_VIEWS_STATUS_IMAGES))
         == (RETRO_VIDEO_VIEWS_STATUS_SCREENS | RETRO_VIDEO_VIEWS_STATUS_IMAGES),
         "stack caps: incompatible preset altered unrelated support");
   CHECK(video_driver_set_views(&map) && out == 0x1e,
         "stack caps: incompatible SET left out 0x%x", out);
   CHECK(retro_atomic_load_acquire_int(&imglane_landings) == 0,
         "stack caps: left-out hand-in uploaded");
   video_driver_views_publish_caps(add);
   CHECK(video_driver_set_views(&map) && out == 0x1c,
         "stack caps: ADD-only rotated SET left out 0x%x", out);
   screens[0].flags = RETRO_VIDEO_SCREEN_FLAG_UPRIGHT;
   CHECK(video_driver_set_views(&map) && out == 0x19,
         "stack caps: UPRIGHT root must exempt its UPRIGHT layer (0x%x)", out);
   screens[0].flags = 0;
   root        = image;
   root.data   = pixels;
   root.format = RETRO_PIXEL_FORMAT_XRGB8888;
   screens[4].show  = RETRO_VIDEO_SCREEN_SHOW_SHOWN;
   screens[4].state = RETRO_VIDEO_SCREEN_STATE_ACTIVE;
   screens[4].image = &root;
   screens[2].base  = 4;
   CHECK(video_driver_set_views(&map) && out == 0x8,
         "stack caps: image root must exempt its UPRIGHT layer (0x%x)", out);
   screens[4].show  = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   screens[4].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   screens[4].image = NULL;
   screens[2].base  = 0;
   runloop_state_get_ptr()->system.rotation = 0;
   CHECK(video_driver_set_views(&map) && out == 0x18,
         "stack caps: unturned SET left out 0x%x", out);
   video_driver_frame(pixels, 320, 240, 320 * sizeof(uint32_t));
   video_thread_wait_idle();
   CHECK(imglane_sync(), "stack caps: upload did not run");
   video_driver_frame(NULL, 320, 240, 0);
   video_thread_wait_idle();
   CHECK(imglane_stack.caps == add && imglane_stack.bounds == 0x6
         && video_st->views_core.rules_out == 0x8
         && (video_st->views_core.unshaded & 0x1e) == 0x1e
         && retro_atomic_load_acquire_int(&imglane_landings) == 1,
         "stack caps: ADD arrangement lost independent rules");

   screens[1].x = 1.0f;
   screens[1].height = 1.0f;
   screens[2].blend = RETRO_VIDEO_SCREEN_BLEND_ALPHA;
   video_driver_views_publish_caps(add | alpha);
   image.data = NULL;
   CHECK(video_driver_set_views(&map) && out == 0x18,
         "stack caps: two-style map refused");
   video_driver_frame(pixels, 320, 240, 320 * sizeof(uint32_t));
   video_thread_wait_idle();
   CHECK(imglane_stack.bounds == 0x6 && imglane_layout.num_placements == 3,
         "stack caps: two-style frame drew %u placements (bounds 0x%x)",
         imglane_layout.num_placements, imglane_stack.bounds);
   kept_image = imglane_first_image;
   CHECK(imglane_ours(kept_image), "stack caps: no retained ADD texture");
   both_layout = imglane_layout;

   /* The driver can change presets before another app-thread refresh. */
   video_driver_views_publish_caps(0);
   CHECK(video_thread_run_blocking(stacklane_redraw, NULL)
         && !imglane_stack.caps && !imglane_stack.bounds
         && imglane_left_out == 0x1e
         && imglane_layout.num_placements == 1,
         "stack caps: worker redraw used withdrawn blends");
   video_driver_views_publish_caps(alpha);
   CHECK(video_thread_run_blocking(stacklane_redraw, NULL)
         && imglane_stack.caps == alpha && imglane_stack.bounds == 0x4
         && imglane_left_out == 0x1a
         && imglane_layout.num_placements == 2
         && imglane_layout.placements[0].dst.dims
            != both_layout.placements[0].dst.dims,
         "stack caps: partial worker redraw did not refit the surviving stack");
   video_driver_views_publish_caps(add | alpha);
   CHECK(video_thread_run_blocking(stacklane_redraw, NULL)
         && imglane_stack.caps == (add | alpha) && imglane_stack.bounds == 0x6
         && imglane_left_out == 0x18
         && video_views_layout_same(&imglane_layout, &both_layout)
         && imglane_first_image == kept_image,
         "stack caps: restoring support must redraw the unchanged snapshot");

   /* A newer image for different packed pixels must wait for them. */
   views[0].width--;
   image.data = replacement;
   image.aspect_ratio = 3.0f;
   image.serial++;
   CHECK(video_driver_set_views(&map) && out == 0x18,
         "stack caps: aspect-only replacement map refused");
   video_driver_frame(NULL, 320, 240, 0);
   video_thread_wait_idle();
   CHECK(imglane_sync(), "stack caps: aspect-only repeat did not drain");
   CHECK(retro_atomic_load_acquire_int(&imglane_landings) == 1,
         "stack caps: incompatible repeat uploaded an aspect-only replacement");

   image.width = 4;
   image.pitch = 4 * sizeof(uint32_t);
   image.serial++;
   CHECK(video_driver_set_views(&map) && out == 0x18,
         "stack caps: changed map refused (0x%x)", out);
   video_driver_frame(NULL, 320, 240, 0);
   video_thread_wait_idle();
   CHECK(imglane_sync(), "stack caps: incompatible repeat did not drain");
   video_driver_frame(NULL, 320, 240, 0);
   video_thread_wait_idle();
   CHECK(imglane_first_image == kept_image
         && imglane_first_image_dims == VIDEO_SCALE_PACK(2, 2)
         && video_views_layout_same(&imglane_layout, &both_layout)
         && retro_atomic_load_acquire_int(&imglane_landings) == 1,
         "stack caps: incompatible repeat used the replacement image");
   video_driver_views_publish_caps(0);
   video_driver_frame(NULL, 320, 240, 0);
   video_thread_wait_idle();
   CHECK(!imglane_stack.caps && !imglane_stack.bounds
         && video_st->views_core.rules_out == 0x8 && out == 0x18,
         "stack caps: repeat did not clear live support independently of SET");
   video_driver_views_publish_caps(add | alpha);
   video_driver_frame(NULL, 320, 240, 0);
   video_thread_wait_idle();
   CHECK(imglane_stack.caps == (add | alpha) && imglane_stack.bounds == 0x6
         && imglane_first_image == kept_image,
         "stack caps: repeat did not restore the held stack");
   video_driver_frame(pixels, 320, 240, 320 * sizeof(uint32_t));
   video_thread_wait_idle();
   CHECK(imglane_sync(), "stack caps: new frame upload did not run");
   video_driver_frame(NULL, 320, 240, 0);
   video_thread_wait_idle();
   CHECK(imglane_ours(imglane_first_image) && imglane_first_image != kept_image
         && imglane_first_image_dims == VIDEO_SCALE_PACK(4, 2)
         && !video_views_layout_same(&imglane_layout, &both_layout)
         && retro_atomic_load_acquire_int(&imglane_landings) == 2,
         "stack caps: new pixels did not draw the replacement and new bounds");

   views[0].width--;
   screens[1].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   screens[1].height = 0.0f;
   screens[1].image = NULL;
   CHECK(video_driver_set_views(&map) && out == 0x18,
         "stack caps: image removal map refused");
   video_driver_frame(NULL, 320, 240, 0);
   video_thread_wait_idle();
   CHECK(!imglane_first_image,
         "stack caps: incompatible repeat named a retired texture");

done:
   runloop_state_get_ptr()->system.rotation = saved_turn;
   settings->uints.video_rotation = saved_rotation;
   settings->uints.video_stereo_mode = saved_stereo;
   settings->bools.video_force_aspect = saved_aspect;
   settings->bools.video_skip_dupe_frames = saved_dupe;
   video_driver_set_output_dims(saved_output);
   video_st->current_video_context.get_flags = get_flags;
   imglane_remove();
   set_threaded_via_setting(false);
   get_flags = video_st->current_video_context.get_flags;
   images    = video_st->views_images;
   video_st->current_video_context.get_flags = vkept_flags;
   video_st->views_images = true;
   CHECK(!(video_driver_views_status() & VIDEO_VIEWS_CAP_BLENDS),
         "stack caps: compositor support survived driver teardown");
   video_st->current_video_context.get_flags = get_flags;
   video_st->views_images = images;
   if (failures == had)
      fprintf(stderr, "[pass] stack caps (published support, SET and repeat)\n");
}

#ifdef HAVE_SLANG
static void test_stack_hdr_caps(void)
{
   static struct video_shader hdr;
   static uint32_t pixels[320 * 240];
   settings_t *settings = config_get_ptr();
   video_driver_state_t *st = video_state_get_ptr();
   video_screen_shaders_slot_t *slot = &st->screen_shaders.slot[0];
   uint32_t (*get_flags)(void*) = st->current_video_context.get_flags;
   struct retro_video_view views[2];
   struct retro_video_screen screens[2];
   struct retro_video_views map;
   video_screen_values_t display;
   unsigned preset_types = st->screen_presets;
   unsigned out = 0, had = failures;
   bool shaders = settings->bools.video_shader_enable;
   bool in_use = st->screen_prefs.in_use;

   set_threaded_via_setting(true);
   run_frames(3);
   if (!imglane_install())
   {
      CHECK(false, "stack HDR: no lane driver");
      return;
   }
   get_flags = st->current_video_context.get_flags;
   st->current_video_context.get_flags = vkept_flags;
   st->screen_presets = 1u << RARCH_SHADER_SLANG;
   settings->bools.video_shader_enable = true;
   st->screen_prefs.in_use = true;
   video_driver_views_publish_caps(VIDEO_VIEWS_CAP_BLENDS);
   strlcpy(st->screen_shaders.directory, settings->paths.directory_video_shader,
         sizeof(st->screen_shaders.directory));

   memset(&map, 0, sizeof(map));
   memset(views, 0, sizeof(views));
   memset(screens, 0, sizeof(screens));
   views[0].width = 320;
   views[0].height = 120;
   views[1] = views[0];
   views[1].y = 120;
   views[1].screen = 1;
   screens[1].show = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   screens[1].width = screens[1].height = 1.0f;
   map.flags = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   map.screens_left_out = &out;
   map.screens = screens;
   map.views = views;
   map.num_screens = map.num_views = 2;
   CHECK(video_driver_set_views(&map) && !out, "stack HDR: SDR layer refused");
   video_driver_frame(pixels, 320, 240, 320 * sizeof(uint32_t));
   video_thread_wait_idle();
   CHECK(imglane_stack.bounds & 2, "stack HDR: SDR layer was not retained");

   hdr.passes = 1;
   hdr.hdr_mode = 2;
   slot->preset = &hdr;
   slot->type = RARCH_SHADER_SLANG;
   slot->screens = 4;
   video_driver_screen_shaders_tick();
   CHECK((video_driver_views_status() & VIDEO_VIEWS_CAP_BLENDS)
         == VIDEO_VIEWS_CAP_BLENDS, "stack HDR: unused HDR slot masked blends");
   slot->screens = 2;
   video_driver_screen_shaders_tick();
   CHECK(!(video_driver_views_status() & VIDEO_VIEWS_CAP_BLENDS),
         "stack HDR: enabled HDR layer did not mask blends");
   slot->preset = NULL;
   CHECK(video_thread_run_blocking(stacklane_redraw, NULL) != 0
         && !(imglane_stack.bounds & 2),
         "stack HDR: redraw consulted the live preset instead of the publication");
   slot->preset = &hdr;

   map.num_views = map.num_screens = 1;
   CHECK(video_driver_set_views(&map) && !out
         && !(video_driver_views_status() & VIDEO_VIEWS_CAP_BLENDS),
         "stack HDR: withholding the layer re-enabled blends");
   memset(&display, 0, sizeof(display));
   strlcpy(display.display, VIDEO_WINDOW_DISPLAY_OFF, sizeof(display.display));
   video_driver_screen_set(1, VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY),
         &display);
   CHECK((video_driver_views_status() & VIDEO_VIEWS_CAP_BLENDS)
         == VIDEO_VIEWS_CAP_BLENDS, "stack HDR: Display Off masked blends");

   memset(slot, 0, sizeof(*slot));
   video_driver_screen_set(1, VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY),
         NULL);
   video_driver_clear_views();
   /* Pre-SET_VIDEO_VIEWS (e.g. during retro_load_game): refreshing HDR
    * restriction after screen_shaders_prepare/init masks blends immediately. */
   slot->preset  = &hdr;
   slot->type    = RARCH_SHADER_SLANG;
   slot->screens = 1;
   video_driver_views_refresh_hdr(st, settings);
   CHECK(!(video_driver_views_status() & VIDEO_VIEWS_CAP_BLENDS),
         "stack HDR: pre-SET refresh did not mask blends");
   memset(slot, 0, sizeof(*slot));
   video_driver_views_refresh_hdr(st, settings);
   CHECK((video_driver_views_status() & VIDEO_VIEWS_CAP_BLENDS)
         == VIDEO_VIEWS_CAP_BLENDS,
         "stack HDR: clearing pre-SET HDR slot did not restore blends");
   st->screen_prefs.in_use = in_use;
   settings->bools.video_shader_enable = shaders;
   st->screen_presets = preset_types;
   st->current_video_context.get_flags = get_flags;
   video_driver_clear_views();
   video_driver_views_publish_caps(0);
   imglane_remove();
   set_threaded_via_setting(false);
   if (failures == had)
      fprintf(stderr, "[pass] stack HDR caps (owner, redraw, unused, withheld, Off)\n");
}
#endif

static void test_stack_redraw(void)
{
   static uint32_t pixels[320 * 240];
   static struct retro_video_screen screens[3];
   struct retro_video_screen_image image;
   struct retro_video_view views[2];
   struct retro_video_views map;
   struct video_viewport vp;
   settings_t *settings           = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   uint32_t (*get_flags)(void*);
   unsigned had                   = failures;
   unsigned saved_turn            = settings->uints.video_rotation;
   unsigned saved_stereo          = settings->uints.video_stereo_mode;
   unsigned saved_aspect_idx      = settings->uints.video_aspect_ratio_idx;
   unsigned saved_custom_pos      = settings->video_vp_custom.pos;
   unsigned saved_custom_dims     = settings->video_vp_custom.dims;
   unsigned saved_core_turn       = runloop_state_get_ptr()->system.rotation;
   bool saved_aspect              = settings->bools.video_force_aspect;
   bool saved_dupe                = settings->bools.video_skip_dupe_frames;
   bool menu                      = menu_is_up();
   const unsigned caps            = RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA
      | RETRO_VIDEO_VIEWS_STATUS_BLEND_ADD | VIDEO_VIEWS_CAP_UPRIGHT;
   const unsigned dims            = VIDEO_SCALE_PACK(320, 240);
   uintptr_t texture              = 0;
   unsigned image_gen             = 0;
   unsigned output, step;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "stack redraw");
   if (menu)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   if (!imglane_install())
   {
      CHECK(false, "stack redraw: no lane driver");
      return;
   }
   output    = video_driver_get_output_dims();
   get_flags = video_st->current_video_context.get_flags;
   video_st->current_video_context.get_flags = vkept_flags;
   video_driver_views_publish_caps(caps);
   settings->bools.video_force_aspect     = false;
   settings->bools.video_skip_dupe_frames = false;
   settings->uints.video_stereo_mode     = VIDEO_STEREO_MODE_2D;
   settings->uints.video_rotation        = 0;
   runloop_state_get_ptr()->system.rotation = 0;
   video_driver_set_output_dims(dims);

   memset(&image, 0, sizeof(image));
   image.data       = imglane_px;
   image.width      = 48;
   image.height     = 32;
   image.pitch      = 48 * sizeof(uint32_t);
   image.format     = RETRO_PIXEL_FORMAT_XRGB8888;
   image.serial     = 1;
   memset(views, 0, sizeof(views));
   views[0].width   = 320;
   views[0].height  = 120;
   views[1]         = views[0];
   views[1].y       = 120;
   views[1].screen  = 1;
   memset(screens, 0, sizeof(screens));
   screens[1].show   = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   screens[1].flags  = RETRO_VIDEO_SCREEN_FLAG_UPRIGHT;
   screens[1].width  = 0.5f;
   screens[1].height = 1.0f;
   screens[2].z      = 1;
   screens[2].image  = &image;
   memset(&map, 0, sizeof(map));
   map.views       = views;
   map.num_views   = 2;
   map.flags       = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   map.screens     = screens;
   map.num_screens = 3;
   memset(&vp, 0, sizeof(vp));
   vp.full_dims = vp.dims = dims;
   /* Take the image while it is a supported standalone screen. The
    * simulated compositor below uses that same serial as a layer. */
   CHECK(video_driver_set_views(&map), "stack redraw: image refused");
   screens[2].show = RETRO_VIDEO_SCREEN_SHOW_LAYER;

   for (step = 0; step <= 7; step++)
   {
      const video_views_placement_t *layer;
      uint32_t pos = 0, screen_pos;
      unsigned turn = 0, x = 240, y = 60;
      unsigned layer_pos = VIDEO_POS_PACK(160, 0);
      unsigned layer_dims = VIDEO_SCALE_PACK(160, 240);
      uint32_t want = VIDEO_POS_PACK(102, 8362); /* (160,150) */
      int n, before;
      switch (step)
      {
         case 0:
            layer_pos = 0;
            want = VIDEO_POS_PACK(16537, -24542); /* (240,30) */
            break;
         case 1: screens[1].x = 0.5f; break;
         case 2: screens[1].blend = RETRO_VIDEO_SCREEN_BLEND_ADD; break;
         case 3: screens[1].z = 2; break;
         case 4:
            screens[1].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
            want = VIDEO_POS_PACK(16537, -24542);
            break;
         case 5: screens[1].state = RETRO_VIDEO_SCREEN_STATE_ACTIVE; break;
         case 6:
            /* Total rotation stays put; only the UPRIGHT layer turns. */
            runloop_state_get_ptr()->system.rotation = 1;
            settings->uints.video_rotation = 3;
            turn = 3;
            y = 180;
            layer_pos = VIDEO_POS_PACK(0, 120);
            layer_dims = VIDEO_SCALE_PACK(320, 120);
            want = VIDEO_POS_PACK(102, 8088); /* (160,149) */
            break;
         case 7:
            /* Custom starts halfway across the wide window. Input
             * must scale into the capped canvas before finding it. */
            runloop_state_get_ptr()->system.rotation = 0;
            settings->uints.video_rotation = 0;
            vp.full_dims = vp.dims = VIDEO_SCALE_PACK(40000, 240);
            video_driver_set_output_dims(vp.full_dims);
            settings->bools.video_force_aspect = true;
            settings->uints.video_aspect_ratio_idx = ASPECT_RATIO_CUSTOM;
            settings->video_vp_custom.pos = VIDEO_POS_PACK(20000, 0);
            settings->video_vp_custom.dims = VIDEO_SCALE_PACK(20000, 240);
            layer_pos = VIDEO_POS_PACK(24576, 0);
            layer_dims = VIDEO_SCALE_PACK(8192, 240);
            x = 36000;
            want = VIDEO_POS_PACK(6470, 8362); /* (191,150) */
            break;
      }
      if (step < 6)
         CHECK(video_driver_set_views(&map), "stack redraw: map refused");
      if (!step)
      {
         video_driver_frame(pixels, 320, 240, 320 * sizeof(uint32_t));
         video_thread_wait_idle();
         CHECK(imglane_sync(), "stack redraw: upload did not run");
      }
      before = retro_atomic_load_acquire_int(&imglane_drawn);
      video_driver_frame(NULL, 320, 240, 0);
      video_thread_wait_idle();
      n = retro_atomic_load_acquire_int(&imglane_drawn);
      CHECK(n > before && n < IMGLANE_FRAMES,
            "stack redraw: step %u did not reach the driver", step);
      if (n <= before || n >= IMGLANE_FRAMES)
         break;
      if (!step)
      {
         texture   = imglane_drawn_tex[n - 1];
         image_gen = imglane_drawn_gen[n - 1];
      }
      CHECK(imglane_ours(texture) && image_gen
            && texture == imglane_drawn_tex[n - 1]
            && image_gen == imglane_drawn_gen[n - 1],
            "stack redraw: step %u changed the held image", step);
      CHECK(imglane_layout.num_placements == (step == 4 ? 2u : 3u),
            "stack redraw: step %u drew %u placements", step,
            imglane_layout.num_placements);
      if (step != 4)
      {
         layer = &imglane_layout.placements[step < 3 ? 1 : 2];
         CHECK(layer->view == 1
               && layer->dst.pos == layer_pos && layer->dst.dims == layer_dims
               && VIDEO_VIEWS_PLACEMENT_TURN(layer->flags) == turn
               && VIDEO_VIEWS_PLACEMENT_BLEND(layer->flags) == screens[1].blend,
               "stack redraw: step %u kept stale placement", step);
      }
      CHECK(video_driver_translate_coord_viewport(&vp, x, y, &pos,
               &screen_pos, true) && pos == want,
            "stack redraw: step %u hit (%d,%d), expected (%d,%d)", step,
            VIDEO_POS_X(pos), VIDEO_POS_Y(pos), VIDEO_POS_X(want), VIDEO_POS_Y(want));
      if (step == 7)
         CHECK(VIDEO_POS_X(screen_pos) == 26214,
               "stack redraw: wide-window screen coordinate overflowed");

      /* Replay from the video thread. A newer setting without a frame
       * must not change the rotation of this accepted map. */
      settings->uints.video_rotation ^= 2;
      CHECK(video_thread_run_blocking(stacklane_redraw, NULL) != 0,
            "stack redraw: no video-thread replay");
      settings->uints.video_rotation ^= 2;
      CHECK(retro_atomic_load_acquire_int(&imglane_drawn) == n + 1
            && video_views_layout_same(&imglane_layout, &video_st->views_layout)
            && !memcmp(&imglane_stack, &video_st->views_core.stack, sizeof(imglane_stack))
            && imglane_drawn_tex[n] == texture && imglane_drawn_gen[n] == image_gen,
            "stack redraw: step %u replay disagreed with the input layout", step);
   }
   settings->uints.video_rotation = saved_turn;
   settings->uints.video_stereo_mode = saved_stereo;
   settings->uints.video_aspect_ratio_idx = saved_aspect_idx;
   settings->video_vp_custom.pos = saved_custom_pos;
   settings->video_vp_custom.dims = saved_custom_dims;
   runloop_state_get_ptr()->system.rotation = saved_core_turn;
   settings->bools.video_force_aspect = saved_aspect;
   settings->bools.video_skip_dupe_frames = saved_dupe;
   video_st->current_video_context.get_flags = get_flags;
   video_driver_views_publish_caps(0);
   video_driver_set_output_dims(output);
   imglane_remove();
   if (menu)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   if (failures == had)
      fprintf(stderr, "[pass] stack redraw (repeat, pointer and replay agree with the held image)\n");
}

static unsigned cached_views_drawn;
static unsigned cached_views_width;
static unsigned cached_views_pixel;
static unsigned cached_views_dims;
static bool cached_views_repeated;
static bool cached_views_uploaded;
static const video_driver_t *cached_views_wrapper;
static bool cached_views_before_push;
static unsigned cached_views_before_width;
static unsigned cached_views_before_pixel;
static bool cached_views_retire_upload;
static bool cached_views_defer_upload;
static geometry_gate_t cached_views_retire_gate;
static geometry_gate_t *cached_stock_gate;
static retro_video_refresh_t cached_stock_frame_cb;
static const void *cached_stock_submission;
static bool cached_stock_probe;
static bool cached_stock_finish_first;
static unsigned cached_stock_uploads;

static void cached_stock_replay(const void *frame, unsigned width,
      unsigned height, size_t pitch)
{
   /* The producer has already loaded the cached pointer. Let the worker
    * claim it before the producer can use it. */
   CHECK(frame, "cached stock: producer did not snapshot the loan");
   if (cached_stock_finish_first)
      CHECK(video_thread_run_blocking(stacklane_redraw, NULL),
            "cached stock: completed worker replay did not run");
   else
   {
      CHECK(video_thread_run_queued(stacklane_redraw, NULL),
            "cached stock: worker replay was not queued");
      CHECK(geometry_gate_wait(cached_stock_gate, &cached_stock_gate->held),
            "cached stock: worker did not claim the loan");
   }
   cached_stock_frame_cb(frame, width, height, pitch);
}

static void cached_views_retire_run(void *unused)
{
   (void)unused;
   geometry_gate_wait(&cached_views_retire_gate,
         &cached_views_retire_gate.held);
   video_driver_cached_frame_retire();
   retro_atomic_store_release_int(&cached_views_retire_gate.done, 1);
   retro_eventcount_notify(&cached_views_retire_gate.event);
}

static bool cached_views_push(void *data, const void *frame, unsigned dims,
      uint64_t frame_count, unsigned pitch, const char *msg,
      video_frame_info_t *info)
{
   if (cached_stock_probe && !video_thread_is_video_thread())
      cached_stock_submission = frame;
   if (!video_thread_is_video_thread() && cached_views_before_push)
   {
      video_driver_state_t *video_st = video_state_get_ptr();
      cached_views_before_push = false;
      video_st->main_flags |= VIDEO_FLAG_FF_DECIDED;
      video_st->main_flags &= ~VIDEO_FLAG_FF_SKIP_FRAME;
      CHECK(video_thread_run_blocking(stacklane_redraw, NULL),
            "cached views: redraw between publication and push did not run");
      cached_views_before_width = cached_views_width;
      cached_views_before_pixel = cached_views_pixel;
   }
   return cached_views_wrapper->frame(data, frame, dims, frame_count,
         pitch, msg, info);
}

static bool cached_views_frame(void *data, const void *frame, unsigned dims,
      uint64_t frame_count, unsigned pitch, const char *msg,
      video_frame_info_t *info)
{
   (void)data;
   (void)frame_count;
   (void)pitch;
   (void)msg;
   if (frame && cached_views_defer_upload)
   {
      cached_views_defer_upload = false;
      info->frame_not_consumed = true;
      return true;
   }
   cached_views_drawn++;
   cached_views_uploaded = frame != NULL;
   if (frame)
   {
      cached_views_pixel = *(const uint8_t*)frame;
      if (cached_stock_probe)
      {
         cached_stock_uploads++;
         if (!cached_stock_finish_first && cached_stock_uploads == 1)
            geometry_park(cached_stock_gate);
      }
      if (cached_views_retire_upload && video_thread_is_video_thread())
      {
         retro_atomic_store_release_int(&cached_views_retire_gate.held, 1);
         retro_eventcount_notify(&cached_views_retire_gate.event);
         CHECK(geometry_gate_wait(&cached_views_retire_gate,
                  &cached_views_retire_gate.done),
               "cached views: cache retirement waited for the stock callback");
      }
   }
   cached_views_width = info->views.num_views ? info->views.views[0].width : 0;
   cached_views_dims = dims;
   cached_views_repeated = info->frame_repeat;
   return true;
}

static void test_cached_stock_claim(const unsigned ff_mask)
{
   static uint32_t fresh[40 * 24];
   video_driver_state_t *video_st = video_state_get_ptr();
   struct retro_callbacks *cbs = &runloop_state_get_ptr()->retro_ctx;
   geometry_gate_t gate;
   unsigned pass, had = failures;

   if (!retro_eventcount_init(&gate.event))
   {
      CHECK(false, "cached stock: eventcount allocation failed");
      return;
   }
   cached_stock_gate = &gate;
   cached_stock_frame_cb = cbs->frame_cb;
   for (pass = 0; pass < 2; pass++)
   {
      struct retro_framebuffer fb;
      retro_atomic_int_init(&gate.held, 0);
      retro_atomic_int_init(&gate.done, 0);
      gate.completed = false;
      memset(&fb, 0, sizeof(fb));
      fb.width = 40;
      fb.height = 24;
      fb.access_flags = RETRO_MEMORY_ACCESS_WRITE;
      CHECK(video_st->poke->get_current_software_framebuffer(video_st->data, &fb),
            "cached stock: framebuffer loan refused");
      if (!fb.data)
         break;
      memset(fb.data, 0x60, fb.pitch * fb.height);
      video_st->main_flags = (video_st->main_flags & ~ff_mask)
         | VIDEO_FLAG_FF_DECIDED | VIDEO_FLAG_FF_SKIP_FRAME;
      video_driver_frame(fb.data, fb.width, fb.height, fb.pitch);

      cached_stock_finish_first = pass != 0;
      cached_stock_uploads = 0;
      cached_stock_submission = NULL;
      cached_stock_probe = true;
      cbs->frame_cb = cached_stock_replay;
      video_st->main_flags = (video_st->main_flags & ~ff_mask) | VIDEO_FLAG_FF_DECIDED;
      video_driver_cached_frame();
      cbs->frame_cb = cached_stock_frame_cb;
      CHECK(!cached_stock_submission,
            "cached stock: claimed pixels reached the producer's frame callback (%s)",
            pass ? "released" : "in flight");
      retro_atomic_store_release_int(&gate.done, 1);
      retro_eventcount_notify(&gate.event);
      video_thread_run_blocking(geometry_fence, NULL);
      video_thread_wait_idle();
      CHECK(pass || gate.completed, "cached stock: worker gate timed out");
      CHECK(cached_stock_uploads == 1,
            "cached stock: expected one upload, got %u (%s)", cached_stock_uploads,
            pass ? "released" : "in flight");
      cached_stock_probe = false;

      memset(fresh, 0x70, sizeof(fresh));
      video_st->main_flags = (video_st->main_flags & ~ff_mask) | VIDEO_FLAG_FF_DECIDED;
      video_driver_frame(fresh, 40, 24, 40 * sizeof(uint32_t));
      video_thread_wait_idle();
      CHECK(cached_views_uploaded && cached_views_pixel == 0x70,
            "cached stock: fresh pixels not accepted");
   }
   retro_eventcount_free(&gate.event);
   if (failures == had)
      fprintf(stderr, "[pass] cached stock (claimed loan uploaded once)\n");
}

static void test_cached_views(bool threaded)
{
   /* The core can overwrite the same buffer between callbacks. */
   static uint32_t pixels[64 * 32];
   struct retro_video_views empty;
   video_driver_state_t *video_st = video_state_get_ptr();
   input_driver_state_t *input = input_state_get_ptr();
   settings_t *settings = config_get_ptr();
   video_driver_t driver;
   video_driver_t wrapper;
   video_driver_t *saved_driver;
   thread_video_t *thr = NULL;
   uint32_t (*saved_flags)(void*);
   const unsigned ff_mask = VIDEO_FLAG_FF_DECIDED | VIDEO_FLAG_FF_SKIP_FRAME
      | VIDEO_FLAG_FF_FRAME_OWED;
   unsigned saved_ff, saved_nonblock;
   unsigned had = failures;
   unsigned draws = 1;
   unsigned i;
   bool saved_skip = settings->bools.fastforward_frameskip;
   bool saved_dupe = settings->bools.video_skip_dupe_frames;
   bool saved_repeat = settings->bools.video_threaded_present_repeat;
   bool menu = menu_is_up();

   set_threaded_via_setting(threaded);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   expect_wrapper(threaded, "cached views");
   CHECK(!menu_is_up(), "cached views: menu would override frameskip");
   if (threaded)
   {
      video_thread_wait_idle();
      thr = (thread_video_t*)video_st->data;
   }
   saved_driver = thr ? (video_driver_t*)thr->driver : video_st->current_video;
   saved_flags  = video_st->current_video_context.get_flags;
   saved_ff     = video_st->main_flags & ff_mask;
   saved_nonblock = input->flags & INP_FLAG_NONBLOCKING;
   driver = *saved_driver;
   driver.frame = cached_views_frame;
   if (thr)
   {
      set_driver(thr, &driver);
      cached_views_wrapper = video_st->current_video;
      wrapper              = *cached_views_wrapper;
      wrapper.frame        = cached_views_push;
      video_st->current_video = &wrapper;
   }
   else
      video_st->current_video = &driver;
   video_st->current_video_context.get_flags = vkept_flags;
   settings->bools.fastforward_frameskip = true;
   settings->bools.video_skip_dupe_frames = false;
   settings->bools.video_threaded_present_repeat = false;
   input->flags |= INP_FLAG_NONBLOCKING;
   cached_views_drawn = 0;

   /* No stack: the core's old packing is the one on the display. */
   vkept_map(32);
   memset(pixels, 0x10, sizeof(pixels));
   video_st->main_flags = (video_st->main_flags & ~ff_mask) | VIDEO_FLAG_FF_DECIDED;
   video_driver_frame(pixels, 64, 32, 64 * sizeof(uint32_t));
   if (thr)
      video_thread_wait_idle();
   CHECK(cached_views_drawn == 1 && cached_views_pixel == 0x10
         && cached_views_width == 32, "cached views: initial pixels/map lost");

   vkept_map(16);
   memset(pixels, 0x20, sizeof(pixels));
   video_st->main_flags |= VIDEO_FLAG_FF_DECIDED | VIDEO_FLAG_FF_SKIP_FRAME;
   video_driver_frame(pixels, 64, 32, 64 * sizeof(uint32_t));
   if (thr)
      video_thread_wait_idle();
   CHECK(cached_views_drawn == 1, "cached views: skipped pixels were drawn");
   if (thr)
   {
      video_st->main_flags = (video_st->main_flags & ~ff_mask) | VIDEO_FLAG_FF_DECIDED;
      CHECK(video_thread_run_blocking(stacklane_redraw, NULL),
            "cached views: worker replay did not run");
      draws++;
      CHECK(cached_views_drawn == draws && cached_views_pixel == 0x10
            && !cached_views_uploaded
            && cached_views_width == 32,
            "cached views: worker replay got %u draws, pixel %u, view width %u",
            cached_views_drawn, cached_views_pixel, cached_views_width);
   }

   /* The next description arrives with no pixels. A NULL repeat
    * retains the old texture, while a cached software replay can
    * consume the skipped pixels, which were packed as 16, not 24. */
   vkept_map(24);
   video_st->main_flags = (video_st->main_flags & ~ff_mask) | VIDEO_FLAG_FF_DECIDED;
   video_driver_frame(NULL, 64, 32, 64 * sizeof(uint32_t));
   if (thr)
      video_thread_wait_idle();
   draws++;
   CHECK(cached_views_drawn == draws && cached_views_pixel == 0x10
         && !cached_views_uploaded
         && cached_views_width == 32,
         "cached views: NULL got %u draws, pixel %u, view width %u",
         cached_views_drawn, cached_views_pixel, cached_views_width);
   if (thr)
   {
      unsigned empty_slots = 0;
      static uint8_t unavailable;
      /* The producer has published B's map by the time it calls the
       * wrapper, but the worker still owns A. Then force the push to
       * stand as a duplicate by withholding every writable buffer. */
      for (i = 0; i < VIDEO_THREAD_FRAME_MEM; i++)
      {
         if (!thr->frame.mem[i].ptr)
         {
            empty_slots |= 1u << i;
            thr->frame.mem[i].ptr = &unavailable;
         }
         retro_atomic_store_release_int(&thr->frame.mem[i].busy, 1);
      }
      cached_views_before_push = true;
      video_st->main_flags = (video_st->main_flags & ~ff_mask) | VIDEO_FLAG_FF_DECIDED;
      video_driver_cached_frame();
      video_thread_wait_idle();
      draws += 2;
      CHECK(cached_views_before_pixel == 0x10 && cached_views_before_width == 32,
            "cached views: publication window got pixel %u, view width %u",
            cached_views_before_pixel, cached_views_before_width);
      CHECK(cached_views_drawn == draws && cached_views_pixel == 0x10
            && !cached_views_uploaded
            && cached_views_width == 32,
            "cached views: refused push got %u draws, pixel %u, view width %u",
            cached_views_drawn, cached_views_pixel, cached_views_width);
      for (i = 0; i < VIDEO_THREAD_FRAME_MEM; i++)
      {
         if (empty_slots & (1u << i))
            thr->frame.mem[i].ptr = NULL;
         retro_atomic_store_release_int(&thr->frame.mem[i].busy, 0);
      }
   }
   /* The backend can decline the upload without failing the driver. */
   cached_views_defer_upload = true;
   video_st->main_flags = (video_st->main_flags & ~ff_mask) | VIDEO_FLAG_FF_DECIDED;
   video_driver_cached_frame();
   if (thr)
      video_thread_wait_idle();
   CHECK(!cached_views_defer_upload, "cached views: backend was not offered the replay");
   if (thr)
   {
      CHECK(video_thread_run_blocking(stacklane_redraw, NULL),
            "cached views: redraw after backend deferral did not run");
      draws++;
      CHECK(cached_views_drawn == draws && cached_views_pixel == 0x10
            && cached_views_width == 32 && !cached_views_uploaded,
            "cached views: deferred backend kept pixel %u with width %u",
            cached_views_pixel, cached_views_width);
   }
   video_st->main_flags = (video_st->main_flags & ~ff_mask) | VIDEO_FLAG_FF_DECIDED;
   video_driver_cached_frame();
   if (thr)
      video_thread_wait_idle();
   draws++;
   CHECK(cached_views_drawn == draws && cached_views_pixel == 0x20
         && cached_views_width == 16 && cached_views_uploaded && !cached_views_repeated,
         "cached views: first replay got pixel %u, view width %u, repeat %d",
         cached_views_pixel, cached_views_width, cached_views_repeated);

   vkept_map(20);
   video_st->main_flags = (video_st->main_flags & ~ff_mask) | VIDEO_FLAG_FF_DECIDED;
   video_driver_cached_frame();
   if (thr)
      video_thread_wait_idle();
   draws++;
   CHECK(cached_views_drawn == draws && cached_views_pixel == 0x20
         && cached_views_width == 16 && cached_views_repeated,
         "cached views: later replay got pixel %u, view width %u, repeat %d",
         cached_views_pixel, cached_views_width, cached_views_repeated);
   if (thr)
   {
      video_st->main_flags = (video_st->main_flags & ~ff_mask) | VIDEO_FLAG_FF_DECIDED;
      CHECK(video_thread_run_blocking(stacklane_redraw, NULL),
            "cached views: accepted worker replay did not run");
      draws++;
      CHECK(cached_views_drawn == draws && cached_views_pixel == 0x20
            && !cached_views_uploaded && cached_views_width == 16,
            "cached views: accepted worker replay got pixel %u, view width %u, upload %d",
            cached_views_pixel, cached_views_width, cached_views_uploaded);
   }

   /* Withdrawing the map on another skipped frame takes effect with
    * its pixels. A NULL repeat in between still displays the 16s. */
   memset(&empty, 0, sizeof(empty));
   CHECK(video_driver_set_views(&empty), "cached views: empty map refused");
   memset(pixels, 0x30, sizeof(pixels));
   video_st->main_flags |= VIDEO_FLAG_FF_DECIDED | VIDEO_FLAG_FF_SKIP_FRAME;
   video_driver_frame(pixels, 64, 32, 64 * sizeof(uint32_t));
   if (thr)
      video_thread_wait_idle();
   CHECK(cached_views_drawn == draws, "cached views: skipped plain pixels were drawn");
   video_st->main_flags = (video_st->main_flags & ~ff_mask) | VIDEO_FLAG_FF_DECIDED;
   video_driver_frame(NULL, 64, 32, 64 * sizeof(uint32_t));
   if (thr)
      video_thread_wait_idle();
   draws++;
   CHECK(cached_views_drawn == draws && cached_views_pixel == 0x20
         && !cached_views_uploaded
         && cached_views_width == 16,
         "cached views: map withdrawal moved retained pixels to width %u",
         cached_views_width);
   video_st->main_flags = (video_st->main_flags & ~ff_mask) | VIDEO_FLAG_FF_DECIDED;
   video_driver_cached_frame();
   if (thr)
      video_thread_wait_idle();
   draws++;
   CHECK(cached_views_drawn == draws && cached_views_pixel == 0x30
         && cached_views_width == 0 && !cached_views_repeated,
         "cached views: plain replay got pixel %u, view width %u, repeat %d",
         cached_views_pixel, cached_views_width, cached_views_repeated);

   if (thr)
   {
      struct retro_framebuffer fb;
      sthread_t *retirement;
      /* This skipped stock frame is core memory, with no wrapper loan. */
      memset(pixels, 0x40, sizeof(pixels));
      video_st->main_flags |= VIDEO_FLAG_FF_DECIDED | VIDEO_FLAG_FF_SKIP_FRAME;
      video_driver_frame(pixels, 40, 24, 40 * sizeof(uint32_t));
      video_thread_wait_idle();
      CHECK(cached_views_drawn == draws, "cached views: skipped stock pixels were drawn");
      video_st->main_flags = (video_st->main_flags & ~ff_mask) | VIDEO_FLAG_FF_DECIDED;
      CHECK(video_thread_run_blocking(stacklane_redraw, NULL),
            "cached views: unowned stock replay did not run");
      draws++;
      CHECK(cached_views_drawn == draws && cached_views_pixel == 0x30
            && !cached_views_uploaded && cached_views_dims == VIDEO_SCALE_PACK(64, 32),
            "cached views: unowned stock replay got pixel %u, size %ux%u",
            cached_views_pixel, VIDEO_SCALE_W(cached_views_dims),
            VIDEO_SCALE_H(cached_views_dims));

      memset(&fb, 0, sizeof(fb));
      fb.width = 40;
      fb.height = 24;
      fb.access_flags = RETRO_MEMORY_ACCESS_READ | RETRO_MEMORY_ACCESS_WRITE;
      CHECK(video_st->poke->get_current_software_framebuffer(video_st->data, &fb),
            "cached views: wrapper refused the stock loan");
      if (fb.data)
      {
         memset(fb.data, 0x50, fb.pitch * fb.height);
         video_st->main_flags |= VIDEO_FLAG_FF_DECIDED | VIDEO_FLAG_FF_SKIP_FRAME;
         video_driver_frame(fb.data, fb.width, fb.height, fb.pitch);
         video_thread_wait_idle();
      }
      retro_atomic_int_init(&cached_views_retire_gate.held, 0);
      retro_atomic_int_init(&cached_views_retire_gate.done, 0);
      retirement = retro_eventcount_init(&cached_views_retire_gate.event)
         ? sthread_create(cached_views_retire_run, NULL) : NULL;
      CHECK(retirement, "cached views: failed to start retirement probe");
      video_st->main_flags = (video_st->main_flags & ~ff_mask) | VIDEO_FLAG_FF_DECIDED;
      cached_views_retire_upload = retirement != NULL;
      CHECK(video_thread_run_blocking(stacklane_redraw, NULL),
            "cached views: stock worker replay did not run");
      cached_views_retire_upload = false;
      if (retirement)
      {
         retro_atomic_store_release_int(&cached_views_retire_gate.held, 1);
         retro_eventcount_notify(&cached_views_retire_gate.event);
         sthread_join(retirement);
         retro_eventcount_free(&cached_views_retire_gate.event);
      }
      draws++;
      CHECK(cached_views_drawn == draws && cached_views_pixel == 0x50
            && cached_views_uploaded && !cached_views_repeated
            && cached_views_width == 0 && cached_views_dims == VIDEO_SCALE_PACK(40, 24),
            "cached views: stock replay got %u draws, pixel %u, views %u, size %ux%u",
            cached_views_drawn, cached_views_pixel, cached_views_width,
            VIDEO_SCALE_W(cached_views_dims), VIDEO_SCALE_H(cached_views_dims));
      test_cached_stock_claim(ff_mask);
      set_driver(thr, saved_driver);
      video_st->current_video = (video_driver_t*)cached_views_wrapper;
   }
   else
      video_st->current_video = saved_driver;
   video_st->current_video_context.get_flags = saved_flags;
   settings->bools.fastforward_frameskip = saved_skip;
   settings->bools.video_skip_dupe_frames = saved_dupe;
   settings->bools.video_threaded_present_repeat = saved_repeat;
   input->flags = (input->flags & ~INP_FLAG_NONBLOCKING) | saved_nonblock;
   video_st->main_flags = (video_st->main_flags & ~ff_mask) | saved_ff;
   video_driver_clear_views();
   video_driver_cached_frame_invalidate();
   if (menu && !menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] cached views (%s: skipped software and retained pixels keep their own packing)\n",
            threaded ? "threaded" : "direct");
}

/* Only the texture backend is stubbed; record the actual upload source. */
static const void *layer_lend_source;
static uint32_t layer_lend_words[4];

static uintptr_t layer_lend_load(void *data, void *img, bool threaded,
      enum texture_filter_type filter)
{
   const struct texture_image *ti = (const struct texture_image*)img;
   CHECK(ti->width == 2 && ti->height == 2,
         "layer lend: expected a 2x2 upload");
   if (ti->width == 2 && ti->height == 2)
   {
      layer_lend_source = ti->pixels;
      memcpy(layer_lend_words, ti->pixels, sizeof(layer_lend_words));
   }
   return imglane_load(data, img, threaded, filter);
}

static enum video_texture_update layer_lend_update(void *data, uintptr_t id,
      const struct texture_image *ti, bool threaded)
{
   layer_lend_source = ti->pixels;
   memcpy(layer_lend_words, ti->pixels, sizeof(layer_lend_words));
   return imglane_update(data, id, ti, threaded);
}

static void test_layer_lend(void)
{
   static const uint32_t argb[] =
         { 0x80402010, 0x00306090, 0xff705030, 0x01020408 };
   static const uint32_t abgr[] =
         { 0x80102040, 0x00906030, 0xff305070, 0x01080402 };
   static const uint32_t pitched[] =
         { 0x80402010, 0x00306090, 0xdeadbeef,
           0xff705030, 0x01020408, 0xdeadbeef };
   static const uint16_t rgb565[] = { 0xf800, 0x07e0, 0x001f, 0xffff };
   static const uint32_t swapped565[] =
         { 0x000000ff, 0x0000ff00, 0x00ff0000, 0x00ffffff };
   static const unsigned status = RETRO_VIDEO_VIEWS_STATUS_IMAGES
         | RETRO_VIDEO_VIEWS_STATUS_BLEND_ADD;
   static video_views_map_t map;
   uint32_t unaligned[5];
   struct retro_video_screen_buffer buf, other, refused;
   struct retro_video_screen_image im;
   struct retro_video_screen screens[2];
   struct retro_video_views in;
   struct retro_video_view view;
   unsigned out, i;
   unsigned had = failures;
   unsigned rgba;
   bool lent;

   set_threaded_via_setting(false);
   rgba = video_driver_get_disp_flags() & VIDEO_FLAG_USE_RGBA;
   memset(&buf, 0, sizeof(buf));
   buf.screen = 1;
   buf.width  = 2;
   buf.height = 2;
   buf.format = RETRO_VIDEO_SCREEN_FORMAT_ARGB8888;
   lent = video_screen_images_lend(&buf, status);
   CHECK(lent, "layer lend: ADD-only ARGB GET was refused");
   if (!lent)
      return;

   CHECK(buf.pitch == 2 * sizeof(uint32_t), "layer lend: invalid pitch");
   memcpy(buf.data, argb, sizeof(argb));
   CHECK(imglane_install(), "layer lend: no direct texture backend");
   imglane_poke.load_texture   = layer_lend_load;
   imglane_poke.update_texture = layer_lend_update;
   video_driver_modify_disp_flags(0, VIDEO_FLAG_USE_RGBA);

   memset(&view, 0, sizeof(view));
   view.width = view.height = 2;
   memset(&im, 0, sizeof(im));
   im.data   = buf.data;
   im.pitch  = buf.pitch;
   im.width  = buf.width;
   im.height = buf.height;
   im.format = buf.format;
   im.serial = 1;
   memset(screens, 0, sizeof(screens));
   screens[1].show  = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   screens[1].blend = RETRO_VIDEO_SCREEN_BLEND_ADD;
   screens[1].image = &im;
   memset(&in, 0, sizeof(in));
   in.flags            = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   in.num_views        = 1;
   in.views            = &view;
   in.num_screens      = 2;
   in.screens          = screens;
   in.screens_left_out = &out;
   CHECK(video_views_validate_map(&in, &map, NULL)
         && map.layer == 2 && map.stack.argb == 2 && !map.rules_out,
         "layer lend: ADD map did not carry ARGB metadata");
   out = 0; /* The fixture supplies ADD support at the store boundary. */
   CHECK(video_screen_images_set(&in, &map, 0, &out) && !out,
         "layer lend: ADD image was not taken");
   video_screen_images_frame(&map, 2, 0);
   CHECK(layer_lend_source == buf.data
         && !memcmp(layer_lend_words, argb, sizeof(argb)),
         "layer lend: ARGB upload must borrow the same packed pixels");

   other = buf;
   other.screen = 0;
   CHECK(video_screen_images_lend(&other, status) && other.data != buf.data,
         "layer lend: no independent screen loan");
   CHECK(video_screen_images_lend(&buf, status) && buf.data != layer_lend_source,
         "layer lend: the kept picture was lent again");
   im.data   = buf.data;
   im.serial = 2;
   memcpy(buf.data, argb, sizeof(argb));
   refused = buf;
   CHECK(!video_screen_images_lend(&refused, RETRO_VIDEO_VIEWS_STATUS_IMAGES)
         && !video_screen_images_lend(&refused, RETRO_VIDEO_VIEWS_STATUS_BLEND_ADD)
         && refused.data == buf.data && refused.pitch == buf.pitch,
         "layer lend: refused GET changed the open loan");

   /* Each bad hand-in leaves the result word, kept serial and lend alone. */
   for (i = 0; i < 4; i++)
   {
      struct retro_video_screen_image bad = im;
      switch (i)
      {
         case 0: bad.format = RETRO_PIXEL_FORMAT_XRGB8888; break;
         case 1: bad.pitch += sizeof(uint32_t); break;
         case 2: bad.width--; break;
         case 3: bad.data = other.data; break;
      }
      screens[1].image = &bad;
      out = 0;
      CHECK(!video_screen_images_set(&in, &map, 0, &out) && !out,
            "layer lend: mismatch %u changed the submission", i);
   }
   screens[1].image = &im;
   out = 0;
   CHECK(video_driver_set_views(&in) && out == 2,
         "layer lend: the production driver must leave unsupported ADD out");
   video_screen_images_frame(&map, 2, 0);
   CHECK(retro_atomic_load_acquire_int(&imglane_landings) == 1,
         "layer lend: a refused or left-out hand-in uploaded");

   /* Driver teardown leaves the kept serial and the separate lend alive. */
   video_screen_images_driver_free();
   video_driver_modify_disp_flags(VIDEO_FLAG_USE_RGBA, 0);
   im.data   = NULL;
   im.serial = 1;
   CHECK(video_views_validate_map(&in, &map, NULL) && map.stack.argb == 2,
         "layer lend: NULL repeat lost ARGB metadata");
   out = 0;
   CHECK(video_screen_images_set(&in, &map, 0, &out) && !out,
         "layer lend: old serial was lost");
   video_screen_images_frame(&map, 2, 0);
   CHECK(retro_atomic_load_acquire_int(&imglane_landings) == 2
         && !memcmp(layer_lend_words, abgr, sizeof(abgr)),
         "layer lend: restart did not preserve alpha while swapping R/B");
   video_screen_images_frame(&map, 2, 0);
   CHECK(retro_atomic_load_acquire_int(&imglane_landings) == 2,
         "layer lend: unchanged repeat uploaded again");

   im.data   = buf.data;
   im.serial = 2;
   CHECK(video_screen_images_set(&in, &map, 0, &out) && !out,
         "layer lend: open lend did not survive");
   video_screen_images_frame(&map, 2, 0);
   CHECK(retro_atomic_load_acquire_int(&imglane_landings) == 3
         && layer_lend_source == buf.data
         && !memcmp(layer_lend_words, abgr, sizeof(abgr)),
         "layer lend: accepted lend was copied or changed alpha");

   for (i = 0; i < 3; i++)
   {
      uint8_t *bytes = (uint8_t*)unaligned;
      im.pitch = 3 * sizeof(uint32_t);
      im.data  = pitched;
      if (i)
      {
         /* Start aligned with a misaligned second row, then misalign
          * a tightly packed source. The backing words align byte 0. */
         im.pitch = 2 * sizeof(uint32_t) + (i == 1);
         bytes   += i == 2;
         memcpy(bytes, argb, 2 * sizeof(uint32_t));
         memcpy(bytes + im.pitch, argb + 2, 2 * sizeof(uint32_t));
         im.data = bytes;
      }
      im.serial = 3 + i;
      CHECK(video_screen_images_set(&in, &map, 0, &out) && !out,
            "layer lend: copy %u was refused", i);
      video_screen_images_frame(&map, 2, 0);
      CHECK(retro_atomic_load_acquire_int(&imglane_landings) == (int)(4 + i)
            && layer_lend_source != im.data
            && !memcmp(layer_lend_words, abgr, sizeof(abgr)),
            "layer lend: copy %u changed the packed upload", i);
   }

   im.format = RETRO_PIXEL_FORMAT_RGB565;
   im.pitch  = 2 * sizeof(uint16_t) + 1;
   im.serial++;
   im.data   = unaligned;
   memcpy(unaligned, rgb565, 2 * sizeof(uint16_t));
   memcpy((uint8_t*)unaligned + im.pitch, rgb565 + 2, 2 * sizeof(uint16_t));
   CHECK(video_views_validate_map(&in, &map, NULL)
         && video_screen_images_set(&in, &map, 0, &out) && !out,
         "layer lend: odd-pitch RGB565 copy refused");
   video_screen_images_frame(&map, 2, 0);
   CHECK(retro_atomic_load_acquire_int(&imglane_landings) == 7
         && !memcmp(layer_lend_words, swapped565, sizeof(swapped565))
         && !map.image_argb,
         "layer lend: odd-pitch RGB565 copy changed the packed upload");

   video_driver_modify_disp_flags(rgba, VIDEO_FLAG_USE_RGBA & ~rgba);
   imglane_remove();
   if (failures == had)
      fprintf(stderr, "[pass] layer lend (straight alpha and retained uploads)\n");
}

static bool layer_alpha_take(struct retro_video_views *in,
      video_views_map_t *map, struct retro_video_screen_image *im,
      unsigned serial, unsigned width, unsigned format)
{
   static const uint32_t pixels[4] =
         { 0x80402010, 0x00306090, 0xff705030, 0x01020408 };
   unsigned out;
   im->data   = pixels;
   im->width  = width;
   im->height = 1;
   im->pitch  = width * sizeof(uint32_t);
   im->serial = serial;
   im->format = format;
   if (!video_views_validate_map(in, map, NULL))
      return false;
   out = map->rules_out;
   return video_screen_images_set(in, map, 0, &out) && !out;
}

static void test_layer_upload_alpha(void)
{
   static video_views_map_t map;
   struct retro_video_screen_image im;
   struct retro_video_screen screens[2];
   struct retro_video_views in;
   struct retro_video_view view;
   uintptr_t xrgb, argb;
   unsigned gen;
   unsigned had = failures;

   set_threaded_via_setting(true);
   run_frames(2);
   expect_wrapper(true, "layer alpha");
   if (!imglane_install())
   {
      CHECK(false, "layer alpha: no fixture texture backend");
      return;
   }
   memset(&view, 0, sizeof(view));
   view.width = view.height = 2;
   memset(&im, 0, sizeof(im));
   memset(screens, 0, sizeof(screens));
   screens[1].show  = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   screens[1].blend = RETRO_VIDEO_SCREEN_BLEND_ADD;
   screens[1].image = &im;
   memset(&in, 0, sizeof(in));
   in.flags       = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   in.num_views   = 1;
   in.views       = &view;
   in.num_screens = 2;
   in.screens     = screens;

   CHECK(layer_alpha_take(&in, &map, &im, 1, 2, RETRO_PIXEL_FORMAT_XRGB8888),
         "layer alpha: XRGB image refused");
   video_screen_images_frame(&map, 2, 0);
   CHECK(imglane_sync(), "layer alpha: initial upload did not finish");
   video_screen_images_frame(&map, 2, 0);
   xrgb = map.image_tex[1];
   gen  = map.image_gen[1];
   CHECK(xrgb && gen && !map.image_argb,
         "layer alpha: initial XRGB texture has sampling alpha");

   CHECK(imglane_hold_begin(), "layer alpha: could not hold ARGB upload");
   CHECK(layer_alpha_take(&in, &map, &im, 2, 2,
         RETRO_VIDEO_SCREEN_FORMAT_ARGB8888), "layer alpha: ARGB image refused");
   video_screen_images_frame(&map, 2, 0);
   CHECK(map.stack.argb == 2 && map.image_tex[1] == xrgb
         && map.image_gen[1] == gen && !map.image_argb,
         "layer alpha: pending ARGB reinterpreted retained XRGB");

   CHECK(layer_alpha_take(&in, &map, &im, 3, 2, RETRO_PIXEL_FORMAT_XRGB8888),
         "layer alpha: subsequent XRGB image refused");
   CHECK(imglane_sync(), "layer alpha: ARGB upload did not finish");
   CHECK(imglane_hold_begin(), "layer alpha: could not hold XRGB upload");
   video_screen_images_frame(&map, 2, 0);
   argb = map.image_tex[1];
   CHECK(!map.stack.argb && argb && argb != xrgb
         && map.image_gen[1] != gen && map.image_argb == 2,
         "layer alpha: finished ARGB lost alpha to pending XRGB or reused its handle");
   gen = map.image_gen[1];
   CHECK(imglane_sync(), "layer alpha: XRGB upload did not finish");
   video_screen_images_frame(&map, 2, 0);
   xrgb = map.image_tex[1];
   CHECK(xrgb && xrgb != argb && map.image_gen[1] != gen && !map.image_argb,
         "layer alpha: replacement XRGB still uses ARGB alpha or handle");

   gen = map.image_gen[1];
   CHECK(imglane_hold_begin(), "layer alpha: could not hold resized upload");
   CHECK(layer_alpha_take(&in, &map, &im, 4, 3,
         RETRO_VIDEO_SCREEN_FORMAT_ARGB8888), "layer alpha: resize refused");
   video_screen_images_frame(&map, 2, 0);
   CHECK(map.image_tex[1] == xrgb && map.image_gen[1] == gen && !map.image_argb,
         "layer alpha: pending resize changed the old texture");
   CHECK(imglane_sync(), "layer alpha: resized upload did not finish");
   video_screen_images_frame(&map, 2, 0);
   argb = map.image_tex[1];
   CHECK(argb && argb != xrgb && map.image_gen[1] != gen && map.image_argb == 2,
         "layer alpha: resized texture did not publish its alpha");

   gen = map.image_gen[1];
   retro_atomic_store_relaxed_int(&imglane_refuse_width, 4);
   CHECK(layer_alpha_take(&in, &map, &im, 5, 4, RETRO_PIXEL_FORMAT_XRGB8888),
         "layer alpha: image for failing upload refused");
   video_screen_images_frame(&map, 2, 0);
   CHECK(imglane_sync(), "layer alpha: failing upload did not finish");
   video_screen_images_frame(&map, 2, 0);
   CHECK(!map.stack.argb && map.image_tex[1] == argb
         && map.image_gen[1] == gen && map.image_argb == 2,
         "layer alpha: failed upload changed retained texture alpha");
   retro_atomic_store_relaxed_int(&imglane_refuse_width, 0);
   video_screen_images_frame(&map, 0, 0);
   CHECK(!map.image_tex[1] && !map.image_gen[1] && !map.image_argb,
         "layer alpha: an undrawn texture still names sampling alpha");
   imglane_remove();
   set_threaded_via_setting(false);
   if (failures == had)
      fprintf(stderr, "[pass] layer alpha (sampling follows the landed texture)\n");
}

static void lane_screen_images(void)
{
   struct retro_video_screen_buffer a, b, c;
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   bool menu = menu_is_up();
   uintptr_t first  = IMGLANE_TAG + 1;
   uintptr_t second = IMGLANE_TAG + 2;
   uintptr_t got;
   int from, at, before, landings, i;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "image lane");
   if (menu)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   CHECK(imglane_install(), "image lane: no lane driver");

   /* 1. A picture lent and handed in goes up on the video thread; while
    * its upload is in flight the slot it is read from is lent to no one
    * and written by no copy */
   CHECK(imglane_get(&a, 48, 32), "image lane: the first GET was refused");
   imglane_fill((uint32_t*)a.data, 48 * 32, 1);
   CHECK(imglane_set(a.data, 48, 32, 1), "image lane: picture 1 refused");
   imglane_align();
   run_frames(1);
   CHECK(video_st->views_presented && (video_st->views_core.image & 4u),
         "image lane: the map was not arranged");
   CHECK(imglane_sync() && retro_atomic_load_acquire_int(&imglane_landings)
         == 1, "image lane: picture 1 never went up");
   got = imglane_frame_drawn();
   CHECK(got == first, "image lane: the frame after the load drew %lx, "
         "not %lx", (unsigned long)got, (unsigned long)first);
   CHECK(imglane_loads == 1 && imglane_landed[0] == 1,
         "image lane: %u loads for one picture", imglane_loads);
   CHECK(imglane_get(&a, 48, 32), "image lane: the second GET was refused");
   imglane_fill((uint32_t*)a.data, 48 * 32, 2);
   CHECK(imglane_set(a.data, 48, 32, 2), "image lane: picture 2 refused");
   CHECK(imglane_hold_begin(), "image lane: the video thread never held");
   run_frames(1);
   CHECK(imglane_get(&b, 48, 32), "image lane: a GET in flight was refused");
   imglane_fill((uint32_t*)b.data, 48 * 32, 3);
   CHECK(imglane_set(b.data, 48, 32, 3), "image lane: picture 3 refused");
   CHECK(imglane_get(&c, 48, 32), "image lane: a third GET was refused");
   CHECK(c.data != a.data && c.data != b.data,
         "image lane: a GET lent the slot an upload still reads");
   CHECK(imglane_sync(), "image lane: the held upload never ran");
   CHECK(retro_atomic_load_acquire_int(&imglane_landings) == 2
         && imglane_landed[1] == 2,
         "image lane: the upload in flight read picture %u, not 2",
         imglane_landed[1]);
   for (i = 0; i < 10 && imglane_content[1] != 3; i++)
   {
      imglane_frame_drawn();
      imglane_sync();
   }
   CHECK(imglane_content[1] == 3, "image lane: picture 3 never went up");

   /* 2. A new size: the frame after its texture landed names it; those
    * before draw the old one, which goes on the video thread only after
    * a frame naming the new one is drawn, and never while the redraw's
    * box names it */
   imglane_frame_drawn();
   from = retro_atomic_load_acquire_int(&imglane_drawn);
   CHECK(imglane_hold_begin(), "image lane: the video thread never held");
   imglane_fill(imglane_px, 32 * 16, 4);
   CHECK(imglane_set(imglane_px, 32, 16, 4), "image lane: picture 4 refused");
   run_frames(1);
   CHECK(imglane_sync(), "image lane: the held load never ran");
   got = imglane_frame_drawn();
   CHECK(got == second, "image lane: the frame after the release drew "
         "%lx, not %lx", (unsigned long)got, (unsigned long)second);
   for (i = 0; i < 10 && !retro_atomic_load_acquire_int(&imglane_unloads);
         i++)
      imglane_frame_drawn();
   for (i = 0; i < 2000 && !retro_atomic_load_acquire_int(&imglane_unloads);
         i++)
      retro_sleep(1);
   at = -1;
   for (i = from; i < retro_atomic_load_acquire_int(&imglane_drawn)
         && i < IMGLANE_FRAMES; i++)
   {
      if (imglane_drawn_tex[i] == second)
      {
         at = i;
         break;
      }
      CHECK(imglane_drawn_tex[i] == first,
            "image lane: frame %d, before the new texture, drew %lx", i,
            (unsigned long)imglane_drawn_tex[i]);
   }
   CHECK(at >= 0, "image lane: no frame drew the resized picture");
   CHECK(retro_atomic_load_acquire_int(&imglane_unloads) == 1
         && !retro_atomic_load_acquire_int(&imglane_live[1]),
         "image lane: the replaced texture was not unloaded (%d unloads)",
         retro_atomic_load_acquire_int(&imglane_unloads));
   CHECK(!retro_atomic_load_acquire_int(&imglane_unload_main),
         "image lane: the replaced texture was unloaded on the main thread");
   CHECK(at >= 0 && imglane_unload_drawn[1] > at,
         "image lane: the replaced texture went with %d frames drawn, "
         "before frame %d named its replacement", imglane_unload_drawn[1],
         at);
   CHECK(!retro_atomic_load_acquire_int(&imglane_boxed),
         "image lane: a texture went while the redraw's box named it");

   /* 3. Two pictures within one upload in flight: the first is passed
    * over and the second goes up with a later frame */
   CHECK(imglane_hold_begin(), "image lane: the video thread never held");
   imglane_fill(imglane_px, 48 * 32, 6);
   CHECK(imglane_set(imglane_px, 48, 32, 6), "image lane: picture 6 refused");
   run_frames(1);
   CHECK(imglane_get(&a, 48, 32), "image lane: a GET in flight was refused");
   imglane_fill((uint32_t*)a.data, 48 * 32, 7);
   CHECK(imglane_set(a.data, 48, 32, 7), "image lane: picture 7 refused");
   imglane_fill(imglane_px, 48 * 32, 8);
   CHECK(imglane_set(imglane_px, 48, 32, 8), "image lane: picture 8 refused");
   before = retro_atomic_load_acquire_int(&imglane_landings);
   CHECK(imglane_sync(), "image lane: the held upload never ran");
   landings = retro_atomic_load_acquire_int(&imglane_landings);
   CHECK(landings == before + 1 && imglane_landed[before] == 6,
         "image lane: the upload in flight read picture %u, not 6",
         imglane_landed[before]);
   for (i = 0; i < 10 && imglane_drawn_content[
            retro_atomic_load_acquire_int(&imglane_drawn) - 1] != 8; i++)
   {
      imglane_frame_drawn();
      imglane_sync();
   }
   CHECK(imglane_drawn_content[
            retro_atomic_load_acquire_int(&imglane_drawn) - 1] == 8,
         "image lane: the newest picture was never drawn");
   CHECK(retro_atomic_load_acquire_int(&imglane_landings) == landings + 1,
         "image lane: %d uploads after the held one, for one picture",
         retro_atomic_load_acquire_int(&imglane_landings) - landings);

   /* 4. A map that drops the image screen and moves the views: the
    * dupe before it is arranged names no texture the store let go, and
    * the redraw's box names none when it goes */
   got = imglane_frame_drawn();
   CHECK(imglane_ours(got), "image lane: no picture drawn before the drop");
   imglane_align_dupe();
   CHECK(imglane_drop(), "image lane: the map without the picture was "
         "refused");
   imglane_frame_drawn();
   at = retro_atomic_load_acquire_int(&imglane_drawn);
   CHECK(at > 0 && at <= IMGLANE_FRAMES && imglane_drawn_tex[at - 1] != got,
         "image lane: the dupe after the drop drew %lx", (unsigned long)got);
   for (i = 0; i < 2000 && imglane_ours(got)
         && retro_atomic_load_acquire_int(&imglane_live[got - IMGLANE_TAG]);
         i++)
      retro_sleep(1);
   CHECK(imglane_ours(got)
         && !retro_atomic_load_acquire_int(&imglane_live[got - IMGLANE_TAG]),
         "image lane: the dropped texture was not unloaded");
   imglane_frame_drawn();

   CHECK(!retro_atomic_load_acquire_int(&imglane_waits),
         "image lane: %d texture calls waited",
         retro_atomic_load_acquire_int(&imglane_waits));
   CHECK(!retro_atomic_load_acquire_int(&imglane_dead),
         "image lane: %d frames drew a texture not loaded",
         retro_atomic_load_acquire_int(&imglane_dead));
   CHECK(!retro_atomic_load_acquire_int(&imglane_boxed),
         "image lane: a texture went while the redraw's box named it");
   imglane_check_gens("image lane");

   imglane_remove();
   if (menu)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] image lane (uploads posted, never waited on; "
            "textures retired behind their frames)\n");
}

/* A new picture every frame through the lend */
static void lane_screen_images_every_frame(void)
{
   struct retro_video_screen_buffer buf;
   unsigned had = failures;
   bool menu = menu_is_up();
   int drawn[61];
   unsigned k;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "image every-frame lane");
   if (menu)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   CHECK(imglane_install(), "image every-frame lane: no lane driver");

   for (k = 1; k <= 60; k++)
   {
      CHECK(imglane_get(&buf, 48, 32),
            "image every-frame lane: GET %u refused", k);
      if (!buf.data)
         break;
      imglane_fill((uint32_t*)buf.data, 48 * 32, 10 + k);
      CHECK(imglane_set(buf.data, 48, 32, 10 + k),
            "image every-frame lane: picture %u refused", k);
      if (k == 1)
         imglane_align();
      imglane_frame_drawn();
      drawn[k] = retro_atomic_load_acquire_int(&imglane_drawn);
      CHECK(imglane_sync(), "image every-frame lane: no sentinel back");
   }
   imglane_frame_drawn();
   /* The frame after each picture's draws it, or a newer one */
   for (k = 1; k < 60; k++)
      CHECK(drawn[k + 1] <= IMGLANE_FRAMES
            && imglane_drawn_content[drawn[k + 1] - 1] >= 10 + k,
            "image every-frame lane: picture %u was not drawn by the "
            "frame after its own (%u)", 10 + k,
            imglane_drawn_content[drawn[k + 1] - 1]);
   CHECK(!retro_atomic_load_acquire_int(&imglane_waits),
         "image every-frame lane: %d texture calls waited",
         retro_atomic_load_acquire_int(&imglane_waits));
   CHECK(!retro_atomic_load_acquire_int(&imglane_dead),
         "image every-frame lane: %d frames drew a texture not loaded",
         retro_atomic_load_acquire_int(&imglane_dead));
   imglane_check_gens("image every-frame lane");

   imglane_remove();
   if (menu)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] image every-frame lane (60 pictures, each "
            "drawn by the next frame, nothing waited)\n");
}

#ifdef HARNESS_COUNT_HEAP
/* With a picture landed and none new, a frame makes no heap call,
 * threaded or not */
static void lane_screen_images_heap(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   bool menu = menu_is_up();
   unsigned long calls[2];
   unsigned i, n;

   if (menu)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   for (i = 0; i < 2; i++)
   {
      set_threaded_via_setting(i == 1);
      run_frames(10);
      expect_wrapper(i == 1, "image heap lane");
      CHECK(imglane_install(), "image heap lane: no lane driver");
      imglane_fill(imglane_px, 48 * 32, 7);
      CHECK(imglane_set(imglane_px, 48, 32, 7),
            "image heap lane: the picture was refused");
      for (n = 0; n < 4 && !video_st->views_presented; n++)
         run_frames(1);
      run_frames(4);
      video_thread_wait_idle();
      CHECK(imglane_loads == 1 && (video_st->views_core.image_tex[2]),
            "image heap lane: the picture never landed (%u loads)",
            imglane_loads);
      calls[i] = heap_calls_over(60);
      imglane_remove();
   }
   CHECK(calls[0] == 0,
         "image heap lane: %lu heap calls over 60 frames, unthreaded",
         calls[0]);
   CHECK(calls[1] == 0,
         "image heap lane: %lu heap calls over 60 frames, threaded",
         calls[1]);
   if (menu)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] image heap lane (0 heap calls in 60 frames "
            "with a picture up, threaded and not)\n");
}
#else
static void lane_screen_images_heap(void)
{
   fprintf(stderr, "[skip] image heap lane (needs glibc, no allocator "
         "sanitizer)\n");
}
#endif

/* ------------------------------------------------------------------ */
/* Lane: an overlay page of the pack's textures through the driver     */
/*   Textures made by video_driver_texture_load() are shown as an      */
/*   overlay page through load_textures(), drawn for a few frames,     */
/*   swapped for another page with no upload, disabled, and only then  */
/*   unloaded - the order input_overlay_free() keeps. Threaded and     */
/*   direct; under validation it is the driver's borrowed-texture      */
/*   page that runs.                                                   */
/* ------------------------------------------------------------------ */

/* An overlay back end for the null driver, which has none, so the lane
 * gets past "no load_textures" to what it is about. It goes on
 * video_null itself and BEFORE the mode switch, because the wrapper's
 * init drops its own overlay entry point when the driver it wraps has
 * none: with one there, the threaded pass runs the real path - the
 * main thread's calls cross the command ring, the video thread's
 * capture of the table happens in the CMD_OVERLAY_LOAD handler, and
 * what arrives here arrives on the video thread.
 *
 * Recording what the driver is told is what lets the pass assert the
 * two things the wrapper promises and nothing has checked: that a page
 * switch passes indices rather than uploading, and that an alpha set
 * cannot be lost. */
#define OVLFAKE_MAX 8

static unsigned  ovl_enables;
static unsigned  ovl_disables;
static unsigned  ovl_loads;           /* the uploading variant         */
static unsigned  ovl_pages;           /* load_textures()               */
static unsigned  ovl_page_num;
static uintptr_t ovl_page[OVLFAKE_MAX];
static unsigned  ovl_tex_geoms;
static unsigned  ovl_vertex_geoms;
static unsigned  ovl_alpha_sets;
static float     ovl_alpha[OVLFAKE_MAX];

/* One shot, armed by the lane and fired by the driver's set_alpha the
 * first time the apply runs: a set that lands after the apply has
 * cleared its flag and read the value it was going to use. The
 * wrapper's order - clear the flag with an acquire exchange, THEN read
 * the values - is what carries this to the next pass. Reading first
 * and clearing after drops it, and that is the defect this catches. */
static retro_atomic_int_t                ovl_inject_arm;
static float                             ovl_inject_value;
static const video_overlay_interface_t  *ovl_inject_iface;
static void                             *ovl_inject_data;

static void ovl_enable(void *data, bool state)
{
   (void)data;
   if (state)
      ovl_enables++;
   else
      ovl_disables++;
}

/* Closed by a lane, the driver's load and load_textures hold the video
 * thread until the main thread opens it again - or two seconds, noted:
 * a caller that waits for the page would otherwise never come back. */
static retro_atomic_int_t ovl_gate;
static retro_atomic_int_t ovl_gate_timed_out;
/* The first image of the last page load() was handed, as it read it */
static const uint32_t *ovl_load_pixels;
static unsigned        ovl_load_width;

static void ovl_gate_wait(void)
{
   unsigned i;
   if (!retro_atomic_load_acquire_int(&ovl_gate))
      return;
   for (i = 0; i < 2000 && retro_atomic_load_acquire_int(&ovl_gate); i++)
      retro_sleep(1);
   if (retro_atomic_load_acquire_int(&ovl_gate))
      retro_atomic_store_release_int(&ovl_gate_timed_out, 1);
}

static bool ovl_load(void *data, const void *images, unsigned num_images)
{
   const struct texture_image *img = (const struct texture_image*)images;
   (void)data;
   ovl_gate_wait();
   ovl_loads++;
   ovl_page_num    = num_images;
   ovl_load_pixels = num_images ? img[0].pixels : NULL;
   ovl_load_width  = num_images ? img[0].width : 0;
   return true;
}

static bool ovl_load_textures(void *data, const uintptr_t *textures,
      unsigned num_textures)
{
   unsigned i;
   (void)data;
   ovl_gate_wait();
   if (num_textures > OVLFAKE_MAX)
      return false;
   ovl_pages++;
   ovl_page_num = num_textures;
   for (i = 0; i < num_textures; i++)
      ovl_page[i] = textures[i];
   return true;
}

static void ovl_tex_geom(void *data, unsigned image,
      float x, float y, float w, float h)
{
   (void)data; (void)image; (void)x; (void)y; (void)w; (void)h;
   ovl_tex_geoms++;
}

static void ovl_vertex_geom(void *data, unsigned image,
      float x, float y, float w, float h)
{
   (void)data; (void)image; (void)x; (void)y; (void)w; (void)h;
   ovl_vertex_geoms++;
}

static void ovl_full_screen(void *data, bool enable)
{
   (void)data; (void)enable;
}

static void ovl_set_alpha(void *data, unsigned image, float mod)
{
   (void)data;
   if (image < OVLFAKE_MAX)
      ovl_alpha[image] = mod;
   ovl_alpha_sets++;

   if (image == 0 && retro_atomic_load_relaxed_int(&ovl_inject_arm))
   {
      /* Cleared first: this must run once, or the flag it raises keeps
       * the apply coming back for good. */
      retro_atomic_store_relaxed_int(&ovl_inject_arm, 0);
      ovl_inject_iface->set_alpha(ovl_inject_data, 0, ovl_inject_value);
   }
}

static const video_overlay_interface_t ovl_iface = {
   ovl_enable,
   ovl_load,
   ovl_load_textures,
   ovl_tex_geom,
   ovl_vertex_geom,
   ovl_full_screen,
   ovl_set_alpha,
};

static void ovl_get_iface(void *data, const video_overlay_interface_t **iface)
{
   (void)data;
   *iface = &ovl_iface;
}

static void ovl_counts_reset(void)
{
   unsigned i;
   ovl_enables = ovl_disables = ovl_loads = ovl_pages = 0;
   ovl_page_num = ovl_tex_geoms = ovl_vertex_geoms = ovl_alpha_sets = 0;
   for (i = 0; i < OVLFAKE_MAX; i++)
   {
      ovl_page[i]  = 0;
      ovl_alpha[i] = -1.0f;
   }
   retro_atomic_store_relaxed_int(&ovl_inject_arm, 0);
}

/* video_null is not const, and the wrapper reads the entry off the
 * driver it wraps at init: installed here, before the mode switch,
 * both passes see an overlay-capable driver. */
static bool ovl_installed;

static void ovl_install(void)
{
   if (ovl_installed || real_driver() || video_null.overlay_interface)
      return;
   video_null.overlay_interface = ovl_get_iface;
   ovl_installed                = true;
}

static void ovl_remove(void)
{
   if (!ovl_installed)
      return;
   video_null.overlay_interface = NULL;
   ovl_installed                = false;
}

static void lane_overlay_textures_pass(bool threaded)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   const video_overlay_interface_t *iface = NULL;
   static struct texture_image img[3];
   static uint32_t px[3][16 * 16];
   uintptr_t tex[3];
   unsigned i, j;
#ifdef HAVE_GFX_INSTRUMENT
   int page_loads;
#endif

   /* Before the switch: the wrapper decides at init whether it has an
    * overlay to offer, from the driver it is about to wrap. */
   ovl_install();
   set_threaded_via_setting(threaded);
   run_frames(3);
   expect_wrapper(threaded, "overlay lane");

   /* And a texture back end, so the pack's textures exist at all. */
   if (!real_driver())
      CHECK(surftex_install(), "overlay lane (%s): no texture back end",
            threaded ? "threaded" : "direct");
   ovl_counts_reset();

   for (i = 0; i < 3; i++)
   {
      for (j = 0; j < 16 * 16; j++)
         px[i][j] = 0x80000000u | (0x0f0f0fu * (i + 1)) | j;
      img[i].width      = img[i].height = 16;
      img[i].pixels     = px[i];
      img[i].compressed = NULL;
      img[i].pix10      = false;
      tex[i] = 0;
      if (!video_driver_texture_load(&img[i], TEXTURE_FILTER_LINEAR, &tex[i]))
         tex[i] = 0;
   }
   if (!tex[0])
   {
      fprintf(stderr, "[skip] overlay lane (%s): driver made no texture\n",
            threaded ? "threaded" : "direct");
      surftex_remove();
      ovl_remove();
      return;
   }
   if (video_st->current_video && video_st->current_video->overlay_interface)
      video_st->current_video->overlay_interface(video_st->data, &iface);
   if (!iface || !iface->load_textures)
   {
      fprintf(stderr, "[skip] overlay lane (%s): no load_textures\n",
            threaded ? "threaded" : "direct");
      for (i = 0; i < 3; i++)
         if (tex[i])
            video_driver_texture_unload(&tex[i]);
      surftex_remove();
      ovl_remove();
      return;
   }

#ifdef HAVE_GFX_INSTRUMENT
   /* Driver setup also uploads menu textures. Measure only the two
    * pages that must reuse the three handles created above. */
   video_thread_wait_idle();
   page_loads = gfx_instrument_get(GFX_INSTR_TEX_LOAD);
#endif
   /* Page one: two of the textures. */
   CHECK(iface->load_textures(video_st->data, tex, 2),
         "load_textures refused page one (%s)", threaded ? "threaded" : "direct");
   iface->enable(video_st->data, true);
   for (i = 0; i < 2; i++)
   {
      iface->tex_geom(video_st->data, i, 0, 0, 1, 1);
      iface->vertex_geom(video_st->data, i, 0.1f * i, 0.1f * i, 0.4f, 0.4f);
      iface->set_alpha(video_st->data, i, 0.75f);
   }
   run_frames(4);
   if (ovl_installed)
   {
      /* What the driver was actually told, on the far side of the
       * command ring: the page it was handed is the frontend's own
       * handles, in order, and the geometry for both images arrived. */
      video_thread_wait_idle();
      CHECK(ovl_pages == 1, "%u load_textures calls reached the driver for "
            "page one", ovl_pages);
      CHECK(ovl_loads == 0, "the uploading load() ran %u times on a driver "
            "with load_textures", ovl_loads);
      CHECK(ovl_page_num == 2 && ovl_page[0] == tex[0] && ovl_page[1] == tex[1],
            "page one arrived as %u handles (%lx, %lx), not (%lx, %lx)",
            ovl_page_num, (unsigned long)ovl_page[0],
            (unsigned long)ovl_page[1], (unsigned long)tex[0],
            (unsigned long)tex[1]);
      CHECK(ovl_enables == 1 && ovl_disables == 0,
            "enable reached the driver %u on, %u off", ovl_enables,
            ovl_disables);
      CHECK(ovl_tex_geoms == 2 && ovl_vertex_geoms == 2,
            "%u tex_geom and %u vertex_geom for two images",
            ovl_tex_geoms, ovl_vertex_geoms);
   }
   /* Page two: a different set of the same textures, no upload. */
   CHECK(iface->load_textures(video_st->data, tex + 1, 2),
         "load_textures refused page two (%s)", threaded ? "threaded" : "direct");
   for (i = 0; i < 2; i++)
   {
      iface->tex_geom(video_st->data, i, 0, 0, 1, 1);
      iface->vertex_geom(video_st->data, i, 0.5f, 0.1f * i, 0.3f, 0.3f);
      iface->set_alpha(video_st->data, i, 1.0f);
   }
   run_frames(4);
#ifdef HAVE_GFX_INSTRUMENT
   video_thread_wait_idle();
   page_loads = gfx_instrument_get(GFX_INSTR_TEX_LOAD) - page_loads;
   CHECK(page_loads == 0, "overlay pages (%s): unexpected texture loads: %d",
         threaded ? "threaded" : "direct", page_loads);
#endif
   if (ovl_installed)
   {
      video_thread_wait_idle();
      /* The switch is a pass over indices: a second page, still no
       * upload, and the handles are the ones the frontend already
       * owns. */
      CHECK(ovl_pages == 2, "%u load_textures calls for two pages",
            ovl_pages);
      CHECK(ovl_loads == 0, "a page switch fell back to the uploading "
            "load() (%u calls)", ovl_loads);
      CHECK(ovl_page[0] == tex[1] && ovl_page[1] == tex[2],
            "page two arrived as (%lx, %lx), not (%lx, %lx)",
            (unsigned long)ovl_page[0], (unsigned long)ovl_page[1],
            (unsigned long)tex[1], (unsigned long)tex[2]);
   }

   /* A page of handles is queued, not waited for: no command crosses
    * the mailbox for it, the caller's array is not read again once the
    * call returns, and what the driver made of it is the answer. A
    * page that needs more alphas than the last one gets a bigger block
    * with it; one the driver refuses is answered so. */
   if (ovl_installed && threaded)
   {
      uintptr_t page[OVLFAKE_MAX + 1];
#ifdef HAVE_GFX_INSTRUMENT
      int cmds;
#endif
      page[0] = tex[2];
      page[1] = tex[0];
      page[2] = tex[1];
      video_thread_wait_idle();
#ifdef HAVE_GFX_INSTRUMENT
      cmds = gfx_instrument_get(GFX_INSTR_WRAPPER_CMD);
#endif
      /* The driver will hold the video thread on this page: the call
       * must come back without it. */
      retro_atomic_store_release_int(&ovl_gate_timed_out, 0);
      retro_atomic_store_release_int(&ovl_gate, 1);
      CHECK(iface->load_textures(video_st->data, page, 3),
            "a page of three handles was refused at the call");
      retro_atomic_store_release_int(&ovl_gate, 0);
      CHECK(!retro_atomic_load_acquire_int(&ovl_gate_timed_out),
            "the caller waited for the driver to take the page");
#ifdef HAVE_GFX_INSTRUMENT
      CHECK(gfx_instrument_get(GFX_INSTR_WRAPPER_CMD) == cmds,
            "a page of handles was sent and waited for (%d commands)",
            gfx_instrument_get(GFX_INSTR_WRAPPER_CMD) - cmds);
#endif
      page[0] = page[1] = page[2] = 0;
      iface->set_alpha(video_st->data, 2, 0.5f);
      run_frames(3);
      video_thread_wait_idle();
      CHECK(video_thread_overlay_answer() == 1,
            "the queued page was answered %d", video_thread_overlay_answer());
      CHECK(ovl_page_num == 3 && ovl_page[0] == tex[2]
            && ovl_page[1] == tex[0] && ovl_page[2] == tex[1],
            "the queued page arrived as %u handles (%lx, %lx, %lx), not "
            "the caller's at the call", ovl_page_num,
            (unsigned long)ovl_page[0], (unsigned long)ovl_page[1],
            (unsigned long)ovl_page[2]);
      CHECK(ovl_alpha[2] == 0.5f,
            "the third image's alpha, set right after its page was "
            "queued, reached the driver as %.3f", (double)ovl_alpha[2]);

      for (i = 0; i <= OVLFAKE_MAX; i++)
         page[i] = tex[i % 3];
      CHECK(iface->load_textures(video_st->data, page, OVLFAKE_MAX + 1),
            "a page was refused at the call");
      run_frames(3);
      video_thread_wait_idle();
      CHECK(video_thread_overlay_answer() == 0,
            "a page the driver refused was answered %d",
            video_thread_overlay_answer());

      CHECK(iface->load_textures(video_st->data, tex + 1, 2),
            "load_textures refused page two again");
      run_frames(3);
      video_thread_wait_idle();
      CHECK(video_thread_overlay_answer() == 1,
            "a page taken after a refusal was answered %d",
            video_thread_overlay_answer());

      /* A page the driver refused is no page: geometry for it is not
       * passed on. */
      for (i = 0; i <= OVLFAKE_MAX; i++)
         page[i] = tex[i % 3];
      CHECK(iface->load_textures(video_st->data, page, OVLFAKE_MAX + 1),
            "a page was refused at the call");
      {
         unsigned geoms = ovl_tex_geoms;
         iface->tex_geom(video_st->data, 0, 0, 0, 1, 1);
         run_frames(3);
         video_thread_wait_idle();
         CHECK(ovl_tex_geoms == geoms,
               "geometry for a refused page reached the driver");
      }

      /* load() too is queued: the driver reads the page's images when
       * it is handed on, from a copy of the caller's array made at the
       * call - the pixels stay the caller's to keep. */
      {
         struct texture_image page_img[2];
         unsigned loads = ovl_loads;
         page_img[0] = img[1];
         page_img[1] = img[2];
         retro_atomic_store_release_int(&ovl_gate_timed_out, 0);
         retro_atomic_store_release_int(&ovl_gate, 1);
         CHECK(iface->load(video_st->data, page_img, 2),
               "a page of pixels was refused at the call");
         retro_atomic_store_release_int(&ovl_gate, 0);
         CHECK(!retro_atomic_load_acquire_int(&ovl_gate_timed_out),
               "the caller waited for the driver to load the page");
         memset(page_img, 0, sizeof(page_img));
         run_frames(3);
         video_thread_wait_idle();
         CHECK(ovl_loads == loads + 1 && ovl_page_num == 2
               && ovl_load_pixels == img[1].pixels && ovl_load_width == 16,
               "the queued pixel page arrived as %u load() calls of %u "
               "images, the first %p wide %u, not the caller's at the call",
               ovl_loads - loads, ovl_page_num, (const void*)ovl_load_pixels,
               ovl_load_width);
         CHECK(video_thread_overlay_answer() == 1,
               "the queued pixel page was answered %d",
               video_thread_overlay_answer());
      }

   }

   /* The alpha path. Threaded, a set is fire-and-forget: the value goes
    * into an atomic and raises a flag the video thread clears with an
    * acquire exchange BEFORE reading the values, so a set that lands
    * mid-apply is applied whole on the next pass. Fire one from inside
    * the apply - the driver's set_alpha below is on the video thread,
    * after the flag was cleared and after the value for image 0 was
    * read - and it must still arrive. Clearing the flag after the read
    * instead would drop it, and nothing else in the tree notices. */
   if (ovl_installed && threaded)
   {
      ovl_alpha[0]     = -1.0f;
      ovl_inject_iface = iface;
      ovl_inject_data  = video_st->data;
      ovl_inject_value = 0.375f;          /* exact in binary32 */
      retro_atomic_store_release_int(&ovl_inject_arm, 1);
      iface->set_alpha(video_st->data, 0, 0.5f);
      run_frames(8);
      video_thread_wait_idle();
      CHECK(!retro_atomic_load_acquire_int(&ovl_inject_arm),
            "the overlay alpha apply never ran");
      CHECK(ovl_alpha[0] == 0.375f,
            "an alpha set from inside the apply was lost: the driver last "
            "saw %.3f, not 0.375", (double)ovl_alpha[0]);
   }

   /* An apply hands the driver only the images whose alpha changed:
    * a driver may pay per set (D3D10/11/12 map the sprite buffer for
    * each), and one press on a page of twenty images is one change.
    * After a new page the driver holds nothing the wrapper sent, so
    * the next apply sets every image. */
   if (ovl_installed && threaded)
   {
      unsigned before;

      video_thread_wait_idle();
      before = ovl_alpha_sets;
      iface->set_alpha(video_st->data, 1, 0.25f);
      run_frames(3);
      video_thread_wait_idle();
      CHECK(ovl_alpha_sets - before == 1 && ovl_alpha[1] == 0.25f,
            "one changed alpha reached the driver as %u sets",
            ovl_alpha_sets - before);

      before = ovl_alpha_sets;
      iface->set_alpha(video_st->data, 1, 0.25f);
      run_frames(3);
      video_thread_wait_idle();
      CHECK(ovl_alpha_sets == before,
            "an alpha set to what the driver already has reached it "
            "(%u sets)", ovl_alpha_sets - before);

      CHECK(iface->load_textures(video_st->data, tex, 2),
            "load_textures refused page three");
      run_frames(2);
      video_thread_wait_idle();
      before = ovl_alpha_sets;
      iface->set_alpha(video_st->data, 0, 1.0f);
      run_frames(3);
      video_thread_wait_idle();
      CHECK(ovl_alpha_sets - before == 2,
            "after a new page the apply set %u of its 2 images",
            ovl_alpha_sets - before);
   }

   iface->enable(video_st->data, false);
   run_frames(2);
   if (ovl_installed)
   {
      video_thread_wait_idle();
      CHECK(ovl_disables == 1, "enable(false) reached the driver %u times",
            ovl_disables);
   }

   if (ovl_installed && threaded)
   {
      /* A pack freed while a page of its pixels is still queued for the
       * driver keeps them until the page is handed on: it is parked,
       * and the next reap after that frees it. */
      {
         static struct texture_image park_img;
         input_driver_state_t *input_st = input_state_get_ptr();
         settings_t *settings           = config_get_ptr();
         input_overlay_t *saved_ptr     = input_st->overlay_ptr;
         input_overlay_t *saved_cache   = input_st->overlay_cache_ptr;
         bool saved_enable              = settings->bools.input_overlay_enable;
         input_overlay_t *ol = (input_overlay_t*)calloc(1, sizeof(*ol));
         uint32_t *pixels    = (uint32_t*)malloc(16 * 16 * sizeof(uint32_t));
         unsigned loads      = ovl_loads;

         CHECK(ol && pixels, "parked pack: no memory");
         if (ol && pixels)
         {
            for (i = 0; i < 16 * 16; i++)
               pixels[i] = 0xff00ff00u | i;
            memset(&park_img, 0, sizeof(park_img));
            park_img.width  = park_img.height = 16;
            park_img.pixels = pixels;
            ol->images      = (struct texture_image**)malloc(sizeof(*ol->images));
            ol->images[0]   = &park_img;
            ol->num_images  = 1;
            ol->iface       = iface;
            ol->iface_data  = video_st->data;
            ol->flags       = INPUT_OVERLAY_ALIVE;

            /* The driver holds the video thread in load(): the page
             * stays queued while the pack goes. */
            retro_atomic_store_release_int(&ovl_gate_timed_out, 0);
            retro_atomic_store_release_int(&ovl_gate, 1);
            CHECK(iface->load(video_st->data, &park_img, 1),
                  "parked pack: its page was refused at the call");
            input_st->overlay_ptr       = ol;
            input_st->overlay_cache_ptr = NULL;
            settings->bools.input_overlay_enable = false;
            heap_watch       = pixels;
            heap_watch_freed = false;
            input_overlay_unload();
            CHECK(!input_st->overlay_ptr, "parked pack: not unloaded");
            CHECK(!heap_watch_freed,
                  "parked pack: its pixels were freed with a page queued");
            input_overlay_reap();
            CHECK(!heap_watch_freed,
                  "parked pack: reaped with a page still queued");
            retro_atomic_store_release_int(&ovl_gate, 0);
            CHECK(!retro_atomic_load_acquire_int(&ovl_gate_timed_out),
                  "parked pack: the unload waited for the video thread");
            run_frames(2);
            video_thread_wait_idle();
            CHECK(ovl_loads == loads + 1 && ovl_load_pixels == pixels,
                  "parked pack: the driver did not read the page's pixels");
            input_overlay_reap();
#ifdef HARNESS_COUNT_HEAP
            CHECK(heap_watch_freed,
                  "parked pack: not freed once no page was queued");
#endif
            heap_watch = NULL;
            settings->bools.input_overlay_enable = saved_enable;
            input_st->overlay_ptr       = saved_ptr;
            input_st->overlay_cache_ptr = saved_cache;
         }
         else
         {
            free(ol);
            free(pixels);
         }
      }
   }

   /* Unloading the pack. Threaded, the wrapper does NOT hand the driver
    * a release here: a texture the in-flight frame may still name is
    * put on the retire list and freed by the video thread once it has
    * drawn the frame that carries it. So nothing reaches the driver
    * until frames run, and this is the only check on that path. */
   {
      unsigned  before = surftex_unloads;
      uintptr_t held[3];
      for (i = 0; i < 3; i++)
      {
         held[i] = tex[i];
         if (tex[i])
            video_driver_texture_unload(&tex[i]);
      }
      if (ovl_installed && threaded)
         CHECK(surftex_unloads == before,
               "%u of the pack's textures were released on the main thread "
               "instead of being retired", surftex_unloads - before);
      run_frames(3);
      if (ovl_installed)
      {
         video_thread_wait_idle();
         run_frames(1);
         video_thread_wait_idle();
         /* Named one by one, so what else the frontend may have
          * uploaded through the same poke in these frames cannot
          * stand in for the pack. */
         for (i = 0; i < 3; i++)
            CHECK(!surftex_is_live(held[i]),
                  "the pack's texture %u (%lx) was never released",
                  i, (unsigned long)held[i]);
      }
   }
   run_frames(3);
   surftex_remove();
   ovl_remove();
}

static void lane_overlay_textures(void)
{
   unsigned had = failures;
#ifdef HAVE_GFX_INSTRUMENT
   gfx_instrument_reset();
#endif
   lane_overlay_textures_pass(true);
   lane_overlay_textures_pass(false);
#ifdef HAVE_GFX_INSTRUMENT
   {
      int loads   = gfx_instrument_get(GFX_INSTR_TEX_LOAD);
      int unloads = gfx_instrument_get(GFX_INSTR_TEX_UNLOAD);
      int kib     = gfx_instrument_get(GFX_INSTR_OVERLAY_PIXEL_KIB);
      fprintf(stderr, "[baseline] overlay: %d loads, %d unloads for "
            "4 pages over 2 passes (including setup), %d KiB of pack pixels held\n",
            loads, unloads, kib);
      /* What a pack holds in system memory after its textures exist
       * is what a release-after-upload would save and a video reinit
       * would have to decode again; the lane's own images are tiny,
       * so this is a check that the accounting balances, not a
       * measurement of a real pack. */
      CHECK(kib >= 0, "pack pixel accounting went negative (%d KiB)", kib);
   }
   {
      /* A drawn page takes one uniform and one vertex range, whatever
       * its image count: every image has the same MVP, and its quad
       * is drawn at its offset in the page's vertices. Counted by the
       * drivers that report it (Vulkan). */
      int draws  = gfx_instrument_get(GFX_INSTR_OVERLAY_DRAW);
      int allocs = gfx_instrument_get(GFX_INSTR_OVERLAY_DRAW_ALLOC);
      if (draws > 0)
      {
         fprintf(stderr, "[baseline] overlay draw: %d pages drawn, "
               "%d buffer ranges\n", draws, allocs);
         CHECK(allocs == 2 * draws, "%d buffer ranges for %d overlay "
               "page draws: a page takes two, not two per image",
               allocs, draws);
      }
   }
#endif
   if (failures == had)
      fprintf(stderr, "[pass] overlay page lane\n");
}


/* ------------------------------------------------------------------ */
/* Lane: a 4K surface streamed for sixty frames                        */
/*   Section 15 of the surface plan asks for the numbers, not the      */
/*   argument: a 3840x2160 surface under the wrapper, sixty submits,   */
/*   the time each submit takes on the main thread and the frames it   */
/*   takes for the slot to come back. The submit must stay a          */
/*   descriptor hand-off - microseconds, not a 33 MB copy - and the    */
/*   counters must show no allocation per post, no copy, and one       */
/*   texture for the run. Latencies are printed as p50/p95/p99 for     */
/*   the record; the check is on the budgets, since the clock here    */
/*   is a software rasteriser's.                                       */
/* ------------------------------------------------------------------ */

/* The time this thread spent, not the time that passed: on a host
 * with one core the video thread's 33 MB upload preempts the main
 * thread in the middle of a submit, and wall clock would charge that
 * to the hand-off. Thread CPU time charges only what the submit
 * itself did. Windows charges thread time in whole 15.625 ms ticks to
 * whichever thread holds the CPU at the tick, which says nothing about
 * a submit of microseconds: there the wall clock is read instead, and
 * the median checked. */
#if defined(_WIN32)
#define SUBMIT_CLOCK_WALL 1
#endif

static int64_t thread_cpu_usec(void)
{
#if defined(CLOCK_THREAD_CPUTIME_ID) && !defined(SUBMIT_CLOCK_WALL)
   struct timespec ts;
   if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0)
      return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
#endif
   return cpu_features_get_time_usec();
}

static int cmp_i64(const void *a, const void *b)
{
   int64_t x = *(const int64_t*)a, y = *(const int64_t*)b;
   return (x > y) - (x < y);
}

static void lane_surface_4k(void)
{
   unsigned had = failures;
   gfx_surface_t *s;
   bool rgba = (video_driver_get_disp_flags() & VIDEO_FLAG_USE_RGBA) != 0;
   int64_t submit_us[60];
   int64_t release_frames[60];
   int64_t submit_total = 0;
   unsigned i, n_sub = 0, n_rel = 0;
   uintptr_t first    = 0;

   set_threaded_via_setting(true);
   run_frames(3);
   expect_wrapper(true, "4k surface lane");

   s = gfx_surface_new(VIDEO_SCALE_PACK(3840, 2160), 2, IMAGE_PIXFMT_8888, TEXTURE_FILTER_LINEAR,
         surf_release_cb, NULL);
   CHECK(s != NULL, "4K surface allocation failed");
   if (!s)
      return;
   surf_releases = 0;
#ifdef HAVE_GFX_INSTRUMENT
   gfx_instrument_reset();
#endif

   for (i = 0; i < 60; i++)
   {
      unsigned slot = i & 1;
      int64_t t0, t1, deadline;
      unsigned before = surf_releases;
      unsigned waited = 0;
      enum gfx_surface_submit_result r;

      /* A released descriptor can still name a GPU-owned lent slot.
       * Unpaced frontend iterations do not bound GPU completion time. */
      deadline = cpu_features_get_time_usec() + 2000000;
      while ((s->inflight || !gfx_surface_slot_writable(s, slot))
            && cpu_features_get_time_usec() < deadline)
      {
         run_frames(1);
         waited++;
      }
      CHECK(!s->inflight && gfx_surface_slot_writable(s, slot),
            "4K frame %u: slot not writable within two seconds (%u frames)",
            i, waited);
      if (s->inflight || !gfx_surface_slot_writable(s, slot))
         break;
      waited = 0;
      before = surf_releases;

      /* Only the top-left tile is touched: what is measured is the
       * hand-off, not the fill. */
      s->slots[slot][0] = 0xff000000u | i;
      t0 = thread_cpu_usec();
      r  = gfx_surface_submit(s, slot, rgba);
      t1 = thread_cpu_usec();
      CHECK(r == GFX_SURFACE_SUBMIT_QUEUED,
            "4K frame %u: submit returned %d", i, r);
      if (r != GFX_SURFACE_SUBMIT_QUEUED)
         continue;
      submit_us[n_sub++] = t1 - t0;
      submit_total      += t1 - t0;
      deadline = cpu_features_get_time_usec() + 2000000;
      while (surf_releases == before
            && cpu_features_get_time_usec() < deadline)
      {
         run_frames(1);
         waited++;
      }
      CHECK(surf_releases != before,
            "4K frame %u: slot not released within two seconds (%u frames)",
            i, waited);
      release_frames[n_rel++] = waited;
      if (surf_releases == before)
         break;
      if (!first)
         first = s->handle;
   }
   run_frames(2);

   if (n_sub)
   {
      qsort(submit_us, n_sub, sizeof(submit_us[0]), cmp_i64);
      qsort(release_frames, n_rel, sizeof(release_frames[0]), cmp_i64);
      fprintf(stderr, "[baseline] 4k surface: %u submits, submit us "
            "mean %lld p50 %lld p95 %lld p99 %lld; slot back in frames "
            "p50 %lld p95 %lld p99 %lld\n", n_sub,
            (long long)(submit_total / n_sub),
            (long long)submit_us[n_sub / 2],
            (long long)submit_us[(n_sub * 95) / 100],
            (long long)submit_us[(n_sub * 99) / 100],
            (long long)release_frames[n_rel / 2],
            (long long)release_frames[(n_rel * 95) / 100],
            (long long)release_frames[(n_rel * 99) / 100]);
      /* A submit hands over a descriptor. A 4K copy on this thread
       * would be milliseconds on every submit; the budget leaves room
       * for a slow host and none for a copy. On the wall clock a
       * preempted submit is charged its wait, which the median rides
       * out and a copy on every submit does not. */
#ifdef SUBMIT_CLOCK_WALL
      CHECK(submit_us[n_sub / 2] < 2000,
            "4K submit median is %lld us: that is a copy, not a hand-off",
            (long long)submit_us[n_sub / 2]);
#else
      CHECK(submit_total / n_sub < 2000,
            "4K submit mean is %lld us: that is a copy, not a hand-off",
            (long long)(submit_total / n_sub));
#endif
   }
   CHECK(n_sub == 60, "only %u of 60 4K submits were accepted", n_sub);
   if (s->handle && video_driver_texture_can_update())
      CHECK(s->handle == first, "4K in-place driver replaced the texture");

#ifdef HAVE_GFX_INSTRUMENT
   {
      int copies = gfx_instrument_get(GFX_INSTR_SUBMIT_COPY);
      int loads  = gfx_instrument_get(GFX_INSTR_TEX_LOAD);
      fprintf(stderr, "[baseline] 4k surface: %d loads, %d copies\n",
            loads, copies);
      CHECK(copies == 0, "4K: %d submits copied", copies);
      if (video_driver_texture_can_update())
         CHECK(loads <= 1, "4K: %d texture loads for one streaming surface", loads);
   }
#endif

   gfx_surface_free(s);
   run_frames(3);
   set_threaded_via_setting(false);
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] 4k surface lane (%u submits)\n", n_sub);
}

/* ------------------------------------------------------------------ */
/* Lane: X11 event pump against the input poll                        */
/*   Under the wrapper the X event pump (x11_alive) runs on the video */
/*   thread, while the input driver polls on the runloop thread; the  */
/*   pointer-entered flag and the wheel/button latch are shared       */
/*   between them. The events are sent from a connection of our own, */
/*   so the lane does not depend on where the server's pointer sits.  */
/* ------------------------------------------------------------------ */

#ifdef HAVE_X11
static void x11_send(Display *dpy, Window win, int type, unsigned button)
{
   XEvent ev;
   memset(&ev, 0, sizeof(ev));
   ev.type = type;
   if (type == EnterNotify || type == LeaveNotify)
   {
      ev.xcrossing.window      = win;
      ev.xcrossing.mode        = NotifyNormal;
      ev.xcrossing.same_screen = True;
   }
   else
   {
      ev.xbutton.window        = win;
      ev.xbutton.button        = button;
      ev.xbutton.same_screen   = True;
   }
   /* An empty mask delivers to the client that created the window:
    * the frontend's own connection, which x11_alive() drains. */
   XSendEvent(dpy, win, False, 0, &ev);
}
#endif

static void lane_x11_event_pump(void)
{
#ifdef HAVE_X11
   unsigned had            = failures;
   unsigned wheel_seen     = 0;
   unsigned r              = 0;
   unsigned spin;
   input_driver_state_t *input_st;
   Display *dpy;
   Window win;

   if (video_driver_display_type_get() != RARCH_DISPLAY_X11)
   {
      fprintf(stderr, "[skip] x11 event pump lane (not an X11 display)\n");
      return;
   }
   if (!(dpy = XOpenDisplay(NULL)))
   {
      fprintf(stderr, "[skip] x11 event pump lane (no X connection)\n");
      return;
   }

   command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   set_threaded_via_setting(true);
   run_frames(5);
   expect_wrapper(true, "x11 event pump");

   input_st = input_state_get_ptr();
   win      = g_x11_win;
   if (     win == None
         || !input_st->current_driver
         || strcmp(input_st->current_driver->ident, "x"))
   {
      fprintf(stderr, "[skip] x11 event pump lane (input driver %s)\n",
            input_st->current_driver
            ? input_st->current_driver->ident : "none");
      goto end;
   }

   /* A frame push waits for the frame before it, so what the worker
    * pumps in the frame just handed over is the part the runloop is
    * not ordered against. Hand one over, then send, then poll while
    * that frame's alive() drains the connection. */
   for (r = 0; r < 64; r++)
   {
      run_frames(1);
      x11_send(dpy, win, EnterNotify,   0);
      x11_send(dpy, win, ButtonPress,   4);
      x11_send(dpy, win, ButtonPress,   8);
      x11_send(dpy, win, ButtonRelease, 8);
      if (r & 1)
         x11_send(dpy, win, LeaveNotify, 0);
      XFlush(dpy);
      for (spin = 0; spin < 200; spin++)
      {
         input_st->current_driver->poll(input_st->current_data);
         /* the driver published its mouse in that poll; the frontend
          * answers for it */
         (void)input_driver_device_state(0,
               RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_BUTTON_4);
         if (input_driver_device_state(0,
                  RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_WHEELUP))
         {
            wheel_seen++;
            break;
         }
         retro_sleep(1);
      }
   }

   CHECK(wheel_seen > 0,
         "x11 event pump: no wheel notch reached the input driver in %u rounds",
         r);

end:
   XCloseDisplay(dpy);
   set_threaded_via_setting(false);
   run_frames(2);
   command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   if (failures == had && win != None && wheel_seen)
      fprintf(stderr, "[pass] x11 event pump lane (%u of %u rounds latched)\n",
            wheel_seen, r);
#endif
}

/* ------------------------------------------------------------------ */
/* Lane: the grabbed mouse                                            */
/*   Grabbed, the X input driver reads the pointer, takes its offset  */
/*   from the window's centre as the motion and warps it back. The    */
/*   pointer is moved from a connection of our own between polls; the */
/*   motion must come out exactly, and a poll must cost the server    */
/*   only its keymap query, its pointer query and the warp - the size */
/*   is the one the event pump recorded, and the warp is not waited   */
/*   for. Direct and under the wrapper.                               */
/* ------------------------------------------------------------------ */

#define GRABLANE_POLLS 20

static void lane_x11_grabbed_mouse(void)
{
#ifdef HAVE_X11
   unsigned had            = failures;
   unsigned i;
   unsigned pass;
   unsigned long before    = 0;
   unsigned long sent      = 0;
   unsigned long most      = 0;
   unsigned dims           = 0;
   int cx, cy;
   input_driver_state_t *input_st;
   Display *dpy;
   Window win;

   if (video_driver_display_type_get() != RARCH_DISPLAY_X11)
   {
      fprintf(stderr, "[skip] x11 grabbed mouse lane (not an X11 display)\n");
      return;
   }
   input_st = input_state_get_ptr();
   win      = g_x11_win;
   if (     win == None
         || !input_st->current_driver
         || strcmp(input_st->current_driver->ident, "x")
         || !input_st->current_driver->grab_mouse)
   {
      fprintf(stderr, "[skip] x11 grabbed mouse lane (input driver %s)\n",
            input_st->current_driver
            ? input_st->current_driver->ident : "none");
      return;
   }
   if (!(dpy = XOpenDisplay(NULL)))
   {
      fprintf(stderr, "[skip] x11 grabbed mouse lane (no X connection)\n");
      return;
   }

   /* Directly, then under the wrapper, where the size is recorded on
    * the video thread and read by the poll on this one. */
   for (pass = 0; pass < 2; pass++)
   {
   set_threaded_via_setting(pass == 1);
   run_frames(3);
   expect_wrapper(pass == 1, "x11 grabbed mouse");
   /* The toggle rebuilt the driver and its window. */
   win = g_x11_win;
   if (     win == None
         || !input_st->current_driver
         || strcmp(input_st->current_driver->ident, "x"))
      break;
   x11_get_video_size(NULL, &dims);
   cx = (int)(VIDEO_SCALE_W(dims) >> 1);
   cy = (int)(VIDEO_SCALE_H(dims) >> 1);

   /* Inside the window, as the pointer is when a core grabs it. */
   x11_send(dpy, win, EnterNotify, 0);
   XWarpPointer(dpy, None, win, 0, 0, 0, 0, cx, cy);
   XSync(dpy, False);
   run_frames(2);
   input_st->current_driver->grab_mouse(input_st->current_data, true);
   /* A frame still queued requests on the shared connection - a title
    * change is three properties - which would count as the poll's. */
   video_thread_wait_idle();

   for (i = 0; i < GRABLANE_POLLS; i++)
   {
      int16_t dx, dy;
      /* Everything the last poll sent has been done, so the move below
       * is relative to the centre it warped back to. */
      XSync(g_x11_dpy, False);
      XWarpPointer(dpy, None, win, 0, 0, 0, 0, cx + 7, cy - 3);
      XSync(dpy, False);

      before = NextRequest(g_x11_dpy);
      input_st->current_driver->poll(input_st->current_data);
      XSync(g_x11_dpy, False);
      /* Less the XSync that reads the count. */
      sent   = NextRequest(g_x11_dpy) - before - 1;
      if (sent > most)
         most = sent;

      /* the motion the driver published in that poll, one packed word */
      {
         uint32_t rel = input_driver_device_pos(0, RETRO_DEVICE_MOUSE, 0);
         dx           = VIDEO_POS_X(rel);
         dy           = VIDEO_POS_Y(rel);
      }
      /* The first poll may still be taking the pointer to the centre. */
      if (i > 0)
         CHECK(dx == 7 && dy == -3,
               "x11 grabbed mouse: poll %u read motion (%d,%d), moved (7,-3)",
               i, (int)dx, (int)dy);
   }

   CHECK(most <= 3,
         "x11 grabbed mouse: a poll sent %lu requests, want keymap,"
         " pointer and warp only", most);

   input_st->current_driver->grab_mouse(input_st->current_data, false);
   }
   CHECK(pass == 2, "x11 grabbed mouse: pass %u lost the X input driver", pass);

   x11_send(dpy, win, LeaveNotify, 0);
   XSync(dpy, False);
   XCloseDisplay(dpy);
   set_threaded_via_setting(false);
   run_frames(2);

   if (failures == had)
      fprintf(stderr, "[pass] x11 grabbed mouse lane (%u polls direct and"
            " threaded, at most %lu requests each)\n",
            (unsigned)GRABLANE_POLLS, most);
#endif
}

/* ------------------------------------------------------------------ */
/* Lane: the Vulkan swapchain has an X connection of its own          */
/*   Every request on a connection is numbered, and a present on the  */
/*   frontend's connection (a software WSI's image data every frame)  */
/*   moves the frontend's numbering with it. The X input driver's     */
/*   keymap and pointer queries are the frontend's own requests - the */
/*   ones a shared connection makes wait behind a frame - so its poll */
/*   is left out while counting, and what remains over a run of       */
/*   presented frames is only what the window poll sends: nothing.    */
/* ------------------------------------------------------------------ */

#define WSILANE_FRAMES 60

#if defined(HAVE_X11) && defined(HAVE_VULKAN)
static void wsilane_no_poll(void *data) { (void)data; }
#endif

static void lane_x11_wsi_connection(void)
{
#if defined(HAVE_X11) && defined(HAVE_VULKAN)
   unsigned had            = failures;
   unsigned long before    = 0;
   unsigned long sent      = 0;
   const char *drv         = getenv("HARNESS_VIDEO_DRIVER");
   input_driver_state_t *input_st;
   input_driver_t *polling;
   input_driver_t quiet;

   if (!drv || strcmp(drv, "vulkan"))
   {
      fprintf(stderr, "[skip] x11 wsi connection lane (driver %s)\n",
            drv ? drv : "null");
      return;
   }
   if (     video_driver_display_type_get() != RARCH_DISPLAY_X11
         || !g_x11_dpy)
   {
      fprintf(stderr, "[skip] x11 wsi connection lane (not an X11 display)\n");
      return;
   }

   expect_wrapper(false, "x11 wsi connection");
   input_st = input_state_get_ptr();
   polling  = input_st->current_driver;
   if (polling)
   {
      quiet                    = *polling;
      quiet.poll               = wsilane_no_poll;
      input_st->current_driver = &quiet;
   }

   run_frames(2);
   XSync(g_x11_dpy, False);
   before = NextRequest(g_x11_dpy);
   run_frames(WSILANE_FRAMES);
   XSync(g_x11_dpy, False);
   /* Less the XSync that reads the count. */
   sent   = NextRequest(g_x11_dpy) - before - 1;

   if (polling)
      input_st->current_driver = polling;

   CHECK(sent < WSILANE_FRAMES / 4,
         "x11 wsi connection: %lu requests on the frontend's connection"
         " over %u presented frames - the swapchain presents on it",
         sent, (unsigned)WSILANE_FRAMES);

   if (failures == had)
      fprintf(stderr, "[pass] x11 wsi connection lane (%lu requests over %u frames)\n",
            sent, (unsigned)WSILANE_FRAMES);
#endif
}

/* ------------------------------------------------------------------ */
/* Lane: a frame that was read back goes to present once              */
/*   A synchronous read_viewport (a GPU screenshot) renders the       */
/*   cached frame with a readback pending: the backbuffer goes to     */
/*   TRANSFER_SRC for the copy and from there to PRESENT_SRC. That    */
/*   frame takes no other transition - one more from                  */
/*   COLOR_ATTACHMENT starts from a layout the image no longer has,   */
/*   which the validation layer reports. Run on a tree configured     */
/*   with OpenXR too, where the headset checks sit in the same chain. */
/*   Unthreaded, and under the wrapper through CMD_READ_VIEWPORT.     */
/*   On d3d11 and d3d12 the read must not need a recording running:   */
/*   their streamed recording ring is also what a screenshot reads.   */
/* ------------------------------------------------------------------ */

static void readback_once(bool threaded)
{
   struct video_viewport vp;
   video_driver_state_t *video_st = video_state_get_ptr();
   const char *mode               = threaded ? "threaded" : "unthreaded";
   uint8_t *buf                   = NULL;
   size_t len;
   bool ok;

   set_threaded_via_setting(threaded);
   run_frames(4);
   expect_wrapper(threaded, "readback lane");
   if (threaded)
      video_thread_wait_idle();

   memset(&vp, 0, sizeof(vp));
   video_driver_get_viewport_info(&vp);
   len = (size_t)VIDEO_SCALE_W(vp.dims) * VIDEO_SCALE_H(vp.dims) * 3;
   CHECK(len > 0, "readback lane (%s): no viewport to read", mode);
   if (!len || !video_st->current_video->read_viewport)
      return;
   if (!(buf = (uint8_t*)malloc(len)))
      return;

   ok = video_st->current_video->read_viewport(video_st->data, buf, false);
   CHECK(ok, "readback lane (%s): read_viewport failed", mode);
   free(buf);

   /* The read-back image is acquired and presented again after it. */
   run_frames(4);
}

/* ------------------------------------------------------------------ */
/* Lane: a GPU recording's frames keep the format it was opened for   */
/*   A GPU recording opened unthreaded on a driver with the 32-bit    */
/*   readback takes B,G,R,X frames. Threaded Video switched on during */
/*   it puts the wrapper's readback in charge: 32-bit rows straight   */
/*   from its read when the driver has a record reader, else BGR24    */
/*   widened into the recording's own buffer. The recorder must get   */
/*   32-bit rows either way, every row of them readable.              */
/* ------------------------------------------------------------------ */

static unsigned       reclane_pushes;
static int            reclane_pitch;
static const uint8_t *reclane_data;
static unsigned       reclane_rows;
static unsigned       reclane_sum;

static bool reclane_push_video(void *data,
      const struct record_video_data *v)
{
   unsigned y;
   size_t   row;
   (void)data;
   if (v->is_dupe || !v->data)
      return true;
   reclane_pushes++;
   reclane_pitch = v->pitch;
   reclane_data  = (const uint8_t*)v->data;
   /* Each row's last byte, as the encoder's copy reads every row */
   row           = (size_t)(v->pitch < 0 ? -v->pitch : v->pitch);
   for (y = 0; y < reclane_rows; y++)
      reclane_sum += ((const uint8_t*)v->data)[(ptrdiff_t)y * v->pitch
            + (ptrdiff_t)row - 1];
   return true;
}

static bool reclane_push_audio(void *data,
      const struct record_audio_data *a)
{
   (void)data;
   (void)a;
   return true;
}

static const record_driver_t reclane_driver = {
   NULL, NULL, reclane_push_video, reclane_push_audio, NULL, "reclane", NULL, NULL
};

static void record_format_once(bool threaded)
{
   struct video_viewport vp;
   video_driver_state_t *video_st = video_state_get_ptr();
   recording_state_t    *rec_st   = recording_state_get_ptr();
   const char *mode               = threaded ? "threaded" : "unthreaded";
   recording_state_t saved;
   size_t saved_size = video_st->record_gpu_size;
   uint8_t *saved_buf;
   uint8_t *buf;
   size_t   area;
   unsigned i;

   set_threaded_via_setting(threaded);
   run_frames(4);
   expect_wrapper(threaded, "record format lane");
   /* Frames the core makes are recorded; the menu's dupes are not */
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   CHECK(!menu_is_up(), "record format lane (%s): menu still up", mode);
   run_frames(2);
   if (threaded)
      video_thread_wait_idle();

   memset(&vp, 0, sizeof(vp));
   video_driver_get_viewport_info(&vp);
   area = VIDEO_SCALE_AREA(vp.dims);
   CHECK(area > 0, "record format lane (%s): no viewport", mode);
   if (!area || !(buf = (uint8_t*)malloc(area * 4)))
      return;

   /* A recording opened for 32-bit frames, as on this driver unthreaded */
   saved                     = *rec_st;
   saved_buf                 = video_st->record_gpu_buffer;
   reclane_pushes            = 0;
   reclane_rows              = VIDEO_SCALE_H(vp.dims);
   rec_st->driver            = &reclane_driver;
   rec_st->gpu_dims          = vp.dims;
   rec_st->gpu_bgrx          = true;
   rec_st->enable            = true;
   video_st->record_gpu_size   = area * 4;
   video_st->record_gpu_buffer = buf;
   rec_st->data              = (void*)&reclane_driver;

   /* The wrapper's readback starts a few frames behind */
   for (i = 0; i < 32 && !reclane_pushes; i++)
      run_frames(1);

   rec_st->data              = NULL;
   if (threaded)
      video_thread_wait_idle();
   *rec_st                   = saved;
   video_st->record_gpu_size   = saved_size;
   video_st->record_gpu_buffer = saved_buf;

   CHECK(reclane_pushes > 0, "record format lane (%s): no frame recorded",
         mode);
   if (reclane_pushes)
   {
      CHECK(reclane_pitch == (int)VIDEO_SCALE_W(vp.dims) * 4
            || reclane_pitch == -(int)VIDEO_SCALE_W(vp.dims) * 4,
            "record format lane (%s): rows of %d bytes for a %u wide "
            "32-bit recording", mode, reclane_pitch, VIDEO_SCALE_W(vp.dims));
      if (!threaded || !video_thread_record_has_reader(video_st->data))
         CHECK(reclane_data >= buf && reclane_data < buf + area * 4,
               "record format lane (%s): the frame is not in the "
               "recording's own buffer", mode);
   }
   free(buf);
}

/* A recording of a viewport that is another size by now, wider or taller
 * than it: it goes on, the picture whole and black around it. */
static unsigned reclane_fit_dims, reclane_fit_pushes, reclane_fit_bad;
static bool     reclane_fit_sides;

static bool reclane_fit_push_video(void *data,
      const struct record_video_data *v)
{
   unsigned x, y;
   unsigned w    = VIDEO_SCALE_W(reclane_fit_dims);
   unsigned h    = VIDEO_SCALE_H(reclane_fit_dims);
   bool sides    = reclane_fit_sides;
   unsigned lit  = 0;
   unsigned bars = 0;
   (void)data;
   if (v->is_dupe || !v->data)
      return true;
   reclane_fit_pushes++;
   if (v->dims != reclane_fit_dims || (unsigned)abs(v->pitch) != w * 4)
   {
      reclane_fit_bad++;
      return true;
   }
   /* Twice too wide or too high: a quarter of it black at either end */
   for (y = 0; y < h; y++)
   {
      const uint8_t *row = (const uint8_t*)v->data + (ptrdiff_t)y * v->pitch;
      for (x = 0; x < w; x++, row += 4)
      {
         unsigned at  = sides ? x : y;
         unsigned end = sides ? w : h;
         if (at + 2 < end / 4 || at > end - end / 4 + 1)
            bars += (row[0] | row[1] | row[2]) != 0;
         else
            lit  += (row[0] | row[1] | row[2]) != 0;
      }
   }
   if (bars || !lit)
      reclane_fit_bad++;
   return true;
}

static const record_driver_t reclane_fit_driver = {
   NULL, NULL, reclane_fit_push_video, reclane_push_audio, NULL, "reclanefit",
   NULL, NULL
};

/* The same, for a recorder that has the frame read into its own slot:
 * scaled right into it, with no buffer of the frontend's. */
static unsigned reclane_fit_reads;

static bool reclane_fit_push_readback(void *data, unsigned dims, void *video,
      bool (*read_bgrx)(void *, uint8_t *, bool, bool *), bool idle)
{
   struct record_video_data v;
   bool bottom_up = false;
   size_t size    = VIDEO_SCALE_AREA(dims) * 4;
   uint8_t *slot  = (uint8_t*)malloc(size + 64);
   if (!slot)
      return false;
   memset(slot, 0x5a, size + 64);
   if (read_bgrx(video, slot, idle, &bottom_up))
   {
      unsigned i;
      for (i = 0; i < 64; i++)
         if (slot[size + i] != 0x5a)
            reclane_fit_bad++;
      v.dims    = dims;
      v.pitch   = (int)VIDEO_SCALE_W(dims) * 4;
      v.data    = slot;
      if (bottom_up)
      {
         v.data  = slot + (VIDEO_SCALE_H(dims) - 1) * (size_t)v.pitch;
         v.pitch = -v.pitch;
      }
      v.is_dupe = false;
      v.rgba    = false;
      reclane_fit_reads++;
      reclane_fit_push_video(data, &v);
   }
   free(slot);
   return true;
}

static record_driver_t reclane_fit_slot_driver;

static void record_fit_once(bool threaded, bool sides, bool slot)
{
   struct video_viewport vp;
   recording_state_t saved;
   unsigned i;
   video_driver_state_t *video_st = video_state_get_ptr();
   recording_state_t *rec_st      = recording_state_get_ptr();
   size_t saved_size              = video_st->record_gpu_size;
   uint8_t *saved_buf             = video_st->record_gpu_buffer;
   const char *mode               = threaded ? "threaded" : "unthreaded";
   int turn;

   set_threaded_via_setting(threaded);
   run_frames(4);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   memset(&vp, 0, sizeof(vp));
   video_driver_get_viewport_info(&vp);
   turn                        = sides ? 2 : 1;
   reclane_fit_dims            = VIDEO_SCALE_PACK(
         VIDEO_SCALE_W(vp.dims) / 2 * turn,
         VIDEO_SCALE_H(vp.dims) / 2 * (3 - turn));
   reclane_fit_pushes          = reclane_fit_bad = 0;
   reclane_fit_sides           = sides;
   saved                       = *rec_st;
   reclane_fit_reads           = 0;
   reclane_fit_slot_driver     = reclane_fit_driver;
   reclane_fit_slot_driver.push_video_readback = reclane_fit_push_readback;
   rec_st->driver              = slot ? &reclane_fit_slot_driver
         : &reclane_fit_driver;
   rec_st->gpu_dims            = reclane_fit_dims;
   rec_st->gpu_bgrx            = true;
   rec_st->enable              = true;
   video_st->record_gpu_size   = VIDEO_SCALE_AREA(reclane_fit_dims) * 4;
   video_st->record_gpu_buffer = NULL;
   run_frames(1);
   rec_st->data                = (void*)&reclane_fit_driver;
   for (i = 0; i < 32 && rec_st->data; i++)
   {
      run_frames(1);
      /* Exercise the scaler on completed presents even on software GPUs. */
      if (threaded)
         video_thread_wait_idle();
   }
   CHECK(i == 32 && rec_st->data, "record fit lane (%s): the recording was ended", mode);
   if (threaded)
      video_thread_record_stop(video_st->data);
   if (slot && video_st->current_video->read_viewport_bgrx)
      CHECK(reclane_fit_reads == reclane_fit_pushes
            && !video_st->record_gpu_buffer,
            "record fit lane: %u of %u frames went by way of another buffer",
            reclane_fit_pushes - reclane_fit_reads, reclane_fit_pushes);
   free(video_st->record_gpu_buffer);
   *rec_st                     = saved;
   video_st->record_gpu_size   = saved_size;
   video_st->record_gpu_buffer = saved_buf;
   run_frames(2);
   CHECK(reclane_fit_pushes > 16 && !reclane_fit_bad,
         "record fit lane (%s, black %s): %u frames, %u of them wrong", mode,
         sides ? "at the sides" : "above and below", reclane_fit_pushes,
         reclane_fit_bad);
}

static void lane_record_fit(void)
{
   unsigned had = failures;
   record_fit_once(false, false, false);
   record_fit_once(false, true, false);
   record_fit_once(false, false, true);
   record_fit_once(false, true, true);
   record_fit_once(true, false, false);
   record_fit_once(true, true, false);
   if (failures == had)
      fprintf(stderr, "[pass] record fit lane\n");
}

/* A recorder that reads the wrapper's frames where they lie: one it
 * holds stays as it was, whatever is drawn after it, also once the
 * wrapper is gone, and one held for each it can be lent has the rest come
 * by copy. */
#define LENDREC_HELD 8
static struct
{
   struct record_video_lease lease;
   const uint8_t *data;
   uint32_t sum;
   int pitch;
} lendrec_held[LENDREC_HELD];
static unsigned lendrec_count, lendrec_copied, lendrec_rows;

static uint32_t lendrec_sum(const uint8_t *data, int pitch)
{
   unsigned x, y;
   uint32_t sum = 5381;
   for (y = 0; y < lendrec_rows; y++, data += pitch)
      for (x = 0; x < (unsigned)abs(pitch); x++)
         sum = sum * 33 + data[x];
   return sum;
}

static bool lendrec_push_video(void *data, const struct record_video_data *v)
{
   (void)data;
   if (!v->is_dupe && v->data)
      lendrec_copied++;
   return true;
}

static bool lendrec_push_video_lend(void *data,
      const struct record_video_data *v,
      const struct record_video_lease *lease)
{
   (void)data;
   if (lendrec_count == LENDREC_HELD)
      return false;
   lendrec_held[lendrec_count].lease = *lease;
   lendrec_held[lendrec_count].data  = (const uint8_t*)v->data;
   lendrec_held[lendrec_count].pitch = v->pitch;
   lendrec_held[lendrec_count].sum   = lendrec_sum(
         (const uint8_t*)v->data, v->pitch);
   lendrec_count++;
   return true;
}

static const record_driver_t lendrec_driver = {
   NULL, NULL, lendrec_push_video, reclane_push_audio, NULL, "lendrec",
   NULL, NULL, lendrec_push_video_lend
};

/* The picture itself, as a recorder that is lent it has it and as one
 * that is not: the same one, whichever way its rows and bytes lie */
static uint8_t *lendpic_rows;
static unsigned lendpic_dims, lendpic_taken, lendpic_lent;

static bool lendpic_push_video(void *data, const struct record_video_data *v)
{
   unsigned x, y;
   uint8_t *out = lendpic_rows;
   (void)data;
   if (v->is_dupe || !v->data || v->dims != lendpic_dims)
      return true;
   for (y = 0; y < VIDEO_SCALE_H(v->dims); y++)
   {
      const uint8_t *in = (const uint8_t*)v->data + (ptrdiff_t)y * v->pitch;
      for (x = 0; x < VIDEO_SCALE_W(v->dims); x++, in += 4)
      {
         *out++ = in[v->rgba ? 2 : 0];
         *out++ = in[1];
         *out++ = in[v->rgba ? 0 : 2];
      }
   }
   lendpic_taken++;
   return true;
}

static bool lendpic_push_video_lend(void *data,
      const struct record_video_data *v,
      const struct record_video_lease *lease)
{
   lendpic_push_video(data, v);
   lendpic_lent++;
   lease->done(lease->owner, lease->slot);
   return true;
}

static const record_driver_t lendpic_copied = {
   NULL, NULL, lendpic_push_video, reclane_push_audio, NULL, "copied",
   NULL, NULL, NULL
};

static const record_driver_t lendpic_lending = {
   NULL, NULL, lendpic_push_video, reclane_push_audio, NULL, "lent",
   NULL, NULL, lendpic_push_video_lend
};

static void record_lend_picture(bool threaded)
{
   struct video_viewport vp;
   recording_state_t saved;
   size_t saved_size, bytes, i, wrong = 0, lit = 0;
   int turn;
   uint8_t *rows                  = NULL;
   uint8_t *saved_buf;
   video_driver_state_t *video_st = video_state_get_ptr();
   recording_state_t *rec_st      = recording_state_get_ptr();
   dylib_t lib                    = runloop_state_get_ptr()->lib_handle;
   void (*freeze)(unsigned)       = lib
      ? (void (*)(unsigned))dylib_proc(lib, "harness_core_freeze") : NULL;
   if (!freeze)
      return;
   set_threaded_via_setting(threaded);
   freeze(1234);
   run_frames(6);
   if (threaded)
      video_thread_wait_idle();
   memset(&vp, 0, sizeof(vp));
   video_driver_get_viewport_info(&vp);
   bytes        = VIDEO_SCALE_AREA(vp.dims) * 3;
   lendpic_dims = vp.dims;
   lendpic_lent = 0;
   if (!(rows = (uint8_t*)calloc(2, bytes)))
      return;
   saved        = *rec_st;
   saved_size   = video_st->record_gpu_size;
   saved_buf    = video_st->record_gpu_buffer;
   for (turn = 0; turn < 2; turn++)
   {
      lendpic_rows              = rows + turn * bytes;
      lendpic_taken             = 0;
      rec_st->driver            = turn ? &lendpic_lending : &lendpic_copied;
      rec_st->gpu_dims          = vp.dims;
      rec_st->gpu_bgrx          = true;
      rec_st->enable            = true;
      video_st->record_gpu_size = VIDEO_SCALE_AREA(vp.dims) * 4;
      video_st->record_gpu_buffer = NULL;
      run_frames(1);
      rec_st->data              = (void*)rec_st->driver;
      for (i = 0; i < 64 && lendpic_taken < 4; i++)
      {
         run_frames(1);
         if (threaded)
            video_thread_wait_idle();
      }
      CHECK(lendpic_taken >= 4, "record lend lane: picture %d: %u frames",
            turn, lendpic_taken);
      *rec_st                   = saved;
      video_st->record_gpu_size = saved_size;
      if (threaded)
         video_thread_record_stop(video_st->data);
      run_frames(3);
      if (threaded)
         video_thread_wait_idle();
      free(video_st->record_gpu_buffer);
      video_st->record_gpu_buffer = saved_buf;
   }
   /* The upper half: a message of an earlier lane's may be fading below */
   for (i = 0; i < bytes / 2; i++)
   {
      if (rows[i] != rows[i + bytes])
         wrong++;
      if (rows[i])
         lit++;
   }
   CHECK((lendpic_lent || !threaded) && lit && !wrong,
         "record lend lane: %u frames lent, %u of %u bytes not as copied",
         lendpic_lent, (unsigned)wrong, (unsigned)(bytes / 2));
   free(rows);
   freeze(0);
}

static void lendrec_give_back(const char *when)
{
   unsigned i;
   for (i = 0; i < lendrec_count; i++)
   {
      CHECK(lendrec_sum(lendrec_held[i].data, lendrec_held[i].pitch)
            == lendrec_held[i].sum,
            "record lend lane: lent frame %u was written over (%s)", i, when);
      lendrec_held[i].lease.done(lendrec_held[i].lease.owner,
            lendrec_held[i].lease.slot);
   }
   lendrec_count = 0;
}

static void lane_record_lend(void)
{
   struct video_viewport vp;
   unsigned i, most               = 0;
   unsigned had                   = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   recording_state_t *rec_st      = recording_state_get_ptr();
   dylib_t lib                    = runloop_state_get_ptr()->lib_handle;
   void (*stamp)(unsigned)        = lib
      ? (void (*)(unsigned))dylib_proc(lib, "harness_core_stamp") : NULL;
   recording_state_t saved;
   size_t saved_size;

   set_threaded_via_setting(true);
   run_frames(4);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   if (!video_thread_record_has_reader(video_st->data))
   {
      fprintf(stderr, "[skip] record lend lane: no recording reader\n");
      return;
   }
   record_lend_picture(false);
   record_lend_picture(true);
   /* Each frame another picture */
   if (stamp)
      stamp(1);
   run_frames(3);
   memset(&vp, 0, sizeof(vp));
   video_driver_get_viewport_info(&vp);
   saved                     = *rec_st;
   saved_size                = video_st->record_gpu_size;
   lendrec_rows              = VIDEO_SCALE_H(vp.dims);
   lendrec_count             = lendrec_copied = 0;
   rec_st->driver            = &lendrec_driver;
   rec_st->gpu_dims          = vp.dims;
   rec_st->gpu_bgrx          = true;
   rec_st->enable            = true;
   video_st->record_gpu_size = VIDEO_SCALE_AREA(vp.dims) * 4;
   rec_st->data              = (void*)&lendrec_driver;

#ifdef HAVE_GFX_INSTRUMENT
   gfx_instrument_reset();
#endif
   for (i = 0; i < 90 && !lendrec_copied; i++)
   {
      run_frames(1);
      video_thread_wait_idle();
   }
#ifdef HAVE_GFX_INSTRUMENT
   if (getenv("HARNESS_REQUIRE_RECORD_HOST"))
      CHECK(gfx_instrument_get(GFX_INSTR_RECORD_HOST_LEND) >= 3,
            "record lend lane: the driver did not lend its own memory");
#endif
   most = lendrec_count;
   CHECK(most == 3 && lendrec_copied,
         "record lend lane: %u frames held, %u copied", most, lendrec_copied);
   run_frames(6);
   lendrec_give_back("drawing on");
   /* What came back is lent again */
   for (i = 0; i < 30 && lendrec_count < 2; i++)
   {
      run_frames(1);
      video_thread_wait_idle();
   }
   CHECK(lendrec_count == 2, "record lend lane: %u frames lent again",
         lendrec_count);
   *rec_st                   = saved;
   video_st->record_gpu_size = saved_size;
   video_thread_record_stop(video_st->data);
   run_frames(6);
   /* The wrapper goes with two of its frames held */
   set_threaded_via_setting(false);
   run_frames(4);
   lendrec_give_back("the wrapper gone");
   if (stamp)
      stamp(0);
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] record lend lane\n");
}

/* A recording stopped while a frame that reads it back is drawing:
 * the stop hands the buffers back to be freed once no frame names
 * them, and does not wait for the frame */
static const video_driver_t *rstop_inner;
static video_driver_t        rstop_driver;
static retro_atomic_int_t    rstop_hold;
static retro_atomic_int_t    rstop_held;

static bool rstop_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   if (retro_atomic_load_acquire_int(&rstop_hold))
   {
      retro_time_t until = cpu_features_get_time_usec() + 1000000;
      retro_atomic_store_release_int(&rstop_held, 1);
      while (     retro_atomic_load_acquire_int(&rstop_hold)
            &&  cpu_features_get_time_usec() < until) { }
   }
   if (video_info->recording_gpu) return true;
   return rstop_inner->frame(data, frame, dims, frame_count,
         pitch, msg, video_info);
}

static void record_stop_in_flight(void)
{
   struct video_viewport vp;
   video_driver_state_t *video_st = video_state_get_ptr();
   recording_state_t    *rec_st   = recording_state_get_ptr();
   recording_state_t saved;
   size_t saved_size = video_st->record_gpu_size;
   uint8_t *saved_buf;
   uint8_t *buf;
   thread_video_t *thr;
   retro_time_t took;
   size_t   area;
   unsigned i;

   set_threaded_via_setting(true);
   run_frames(4);
   expect_wrapper(true, "record stop lane");
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   video_thread_wait_idle();
   memset(&vp, 0, sizeof(vp));
   video_driver_get_viewport_info(&vp);
   area = VIDEO_SCALE_AREA(vp.dims);
   if (!area || !(buf = (uint8_t*)malloc(area * 4)))
      return;

   saved                       = *rec_st;
   saved_buf                   = video_st->record_gpu_buffer;
   reclane_pushes              = 0;
   reclane_rows                = VIDEO_SCALE_H(vp.dims);
   rec_st->driver              = &reclane_driver;
   rec_st->gpu_dims            = vp.dims;
   rec_st->gpu_bgrx            = true;
   rec_st->enable              = true;
   video_st->record_gpu_size   = area * 4;
   video_st->record_gpu_buffer = buf;
   rec_st->data                = (void*)&reclane_driver;
   for (i = 0; i < 32 && !reclane_pushes; i++)
      run_frames(1);

   thr                 = (thread_video_t*)video_st->data;
   rstop_inner        = thr->driver;
   rstop_driver       = *thr->driver;
   rstop_driver.frame = rstop_frame;
   set_driver(thr, &rstop_driver);
   retro_atomic_store_release_int(&rstop_held, 0);
   retro_atomic_store_release_int(&rstop_hold, 1);
   /* A recorded frame drawing, then the recording stopped */
   run_frames(1);
   for (i = 0; i < 1000 && !retro_atomic_load_acquire_int(&rstop_held); i++)
      retro_sleep(1);
   took = cpu_features_get_time_usec();
   recording_deinit();
   took = cpu_features_get_time_usec() - took;
   retro_atomic_store_release_int(&rstop_hold, 0);
   video_thread_wait_idle();
   set_driver(thr, rstop_inner);
   run_frames(4);

   CHECK(retro_atomic_load_acquire_int(&rstop_held),
         "record stop lane: no recorded frame was in flight");
   CHECK(took < 200000,
         "record stop lane: the stop waited %lld us for the frame",
         (long long)took);
   CHECK(!rec_st->data && !video_st->record_gpu_buffer && !video_st->record_gpu_size,
         "record stop lane: the recording is still open");

   /* recording_deinit() freed buf as the recording's buffer */
   *rec_st                     = saved;
   video_st->record_gpu_size   = saved_size;
   video_st->record_gpu_buffer = saved_buf;
}

static void record_gpu_stop_in_flight(void)
{
   video_driver_state_t *video = video_state_get_ptr();
   thread_video_t *thr;
   video_frame_info_t info;
   uint32_t pixels[64] = {0};
   unsigned i, had = failures;
   bool was_menu = menu_is_up();
   bool was_threaded = video_driver_thread_wrapper_active();
   set_threaded_via_setting(true);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   video_thread_wait_idle();
   thr = (thread_video_t*)video->data;
   rstop_inner = thr->driver;
   rstop_driver = *thr->driver;
   rstop_driver.frame = rstop_frame;
   set_driver(thr, &rstop_driver);
   memset(&info, 0, sizeof(info));
   video_driver_build_info(&info);
   info.threaded_display_pacing = false;
   info.input_driver_nonblock_state = true;
   info.recording_gpu = &rstop_driver;
   retro_atomic_store_release_int(&rstop_held, 0);
   retro_atomic_store_release_int(&rstop_hold, 1);
   harness_frame_stamp(&info);
   video->current_video->frame(video->data, pixels, VIDEO_SCALE_PACK(8, 8),
         0, 32, NULL, &info);
   for (i = 0; i < 1000 && !retro_atomic_load_acquire_int(&rstop_held); i++)
      retro_sleep(1);
   CHECK(retro_atomic_load_acquire_int(&rstop_held), "GPU lease: no drawing frame");
   CHECK(video_thread_record_gpu_in_flight(thr, &rstop_driver),
         "GPU lease: drawing frame was missed (state %d, slots %p/%p, want %p)",
         retro_atomic_load_acquire_int(&thr->frame.state),
         thr->frame.slot[0].video_info.recording_gpu,
         thr->frame.slot[1].video_info.recording_gpu, (void*)&rstop_driver);
   info.recording_gpu = &rstop_hold;
   harness_frame_stamp(&info);
   video->current_video->frame(video->data, pixels, VIDEO_SCALE_PACK(8, 8),
         1, 32, NULL, &info);
   CHECK(video_thread_record_gpu_in_flight(thr, &rstop_hold),
         "GPU lease: queued frame was missed");
   CHECK(!video_thread_record_gpu_in_flight(thr, &rstop_held)
         && !video_thread_record_gpu_in_flight(thr, NULL),
         "GPU lease: unrelated recorder matched");
   retro_atomic_store_release_int(&rstop_hold, 0);
   video_thread_wait_idle();
   CHECK(!video_thread_record_gpu_in_flight(thr, &rstop_driver)
         && !video_thread_record_gpu_in_flight(thr, &rstop_hold),
         "GPU lease: stale idle slot retained recorder");
   set_driver(thr, rstop_inner);
   set_threaded_via_setting(was_threaded);
   if (was_menu != menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] GPU recording frame leases (drawing, queued, idle)\n");
}

/* A GPU recording's frames, in the order they were shown: the core stamps
 * its run into each, eight stripes for its low bits, and every third is a
 * dupe, which shows the one before it again, with the statistics over
 * some. A driver that reads a frame
 * some frames after it was shown leaves none out, and gives none twice,
 * a device reset or a screenshot in between included. */
#define RECSEQ_RUNS 90
static unsigned recseq_dims, recseq_pushes, recseq_bad, recseq_last;
static int      recseq_step;

static bool recseq_push_video(void *data,
      const struct record_video_data *v)
{
   unsigned i, x, y, got = 0;
   unsigned width  = VIDEO_SCALE_W(recseq_dims);
   unsigned height = VIDEO_SCALE_H(recseq_dims);
   (void)data;
   if (v->is_dupe || !v->data)
      return true;
   /* What most of a stripe is: there may be text over it */
   for (i = 0; i < 8; i++)
   {
      unsigned lit = 0, all = 0;
      for (y = 0; y < height; y += 8)
      {
         const uint8_t *row = (const uint8_t*)v->data
            + (ptrdiff_t)y * v->pitch;
         for (x = width * i / 8 + 2; x < width * (i + 1) / 8 - 2; x += 4, all++)
            if (row[(size_t)x * 4] > 127)
               lit++;
      }
      if (lit * 2 > all)
         got |= 1u << i;
   }
   /* From one to the next: 1 for a new run, 0 for its dupe, then 2 */
   if (recseq_pushes++)
   {
      int step = (int)((got - recseq_last) & 0xff);
      if (     (recseq_step >= 0 && step != (recseq_step == 1 ? 0
                  : recseq_step == 0 ? 2 : 1))
            || step > 2)
         if (++recseq_bad < 6)
            fprintf(stderr, "record order lane: frame %u is %d runs on, "
                  "after %d\n", recseq_pushes, step, recseq_step);
      recseq_step = step;
   }
   recseq_last = got;
   return true;
}

static const record_driver_t recseq_driver = {
   NULL, NULL, recseq_push_video, reclane_push_audio, NULL, "recseq", NULL, NULL
};

/* The same, of frames read where they lie. Each is held until the second
 * one after it comes, and is as it was when it goes back; for a while
 * they are all held, and the rest has to come by copy. */
static struct
{
   struct record_video_lease lease;
   const uint8_t *data;
   uint32_t sum;
   int pitch;
} recseq_held[RECSEQ_RUNS];
static unsigned recseq_lent, recseq_back, recseq_copied, recseq_changed;
static bool     recseq_hold;

static uint32_t recseq_sum(const uint8_t *data, int pitch)
{
   unsigned x, y;
   uint32_t sum = 5381;
   for (y = 0; y < VIDEO_SCALE_H(recseq_dims); y++, data += pitch)
      for (x = 0; x < VIDEO_SCALE_W(recseq_dims) * 4; x++)
         sum = sum * 33 + data[x];
   return sum;
}

static void recseq_give_back(unsigned keep)
{
   for (; recseq_back + keep < recseq_lent; recseq_back++)
   {
      if (recseq_sum(recseq_held[recseq_back].data,
               recseq_held[recseq_back].pitch) != recseq_held[recseq_back].sum)
         recseq_changed++;
      recseq_held[recseq_back].lease.done(recseq_held[recseq_back].lease.owner,
            recseq_held[recseq_back].lease.slot);
   }
}

static bool recseq_push_video_lend(void *data,
      const struct record_video_data *v,
      const struct record_video_lease *lease)
{
   recseq_push_video(data, v);
   recseq_held[recseq_lent].lease = *lease;
   recseq_held[recseq_lent].data  = (const uint8_t*)v->data;
   recseq_held[recseq_lent].pitch = v->pitch;
   recseq_held[recseq_lent].sum   = recseq_sum((const uint8_t*)v->data,
         v->pitch);
   recseq_lent++;
   if (!recseq_hold)
      recseq_give_back(1);
   return true;
}

static bool recseq_push_video_copy(void *data,
      const struct record_video_data *v)
{
   if (!v->is_dupe && v->data)
      recseq_copied++;
   if (!recseq_hold)
      recseq_give_back(1);
   return recseq_push_video(data, v);
}

static const record_driver_t recseq_lend_driver = {
   NULL, NULL, recseq_push_video_copy, reclane_push_audio, NULL, "recseqlend",
   NULL, NULL, recseq_push_video_lend
};

static void record_order_once(bool lend)
{
   struct video_viewport vp;
   unsigned i, had                = failures;
   settings_t *settings           = config_get_ptr();
   bool saved_stats               = settings->bools.video_statistics_show;
   video_driver_state_t *video_st = video_state_get_ptr();
   recording_state_t *rec_st      = recording_state_get_ptr();
   dylib_t lib                    = runloop_state_get_ptr()->lib_handle;
   void (*stamp)(unsigned)        = lib
      ? (void (*)(unsigned))dylib_proc(lib, "harness_core_stamp") : NULL;
   recording_state_t saved;
   size_t saved_size;
   uint8_t *saved_buf;
   uint8_t *buf;
   size_t area;

   CHECK(stamp != NULL, "record order lane: harness core lacks harness_core_stamp");
   if (!stamp)
      return;
   set_threaded_via_setting(false);
   run_frames(4);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   stamp(1);
   run_frames(3);
   memset(&vp, 0, sizeof(vp));
   video_driver_get_viewport_info(&vp);
   area = VIDEO_SCALE_AREA(vp.dims);
   if (!area || !(buf = (uint8_t*)malloc(area * 4)))
      return;
   saved                       = *rec_st;
   saved_size                  = video_st->record_gpu_size;
   saved_buf                   = video_st->record_gpu_buffer;
   recseq_dims                 = vp.dims;
   recseq_pushes               = recseq_bad = 0;
   recseq_step                 = -1;
   recseq_lent                 = recseq_back = 0;
   recseq_copied               = recseq_changed = 0;
   rec_st->driver              = lend ? &recseq_lend_driver : &recseq_driver;
   rec_st->gpu_dims            = vp.dims;
   rec_st->gpu_bgrx            = true;
   rec_st->enable              = true;
   video_st->record_gpu_size   = area * 4;
   video_st->record_gpu_buffer = buf;
   /* The driver hears of the recording a frame ahead of its first read */
   run_frames(1);
   rec_st->data                = (void*)rec_st->driver;
   for (i = 0; i < RECSEQ_RUNS; i++)
   {
      if (i == RECSEQ_RUNS / 3 || i == 2 * RECSEQ_RUNS / 3)
         video_st->current_video->set_nonblock_state(video_st->data,
               i == RECSEQ_RUNS / 3, false, 1);
      /* Comes and goes on a dupe as well as on a frame */
      settings->bools.video_statistics_show = i % 20 >= 10 && i % 20 < 17;
      recseq_hold = i >= 20 && i < 28;
      run_frames(1);
      /* A screenshot's redraw is not a frame of the recording's, and
       * takes none from it */
      if (     (i == RECSEQ_RUNS / 2 || i == RECSEQ_RUNS / 2 + 10)
            && video_st->poke && video_st->poke->read_viewport_begin)
      {
         video_readback_t rb;
         memset(&rb, 0, sizeof(rb));
         if (video_st->poke->read_viewport_begin(video_st->data,
                  &rb, false))
            rb.release(rb.handle);
         else
            CHECK(false, "record order lane: no screenshot");
      }
   }
   *rec_st                     = saved;
   video_st->record_gpu_size   = saved_size;
   video_st->record_gpu_buffer = saved_buf;
   free(buf);
   recseq_give_back(0);
   stamp(0);
   settings->bools.video_statistics_show = saved_stats;
   run_frames(4);
   fprintf(stderr, "[baseline] record order lane: %u of %u frames, %u wrong,"
         " %u lent\n", recseq_pushes, RECSEQ_RUNS, recseq_bad, recseq_lent);
   CHECK(!recseq_changed, "record order lane: %u lent frames were written over",
         recseq_changed);
   if (recseq_lent)
      CHECK(recseq_copied, "record order lane: all lent while all were held");
#ifdef HAVE_GFX_INSTRUMENT
   if (lend && getenv("HARNESS_REQUIRE_RECORD_HOST"))
      CHECK(recseq_lent > RECSEQ_RUNS / 2,
            "record order lane: only %u frames lent", recseq_lent);
#endif
   CHECK(recseq_pushes + 6 >= RECSEQ_RUNS,
         "record order lane: only %u of %u frames came", recseq_pushes,
         RECSEQ_RUNS);
   CHECK(!recseq_bad, "record order lane: %u frames out of order",
         recseq_bad);
   if (failures == had)
      fprintf(stderr, "[pass] record order lane%s\n", lend ? " (lent)" : "");
}

static void lane_record_order(void)
{
   record_order_once(false);
   record_order_once(true);
}

static void lane_record_format(void)
{
   unsigned had = failures;

   record_format_once(false);
   record_format_once(true);
   record_stop_in_flight();
   set_threaded_via_setting(false);
   run_frames(2);

   if (failures == had)
      fprintf(stderr, "[pass] gpu record format lane (and a stop in flight)\n");
}

/* ------------------------------------------------------------------ */
/* Lane: a core's 0RGB1555 and XRGB2101010 frames, converted          */
/*   A driver gets 0RGB1555 frames as RGB565 and XRGB2101010 ones     */
/*   narrowed to XRGB8888, converted on the main thread without the   */
/*   wrapper and on the video thread with it. Either way every pixel  */
/*   of the frame's first row must be the converted core pixel, at   */
/*   the converted format's pitch.                                    */
/* ------------------------------------------------------------------ */

#define PIXLANE_W     320
#define PIXLANE_FROZE 0x1234u

static video_driver_t      pixlane_driver;
static const video_driver_t *pixlane_inner;
static uint32_t            pixlane_row[PIXLANE_W];
static unsigned            pixlane_pitch;
static unsigned            pixlane_dims;
/* Frames captured; stored with release after the row */
static retro_atomic_int_t  pixlane_frames;
static bool                pixlane_wide; /* the row is 32-bit */
static unsigned            pixlane_lend_mode;
static unsigned            pixlane_lend_calls;
static unsigned            pixlane_lend_bad;
static union
{
   uint16_t narrow[(PIXLANE_W + 8) * 240];
   uint32_t wide[(PIXLANE_W + 8) * 240];
} pixlane_lend_pixels;

static void *pixlane_lend_buffer(void)
{
   return pixlane_wide ? (void*)pixlane_lend_pixels.wide
      : (void*)pixlane_lend_pixels.narrow;
}

static unsigned pixlane_seed(void)
{
   return pixlane_wide ? 0xd5a5b6c7u : PIXLANE_FROZE;
}

static bool pixlane_lend(void *data, struct retro_framebuffer *fb)
{
   (void)data;
   pixlane_lend_calls++;
   if (     fb->access_flags != RETRO_MEMORY_ACCESS_WRITE
         || !retro_atomic_load_acquire_size(
               &video_state_get_ptr()->frame_cache_keeper))
      pixlane_lend_bad++;
   memset(&pixlane_lend_pixels, 0x5a, sizeof(pixlane_lend_pixels));
   fb->data         = pixlane_lend_buffer();
   fb->pitch        = (PIXLANE_W + 8) * (pixlane_wide ? 4u : 2u);
   fb->format       = pixlane_wide
      ? RETRO_PIXEL_FORMAT_XRGB8888 : RETRO_PIXEL_FORMAT_RGB565;
   fb->memory_flags = 0; /* Write-only loans need not be cached. */
   switch (pixlane_lend_mode)
   {
      case 2: return false;
      case 3: fb->format = pixlane_wide
                 ? RETRO_PIXEL_FORMAT_XRGB2101010
                 : RETRO_PIXEL_FORMAT_XRGB8888; break;
      case 4: fb->pitch = (PIXLANE_W - 1) * (pixlane_wide ? 4u : 2u); break;
      case 5: fb->pitch++; break;
      case 6: fb->data = (uint8_t*)fb->data + 1; break;
      case 7: fb->pitch = (size_t)INT_MAX + 1; break;
      case 8: fb->width++; break;
      default: break;
   }
   return true;
}

static bool pixlane_frame(void *data, const void *frame, unsigned dims,
      uint64_t frame_count, unsigned pitch, const char *msg,
      video_frame_info_t *video_info)
{
   if (frame && VIDEO_SCALE_W(dims) == PIXLANE_W)
   {
      unsigned x;
      if (pixlane_lend_mode)
      {
         bool lent = pixlane_lend_mode == 1;
         if (     (frame == pixlane_lend_buffer()) != lent
               || (retro_atomic_load_acquire_size(
                     &video_state_get_ptr()->frame_cache_keeper) != 0) != lent)
            pixlane_lend_bad++;
         if (lent)
         {
            unsigned y;
            for (y = 0; y < VIDEO_SCALE_H(dims); y++)
               for (x = 0; x < PIXLANE_W + 8; x++)
               {
                  unsigned at = y * (PIXLANE_W + 8) + x;
                  uint32_t want = pixlane_wide ? 0x5a5a5a5au : 0x5a5au;
                  uint32_t got = pixlane_wide ? pixlane_lend_pixels.wide[at]
                     : pixlane_lend_pixels.narrow[at];
                  if (x < PIXLANE_W)
                  {
                     uint32_t v = pixlane_seed() + y * PIXLANE_W + x;
                     if (pixlane_wide)
                        want = 0xff000000u
                           | ((v >> 22) & 0xff) << 16
                           | ((v >> 12) & 0xff) << 8
                           | ((v >> 2) & 0xff);
                     else
                     {
                        uint16_t src = (uint16_t)v, out;
                        conv_0rgb1555_rgb565(&out, &src, 1, 1, 2, 2);
                        want = out;
                     }
                  }
                  if (got != want)
                     pixlane_lend_bad++;
               }
         }
      }
      for (x = 0; x < PIXLANE_W; x++)
         pixlane_row[x] = pixlane_wide
            ? ((const uint32_t*)frame)[x]
            : ((const uint16_t*)frame)[x];
      pixlane_pitch = pitch;
      pixlane_dims  = dims;
      retro_atomic_inc_int(&pixlane_frames);
   }
   return pixlane_inner->frame(data, frame, dims, frame_count, pitch, msg,
         video_info);
}

static unsigned pixlane_skip_recorded;
static unsigned pixlane_skip_bad;

static bool pixlane_skip_record(void *data, const struct record_video_data *v)
{
   unsigned x, y;
   unsigned bpp = pixlane_wide ? 4 : 2;
   (void)data;
   pixlane_skip_recorded++;
   if (     !v->data || v->is_dupe || v->dims != VIDEO_SCALE_PACK(PIXLANE_W, 240)
         || v->pitch != (int)(PIXLANE_W * bpp))
   {
      pixlane_skip_bad++;
      return true;
   }
   for (y = 0; y < 240; y++)
      for (x = 0; x < PIXLANE_W; x++)
      {
         unsigned at = y * PIXLANE_W + x;
         uint32_t pixel = pixlane_wide ? ((const uint32_t*)v->data)[at]
            : ((const uint16_t*)v->data)[at];
         if (pixel != (pixlane_wide ? 0xffff0000u : 0xf800u))
            pixlane_skip_bad++;
      }
   return true;
}

static const record_driver_t pixlane_skip_recorder = {
   NULL, NULL, pixlane_skip_record, NULL, NULL, "conversion-skip", NULL, NULL
};

static void pixlane_skip_cache(void *userdata, const void *data,
      unsigned dims, size_t pitch)
{
   bool *ok = (bool*)userdata;
   *ok = data == pixlane_lend_buffer()
      && dims == VIDEO_SCALE_PACK(PIXLANE_W, 240)
      && pitch == PIXLANE_W * (pixlane_wide ? 4u : 2u);
}

static void pixlane_skip_conversion(bool threaded)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   recording_state_t *rec = recording_state_get_ptr();
   input_driver_state_t *input = input_state_get_ptr();
   settings_t *settings = config_get_ptr();
   recording_state_t saved_rec = *rec;
   const video_poke_interface_t *saved_poke = video_st->poke;
   video_poke_interface_t poke;
   unsigned lend_calls;
   bool saved_skip = settings->bools.fastforward_frameskip;
   unsigned saved_nonblock = input->flags & INP_FLAG_NONBLOCKING;
   unsigned ff_mask = VIDEO_FLAG_FF_DECIDED | VIDEO_FLAG_FF_SKIP_FRAME
      | VIDEO_FLAG_FF_FRAME_OWED;
   unsigned saved_ff = video_st->main_flags & ff_mask;
   unsigned bpp = pixlane_wide ? 4 : 2;
   size_t bytes = PIXLANE_W * 240 * bpp;
   uint8_t *scratch = pixlane_wide ? (uint8_t*)video_st->pix10_convert_buf
      : (uint8_t*)video_st->scaler_ptr->scaler_out;
   uint64_t swaps;
   size_t i;
   bool cache_ok = false;

   CHECK(scratch && !rec->data && !video_st->record_gpu_buffer,
         "conversion skip: missing scratch or recorder already active");
   if (!scratch || rec->data || video_st->record_gpu_buffer)
      return;
   for (i = 0; i < PIXLANE_W * 240; i++)
      if (pixlane_wide)
         pixlane_lend_pixels.wide[i] = 0x3ff00000u;
      else
         pixlane_lend_pixels.narrow[i] = 0x7c00u;
   input->flags |= INP_FLAG_NONBLOCKING;
   settings->bools.fastforward_frameskip = true;
   video_st->main_flags = (video_st->main_flags & ~ff_mask) | VIDEO_FLAG_FF_DECIDED;
   video_driver_frame(pixlane_lend_buffer(), PIXLANE_W, 240, PIXLANE_W * bpp);
   if (threaded)
      video_thread_wait_idle();
   swaps = video_st->swap_count;
   memset(&poke, 0, sizeof(poke));
   if (saved_poke)
      poke = *saved_poke;
   poke.get_current_software_framebuffer = pixlane_lend;
   video_st->poke = &poke;
   lend_calls = pixlane_lend_calls;
   memset(scratch, 0xa5, bytes);
   video_st->main_flags |= VIDEO_FLAG_FF_DECIDED | VIDEO_FLAG_FF_SKIP_FRAME;
   video_driver_frame(pixlane_lend_buffer(), PIXLANE_W, 240, PIXLANE_W * bpp);
   for (i = 0; i < bytes && scratch[i] == 0xa5; i++) { }
   CHECK(i == bytes, "conversion skip (%u-bit): discarded frame converted", bpp * 8);
   CHECK(video_st->swap_count == swaps, "conversion skip: discarded frame presented");
   if (threaded)
      CHECK(!((thread_video_t*)video_st->data)->convert_next[0],
            "conversion skip: discarded frame staged worker conversion");
   video_driver_cached_frame_read(&cache_ok, pixlane_skip_cache);
   CHECK(cache_ok, "conversion skip: raw cached frame not updated");

   rec->driver = &pixlane_skip_recorder;
   rec->data   = (void*)&pixlane_skip_recorder;
   rec->enable = false;
   pixlane_skip_recorded = pixlane_skip_bad = 0;
   video_st->main_flags |= VIDEO_FLAG_FF_DECIDED | VIDEO_FLAG_FF_SKIP_FRAME;
   video_driver_frame(pixlane_lend_buffer(), PIXLANE_W, 240, PIXLANE_W * bpp);
   CHECK(pixlane_skip_recorded == 1 && !pixlane_skip_bad,
         "conversion skip: recorder lost converted pixels (%u pushes, %u errors)",
         pixlane_skip_recorded, pixlane_skip_bad);
   CHECK(video_st->swap_count == swaps, "conversion skip: recorded drop presented");

   *rec = saved_rec;
   video_st->main_flags = (video_st->main_flags & ~ff_mask) | VIDEO_FLAG_FF_DECIDED;
   video_driver_cached_frame();
   if (threaded)
      video_thread_wait_idle();
   CHECK(pixlane_lend_calls == lend_calls,
         "conversion skip: dropped, recorded or replayed frame requested a loan");
   video_st->poke = saved_poke;
   settings->bools.fastforward_frameskip = saved_skip;
   input->flags = (input->flags & ~INP_FLAG_NONBLOCKING) | saved_nonblock;
   video_st->main_flags = (video_st->main_flags & ~ff_mask) | saved_ff;
}

static void pixlane_once(unsigned fmt, bool threaded, unsigned lend_mode)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   dylib_t lib = runloop_state_get_ptr()->lib_handle;
   bool (*set_format)(unsigned) = lib
      ? (bool (*)(unsigned))dylib_proc(lib, "harness_core_set_format") : NULL;
   void (*freeze)(unsigned) = lib
      ? (void (*)(unsigned))dylib_proc(lib, "harness_core_freeze") : NULL;
   const char *name = fmt == RETRO_PIXEL_FORMAT_0RGB1555
      ? "0RGB1555" : "XRGB2101010";
   const char *mode = threaded ? "threaded" : "unthreaded";
   int flags        = DRIVER_VIDEO_MASK;
   unsigned i, bad;
   video_poke_interface_t poke;
   const video_poke_interface_t *saved_poke = NULL;
   uint8_t *scratch = NULL;
   size_t scratch_bytes = 0;

   CHECK(set_format && freeze, "harness core lacks the format exports");
   if (!set_format || !freeze)
      return;
   CHECK(set_format(fmt), "pixel format lane: %s refused", name);

   /* The converters are made with the driver */
   set_threaded_via_setting(threaded);
   command_event(CMD_EVENT_REINIT, &flags);
   run_frames(4);
   expect_wrapper(threaded, "pixel format lane");
   if (threaded)
      video_thread_wait_idle();

   pixlane_wide = fmt == RETRO_PIXEL_FORMAT_XRGB2101010;
   pixlane_lend_mode  = lend_mode;
   pixlane_lend_calls = 0;
   pixlane_lend_bad   = 0;
   if (lend_mode == 1)
   {
      scratch = pixlane_wide ? (uint8_t*)video_st->pix10_convert_buf
         : (uint8_t*)video_st->scaler_ptr->scaler_out;
      scratch_bytes = PIXLANE_W * 240 * (pixlane_wide ? 4u : 2u);
      memset(scratch, 0xa5, scratch_bytes);
   }
   retro_atomic_store_release_int(&pixlane_frames, 0);
   if (threaded)
   {
      thread_video_t *thr = (thread_video_t*)video_st->data;
      pixlane_inner        = thr->driver;
      pixlane_driver       = *thr->driver;
      pixlane_driver.frame = pixlane_frame;
      set_driver(thr, &pixlane_driver);
      if (lend_mode)
      {
         saved_poke = thr->poke;
         memset(&poke, 0, sizeof(poke));
         if (saved_poke)
            poke = *saved_poke;
         poke.get_current_software_framebuffer = pixlane_lend;
         set_poke(thr, &poke);
      }
   }
   else
   {
      pixlane_inner          = video_st->current_video;
      pixlane_driver         = *video_st->current_video;
      pixlane_driver.frame   = pixlane_frame;
      video_st->current_video = &pixlane_driver;
      if (lend_mode)
      {
         saved_poke = video_st->poke;
         memset(&poke, 0, sizeof(poke));
         if (saved_poke)
            poke = *saved_poke;
         poke.get_current_software_framebuffer = pixlane_lend;
         video_st->poke = &poke;
      }
   }

   freeze(pixlane_seed());
   for (i = 0; i < 64
         && retro_atomic_load_acquire_int(&pixlane_frames) < 2; i++)
   {
      run_frames(1);
      if (threaded)
         video_thread_wait_idle();
   }
   freeze(0);

   if (threaded)
   {
      if (lend_mode)
         set_poke((thread_video_t*)video_st->data, saved_poke);
      set_driver((thread_video_t*)video_st->data, pixlane_inner);
   }
   else
   {
      if (lend_mode)
         video_st->poke = saved_poke;
      video_st->current_video = (video_driver_t*)pixlane_inner;
   }

   CHECK(retro_atomic_load_acquire_int(&pixlane_frames) >= 2,
         "pixel format lane (%s, %s): no frame reached the driver", name,
         mode);
   if (retro_atomic_load_acquire_int(&pixlane_frames) >= 2)
   {
      for (bad = 0, i = 0; i < PIXLANE_W; i++)
      {
         uint32_t v = pixlane_seed() + i;
         uint32_t want;
         if (pixlane_wide)
            want = 0xff000000u
                 | ((v >> 22) & 0xff) << 16
                 | ((v >> 12) & 0xff) << 8
                 | ((v >>  2) & 0xff);
         else
         {
            uint16_t src = (uint16_t)v, out;
            conv_0rgb1555_rgb565(&out, &src, 1, 1, 2, 2);
            want = out;
         }
         if (pixlane_row[i] != want)
            bad++;
      }
      CHECK(!bad, "pixel format lane (%s, %s): %u of %u pixels not "
            "converted (first %08x, dims %ux%u)", name, mode, bad, PIXLANE_W,
            (unsigned)pixlane_row[0], VIDEO_SCALE_W(pixlane_dims),
            VIDEO_SCALE_H(pixlane_dims));
      CHECK(pixlane_pitch == (PIXLANE_W + (lend_mode == 1 ? 8 : 0))
               * (pixlane_wide ? 4u : 2u),
            "pixel format lane (%s, %s): pitch %u", name, mode,
            pixlane_pitch);
   }
   if (lend_mode)
   {
      CHECK(pixlane_lend_calls >= 2 && !pixlane_lend_bad,
            "conversion lend %u: calls %u, errors %u", lend_mode,
            pixlane_lend_calls, pixlane_lend_bad);
      CHECK(!retro_atomic_load_acquire_size(&video_st->frame_cache_keeper),
            "conversion lend %u retained the cached-frame keeper", lend_mode);
   }
   if (scratch)
   {
      size_t at;
      for (at = 0; at < scratch_bytes && scratch[at] == 0xa5; at++) { }
      CHECK(at == scratch_bytes, "conversion loan (%s, %s) wrote scratch", name, mode);
   }
   pixlane_lend_mode = 0;
   if (!lend_mode)
      pixlane_skip_conversion(threaded);
}

static void lane_pixel_format(void)
{
   unsigned had = failures;
   dylib_t lib  = runloop_state_get_ptr()->lib_handle;
   bool (*set_format)(unsigned) = lib
      ? (bool (*)(unsigned))dylib_proc(lib, "harness_core_set_format") : NULL;
   bool menu_was_up = menu_is_up();
   int flags        = DRIVER_VIDEO_MASK;
   enum retro_pixel_format was = video_state_get_ptr()->pix_fmt;
   unsigned lend_mode;

   if (menu_was_up)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   pixlane_once(RETRO_PIXEL_FORMAT_0RGB1555,    false, 0);
   pixlane_once(RETRO_PIXEL_FORMAT_0RGB1555,    true, 0);
   pixlane_once(RETRO_PIXEL_FORMAT_XRGB2101010, false, 0);
   pixlane_once(RETRO_PIXEL_FORMAT_XRGB2101010, true, 0);
   for (lend_mode = 1; lend_mode <= 8; lend_mode++)
   {
      pixlane_once(RETRO_PIXEL_FORMAT_0RGB1555, true, lend_mode);
      pixlane_once(RETRO_PIXEL_FORMAT_XRGB2101010, true, lend_mode);
      pixlane_once(RETRO_PIXEL_FORMAT_0RGB1555, false, lend_mode);
      pixlane_once(RETRO_PIXEL_FORMAT_XRGB2101010, false, lend_mode);
   }

   /* Back to the core's own format, the driver made for it */
   if (set_format)
      set_format((unsigned)was);
   set_threaded_via_setting(false);
   command_event(CMD_EVENT_REINIT, &flags);
   run_frames(2);
   if (menu_was_up)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);

   if (failures == had)
      fprintf(stderr, "[pass] pixel format lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: the wrapper reads back in the recording's own format         */
/*   A driver whose poke has record_read is read back on the video    */
/*   thread, and a GPU recording opened for 32-bit frames gets them   */
/*   from that read as B,G,R,X, in the row order the driver wrote -   */
/*   never as BGR24 widened on the main thread. A BGR24 recording     */
/*   gets BGR24, bottom row first.                                    */
/* ------------------------------------------------------------------ */

#define RECREAD_W 64
#define RECREAD_H 48

static video_driver_t                recread_driver;
static const video_driver_t         *recread_inner;
static video_poke_interface_t        recread_poke;
static retro_atomic_int_t            recread_bgrx_reads;
static retro_atomic_int_t            recread_bgr24_reads;

static void recread_viewport_info(void *data, struct video_viewport *vp)
{
   (void)data;
   vp->pos       = VIDEO_POS_PACK(0, 0);
   vp->dims      = VIDEO_SCALE_PACK(RECREAD_W, RECREAD_H);
   vp->full_dims = vp->dims;
}

/* B = x, G = the row from the top, R = 0x5a: B,G,R,X top row first, or
 * BGR24 bottom row first. */
static bool recread_read(void *data, uint8_t *buffer, bool bgrx,
      bool *bottom_up)
{
   unsigned x, y;
   (void)data;
   for (y = 0; y < RECREAD_H; y++)
      for (x = 0; x < RECREAD_W; x++)
      {
         if (bgrx)
         {
            uint8_t *p = buffer + ((size_t)y * RECREAD_W + x) * 4;
            p[0] = (uint8_t)x;
            p[1] = (uint8_t)y;
            p[2] = 0x5a;
            p[3] = 0xff;
         }
         else
         {
            uint8_t *p = buffer
               + ((size_t)(RECREAD_H - 1 - y) * RECREAD_W + x) * 3;
            p[0] = (uint8_t)x;
            p[1] = (uint8_t)y;
            p[2] = 0x5a;
         }
      }
   *bottom_up = !bgrx;
   retro_atomic_inc_int(bgrx ? &recread_bgrx_reads : &recread_bgr24_reads);
   return true;
}

static void recread_get_poke(void *data, const video_poke_interface_t **iface)
{
   const video_poke_interface_t *inner = NULL;
   if (recread_inner->poke_interface)
      recread_inner->poke_interface(data, &inner);
   if (inner)
      recread_poke = *inner;
   else
      memset(&recread_poke, 0, sizeof(recread_poke));
   recread_poke.record_read = recread_read;
   *iface                   = &recread_poke;
}

static int            recread_pitch;
static unsigned       recread_pushes;
static unsigned       recread_bad;

static bool recread_push_video(void *data,
      const struct record_video_data *v)
{
   unsigned x, y;
   unsigned bpp;
   (void)data;
   if (v->is_dupe || !v->data)
      return true;
   recread_pushes++;
   recread_pitch = v->pitch;
   bpp           = (unsigned)((v->pitch < 0 ? -v->pitch : v->pitch)
         / RECREAD_W);
   /* Every pixel, walked with the pitch the encoder is handed */
   for (y = 0; y < RECREAD_H; y++)
      for (x = 0; x < RECREAD_W; x++)
      {
         const uint8_t *p = (const uint8_t*)v->data
            + (ptrdiff_t)y * v->pitch + (ptrdiff_t)x * bpp;
         if (p[0] != (uint8_t)x || p[1] != (uint8_t)y || p[2] != 0x5a)
            recread_bad++;
      }
   return true;
}

static const record_driver_t recread_rec_driver = {
   NULL, NULL, recread_push_video, reclane_push_audio, NULL, "recread", NULL, NULL
};

static void record_reader_once(thread_video_t *thr, bool bgrx)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   recording_state_t    *rec_st   = recording_state_get_ptr();
   const char *mode               = bgrx ? "BGRX" : "BGR24";
   size_t      size               = (size_t)RECREAD_W * RECREAD_H * (bgrx ? 4 : 3);
   recording_state_t saved;
   size_t saved_size = video_st->record_gpu_size;
   uint8_t *saved_buf;
   unsigned i;

   retro_atomic_store_release_int(&recread_bgrx_reads, 0);
   retro_atomic_store_release_int(&recread_bgr24_reads, 0);
   recread_pushes = 0;
   recread_bad    = 0;

   saved                       = *rec_st;
   saved_buf                   = video_st->record_gpu_buffer;
   rec_st->driver              = &recread_rec_driver;
   rec_st->gpu_dims            = VIDEO_SCALE_PACK(RECREAD_W, RECREAD_H);
   rec_st->gpu_bgrx            = bgrx;
   rec_st->enable              = true;
   video_st->record_gpu_size   = size;
   video_st->record_gpu_buffer = NULL;
   rec_st->data                = (void*)&recread_rec_driver;

   /* The wrapper's readback starts a few frames behind */
   for (i = 0; i < 64 && !recread_pushes; i++)
      run_frames(1);

   rec_st->data                = NULL;
   video_thread_wait_idle();
   video_thread_record_stop(thr);
   CHECK(!video_st->record_gpu_buffer,
         "record reader lane (%s): allocated an unused fallback frame", mode);
   free(video_st->record_gpu_buffer);
   *rec_st                     = saved;
   video_st->record_gpu_size   = saved_size;
   video_st->record_gpu_buffer = saved_buf;

   CHECK(recread_pushes > 0, "record reader lane (%s): no frame recorded",
         mode);
   if (recread_pushes)
   {
      int pitch = bgrx ? RECREAD_W * 4 : -(RECREAD_W * 3);
      CHECK(recread_pitch == pitch,
            "record reader lane (%s): rows of %d bytes, not %d", mode,
            recread_pitch, pitch);
      CHECK(!recread_bad,
            "record reader lane (%s): %u pixels not as the driver read "
            "them", mode, recread_bad);
   }
   CHECK(retro_atomic_load_acquire_int(bgrx
            ? &recread_bgr24_reads : &recread_bgrx_reads) == 0,
         "record reader lane (%s): the driver was asked for the other "
         "format", mode);
}

static void lane_record_reader(void)
{
   unsigned had = failures;
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr;
   bool menu_was_up;

   set_threaded_via_setting(true);
   run_frames(4);
   expect_wrapper(true, "record reader lane");
   /* Frames the core makes are recorded; the menu's dupes are not */
   if ((menu_was_up = menu_is_up()))
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   if (!(thr = (thread_video_t*)video_st->data))
      return;

   CHECK(!video_thread_record_has_reader(thr) || real_driver(),
         "record reader lane: the null driver reports a reader");

   video_thread_wait_idle();
   recread_inner                 = thr->driver;
   recread_driver                = *thr->driver;
   recread_driver.viewport_info  = recread_viewport_info;
   recread_driver.poke_interface = recread_get_poke;
   set_driver(thr, &recread_driver);
   set_poke_from(thr, &recread_driver);

   CHECK(video_thread_record_has_reader(thr),
         "record reader lane: a poke with record_read is not a reader");
   record_reader_once(thr, true);
   record_reader_once(thr, false);

   set_driver(thr, recread_inner);
   set_poke_from(thr, recread_inner);
   run_frames(2);
   if (menu_was_up)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   set_threaded_via_setting(false);
   run_frames(2);

   if (failures == had)
      fprintf(stderr, "[pass] gpu record reader lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: Record Game Only keeps the on-screen messages out            */
/*   A GPU recording's read (read_viewport_bgrx) with Record Game     */
/*   Only on takes the core's image before anything is drawn over it. */
/*   With the content paused, so the image holds still, a message is  */
/*   put on screen: an ordinary read must change with it - else there */
/*   is nothing for the lane to keep out - and a game-only read must  */
/*   not. The SDL drivers read back the core's frame alone whatever   */
/*   the setting, so there only the game-only read is held to it.     */
/* ------------------------------------------------------------------ */

static bool game_only_read(uint8_t *buf, bool game_only)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   const char *driver             = getenv("HARNESS_VIDEO_DRIVER");
   bool bottom_up                 = true;
   config_get_ptr()->bools.video_record_game_only = game_only;
   /* A driver that reads a frame some frames after it was drawn: one from
    * after the setting, for the frames before it are read first */
   if (driver && (!strcmp(driver, "metal") || !strcmp(driver, "gl1")))
   {
      unsigned i, got = 0;
      for (i = 0; i < 64 && got < 8; i++)
      {
         run_frames(1);
         got += video_st->current_video->read_viewport_bgrx(video_st->data,
               buf, false, &bottom_up);
      }
      return got == 8;
   }
   return video_st->current_video->read_viewport_bgrx(video_st->data, buf,
         false, &bottom_up);
}

static void lane_record_game_only(bool full_read_has_ui)
{
   struct video_viewport vp;
   unsigned had                   = failures;
   settings_t *settings           = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   recording_state_t *rec_st      = recording_state_get_ptr();
   dylib_t lib                    = runloop_state_get_ptr()->lib_handle;
   void (*freeze)(unsigned)       = lib
      ? (void (*)(unsigned))dylib_proc(lib, "harness_core_freeze") : NULL;
   bool saved_game_only           = settings->bools.video_record_game_only;
   bool saved_enable              = rec_st->enable;
   static const char msg[]        = "RECORD GAME ONLY LANE MESSAGE";
   uint8_t *buf                   = NULL;
   size_t len;
   bool ok;

   CHECK(freeze != NULL, "game-only lane: harness core lacks harness_core_freeze");
   if (!freeze)
      return;
   set_threaded_via_setting(false);
   run_frames(4);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   CHECK(!menu_is_up(), "game-only lane: menu still up");
   if (!video_st->current_video->read_viewport_bgrx)
   {
      fprintf(stderr, "[skip] game-only lane (no 32-bit readback)\n");
      return;
   }
   /* Base-size frames only: the dupe of an oversize frame drops the
    * cached frame, and the paused redraws then have no core image */
   freeze(1);
   run_frames(2);
   command_event(CMD_EVENT_PAUSE, NULL);
   run_frames(2);

   memset(&vp, 0, sizeof(vp));
   video_driver_get_viewport_info(&vp);
   len = VIDEO_SCALE_AREA(vp.dims) * 4;
   CHECK(len > 0, "game-only lane: no viewport");
   if (len && (buf = (uint8_t*)malloc(len * 4)))
   {
      uint8_t *g0 = buf, *n0 = buf + len, *g1 = buf + 2 * len,
              *n1 = buf + 3 * len;
      size_t saved_size = video_st->record_gpu_size;
      /* Metal and GL1 capture only when a GPU recording has a frame size. */
      video_st->record_gpu_size = len;
      rec_st->enable = true;
      ok             = game_only_read(g0, true) && game_only_read(n0, false);
      runloop_msg_queue_push(msg, sizeof(msg) - 1, 1, 600, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      run_frames(30);
      ok             = ok && game_only_read(g1, true) && game_only_read(n1, false);
      video_st->record_gpu_size = saved_size;
      rec_st->enable = saved_enable;
      settings->bools.video_record_game_only = saved_game_only;

      CHECK(ok, "game-only lane: a read failed");
      if (ok)
      {
         if (full_read_has_ui)
            CHECK(memcmp(n0, n1, len) != 0,
                  "game-only lane: the message never reached an ordinary read,"
                  " so there is nothing to keep out");
         CHECK(memcmp(g0, g1, len) == 0,
               "game-only lane: a game-only read holds the message");
      }
      free(buf);
   }

   command_event(CMD_EVENT_UNPAUSE, NULL);
   freeze(0);
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] record game only lane\n");
}

/* A screenshot whose frame is still with the GPU when it is asked for: the
 * task waits for it, encodes it out of the memory it is lent, rows of any
 * pitch, and lets go of it once. */
#define SBLANE_W     64
#define SBLANE_H     40
#define SBLANE_PITCH 300
static uint8_t sblane_px[SBLANE_PITCH * SBLANE_H];
static uintptr_t sblane_asker;
static unsigned sblane_begun, sblane_waited, sblane_released, sblane_told;
static bool sblane_fails, sblane_wait_on_asker, sblane_told_ok;
static bool sblane_hdr, sblane_hdr_asked;
/* It has a poll(), as one that only a thread with GL's context may touch:
 * that and release() are the asker's, and its rows run upwards */
static bool sblane_polled, sblane_astray;
static unsigned sblane_polls;

static bool sblane_poll(void *handle, bool block)
{
   if (sthread_get_current_thread_id() != sblane_asker)
      sblane_astray = true;
   sblane_polls++;
   return block || sblane_polls >= 3;
}

static const void *sblane_wait(void *handle, ptrdiff_t *pitch)
{
   sblane_waited++;
   if (sthread_get_current_thread_id() == sblane_asker)
      sblane_wait_on_asker = true;
   if (sblane_polled && sblane_polls < 3)
      sblane_astray = true;
   *pitch = SBLANE_PITCH;
   if (sblane_fails)
      return NULL;
   if (sblane_polled)
   {
      *pitch = -SBLANE_PITCH;
      return (const uint8_t*)handle + SBLANE_PITCH * (SBLANE_H - 1);
   }
   return handle;
}

/* Dark above, bright below */
static bool sblane_wait_hdr(void *handle, uint16_t *rgb,
      struct rpng_hdr_metadata *meta)
{
   unsigned i;
   ptrdiff_t pitch;
   if (!sblane_wait(handle, &pitch))
      return false;
   for (i = 0; i < SBLANE_W * SBLANE_H * 3; i++)
      rgb[i] = i < SBLANE_W * SBLANE_H * 3 / 2 ? 0x1111 : 0xA5C3;
   memset(meta, 0, sizeof(*meta));
   meta->colour_primaries      = 9;
   meta->transfer_function     = 16;
   meta->video_full_range_flag = 1;
   return true;
}

static void sblane_release(void *handle)
{
   if (handle == sblane_px)
      sblane_released++;
   if (     sblane_polled
         && sthread_get_current_thread_id() != sblane_asker)
      sblane_astray = true;
}

static bool sblane_begin(void *data, video_readback_t *rb, bool hdr)
{
   (void)data;
   sblane_hdr_asked = hdr;
   rb->handle   = sblane_px;
   rb->poll     = sblane_polled ? sblane_poll : NULL;
   rb->wait     = sblane_hdr ? NULL : sblane_wait;
   rb->wait_hdr = sblane_hdr ? sblane_wait_hdr : NULL;
   rb->release  = sblane_release;
   rb->dims     = VIDEO_SCALE_PACK(SBLANE_W, SBLANE_H);
   sblane_begun++;
   return true;
}

static void sblane_done(retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   (void)task;
   (void)task_data;
   (void)user_data;
   sblane_told_ok = !error;
   sblane_told++;
}

static void screenshot_begin_once(bool fails, bool hdr)
{
   char path[PATH_MAX_LENGTH];
   struct texture_image image;
   unsigned x, y, i, asked, bad = 0;
   snprintf(path, sizeof(path), "%s/shot.png", harness_dir);
   filestream_delete(path);
   sblane_fails = fails;
   sblane_hdr   = hdr;
   sblane_begun = sblane_waited = sblane_released = sblane_told = 0;
   sblane_wait_on_asker = sblane_astray = false;
   sblane_polls = 0;
   CHECK(take_screenshot_notify(NULL, path, false, false, true, true, false,
            sblane_done, NULL), "screenshot lane: refused");
   asked = sblane_begun;
   for (i = 0; i < 600 && !sblane_told; i++)
   {
      run_frames(1);
      task_queue_check();
      if (!sblane_told)
         retro_sleep(1);
   }
   run_frames(4);
   CHECK(asked == 1 && sblane_told == 1 && sblane_waited == 1
         && sblane_released == 1 && !sblane_wait_on_asker,
         "screenshot lane: begun %u, told %u, waited %u%s, released %u",
         asked, sblane_told, sblane_waited,
         sblane_wait_on_asker ? " on the asking thread" : "",
         sblane_released);
   CHECK(!sblane_astray, "screenshot lane: a polled read was touched too "
         "early, or on the wrong thread");
   CHECK(sblane_hdr_asked, "screenshot lane: an HDR frame was not welcome");
   CHECK(sblane_told_ok == !fails, "screenshot lane: said it %s",
         sblane_told_ok ? "worked" : "failed");
   memset(&image, 0, sizeof(image));
   image.supports_rgba = false;
   if (fails)
      CHECK(!path_is_valid(path), "screenshot lane: a failed read left a file");
   else if (!image_texture_load(&image, path))
      CHECK(false, "screenshot lane: no picture at %s", path);
   else
   {
      CHECK(image.width == SBLANE_W && image.height == SBLANE_H,
            "screenshot lane: %ux%u", image.width, image.height);
      if (hdr)
      {
         /* 16 bits a channel, the right way up */
         uint8_t head[26] = {0};
         RFILE *file      = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE);
         if (file)
         {
            filestream_read(file, head, sizeof(head));
            filestream_close(file);
         }
         CHECK(head[24] == 16 && head[25] == 2,
               "screenshot lane: an HDR frame became %u bits, type %u",
               head[24], head[25]);
         CHECK(image.width == SBLANE_W && image.height == SBLANE_H
               && (image.pixels[0] & 0xff)
                < (image.pixels[SBLANE_W * SBLANE_H - 1] & 0xff),
               "screenshot lane: an HDR frame is upside down");
      }
      else if (image.width == SBLANE_W && image.height == SBLANE_H)
         for (y = 0; y < SBLANE_H; y++)
            for (x = 0; x < SBLANE_W; x++)
            {
               const uint8_t *p = sblane_px + x * 4 + SBLANE_PITCH
                  * (sblane_polled ? SBLANE_H - 1 - y : y);
               if ((image.pixels[y * SBLANE_W + x] & 0xffffff)
                     != (uint32_t)(p[2] << 16 | p[1] << 8 | p[0]))
                  bad++;
            }
      CHECK(!bad, "screenshot lane: %u pixels are not the frame's", bad);
      image_texture_free(&image);
   }
   filestream_delete(path);
}

/* As the screenshot's poll task does, then as at the driver's end */
static void screenshot_poll(video_readback_t *rb)
{
   unsigned i;
   for (i = 0; rb->poll && !rb->poll(rb->handle, i > 200) && i < 400; i++)
      run_frames(1);
}

/* The driver's own, against what read_viewport gives of the same frame */
static void screenshot_begin_real(bool threaded)
{
   struct video_viewport vp;
   video_readback_t rb;
   ptrdiff_t pitch                = 0;
   unsigned x, y, w, h, bad       = 0;
   uint8_t *buf                   = NULL;
   const uint8_t *px              = NULL;
   video_driver_state_t *video_st = video_state_get_ptr();
   set_threaded_via_setting(threaded);
   run_frames(4);
   expect_wrapper(threaded, "screenshot lane");
   video_st = video_state_get_ptr();
   command_event(CMD_EVENT_PAUSE, NULL);
   run_frames(2);
   memset(&vp, 0, sizeof(vp));
   memset(&rb, 0, sizeof(rb));
   video_driver_get_viewport_info(&vp);
   w = VIDEO_SCALE_W(vp.dims);
   h = VIDEO_SCALE_H(vp.dims);
   if (     (buf = (uint8_t*)malloc((size_t)w * h * 3))
         && video_st->current_video->read_viewport(video_st->data, buf, false))
   {
      bool begun = video_st->poke->read_viewport_begin(video_st->data, &rb,
            false);
      CHECK(begun, "screenshot lane: the driver began no read");
      if (begun)
      {
         const char *drv = getenv("HARNESS_VIDEO_DRIVER");
         /* D3D9 resets its device for another present interval, which
          * no surface of the read may stand in the way of */
         if (drv && !strncmp(drv, "d3d9", 4))
         {
            video_st->current_video->set_nonblock_state(video_st->data,
                  true, false, 1);
            run_frames(2);
            video_st->current_video->set_nonblock_state(video_st->data,
                  false, false, 1);
         }
         /* It is not of the driver's frames any more */
         run_frames(4);
         screenshot_poll(&rb);
         px = (const uint8_t*)rb.wait(rb.handle, &pitch);
         CHECK(px && rb.dims == vp.dims, "screenshot lane: read %ux%u of %ux%u",
               VIDEO_SCALE_W(rb.dims), VIDEO_SCALE_H(rb.dims), w, h);
         if (px && rb.dims == vp.dims)
            for (y = 0; y < h; y++)
               for (x = 0; x < w; x++)
                  if (memcmp(px + (ptrdiff_t)y * pitch + x * 4,
                           buf + ((size_t)(h - 1 - y) * w + x) * 3, 3))
                     bad++;
         CHECK(!bad, "screenshot lane (%s): %u pixels differ from "
               "read_viewport's", threaded ? "threaded" : "unthreaded", bad);
         rb.release(rb.handle);
      }
   }
   else
      CHECK(false, "screenshot lane: read_viewport failed");
   free(buf);
   command_event(CMD_EVENT_UNPAUSE, NULL);
   run_frames(2);
}

/* An HDR frame that way, against what read_viewport_hdr gives of it */
static void screenshot_begin_hdr(bool threaded)
{
   struct video_viewport vp;
   video_readback_t rb;
   struct rpng_hdr_metadata meta[2];
   size_t row;
   unsigned y, h, bad             = 0;
   uint16_t *old_way              = NULL;
   uint16_t *rgb                  = NULL;
   video_driver_state_t *video_st = NULL;
   set_threaded_via_setting(threaded);
   run_frames(4);
   video_st = video_state_get_ptr();
   command_event(CMD_EVENT_PAUSE, NULL);
   run_frames(2);
   memset(&vp, 0, sizeof(vp));
   memset(&rb, 0, sizeof(rb));
   memset(meta, 0, sizeof(meta));
   video_driver_get_viewport_info(&vp);
   row     = (size_t)VIDEO_SCALE_W(vp.dims) * 3;
   h       = VIDEO_SCALE_H(vp.dims);
   old_way = (uint16_t*)malloc(row * h * 2);
   rgb     = (uint16_t*)malloc(row * h * 2);
   if (     old_way && rgb
         && video_st->current_video->read_viewport_hdr(video_st->data,
            old_way, false, &meta[0])
         && video_st->poke->read_viewport_begin(video_st->data, &rb, true))
   {
      run_frames(4);
      screenshot_poll(&rb);
      CHECK(rb.wait_hdr != NULL, "screenshot lane: an HDR frame came as SDR");
      if (rb.wait_hdr)
      {
         CHECK(rb.dims == vp.dims, "screenshot lane: HDR read %ux%u of %ux%u",
               VIDEO_SCALE_W(rb.dims), VIDEO_SCALE_H(rb.dims),
               VIDEO_SCALE_W(vp.dims), h);
         CHECK(rb.wait_hdr(rb.handle, rgb, &meta[1]),
               "screenshot lane: an HDR read failed");
         if (rb.dims == vp.dims)
            for (y = 0; y < h; y++)
               if (memcmp(rgb + y * row, old_way + (h - 1 - y) * row, row * 2))
                  bad++;
         CHECK(!bad, "screenshot lane (%s): %u HDR rows differ from "
               "read_viewport_hdr's", threaded ? "threaded" : "unthreaded",
               bad);
         CHECK(meta[1].colour_primaries == meta[0].colour_primaries
               && meta[1].max_cll == meta[0].max_cll
               && fabs(meta[1].max_fall - meta[0].max_fall) < 0.01
               && meta[1].max_luminance == meta[0].max_luminance
               && meta[1].max_cll > 0.0f,
               "screenshot lane: HDR metadata: primaries %u and %u, "
               "brightest %f and %f nits, on average %f and %f",
               meta[1].colour_primaries, meta[0].colour_primaries,
               meta[1].max_cll, meta[0].max_cll,
               meta[1].max_fall, meta[0].max_fall);
      }
      rb.release(rb.handle);
   }
   else
      CHECK(false, "screenshot lane: an HDR read failed");
   free(old_way);
   free(rgb);
   command_event(CMD_EVENT_UNPAUSE, NULL);
   run_frames(2);
}

/* The driver goes while screenshots of its frames are being encoded, or
 * held behind one that is: they are seen through first. */
static void screenshot_begin_reinit(bool threaded, bool tasks)
{
   char path[3][PATH_MAX_LENGTH];
   unsigned i;
   struct texture_image image;
   struct video_viewport vp;
   const char *mode = tasks ? "threaded tasks" : "unthreaded tasks";
   set_threaded_via_setting(threaded);
   run_frames(4);
   if (tasks)
      task_queue_set_threaded();
   else
      task_queue_unset_threaded();
   task_queue_check();
   memset(&vp, 0, sizeof(vp));
   video_driver_get_viewport_info(&vp);
   sblane_told = 0;
   for (i = 0; i < 3; i++)
   {
      snprintf(path[i], sizeof(path[i]), "%s/shot_%u.png", harness_dir, i);
      filestream_delete(path[i]);
      CHECK(take_screenshot_notify(NULL, path[i], false, false, true, true,
               false, sblane_done, NULL), "screenshot lane: %u refused", i);
   }
   set_threaded_via_setting(!threaded);
   for (i = 0; i < 2000 && sblane_told < 3; i++)
   {
      run_frames(1);
      task_queue_check();
      retro_sleep(1);
   }
   CHECK(sblane_told == 3, "screenshot lane (%s): %u of 3 came through a "
         "driver's end", mode, sblane_told);
   for (i = 0; i < 3; i++)
   {
      memset(&image, 0, sizeof(image));
      if (image_texture_load(&image, path[i]))
      {
         CHECK(image.width == VIDEO_SCALE_W(vp.dims)
               && image.height == VIDEO_SCALE_H(vp.dims),
               "screenshot lane (%s): %ux%u of %ux%u", mode, image.width,
               image.height, VIDEO_SCALE_W(vp.dims), VIDEO_SCALE_H(vp.dims));
         image_texture_free(&image);
      }
      else
         CHECK(false, "screenshot lane (%s): %u is no picture", mode, i);
      filestream_delete(path[i]);
   }
}

static void lane_screenshot_begin(void)
{
   static video_poke_interface_t poke;
   unsigned i, had                     = failures;
   settings_t *settings                = config_get_ptr();
   video_driver_state_t *video_st      = video_state_get_ptr();
   const video_poke_interface_t *saved = NULL;
   bool saved_gpu                      = settings->bools.video_gpu_screenshot;
   bool saved_tasks                    = task_queue_is_threaded();
   bool hdr                            = false;

   set_threaded_via_setting(false);
   run_frames(4);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   video_st = video_state_get_ptr();
   saved    = video_st->poke;
   if (!saved || !video_st->current_video->read_viewport)
   {
      fprintf(stderr, "[skip] screenshot lane (no readback)\n");
      return;
   }
   for (i = 0; i < sizeof(sblane_px); i++)
      sblane_px[i] = (uint8_t)(i * 7 + (i >> 8) * 13);
   poke                     = *saved;
   poke.read_viewport_begin = sblane_begin;
   video_st->poke           = &poke;
   settings->bools.video_gpu_screenshot = true;
   sblane_asker             = sthread_get_current_thread_id();
   task_queue_set_threaded();
   task_queue_check();
   CHECK(task_queue_is_threaded(), "screenshot lane: tasks have no thread");
   screenshot_begin_once(false, false);
   screenshot_begin_once(true, false);
   screenshot_begin_once(false, true);
   screenshot_begin_once(true, true);
   sblane_polled            = true;
   screenshot_begin_once(false, false);
   screenshot_begin_once(true, false);
   screenshot_begin_once(false, true);
   sblane_polled            = false;
   video_st->poke           = saved;

   if (saved->read_viewport_begin)
   {
      hdr = video_st->current_video->read_viewport_hdr
         && video_st->current_video->read_viewport_hdr(video_st->data, NULL,
               false, NULL);
      CHECK(hdr || !getenv("HARNESS_HDR_MODE"),
            "screenshot lane: the output is not in HDR");
      if (hdr)
      {
         screenshot_begin_hdr(false);
         screenshot_begin_hdr(true);
      }
      screenshot_begin_real(false);
      screenshot_begin_real(true);
      screenshot_begin_reinit(false, true);
      screenshot_begin_reinit(true, true);
      screenshot_begin_reinit(false, false);
      set_threaded_via_setting(false);
      run_frames(2);
   }
   if (saved_tasks)
      task_queue_set_threaded();
   else
      task_queue_unset_threaded();
   task_queue_check();
   settings->bools.video_gpu_screenshot = saved_gpu;
   if (failures == had)
      fprintf(stderr, "[pass] screenshot lane%s%s\n",
            saved->read_viewport_begin ? ", the driver's own too" : "",
            hdr ? ", and in HDR" : "");
}

static void lane_gpu_readback(void)
{
   unsigned had = failures;

   readback_once(false);
   readback_once(true);
   set_threaded_via_setting(false);
   run_frames(2);

   if (failures == had)
      fprintf(stderr, "[pass] gpu readback lane\n");
}

/* ------------------------------------------------------------------ */
/* Lane: a hardware core's image is not drawn from after it is gone   */
/*   A Vulkan hardware core hands the frontend an image of its own    */
/*   and destroys it in context_destroy. A staged content close keeps */
/*   the old drivers presenting dupes of the last frame until the new */
/*   session's are built, so unless the driver is made to let go of   */
/*   the image first, every one of those dupes samples a destroyed    */
/*   VkImageView: reported as a freeze and a fault inside the GPU     */
/*   driver on closing content with LRPS2 (libretro/ps2 #171).        */
/*   The same for a core that withdraws its image in mid-session with */
/*   set_image(NULL) and then destroys it: under the wrapper the      */
/*   withdrawal reached only the ring slot the core fills next, and   */
/*   the dupes that followed re-read the slot last presented.         */
/*                                                                    */
/*   Runs with the harness core in its hardware mode, which is a      */
/*   separate invocation (HARNESS_CORE_HW_VULKAN=1) with this lane    */
/*   alone: the other lanes are about software frames. Unthreaded the */
/*   proof is the run itself - the driver's pointer to the core's     */
/*   image goes into the unloaded core, and the validation layer sees */
/*   the destroyed view. Under the wrapper the ring's installs are    */
/*   also counted: none may name an image after the core destroyed    */
/*   it.                                                              */
/* ------------------------------------------------------------------ */

static video_poke_interface_t        hwlane_poke;
static const video_poke_interface_t *hwlane_inner_poke;
static retro_hw_context_reset_t      hwlane_core_destroy;
static retro_atomic_int_t hwlane_gone;          /* the core's image is destroyed */
static retro_atomic_int_t hwlane_installs;      /* installs that named an image */
static retro_atomic_int_t hwlane_installs_gone; /* ... after it was destroyed */

static bool hwlane_install(void *data, const void *image,
      const void *semaphores, unsigned num_semaphores,
      unsigned src_queue_family, const void *cmd, unsigned num_cmd)
{
   if (image)
   {
      retro_atomic_fetch_add_int(&hwlane_installs, 1);
      if (retro_atomic_load_acquire_int(&hwlane_gone))
         retro_atomic_fetch_add_int(&hwlane_installs_gone, 1);
   }
   return hwlane_inner_poke->hw_ring_install(data, image, semaphores,
         num_semaphores, src_queue_family, cmd, num_cmd);
}

/* In front of the core's context_destroy, to know when the image went. */
static void hwlane_context_destroy(void)
{
   hwlane_core_destroy();
   retro_atomic_store_release_int(&hwlane_gone, 1);
}

static unsigned hwlane_core_call(const char *name)
{
   dylib_t lib = runloop_state_get_ptr()->lib_handle;
   unsigned (*fn)(void) = lib
      ? (unsigned (*)(void))dylib_proc(lib, name) : NULL;
   return fn ? fn() : 0;
}

/* The frame loop as the frontend's main loop runs it: the staged close
 * and load are tasks. */
static void hwlane_pump(unsigned n)
{
   unsigned i;
   for (i = 0; i < n; i++)
   {
      runloop_iterate();
      task_queue_check();
   }
}

/* Counts the wrapper's installs from here on. The wrapper is idle
 * while its table is swapped. */
static bool hwlane_probe(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr            = (thread_video_t*)video_st->data;
   if (     !video_st->thread_wrapper_active
         || !thr || !thr->poke || !thr->poke->hw_ring_install)
      return false;
   video_thread_wait_idle();
   hwlane_inner_poke           = thr->poke;
   hwlane_poke                 = *thr->poke;
   hwlane_poke.hw_ring_install = hwlane_install;
   thr->poke                   = &hwlane_poke;
   return true;
}

/* Closes content from the menu, staged, and runs the frame loop until
 * the dummy core's drivers are up. Returns the frames the old drivers
 * presented after the core destroyed its image. */
static unsigned hwlane_close(const char *when)
{
   struct menu_state *menu_st     = menu_state_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned i;
   unsigned after = 0;

   if (!menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   hwlane_pump(2);
   CHECK(menu_is_up(), "%s: menu did not open", when);

   hwlane_core_destroy = video_st->hw_render.context_destroy;
   CHECK(hwlane_core_destroy != NULL, "%s: the core has no context_destroy", when);
   if (!hwlane_core_destroy)
      return 0;
   retro_atomic_store_release_int(&hwlane_gone, 0);
   retro_atomic_store_release_int(&hwlane_installs_gone, 0);
   video_st->hw_render.context_destroy = hwlane_context_destroy;

   menu_st->flags |= MENU_ST_FLAG_PENDING_CLOSE_CONTENT;
   hwlane_pump(1);
   CHECK(runloop_is_content_switching(),
         "%s: the close did not start a staged load", when);
   for (i = 0; i < 400 && runloop_is_content_switching(); i++)
   {
      if (retro_atomic_load_acquire_int(&hwlane_gone))
         after++;
      hwlane_pump(1);
   }
   CHECK(!runloop_is_content_switching(), "%s: the close did not finish", when);
   CHECK(retro_atomic_load_acquire_int(&hwlane_gone),
         "%s: the core's context_destroy never ran", when);
   CHECK(runloop_state_get_ptr()->current_core_type == CORE_TYPE_DUMMY,
         "%s: not on the dummy core after the close", when);
   /* The window the lane is about. If the close ever stops presenting
    * between the core's teardown and the new drivers, this lane no
    * longer tests anything and should say so. */
   CHECK(after >= 1,
         "%s: no frame presented between the core's teardown and the new drivers",
         when);
   hwlane_pump(5);
   return after;
}

static void lane_hw_image_lifetime(const char *core_path)
{
   unsigned had = failures;
   unsigned after_plain, after_wrapped;
   int before;
   unsigned i;

   if (!hwlane_core_call("harness_core_hw_active"))
   {
      CHECK(0, "hw image lifetime: the harness core is not a hardware core"
            " (needs the vulkan driver)");
      return;
   }

   /* Unthreaded: frames in game, then the close. */
   expect_wrapper(false, "hw unthreaded");
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   hwlane_pump(20);
   after_plain = hwlane_close("hw unthreaded close");

   /* The core again, under the wrapper this time. */
   CHECK(task_push_load_contentless_core_from_menu(core_path),
         "hw image lifetime: the core was not started again");
   for (i = 0; i < 400 && runloop_is_content_switching(); i++)
      hwlane_pump(1);
   CHECK(!runloop_is_content_switching(),
         "hw image lifetime: the core's restart did not finish");
   hwlane_pump(5);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   set_threaded_via_setting(true);
   hwlane_pump(20);
   expect_wrapper(true, "hw under the wrapper");
   CHECK(hwlane_core_call("harness_core_hw_active"),
         "hw image lifetime: the core did not come back as a hardware core");
   if (!hwlane_probe())
   {
      CHECK(0, "hw image lifetime: the wrapper has no hardware ring for this driver");
      return;
   }

   retro_atomic_store_release_int(&hwlane_gone, 0);
   retro_atomic_store_release_int(&hwlane_installs, 0);
   retro_atomic_store_release_int(&hwlane_installs_gone, 0);
   hwlane_pump(20);
   video_thread_wait_idle();
   before = retro_atomic_load_acquire_int(&hwlane_installs);
   CHECK(before > 0, "hw image lifetime: no hardware frame reached the driver");

   /* The core withdraws its image and destroys it; dupes follow. */
   CHECK(hwlane_core_call("harness_core_hw_withdraw"),
         "hw image lifetime: the core did not withdraw its image");
   retro_atomic_store_release_int(&hwlane_gone, 1);
   hwlane_pump(20);
   video_thread_wait_idle();
   CHECK(retro_atomic_load_acquire_int(&hwlane_installs_gone) == 0,
         "hw image lifetime: the core withdrew and destroyed its image, and"
         " the ring handed it to the driver %d more time(s)",
         retro_atomic_load_acquire_int(&hwlane_installs_gone));

   /* And presents again: the ring is not left deaf. */
   retro_atomic_store_release_int(&hwlane_gone, 0);
   before = retro_atomic_load_acquire_int(&hwlane_installs);
   CHECK(hwlane_core_call("harness_core_hw_restore"),
         "hw image lifetime: the core did not restore its image");
   hwlane_pump(20);
   video_thread_wait_idle();
   CHECK(retro_atomic_load_acquire_int(&hwlane_installs) > before,
         "hw image lifetime: no hardware frame reached the driver after the"
         " core presented again");

   /* The close, under the wrapper. */
   after_wrapped = hwlane_close("hw wrapped close");
   CHECK(retro_atomic_load_acquire_int(&hwlane_installs_gone) == 0,
         "hw image lifetime: the core destroyed its image at the close, and"
         " the ring handed it to the driver %d more time(s)",
         retro_atomic_load_acquire_int(&hwlane_installs_gone));

   set_threaded_via_setting(false);
   hwlane_pump(5);

   if (failures == had)
      fprintf(stderr, "[pass] hw image lifetime lane (%u + %u frames presented"
            " after the core's teardown)\n", after_plain, after_wrapped);
}

/* ------------------------------------------------------------------ */
/* Lane: a hardware core's own images, behind a semaphore per frame   */
/*   The harness core in its ring mode renders into an image per sync */
/*   index, which the video thread reads a frame or two later, behind */
/*   a semaphore per frame, and dupes every third: a dupe draws the   */
/*   last image again. Then, behind a present slower than a frame,    */
/*   with a software frame every third and then with hardware frames  */
/*   only, hardware frames the video thread never drew are replaced   */
/*   or taken back, and the core comes back to slots still queued.    */
/*   The core signals a slot's semaphore again on every other use and */
/*   recycles it on the rest, so the validation layer reports one the */
/*   frontend never waited, and one whose wait is still on the queue. */
/*   A slot queued twice behind one signal hangs the queue. The core  */
/*   must also keep running ahead of the slow present rather than     */
/*   wait for it, and never be handed the image the video thread is   */
/*   drawing from.                                                    */
/* ------------------------------------------------------------------ */

#define HWRING_FRAMES      600
#define HWRING_SLOW_FRAMES 120

static video_driver_t        hwring_driver;
static const video_driver_t *hwring_inner;
static unsigned              hwring_hw_drawn;
static unsigned              hwring_present_ms;
static video_poke_interface_t        hwring_poke;
static const video_poke_interface_t *hwring_inner_poke;
/* The core's image the ring installed for the next frame call (the
 * video thread's own), and the one inside the frame call now. */
static uint64_t              hwring_installed;
static retro_atomic_ptr_t    hwring_drawing;
/* Images the core cleared while the video thread was drawing them. */
static unsigned              hwring_overlaps;

static bool hwring_install(void *data, const void *image,
      const void *semaphores, unsigned num_semaphores,
      unsigned src_queue_family, const void *cmd, unsigned num_cmd)
{
   hwring_installed = 0;
#ifdef HAVE_VULKAN
   if (image)
      memcpy(&hwring_installed,
            &((const struct retro_vulkan_image*)image)->create_info.image,
            sizeof(VkImage));
#endif
   return hwring_inner_poke->hw_ring_install(data, image, semaphores,
         num_semaphores, src_queue_family, cmd, num_cmd);
}

static bool hwring_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   bool ret;
   if (frame == RETRO_HW_FRAME_BUFFER_VALID)
      hwring_hw_drawn++;
   retro_atomic_store_release_ptr(&hwring_drawing,
         (void*)(uintptr_t)hwring_installed);
   hwring_installed = 0;
   retro_sleep(hwring_present_ms);
   ret = hwring_inner->frame(data, frame, dims, frame_count,
         pitch, msg, video_info);
   retro_atomic_store_release_ptr(&hwring_drawing, NULL);
   return ret;
}

/* The core's thread, before it clears an image. */
static void hwring_on_clear(uint64_t image)
{
   if (     image
         && (void*)(uintptr_t)image
            == retro_atomic_load_acquire_ptr(&hwring_drawing))
      hwring_overlaps++;
}


#ifdef HAVE_TEMPORAL_UPSCALER
/* ------------------------------------------------------------------ */
/* Lane: the temporal upscaler's inputs ride with their frame.         */
/*   A core sets the upscaler's inputs for a frame, then pushes it;    */
/*   the driver takes them inside its frame call. Under the wrapper    */
/*   that call is on the video thread, frames later, by which time the */
/*   core has set the inputs of a newer frame, or they were taken for  */
/*   the one before: the driver then upscaled with the wrong jitter    */
/*   and motion, or showed the frame raw. Every hardware frame drawn   */
/*   must take exactly the inputs its own frame was pushed with.       */
/* ------------------------------------------------------------------ */

/* The inputs the core sets: one struct rewritten every frame, as a
 * core's is, jitter_x the serial of the image it is for */
static struct retro_hw_upscaler_inputs hwupsc_inputs;
static unsigned hwupsc_serial;
static struct { uint64_t image; unsigned serial; } hwupsc_images[16];
static unsigned hwupsc_drawn, hwupsc_wrong, hwupsc_missing;
static const struct retro_hw_render_upscaler_interface *hwupsc_iface;

static bool hwupsc_optimal(void *data, unsigned mode, unsigned out_dims,
      unsigned *render_dims, unsigned *min_dims, unsigned *max_dims)
{
   (void)data; (void)mode; (void)out_dims;
   (void)render_dims; (void)min_dims; (void)max_dims;
   return false;
}

/* The core's thread, before it clears the image it then hands over */
static void hwupsc_on_clear(uint64_t image)
{
   unsigned i;
   if (!image || !hwupsc_iface)
      return;
   hwupsc_serial++;
   for (i = 0; i < 16; i++)
      if (hwupsc_images[i].image == image || !hwupsc_images[i].image)
         break;
   if (i < 16)
   {
      hwupsc_images[i].image  = image;
      hwupsc_images[i].serial = hwupsc_serial;
   }
   memset(&hwupsc_inputs, 0, sizeof(hwupsc_inputs));
   hwupsc_inputs.jitter_x = (float)hwupsc_serial;
   hwupsc_iface->set_inputs(hwupsc_iface->handle, &hwupsc_inputs);
}

/* The video thread's frame call: a hardware frame takes its inputs.
 * The wait comes first, between the frame's claim and the driver's
 * take: the core pushes a frame or two more in it, with their inputs. */
static bool hwupsc_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   retro_sleep(hwring_present_ms);
   if (frame == RETRO_HW_FRAME_BUFFER_VALID)
   {
      const struct retro_hw_upscaler_inputs *in = video_upscaler_take_inputs();
      unsigned i, want = 0;
      for (i = 0; i < 16; i++)
         if (hwupsc_images[i].image == hwring_installed)
            want = hwupsc_images[i].serial;
      /* (a frame pushed before the hook was armed has no inputs to
       * take, rightly) */
      if (want)
      {
         hwupsc_drawn++;
         if (!in)
            hwupsc_missing++;
         else if ((unsigned)in->jitter_x != want)
            hwupsc_wrong++;
      }
   }
   hwring_installed = 0;
   return hwring_inner->frame(data, frame, dims, frame_count,
         pitch, msg, video_info);
}

static void lane_hw_ring_upscaler(void)
{
   dylib_t lib = runloop_state_get_ptr()->lib_handle;
   void (*ring)(int) = lib
      ? (void (*)(int))dylib_proc(lib, "harness_core_hw_ring") : NULL;
   void (*on_clear)(void (*)(uint64_t)) = lib
      ? (void (*)(void (*)(uint64_t)))dylib_proc(lib,
            "harness_core_hw_ring_on_clear") : NULL;
   video_upscaler_backend_t backend;
   thread_video_t *thr;

   if (!ring || !on_clear)
   {
      CHECK(0, "hw ring upscaler: the harness core has no ring mode");
      return;
   }
   set_threaded_via_setting(true);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   hwlane_pump(5);
   expect_wrapper(true, "hw ring upscaler");
   thr = (thread_video_t*)video_state_get_ptr()->data;
   if (!thr || !thr->frame.hw_ring)
   {
      CHECK(0, "hw ring upscaler: the wrapper has no hardware ring for this driver");
      set_threaded_via_setting(false);
      hwlane_pump(5);
      return;
   }

   /* (an upscaler session: the interface exists while one is attached) */
   backend.data    = NULL;
   backend.optimal = hwupsc_optimal;
   video_upscaler_attach(&backend);
   hwupsc_iface = video_upscaler_get_interface();
   CHECK(hwupsc_iface != NULL, "hw ring upscaler: the upscaler interface is handed out");
   memset(hwupsc_images, 0, sizeof(hwupsc_images));
   hwupsc_serial = hwupsc_drawn = hwupsc_wrong = hwupsc_missing = 0;

   hwring_inner        = thr->driver;
   hwring_driver       = *thr->driver;
   hwring_driver.frame = hwupsc_frame;
   hwring_present_ms   = 30;
   hwring_installed    = 0;
   set_driver(thr, &hwring_driver);
   hwring_inner_poke           = thr->poke;
   hwring_poke                 = *thr->poke;
   hwring_poke.hw_ring_install = hwring_install;
   set_poke(thr, &hwring_poke);
   on_clear(hwupsc_on_clear);
   ring(3);
   hwlane_pump(HWRING_SLOW_FRAMES);
   video_thread_wait_idle();
   ring(0);
   on_clear(NULL);
   set_poke(thr, hwring_inner_poke);
   set_driver(thr, hwring_inner);
   video_upscaler_take_inputs();
   video_upscaler_detach();
   hwupsc_iface = NULL;

   CHECK(hwupsc_drawn >= HWRING_SLOW_FRAMES / 12,
         "hw ring upscaler: %u hardware frames drawn behind a slow present:"
         " the lane proved nothing", hwupsc_drawn);
   CHECK(hwupsc_missing == 0,
         "hw ring upscaler: %u of %u hardware frames drawn took no upscaler"
         " inputs", hwupsc_missing, hwupsc_drawn);
   CHECK(hwupsc_wrong == 0,
         "hw ring upscaler: %u of %u hardware frames drawn took another"
         " frame's upscaler inputs", hwupsc_wrong, hwupsc_drawn);
   if (!hwupsc_missing && !hwupsc_wrong && hwupsc_drawn >= HWRING_SLOW_FRAMES / 12)
      fprintf(stderr, "[pass] hw ring upscaler: %u hardware frames each took"
            " their own upscaler inputs behind a slow present\n", hwupsc_drawn);
   set_threaded_via_setting(false);
   hwlane_pump(5);
}
#endif

#ifdef HAVE_VULKAN
/* The Vulkan context the driver is on now; the context driver's data
 * is replaced by a reinit, so it is fetched again after each. */
static vulkan_context_t *hwcached_context(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   if (!video_st->context_data || !video_st->current_video_context.get_context_data)
      return NULL;
   return (vulkan_context_t*)video_st->current_video_context.get_context_data(
         video_st->context_data);
}

#ifdef HAVE_WAYLAND
static uintptr_t vulkan_deferred_frame(void *data)
{
   static const uint32_t pixels[4] = {0};
   static video_frame_info_t info;
   video_driver_state_t *video_st = video_state_get_ptr();
   thread_video_t *thr = (thread_video_t*)data;
   const video_driver_t *driver = thr ? thr->driver : video_st->current_video;
   vulkan_context_t *ctx = hwcached_context();
   uint16_t flags;
   unsigned images;
   bool ret;

   if (!ctx)
      return 0;
   flags = ctx->flags;
   images = ctx->num_swapchain_images;
   /* Force the Wayland no-slot path without depending on fence timing. */
   ctx->flags |= VK_CTX_FLAG_FRAME_SLOT_PENDING;
   ctx->num_swapchain_images = 0;
   memset(&info, 0, sizeof(info));
   ret = driver->frame(thr ? thr->driver_data : video_st->data,
         pixels, VIDEO_SCALE_PACK(2, 2), 0, 8, NULL, &info);
   ctx->num_swapchain_images = images;
   ctx->flags = flags;
   return ret && info.frame_not_consumed;
}

static void lane_vulkan_deferred_frame(void)
{
   unsigned had = failures;
   set_threaded_via_setting(false);
   CHECK(vulkan_deferred_frame(NULL), "Vulkan no-slot frame reported consumption (direct)");
   set_threaded_via_setting(true);
   video_thread_wait_idle();
   CHECK(video_thread_run_blocking(vulkan_deferred_frame, video_state_get_ptr()->data),
         "Vulkan no-slot frame reported consumption (worker)");
   if (failures == had)
      fprintf(stderr, "[pass] Vulkan no-slot frame reports no consumption\n");
}
#endif
#endif

/* A core that caches its context has the instance reused on a reinit,
 * never re-probed: what the instance was created with must come back
 * with it. The ICD here may not offer the colorspace extension, so the
 * flag is set by hand before the reinit; the lane holds the carry-over,
 * not the probe. */
static void lane_hw_cached_context(void)
{
#ifdef HAVE_VULKAN
   unsigned had = failures;
   unsigned i;
   vulkan_context_t *ctx;

   if (!hwlane_core_call("harness_core_hw_cached"))
   {
      CHECK(0, "hw cached context: the harness core does not cache its context");
      return;
   }
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   hwlane_pump(5);
   CHECK(hwlane_core_call("harness_core_hw_active"),
         "hw cached context: the core has no image to hand over");
   ctx = hwcached_context();
   if (!ctx)
   {
      CHECK(0, "hw cached context: no Vulkan context data from the context driver");
      return;
   }
   for (i = 0; i < 3; i++)
   {
      int flags       = DRIVER_VIDEO_MASK | DRIVER_INPUT_MASK;
      unsigned resets = hwlane_core_call("harness_core_hw_resets");
      ctx->flags     |= VK_CTX_FLAG_HDR_SUPPORT;
      command_event(CMD_EVENT_REINIT, &flags);
      hwlane_pump(5);
      CHECK(hwlane_core_call("harness_core_hw_resets") == resets,
            "hw cached context: reinit %u called context_reset on a cached context", i + 1);
      ctx = hwcached_context();
      CHECK(ctx != NULL, "hw cached context: no context data after reinit %u", i + 1);
      if (!ctx)
         return;
      CHECK(ctx->flags & VK_CTX_FLAG_HDR_SUPPORT,
            "hw cached context: HDR support lost with the reused instance, reinit %u", i + 1);
      CHECK(hwlane_core_call("harness_core_hw_active"),
            "hw cached context: the core's image did not survive reinit %u", i + 1);
   }
   if (failures == had)
      fprintf(stderr, "[pass] hw cached context lane (HDR support kept over 3 reinits)\n");
#endif
}

#if defined(HAVE_VULKAN) && defined(HAVE_THREADS)
/* A thread of the core's own that submits under lock_queue, as Eden's
 * VulkanWorker and PPSSPP's render thread do: through the interface the
 * core holds, with the handle copied out of it once (keep_handle, as Eden
 * does) or read from it on every call. */
static struct
{
   const struct retro_hw_render_interface_vulkan *iface;
   void                                          *handle;
   PFN_vkQueueSubmit                              submit;
   bool                                           keep_handle;
   retro_atomic_int_t                             stop;
   retro_atomic_int_t                             pairs;
} hwqlock;

static void hwqlock_run(void *data)
{
   const struct retro_hw_render_interface_vulkan *vk = hwqlock.iface;
   (void)data;
   while (!retro_atomic_load_acquire_int(&hwqlock.stop))
   {
      vk->lock_queue(hwqlock.keep_handle ? hwqlock.handle : vk->handle);
      hwqlock.submit(vk->queue, 0, NULL, VK_NULL_HANDLE);
      vk->unlock_queue(hwqlock.keep_handle ? hwqlock.handle : vk->handle);
      retro_atomic_fetch_add_int(&hwqlock.pairs, 1);
      /* Paced, so the frontend's own queue use is not starved */
      retro_sleep(1);
   }
}

/* Frames until the core's thread has been through lock_queue again.
 * A thread that never is cannot be joined: the run ends there. */
static void hwqlock_moved(int since, const char *what, unsigned reinit)
{
   unsigned i;
   for (i = 0; i < 1000; i++)
   {
      if (retro_atomic_load_acquire_int(&hwqlock.pairs) != since)
         return;
      hwlane_pump(1);
   }
   fprintf(stderr, "FAIL hw cached queue lock (%s): the core's thread is"
         " stuck in lock_queue, %u reinit(s) in\n", what, reinit);
   fflush(stderr);
   abort();
}
#endif

/* A core that keeps its context goes on submitting from its own threads
 * through a video reinit it is not told of. Through either handle, and
 * unthreaded or under the wrapper, lock_queue must reach a live lock -
 * the same one before and after - and never the driver or the wrapper
 * the reinit freed. */
static void lane_hw_cached_queue_lock(void)
{
#if defined(HAVE_VULKAN) && defined(HAVE_THREADS)
   unsigned had = failures;
   unsigned pass;
   const struct retro_hw_render_interface_vulkan *(*held)(void);
   dylib_t lib = runloop_state_get_ptr()->lib_handle;

   held = lib ? (const struct retro_hw_render_interface_vulkan *(*)(void))
      dylib_proc(lib, "harness_core_hw_vk") : NULL;
   if (!held || !hwlane_core_call("harness_core_hw_cached"))
   {
      CHECK(0, "hw cached queue lock: the harness core does not cache its context");
      return;
   }
   for (pass = 0; pass < 4; pass++)
   {
      bool threaded         = pass >= 2;
      const char *how       = threaded ? "threaded" : "unthreaded";
      const char *handle    = (pass & 1) ? "read each call" : "copied";
      char what[64];
      slock_t *lock         = NULL;
      vulkan_context_t *ctx;
      sthread_t *t;
      unsigned i;

      if (video_state_get_ptr()->thread_wrapper_active != threaded)
         set_threaded_via_setting(threaded);
      if (menu_is_up())
         command_event(CMD_EVENT_MENU_TOGGLE, NULL);
      hwlane_pump(5);
      hwqlock.iface       = held();
      hwqlock.keep_handle = !(pass & 1);
      CHECK(hwqlock.iface != NULL, "hw cached queue lock (%s): the core holds no interface", how);
      if (!hwqlock.iface)
         break;
      hwqlock.handle = hwqlock.iface->handle;
      hwqlock.submit = (PFN_vkQueueSubmit)hwqlock.iface->get_device_proc_addr(
            hwqlock.iface->device, "vkQueueSubmit");
      ctx            = hwcached_context();
      if (ctx)
         lock = ctx->queue_lock;
      CHECK(lock != NULL, "hw cached queue lock (%s): no queue lock", how);
      retro_atomic_store_release_int(&hwqlock.stop, 0);
      retro_atomic_store_release_int(&hwqlock.pairs, 0);
      t = sthread_create(hwqlock_run, NULL);
      CHECK(t != NULL, "hw cached queue lock: could not start the core's thread");
      if (!t)
         break;
      snprintf(what, sizeof(what), "%s, handle %s", how, handle);
      hwqlock_moved(0, what, 0);
      for (i = 0; i < 3; i++)
      {
         int flags       = DRIVER_VIDEO_MASK | DRIVER_INPUT_MASK;
         unsigned resets = hwlane_core_call("harness_core_hw_resets");
         int since;
         command_event(CMD_EVENT_REINIT, &flags);
         since = retro_atomic_load_acquire_int(&hwqlock.pairs);
         hwqlock_moved(since, what, i + 1);
         CHECK(hwlane_core_call("harness_core_hw_resets") == resets,
               "hw cached queue lock (%s): reinit %u reset the core", how, i + 1);
         ctx = hwcached_context();
         CHECK(ctx && ctx->queue_lock == lock, "hw cached queue lock (%s): reinit %u"
               " changed the queue lock", how, i + 1);
      }
      retro_atomic_store_release_int(&hwqlock.stop, 1);
      sthread_join(t);
   }
   set_threaded_via_setting(false);
   hwlane_pump(5);
   if (failures == had)
      fprintf(stderr, "[pass] hw cached queue lock lane (a core thread under"
            " lock_queue through 3 reinits, copied and live handle,"
            " unthreaded and threaded)\n");
#endif
}

#ifdef HAVE_VULKAN
/* Prefixes extracted by build.sh from the shipping driver's structures. */
#include "vulkan_readback_types.h"

/* What Vulkan texture @id holds, as R,G,B,A bytes; direct video only,
 * the queue taken under its lock and waited idle - a test's readback */
static bool planar_vk_readback(uintptr_t id, unsigned w, unsigned h,
      uint32_t *out)
{
   const struct planar_vk_texture_head *tex =
         (const struct planar_vk_texture_head*)id;
   vulkan_context_t *ctx = hwcached_context();
   VkBufferCreateInfo binfo;
   VkMemoryRequirements req;
   VkMemoryAllocateInfo alloc;
   VkCommandPoolCreateInfo pinfo;
   VkCommandBufferAllocateInfo cinfo;
   VkCommandBufferBeginInfo begin;
   VkImageMemoryBarrier bar;
   VkBufferImageCopy region;
   VkSubmitInfo submit;
   VkBuffer buf          = VK_NULL_HANDLE;
   VkDeviceMemory mem    = VK_NULL_HANDLE;
   VkCommandPool pool    = VK_NULL_HANDLE;
   VkCommandBuffer cmd   = VK_NULL_HANDLE;
   void *ptr             = NULL;
   bool ok               = false;
   uint32_t i;
   /* The pixels live where the driver samples them from */
   if (tex && tex->media_owner)
      tex = tex->media_owner;
   if (tex && tex->media_pool)
      tex = &tex->media_pool->current->texture;
   if (!ctx || !tex || !tex->image)
      return false;
   memset(&binfo, 0, sizeof(binfo));
   binfo.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   binfo.size        = (VkDeviceSize)w * h * 4;
   binfo.usage       = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   binfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
   if (vkCreateBuffer(ctx->device, &binfo, NULL, &buf) != VK_SUCCESS)
      return false;
   vkGetBufferMemoryRequirements(ctx->device, buf, &req);
   memset(&alloc, 0, sizeof(alloc));
   alloc.sType          = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   alloc.allocationSize = req.size;
   for (i = 0; i < ctx->memory_properties.memoryTypeCount; i++)
      if (     (req.memoryTypeBits & (1u << i))
            && (ctx->memory_properties.memoryTypes[i].propertyFlags
               & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                  | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
               == (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                  | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
         break;
   alloc.memoryTypeIndex = i;
   memset(&pinfo, 0, sizeof(pinfo));
   pinfo.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pinfo.queueFamilyIndex = ctx->graphics_queue_index;
   memset(&cinfo, 0, sizeof(cinfo));
   cinfo.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   cinfo.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   cinfo.commandBufferCount = 1;
   if (     i == ctx->memory_properties.memoryTypeCount
         || vkAllocateMemory(ctx->device, &alloc, NULL, &mem) != VK_SUCCESS
         || vkBindBufferMemory(ctx->device, buf, mem, 0) != VK_SUCCESS
         || vkCreateCommandPool(ctx->device, &pinfo, NULL, &pool) != VK_SUCCESS)
      goto end;
   cinfo.commandPool = pool;
   if (vkAllocateCommandBuffers(ctx->device, &cinfo, &cmd) != VK_SUCCESS)
      goto end;
   memset(&begin, 0, sizeof(begin));
   begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   vkBeginCommandBuffer(cmd, &begin);
   memset(&bar, 0, sizeof(bar));
   bar.sType                       = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   bar.srcAccessMask               = VK_ACCESS_SHADER_WRITE_BIT
                                   | VK_ACCESS_SHADER_READ_BIT;
   bar.dstAccessMask               = VK_ACCESS_TRANSFER_READ_BIT;
   bar.oldLayout                   = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   bar.newLayout                   = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   bar.srcQueueFamilyIndex         = VK_QUEUE_FAMILY_IGNORED;
   bar.dstQueueFamilyIndex         = VK_QUEUE_FAMILY_IGNORED;
   bar.image                       = tex->image;
   bar.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   bar.subresourceRange.levelCount = 1;
   bar.subresourceRange.layerCount = 1;
   vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &bar);
   memset(&region, 0, sizeof(region));
   region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   region.imageSubresource.layerCount = 1;
   region.imageExtent.width           = w;
   region.imageExtent.height          = h;
   region.imageExtent.depth           = 1;
   vkCmdCopyImageToBuffer(cmd, tex->image,
         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &region);
   bar.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   bar.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
   bar.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   bar.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &bar);
   vkEndCommandBuffer(cmd);
   memset(&submit, 0, sizeof(submit));
   submit.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit.commandBufferCount = 1;
   submit.pCommandBuffers    = &cmd;
   slock_lock(ctx->queue_lock);
   ok = vkQueueSubmit(ctx->queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS
      && vkQueueWaitIdle(ctx->queue) == VK_SUCCESS;
   slock_unlock(ctx->queue_lock);
   if (ok && vkMapMemory(ctx->device, mem, 0, binfo.size, 0, &ptr)
         == VK_SUCCESS)
   {
      memcpy(out, ptr, (size_t)binfo.size);
      vkUnmapMemory(ctx->device, mem);
   }
   else
      ok = false;
end:
   if (pool)
      vkDestroyCommandPool(ctx->device, pool, NULL);
   if (buf)
      vkDestroyBuffer(ctx->device, buf, NULL);
   if (mem)
      vkFreeMemory(ctx->device, mem, NULL);
   return ok;
}
#endif

#if defined(HAVE_VULKAN) || (defined(HAVE_OPENGL) && defined(HAVE_GL_TEXTURE_LEND))
/* Within @tol in each channel */
static bool planar_close(uint32_t a, uint32_t b, unsigned tol)
{
   unsigned k;
   for (k = 0; k < 32; k += 8)
   {
      int d = (int)((a >> k) & 0xff) - (int)((b >> k) & 0xff);
      if (d > (int)tol || d < -(int)tol)
         return false;
   }
   return true;
}
#endif

/* Planar surfaces on the real driver, direct and threaded, I420 from
 * the caller's padded planes and NV12 from a slot, at an odd size. A
 * driver that converts on the GPU (Vulkan) is checked against the CPU
 * conversion pixel for pixel; one that does not is given the CPU's. */
static void lane_surface_planar(void)
{
   enum { PW = 63, PH = 47, PS = 72 };
   static uint8_t y[PS * PH], u[PS * 24], v[PS * 24];
   static uint32_t want[PW * PH], got[PW * PH];
   unsigned had   = failures;
   const char *drv = getenv("HARNESS_VIDEO_DRIVER");
   bool gpu       = false, checked = false;
   unsigned pass, k, i, j, tries;

   if (!real_driver())
   {
      fprintf(stderr, "[skip] surface planar lane (no real driver)\n");
      return;
   }
   if (!driver_makes_textures())
   {
      fprintf(stderr, "[skip] surface planar lane (driver makes no textures)\n");
      return;
   }
   for (j = 0; j < PH; j++)
      for (i = 0; i < PW; i++)
         y[j * PS + i] = (uint8_t)(16 + ((i * 3 + j * 5) % 220));
   for (j = 0; j < 24; j++)
      for (i = 0; i < 32; i++)
      {
         u[j * PS + i] = (uint8_t)(40 + ((i * 7 + j) % 180));
         v[j * PS + i] = (uint8_t)(220 - ((i + j * 9) % 180));
      }

   for (pass = 0; pass < 2; pass++)
   {
      bool threaded = pass == 1;
      unsigned fmt;
      set_threaded_via_setting(threaded);
      run_frames(3);
      expect_wrapper(threaded, "surface planar lane");
      if (!threaded)
         gpu = video_driver_supports_texture_format(
               TEXTURE_GPU_FORMAT_YUV420);
      for (fmt = 0; fmt < 2; fmt++)
      {
         bool nv12        = fmt == 1;
         unsigned flags   = nv12 ? IMAGE_YUV_FLAG_BT709 : 0;
         uintptr_t first  = 0;
         gfx_surface_t *s = gfx_surface_new(VIDEO_SCALE_PACK(PW, PH), 2,
               nv12 ? IMAGE_PIXFMT_NV12 : IMAGE_PIXFMT_I420,
               TEXTURE_FILTER_LINEAR, NULL, NULL);
         CHECK(s != NULL, "surface planar lane: no surface");
         if (!s)
            continue;
         gfx_surface_set_yuv(s, flags);
         for (k = 0; k < 4; k++)
         {
            enum gfx_surface_submit_result r = GFX_SURFACE_SUBMIT_FAILED;
            unsigned slot = k & 1;
            /* Frames, then real time: a slot comes back when the GPU
             * says its copy ran, which a slow GPU (CI's paravirtual
             * Metal) takes longer than 16 unpaced frames to say */
            retro_time_t until = harness_real_usec()
               + 2000000;
            for (tries = 0; (s->inflight
                     || !gfx_surface_slot_writable(s, slot))
                  && (tries < 16
                     || harness_real_usec() < until);
                  tries++)
               run_frames(1);
            if (nv12)
            {
               /* A slot: the luma rows, then Cb,Cr pairs */
               uint8_t *f = (uint8_t*)s->slots[slot];
               for (j = 0; j < PH; j++)
                  memcpy(f + j * PW, y + j * PS, PW);
               f += PW * PH;
               for (j = 0; j < 24; j++)
                  for (i = 0; i < 32; i++)
                  {
                     f[(j * 32 + i) * 2]     = u[j * PS + i];
                     f[(j * 32 + i) * 2 + 1] = v[j * PS + i];
                  }
            }
            for (tries = 0; tries < 16
                  || harness_real_usec() < until; tries++)
            {
               if (nv12)
                  r = gfx_surface_submit(s, slot, false);
               else
               {
                  gfx_surface_planes_t p;
                  p.planes[0]   = y;
                  p.planes[1]   = u;
                  p.planes[2]   = v;
                  p.strides[0]  = p.strides[1] = p.strides[2] = PS;
                  p.chroma_step = 1;
                  r = gfx_surface_submit_planes(s, &p, false);
               }
               if (r != GFX_SURFACE_SUBMIT_DROPPED
                     && r != GFX_SURFACE_SUBMIT_BUSY)
                  break;
               run_frames(1);
            }
            CHECK(r == GFX_SURFACE_SUBMIT_DONE
                  || r == GFX_SURFACE_SUBMIT_QUEUED,
                  "surface planar lane: %s %s submit %u returned %d",
                  threaded ? "threaded" : "direct", nv12 ? "NV12" : "I420",
                  k, r);
            for (tries = 0; s->inflight && (tries < 16
                     || harness_real_usec() < until);
                  tries++)
               run_frames(1);
            if (k == 0)
               first = s->handle;
            else if (s->can_update)
               CHECK(s->handle == first, "surface planar lane: frame %u "
                     "replaced the texture", k);
         }
         CHECK(s->handle != 0, "surface planar lane: no texture");
         CHECK(gpu == !s->rgb, "surface planar lane: %s converted on "
               "the %s", drv ? drv : "?", s->rgb ? "CPU" : "GPU");
#ifdef HAVE_VULKAN
         if (!threaded && gpu && drv && !strcmp(drv, "vulkan"))
         {
            unsigned bad = PW * PH;
            image_yuv_420_to_rgb32(want, PW, y, PS, u, PS, v, PS, 1,
                  PW, PH, flags | IMAGE_YUV_FLAG_RGBA);
            CHECK(planar_vk_readback(s->handle, PW, PH, got),
                  "surface planar lane: Vulkan readback failed");
            for (i = 0; i < PW * PH && bad == PW * PH; i++)
               if (!planar_close(got[i], want[i], 2))
                  bad = i;
            CHECK(bad == PW * PH, "surface planar lane: %s texel %u is "
                  "%08x, the CPU makes %08x", nv12 ? "NV12" : "I420", bad,
                  bad < PW * PH ? (unsigned)got[bad] : 0u,
                  bad < PW * PH ? (unsigned)want[bad] : 0u);
            checked = true;
         }
#endif
#if defined(HAVE_OPENGL) && defined(HAVE_GL_TEXTURE_LEND)
         /* Draw through the display consumer; planar handles may defer RGB. */
         if (     !threaded && gpu && drv
               && (!strcmp(drv, "gl") || !strcmp(drv, "glcore")))
         {
            unsigned bad = PW * PH;
            image_yuv_420_to_rgb32(want, PW, y, PS, u, PS, v, PS, 1,
                  PW, PH, flags | IMAGE_YUV_FLAG_RGBA);
            CHECK(planar_gl_readback(PW, PH, s->handle, got),
                  "surface planar lane: GL readback failed");
            for (i = 0; i < PW * PH && bad == PW * PH; i++)
               if (!planar_close(got[i], want[i], 2))
                  bad = i;
            CHECK(bad == PW * PH, "surface planar lane: %s %s texel %u is "
                  "%08x, the CPU makes %08x", drv, nv12 ? "NV12" : "I420",
                  bad, bad < PW * PH ? (unsigned)got[bad] : 0u,
                  bad < PW * PH ? (unsigned)want[bad] : 0u);
            checked = true;
         }
#endif
         gfx_surface_free(s);
         run_frames(2);
      }
   }
   set_threaded_via_setting(false);
   run_frames(2);
   if (drv && !strcmp(drv, "vulkan"))
      CHECK(gpu && checked, "surface planar lane: %s did not convert "
            "on the GPU", drv);
   /* Read back through the lend's GL entry points: in a GLES build
    * only that it converts */
   if (drv && (!strcmp(drv, "gl") || !strcmp(drv, "glcore")))
#if defined(HAVE_OPENGL) && defined(HAVE_GL_TEXTURE_LEND)
      CHECK(gpu && checked, "surface planar lane: %s did not convert "
            "on the GPU", drv);
#else
      CHECK(gpu, "surface planar lane: %s did not convert on the GPU",
            drv);
#endif
   /* No readback here: that it converts, and every submit landed */
   if (drv && (!strcmp(drv, "d3d11") || !strcmp(drv, "d3d12")
            || !strcmp(drv, "metal")))
      CHECK(gpu, "surface planar lane: %s did not convert on the GPU",
            drv);
   if (failures == had)
      fprintf(stderr, "[pass] surface planar lane (%s%s)\n",
            gpu ? "GPU conversion" : "CPU conversion",
            checked ? ", texels match the CPU's" : "");
}

/* ------------------------------------------------------------------ */
/* Imported frames: a producer on the driver's own device - what a     */
/* hardware decoder is - hands over NV12 images and the driver turns   */
/* them into the surface's texture on the GPU. The producer here is a  */
/* stand-in for one: it writes a linear image from the host and        */
/* signals its timeline from the host, so the contract - wait for the  */
/* producer's timeline, signal the other once the frame is read, never */
/* wait on the CPU, one texture for the stream - is held on lavapipe   */
/* under the validation layer, threaded and not, with the texels        */
/* checked against the CPU's conversion.                               */
/* ------------------------------------------------------------------ */

#ifdef HAVE_VULKAN
#include "../../../gfx/common/vulkan_video_planes.h"
typedef struct
{
   VkImage image;
   VkImageView views[2];
   VkDeviceMemory mem;
   VkSemaphore wait, done;
   VkSubresourceLayout planes[2];
   uint8_t *map;
   PFN_vkSignalSemaphoreKHR signal;
   PFN_vkGetSemaphoreCounterValueKHR value;
} import_producer_t;

static void import_release_cb(void *user, gfx_surface_t *s, unsigned slot)
{
   (void)slot;
   if (s->dropped)
      (*(unsigned*)user)++;
}

static VkSemaphore import_timeline(VkDevice dev)
{
   VkSemaphoreTypeCreateInfoKHR type;
   VkSemaphoreCreateInfo info;
   VkSemaphore sem = VK_NULL_HANDLE;
   type.sType         = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO_KHR;
   type.pNext         = NULL;
   type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE_KHR;
   type.initialValue  = 0;
   info.sType         = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
   info.pNext         = &type;
   info.flags         = 0;
   if (vkCreateSemaphore(dev, &info, NULL, &sem) != VK_SUCCESS)
      return VK_NULL_HANDLE;
   return sem;
}

/* A linear NV12/P010 image the host writes; false where the device cannot
 * have one, which is a skip rather than a failure */
static bool import_producer_new(vulkan_context_t *ctx, unsigned w,
      unsigned h, unsigned pixfmt, import_producer_t *p)
{
   VkFormatProperties fp;
   VkImageFormatProperties props;
   bool sampled = getenv("HARNESS_SAMPLED_IMPORT") != NULL;
   VkImageCreateInfo info;
   VkMemoryRequirements req;
   VkMemoryAllocateInfo alloc;
   VkImageSubresource sub;
   video_device_info_t dev;
   uint32_t i;
   VkFormat format = pixfmt == IMAGE_PIXFMT_P010
      ? VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16
      : VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;

   memset(p, 0, sizeof(*p));
   if (!video_driver_get_device(&dev))
      return false;
   vkGetPhysicalDeviceFormatProperties((VkPhysicalDevice)dev.physical_device,
         format, &fp);
   if (!(fp.linearTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT))
      return false;
   p->signal = (PFN_vkSignalSemaphoreKHR)vkGetDeviceProcAddr(ctx->device,
         "vkSignalSemaphoreKHR");
   p->value  = (PFN_vkGetSemaphoreCounterValueKHR)vkGetDeviceProcAddr(
         ctx->device, "vkGetSemaphoreCounterValueKHR");
   if (!p->signal || !p->value)
      return false;
   memset(&info, 0, sizeof(info));
   info.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   info.imageType     = VK_IMAGE_TYPE_2D;
   info.format        = format;
   info.extent.width  = w;
   info.extent.height = h;
   info.extent.depth  = 1;
   info.mipLevels     = 1;
   info.arrayLayers   = 1;
   info.samples       = VK_SAMPLE_COUNT_1_BIT;
   info.tiling        = VK_IMAGE_TILING_LINEAR;
   info.usage         = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
   if (sampled)
   {
      info.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
      info.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
      if (vkGetPhysicalDeviceImageFormatProperties(ctx->gpu, format, info.imageType,
               info.tiling, info.usage, info.flags, &props) != VK_SUCCESS) return false;
   }
   info.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
   info.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
   if (vkCreateImage(ctx->device, &info, NULL, &p->image) != VK_SUCCESS)
   {
      p->image = VK_NULL_HANDLE;
      return false;
   }
   vkGetImageMemoryRequirements(ctx->device, p->image, &req);
   memset(&alloc, 0, sizeof(alloc));
   alloc.sType          = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   alloc.allocationSize = req.size;
   for (i = 0; i < ctx->memory_properties.memoryTypeCount; i++)
      if (     (req.memoryTypeBits & (1u << i))
            && (ctx->memory_properties.memoryTypes[i].propertyFlags
               & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                  | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
               == (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                  | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
         break;
   alloc.memoryTypeIndex = i;
   if (     i == ctx->memory_properties.memoryTypeCount
         || vkAllocateMemory(ctx->device, &alloc, NULL, &p->mem) != VK_SUCCESS
         || vkBindImageMemory(ctx->device, p->image, p->mem, 0) != VK_SUCCESS
         || vkMapMemory(ctx->device, p->mem, 0, VK_WHOLE_SIZE, 0,
               (void**)&p->map) != VK_SUCCESS)
      return false;
   sub.mipLevel   = 0;
   sub.arrayLayer = 0;
   sub.aspectMask = VK_IMAGE_ASPECT_PLANE_0_BIT;
   vkGetImageSubresourceLayout(ctx->device, p->image, &sub, &p->planes[0]);
   sub.aspectMask = VK_IMAGE_ASPECT_PLANE_1_BIT;
   vkGetImageSubresourceLayout(ctx->device, p->image, &sub, &p->planes[1]);
   if (sampled && !vulkan_video_plane_views(ctx->device, p->image, pixfmt, p->views)) return false;
   p->wait = import_timeline(ctx->device);
   p->done = import_timeline(ctx->device);
   return p->wait != VK_NULL_HANDLE && p->done != VK_NULL_HANDLE;
}

static void import_producer_free(vulkan_context_t *ctx, import_producer_t *p)
{
   if (p->map)
      vkUnmapMemory(ctx->device, p->mem);
   if (p->wait)
      vkDestroySemaphore(ctx->device, p->wait, NULL);
   if (p->done)
      vkDestroySemaphore(ctx->device, p->done, NULL);
   if (p->views[0]) vkDestroyImageView(ctx->device, p->views[0], NULL);
   if (p->views[1]) vkDestroyImageView(ctx->device, p->views[1], NULL);
   if (p->image)
      vkDestroyImage(ctx->device, p->image, NULL);
   if (p->mem)
      vkFreeMemory(ctx->device, p->mem, NULL);
}

/* Frame @k into the image, and the same as tight planes for the CPU */
static void import_fill(import_producer_t *p, unsigned w, unsigned h,
      unsigned k, uint8_t *y, uint8_t *uv)
{
   unsigned i, j;
   for (j = 0; j < h; j++)
      for (i = 0; i < w; i++)
         y[j * w + i] = (uint8_t)(16 + ((i * 3 + j * 5 + k * 11) % 220));
   for (j = 0; j < h / 2; j++)
      for (i = 0; i < w / 2; i++)
      {
         uv[j * w + i * 2]     = (uint8_t)(40 + ((i * 7 + j + k * 13) % 180));
         uv[j * w + i * 2 + 1] = (uint8_t)(220 - ((i + j * 9 + k) % 180));
      }
   for (j = 0; j < h; j++)
      memcpy(p->map + p->planes[0].offset + j * p->planes[0].rowPitch,
            y + j * w, w);
   for (j = 0; j < h / 2; j++)
      memcpy(p->map + p->planes[1].offset + j * p->planes[1].rowPitch,
            uv + j * w, w);
}
#endif

static void lane_surface_import(void)
{
#ifdef HAVE_VULKAN
   enum { IW = 64, IH = 48, FRAMES = 4 };
   static uint8_t y[IW * IH], uv[IW * IH / 2];
   static uint32_t want[IW * IH], got[IW * IH];
   const char *drv = getenv("HARNESS_VIDEO_DRIVER");
   unsigned had    = failures;
   bool checked    = false;
   video_device_info_t dev;
   vulkan_context_t *ctx;
   unsigned pass;

   if (!real_driver() || !drv || strcmp(drv, "vulkan"))
      return;
   set_threaded_via_setting(false);
   run_frames(3);
   if (     !video_driver_get_device(&dev)
         || !(dev.import_formats & IMAGE_PIXFMT_NV12))
   {
      fprintf(stderr, "[skip] surface import lane (no import on this device)\n");
      return;
   }

   for (pass = 0; pass < 2; pass++)
   {
      bool threaded       = pass == 1;
      import_producer_t p;
      unsigned dropped    = 0;
      uintptr_t first     = 0;
      uint64_t value      = 0;
      unsigned layout     = VK_IMAGE_LAYOUT_PREINITIALIZED;
      gfx_surface_t *s;
      unsigned k, tries;

      set_threaded_via_setting(threaded);
      run_frames(3);
      expect_wrapper(threaded, "surface import lane");
      /* The toggle made the driver, and its device, again */
      if (!(ctx = hwcached_context()))
         break;
      CHECK(     video_driver_get_device(&dev)
            && dev.api == VIDEO_DEVICE_VULKAN
            && dev.device == (void*)ctx->device,
            "surface import lane: get_device named another device");
      if (!import_producer_new(ctx, IW, IH, IMAGE_PIXFMT_NV12, &p))
      {
         import_producer_free(ctx, &p);
         CHECK(pass == 0, "surface import lane: the producer could not "
               "be made again");
         fprintf(stderr, "[skip] surface import lane (no linear NV12)\n");
         set_threaded_via_setting(false);
         return;
      }
      s = gfx_surface_new_import(VIDEO_SCALE_PACK(IW, IH),
            TEXTURE_FILTER_LINEAR, import_release_cb, &dropped);
      CHECK(s != NULL, "surface import lane: no surface");
      for (k = 0; s && k < FRAMES; k++)
      {
         video_frame_import_t f;
         VkSemaphoreSignalInfoKHR sig;
         enum gfx_surface_submit_result r = GFX_SURFACE_SUBMIT_FAILED;
         uint64_t seen = 0;

         import_fill(&p, IW, IH, k, y, uv);
         value++;
         sig.sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO_KHR;
         sig.pNext     = NULL;
         sig.semaphore = p.wait;
         sig.value     = value;
         p.signal(ctx->device, &sig);
         memset(&f, 0, sizeof(f));
         memcpy(&f.image, &p.image, sizeof(p.image));
         memcpy(&f.plane_views[0], &p.views[0], sizeof(VkImageView));
         memcpy(&f.plane_views[1], &p.views[1], sizeof(VkImageView));
         memcpy(&f.wait, &p.wait, sizeof(p.wait));
         memcpy(&f.done, &p.done, sizeof(p.done));
         f.wait_value = value;
         f.done_value = value;
         f.pixfmt     = IMAGE_PIXFMT_NV12;
         f.dims       = VIDEO_SCALE_PACK(IW, IH);
         f.layout     = layout;
         f.yuv        = IMAGE_YUV_FLAG_BT709;
         for (tries = 0; tries < 16; tries++)
         {
            r = gfx_surface_submit_import(s, &f);
            if (r != GFX_SURFACE_SUBMIT_BUSY && r != GFX_SURFACE_SUBMIT_DROPPED)
               break;
            run_frames(1);
         }
         CHECK(r == GFX_SURFACE_SUBMIT_DONE || r == GFX_SURFACE_SUBMIT_QUEUED,
               "surface import lane: %s frame %u returned %d",
               threaded ? "threaded" : "direct", k, r);
         CHECK(threaded == (r == GFX_SURFACE_SUBMIT_QUEUED),
               "surface import lane: %s frame %u came back %d",
               threaded ? "threaded" : "direct", k, r);
         for (tries = 0; tries < 64 && s->inflight; tries++)
            run_frames(1);
         /* The producer waits for its frame, the CPU never does */
         for (tries = 0; tries < 200; tries++)
         {
            p.value(ctx->device, p.done, &seen);
            if (seen >= value)
               break;
            run_frames(1);
         }
         CHECK(seen >= value, "surface import lane: %s frame %u never "
               "released (done at %llu)", threaded ? "threaded" : "direct",
               k, (unsigned long long)seen);
         layout = VK_IMAGE_LAYOUT_GENERAL;
         if (k == 0)
            first = s->handle;
         else
            CHECK(s->handle == first, "surface import lane: frame %u "
                  "replaced the texture", k);
      }
      CHECK(!dropped, "surface import lane: %u frames not taken", dropped);
      CHECK(s && s->handle, "surface import lane: no texture");
      if (s && s->handle && !threaded)
      {
         unsigned i, bad = IW * IH;
         image_yuv_420_to_rgb32(want, IW, y, IW, uv, IW, uv + 1, IW, 2,
               IW, IH, IMAGE_YUV_FLAG_BT709 | IMAGE_YUV_FLAG_RGBA);
         CHECK(planar_vk_readback(s->handle, IW, IH, got),
               "surface import lane: readback failed");
         for (i = 0; i < IW * IH && bad == IW * IH; i++)
            if (!planar_close(got[i], want[i], 2))
               bad = i;
         CHECK(bad == IW * IH, "surface import lane: texel %u is %08x, "
               "the CPU makes %08x", bad,
               bad < IW * IH ? (unsigned)got[bad] : 0u,
               bad < IW * IH ? (unsigned)want[bad] : 0u);
         checked = true;
      }
      gfx_surface_free(s);
      run_frames(2);
      import_producer_free(ctx, &p);
   }
   set_threaded_via_setting(false);
   run_frames(2);
   if (failures == had)
      fprintf(stderr, "[pass] surface import lane (%s)\n",
            checked ? "texels match the CPU's" : "not read back");
#endif
}

#ifdef HAVE_VULKAN
static retro_atomic_int_t movie_gpu_abandons;
static void movie_gpu_abandon(void *owner, uint64_t done, uint64_t value)
{
   (void)owner; (void)done; (void)value;
   retro_atomic_fetch_add_int(&movie_gpu_abandons, 1);
}

static void movie_gpu_read(uint32_t expected, bool threaded, unsigned index)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   struct video_viewport vp;
   uint8_t *pixels;
   unsigned w, h, i, j;
   bool ok;
   memset(&vp, 0, sizeof(vp));
   video_driver_get_viewport_info(&vp);
   w = VIDEO_SCALE_W(vp.dims); h = VIDEO_SCALE_H(vp.dims);
   CHECK(w && h && video_st->current_video->read_viewport,
         "movie GPU: no viewport reader");
   if (!w || !h || !video_st->current_video->read_viewport) return;
   pixels = (uint8_t*)malloc((size_t)w * h * 3);
   CHECK(pixels != NULL, "movie GPU: readback allocation");
   if (!pixels) return;
   ok = video_st->current_video->read_viewport(video_st->data, pixels, false);
   CHECK(ok, "movie GPU: %s frame %u readback", threaded ? "threaded" : "direct", index);
   for (j = 1; ok && j <= 3; j++)
      for (i = 1; i <= 3; i++)
      {
         size_t off = ((size_t)(j * h / 4) * w + i * w / 4) * 3;
         uint32_t pixel = pixels[off + 2] | ((uint32_t)pixels[off + 1] << 8)
            | ((uint32_t)pixels[off] << 16) | UINT32_C(0xff000000);
         CHECK(planar_close(pixel, expected, 2),
               "movie GPU: %s frame %u pixel %u,%u got %08x expected %08x",
               threaded ? "threaded" : "direct", index, i, j,
               (unsigned)pixel, (unsigned)expected);
      }
   free(pixels);
}
#endif

static void lane_movie_gpu(void)
{
#ifdef HAVE_VULKAN
   enum { MAX_W = 96, MAX_H = 64, FRAMES = 10 };
   static uint8_t y[MAX_W * MAX_H], uv[MAX_W * MAX_H / 2];
   static uint32_t expected[MAX_W * MAX_H];
   const char *driver = getenv("HARNESS_VIDEO_DRIVER");
   unsigned had = failures, pass, k, checked = 0;
   bool menu_was_up = menu_is_up();
   if (!real_driver() || !driver || strcmp(driver, "vulkan")) return;
   if (menu_was_up) command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   for (pass = 0; pass < 2; pass++)
   {
      bool threaded = pass != 0;
      vulkan_context_t *ctx;
      video_device_info_t dev;
      set_threaded_via_setting(threaded);
      run_frames(3);
      if (threaded) video_thread_wait_idle();
      ctx = hwcached_context();
      if (!ctx || !video_driver_get_device(&dev)
            || !(dev.import_formats & IMAGE_PIXFMT_NV12)
            || !video_driver_movie_refresh(NULL, NULL))
      {
         CHECK(false, "movie GPU: missing movie import capability");
         break;
      }
#ifdef HAVE_GFX_INSTRUMENT
      gfx_instrument_reset();
#endif
      for (k = 0; k < FRAMES; k++)
      {
         import_producer_t producer;
         video_hw_frame_t hw;
         VkSemaphoreSignalInfoKHR signal;
         unsigned pixfmt = k & 1 ? IMAGE_PIXFMT_P010 : IMAGE_PIXFMT_NV12;
         unsigned w = k < 8 ? 64 : MAX_W, h = k < 8 ? 48 : MAX_H;
         unsigned flags = (k & 2 ? IMAGE_YUV_FLAG_BT709 : 0)
            | (k & 4 ? IMAGE_YUV_FLAG_FULL_RANGE : 0);
         unsigned row, col, plane, bps = pixfmt == IMAGE_PIXFMT_P010 ? 2 : 1;
         unsigned tries;
         uint64_t done = 0;
         if (!(dev.import_formats & pixfmt))
         {
            fprintf(stderr, "[skip] movie GPU format %u unavailable\n", pixfmt);
            continue;
         }
         if (!import_producer_new(ctx, w, h, pixfmt, &producer))
         {
            import_producer_free(ctx, &producer);
            fprintf(stderr, "[skip] movie GPU format %u has no linear producer\n", pixfmt);
            continue;
         }
         memset(y, 72 + k * 17, w * h);
         for (col = 0; col < w * h / 2; col += 2)
         { uv[col] = (uint8_t)(65 + k * 13); uv[col + 1] = (uint8_t)(190 - k * 11); }
         for (plane = 0; plane < 2; plane++)
            for (row = 0; row < (plane ? h / 2 : h); row++)
               for (col = 0; col < w; col++)
               {
                  uint8_t *to = producer.map + producer.planes[plane].offset
                     + row * producer.planes[plane].rowPitch + col * bps;
                  unsigned sample = plane ? uv[row * w + col] : y[row * w + col];
                  if (bps == 2)
                  {
                     uint16_t packed = (uint16_t)(sample << 8);
                     memcpy(to, &packed, sizeof(packed));
                  }
                  else *to = (uint8_t)sample;
               }
         signal.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO_KHR;
         signal.pNext = NULL; signal.semaphore = producer.wait; signal.value = 1;
         CHECK(producer.signal(ctx->device, &signal) == VK_SUCCESS, "movie GPU: ready signal");
         memset(&hw, 0, sizeof(hw));
         memcpy(&hw.image, &producer.image, sizeof(producer.image));
         memcpy(&hw.plane_views[0], &producer.views[0], sizeof(VkImageView));
         memcpy(&hw.plane_views[1], &producer.views[1], sizeof(VkImageView));
         memcpy(&hw.wait, &producer.wait, sizeof(producer.wait));
         memcpy(&hw.done, &producer.done, sizeof(producer.done));
         hw.wait_value = hw.done_value = 1;
         hw.width = w; hw.height = h; hw.pixfmt = pixfmt;
         hw.yuv = flags; hw.layout = VK_IMAGE_LAYOUT_PREINITIALIZED;
         hw.abandon = movie_gpu_abandon;
         retro_atomic_store_relaxed_int(&movie_gpu_abandons, 0);
         CHECK(video_driver_movie_refresh(NULL, &hw), "movie GPU: frame not accepted");
         video_driver_frame(NULL, w, h, 0);
         if (threaded) video_thread_wait_idle();
         for (tries = 0; tries < 2000 && !retro_atomic_load_acquire_int(&movie_gpu_abandons); tries++)
         {
            producer.value(ctx->device, producer.done, &done);
            if (done >= 1) break;
            retro_sleep(1);
         }
         CHECK(done >= 1, "movie GPU: no GPU done signal (%s %u)", threaded ? "threaded" : "direct", k);
         image_yuv_420_to_rgb32(expected, w, y, w, uv, w, uv + 1, w, 2,
               w, h, flags | IMAGE_YUV_FLAG_RGBA);
         movie_gpu_read(expected[0], threaded, k);
         /* A second screenshot redraws the cached hardware sentinel. */
         movie_gpu_read(expected[0], threaded, k);
         checked++;
         import_producer_free(ctx, &producer);
      }
#ifdef HAVE_GFX_INSTRUMENT
      CHECK(gfx_instrument_get(GFX_INSTR_FRAME_COPY_HOST) == 0,
            "movie GPU: CPU frame copies during GPU playback");
#endif
      /* A real software frame must clear the imported movie source. */
      {
         static uint32_t software32[MAX_W * MAX_H];
         static uint16_t software16[MAX_W * MAX_H];
         enum retro_pixel_format format = video_state_get_ptr()->pix_fmt;
         unsigned i;
         const void *pixels;
         unsigned pitch;
         for (i = 0; i < MAX_W * MAX_H; i++)
         {
            software32[i] = format == RETRO_PIXEL_FORMAT_XRGB2101010
               ? UINT32_C(0x3ff00000) : UINT32_C(0x00ff0000);
            software16[i] = format == RETRO_PIXEL_FORMAT_0RGB1555 ? 0x7c00 : 0xf800;
         }
         pixels = (format == RETRO_PIXEL_FORMAT_RGB565 || format == RETRO_PIXEL_FORMAT_0RGB1555)
            ? (const void*)software16 : (const void*)software32;
         pitch = pixels == software16 ? MAX_W * 2 : MAX_W * 4;
         video_driver_frame(pixels, MAX_W, MAX_H, pitch);
         if (threaded) video_thread_wait_idle();
         movie_gpu_read(UINT32_C(0xff0000ff), threaded, FRAMES);
         movie_gpu_read(UINT32_C(0xff0000ff), threaded, FRAMES);
      }
      video_driver_movie_clear();
      video_driver_frame(NULL, 64, 48, 0);
      if (threaded) video_thread_wait_idle();
   }
   set_threaded_via_setting(false);
   run_frames(3);
   if (menu_was_up && !menu_is_up()) command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   if (failures == had && checked)
      fprintf(stderr, "[pass] movie GPU presentation: %u direct/threaded cases, resize, cached redraw and software transition\n", checked);
   else if (!checked) fprintf(stderr, "[skip] movie GPU presentation: no compatible producer\n");
#endif
}

static void lane_hw_ring_sync(void)
{
   unsigned had = failures;
   dylib_t lib  = runloop_state_get_ptr()->lib_handle;
   void (*ring)(int) = lib
      ? (void (*)(int))dylib_proc(lib, "harness_core_hw_ring") : NULL;
   void (*on_clear)(void (*)(uint64_t)) = lib
      ? (void (*)(void (*)(uint64_t)))dylib_proc(lib,
            "harness_core_hw_ring_on_clear") : NULL;
   unsigned f0, f1, s0, s1, replaced;
   unsigned h0, h1, hw_drawn, hw_replaced;
   thread_video_t *thr;

   if (!ring || !on_clear || !hwlane_core_call("harness_core_hw_active"))
   {
      CHECK(0, "hw ring sync: the harness core is not a hardware core"
            " with a ring mode");
      return;
   }

   set_threaded_via_setting(true);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   hwlane_pump(5);
   expect_wrapper(true, "hw ring sync");
   thr = (thread_video_t*)video_state_get_ptr()->data;
   if (!thr || !thr->frame.hw_ring)
   {
      CHECK(0, "hw ring sync: the wrapper has no hardware ring for this driver");
      set_threaded_via_setting(false);
      hwlane_pump(5);
      return;
   }

   ring(1);
   f0 = hwlane_core_call("harness_core_hw_ring_sent");
   hwlane_pump(HWRING_FRAMES);
   video_thread_wait_idle();
   f1 = hwlane_core_call("harness_core_hw_ring_sent");
   CHECK(f1 - f0 >= HWRING_FRAMES / 2,
         "hw ring sync: %u images handed over in %u frames",
         f1 - f0, (unsigned)HWRING_FRAMES);

   /* Every hardware frame handed over and never drawn was replaced
    * or taken back by the push. */
   hwring_inner        = thr->driver;
   hwring_driver       = *thr->driver;
   hwring_driver.frame = hwring_frame;
   hwring_hw_drawn     = 0;
   hwring_present_ms   = 30;
   hwring_installed    = 0;
   hwring_overlaps     = 0;
   retro_atomic_ptr_init(&hwring_drawing, NULL);
   set_driver(thr, &hwring_driver);
   hwring_inner_poke           = thr->poke;
   hwring_poke                 = *thr->poke;
   hwring_poke.hw_ring_install = hwring_install;
   set_poke(thr, &hwring_poke);
   on_clear(hwring_on_clear);
#ifdef HAVE_GFX_INSTRUMENT
   gfx_instrument_reset();
#endif
   ring(2);
   s0 = hwlane_core_call("harness_core_hw_ring_sent");
   hwlane_pump(HWRING_SLOW_FRAMES);
   video_thread_wait_idle();
   s1 = hwlane_core_call("harness_core_hw_ring_sent");
   replaced = s1 - s0 - hwring_hw_drawn;
   CHECK(replaced >= HWRING_SLOW_FRAMES / 12,
         "hw ring sync: %u of %u hardware frames replaced behind a"
         " slow present: the lane proved nothing",
         replaced, s1 - s0);

   /* Hardware frames only: nothing but the core's own frames to drop,
    * and the core must not be held to the present's rate for it. The
    * present is slow enough that a slow runner's core still outruns
    * it several times over. */
   hwring_hw_drawn   = 0;
   hwring_present_ms = 100;
   ring(3);
   h0 = hwlane_core_call("harness_core_hw_ring_sent");
   hwlane_pump(HWRING_SLOW_FRAMES);
   video_thread_wait_idle();
   h1 = hwlane_core_call("harness_core_hw_ring_sent");
   on_clear(NULL);
   set_poke(thr, hwring_inner_poke);
   set_driver(thr, hwring_inner);
   hw_drawn    = hwring_hw_drawn;
   hw_replaced = h1 - h0 - hw_drawn;
   CHECK(hw_replaced >= (h1 - h0) / 3,
         "hw ring sync: hardware frames only, %u handed over and %u drawn"
         " behind a slow present: the core is held to the present",
         h1 - h0, hw_drawn);
   CHECK(hwring_overlaps == 0,
         "hw ring sync: the core cleared the image being drawn %u time(s)",
         hwring_overlaps);
#ifdef HAVE_GFX_INSTRUMENT
   {
      int drops   = gfx_instrument_get(GFX_INSTR_HW_DROP);
      int submits = gfx_instrument_get(GFX_INSTR_HW_DROP_SUBMIT);
      /* Every frame handed over behind a semaphore and never drawn was
       * dropped, and a drop costs the core's thread one queue
       * submission: the semaphore wait and the slot's fence together. */
      CHECK(drops == (int)(replaced + hw_replaced),
            "hw ring sync: %u frames replaced but %d dropped on the ring",
            replaced + hw_replaced, drops);
      CHECK(submits == drops,
            "hw ring sync: %d drops cost %d queue submissions, not one each",
            drops, submits);
      fprintf(stderr, "[baseline] hw ring sync: %d drops, %d queue submissions\n",
            drops, submits);
   }
#endif

   ring(0);
   hwlane_pump(5);
   set_threaded_via_setting(false);
   hwlane_pump(5);

   if (failures == had)
      fprintf(stderr, "[pass] hw ring sync lane (%u images, %u of %u"
            " hardware frames replaced behind a slow present, %u of %u"
            " with hardware frames only)\n",
            f1 - f0, replaced, s1 - s0, hw_replaced, h1 - h0);
}

/* ------------------------------------------------------------------ */
/* Lane: a hardware core's frames make no heap calls                  */
/*   The core hands over an image and a semaphore every frame, as     */
/*   ring mode 1 does, unthreaded and under the wrapper. Once settled */
/*   the frontend's side of that - set_image, the slot, the install,  */
/*   the submit - allocates nothing. Calls from the ICD and layers     */
/*   are not counted.                                                 */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* Lane: a Vulkan core's maximum size restarts and sizes nothing      */
/*   The core draws into images of its own, so a larger maximum is    */
/*   taken with the driver and the core's context as they are, and a  */
/*   driver made under it makes a preset's passes for the frames      */
/*   drawn: one at twice a 16384 maximum is more than a device makes. */
/* ------------------------------------------------------------------ */
static void lane_hw_max_geometry(void)
{
#if defined(HAVE_VULKAN) && defined(HAVE_SLANG)
   static char pass[PATH_MAX_LENGTH];
   static char preset[PATH_MAX_LENGTH];
   video_driver_state_t *video_st   = video_state_get_ptr();
   struct retro_system_av_info orig = video_st->av_info;
   struct retro_system_av_info info = orig;
   unsigned had                     = failures;
   unsigned resets;
   void *instance;
   FILE *f;

   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   hwlane_pump(5);
   if (!hwlane_core_call("harness_core_hw_active"))
   {
      CHECK(0, "hw max geometry: the core has no image to hand over");
      return;
   }
   resets   = hwlane_core_call("harness_core_hw_resets");
   instance = video_st->data;

   info.geometry.max_width  = 16384;
   info.geometry.max_height = 16384;
   CHECK(runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info),
         "hw max geometry: larger maximum rejected");
   hwlane_pump(3);
   CHECK(    hwlane_core_call("harness_core_hw_resets") == resets
         && video_st->data == instance
         && hwlane_core_call("harness_core_hw_active"),
         "hw max geometry: a larger maximum restarted video");

   /* A driver made under that maximum, as on a fullscreen toggle. */
   {
      int flags = DRIVER_VIDEO_MASK | DRIVER_INPUT_MASK;
      command_event(CMD_EVENT_REINIT, &flags);
   }
   hwlane_pump(5);
   CHECK(hwlane_core_call("harness_core_hw_active"),
         "hw max geometry: no image after a reinit under the maximum");
   resets   = hwlane_core_call("harness_core_hw_resets");
   instance = video_st->data;

   fill_pathname_join(pass, harness_dir, "hw_max_pass.slang", sizeof(pass));
   fill_pathname_join(preset, harness_dir, "hw_max.slangp", sizeof(preset));
   if ((f = fopen(pass, "wb")))
   {
      fputs(scrsh_pass, f);
      fclose(f);
   }
   if ((f = fopen(preset, "wb")))
   {
      fputs("shaders = 2\n"
            "shader0 = hw_max_pass.slang\n"
            "scale_type0 = source\n"
            "scale0 = 2.0\n"
            "shader1 = hw_max_pass.slang\n", f);
      fclose(f);
   }
   CHECK(    video_st->current_video->set_shader
         && video_st->current_video->set_shader(video_st->data,
               RARCH_SHADER_SLANG, preset),
         "hw max geometry: preset refused under a 16384 maximum");
   hwlane_pump(5);
   CHECK(hwlane_core_call("harness_core_hw_active"),
         "hw max geometry: the core's image lost under the preset");
   if (video_st->current_video->set_shader)
      video_st->current_video->set_shader(video_st->data,
            RARCH_SHADER_NONE, NULL);
   hwlane_pump(3);
   runloop_environment_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &orig);
   hwlane_pump(3);
   CHECK(    hwlane_core_call("harness_core_hw_resets") == resets
         && video_st->data == instance,
         "hw max geometry: a smaller maximum restarted video");
   remove(pass);
   remove(preset);
   if (failures == had)
      fprintf(stderr, "[pass] hw max geometry lane (in place, passes sized for the frames)\n");
#endif
}

static void lane_hw_frame_path_heap(void)
{
#ifdef HARNESS_COUNT_HEAP
   unsigned had = failures;
   dylib_t lib  = runloop_state_get_ptr()->lib_handle;
   void (*ring)(int) = lib
      ? (void (*)(int))dylib_proc(lib, "harness_core_hw_ring") : NULL;
   unsigned long calls[2];
   unsigned pass;

   if (!ring || !hwlane_core_call("harness_core_hw_active"))
   {
      CHECK(0, "hw frame-path heap: the harness core is not a hardware"
            " core with a ring mode");
      return;
   }
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   ring(1);
   for (pass = 0; pass < 2; pass++)
   {
      unsigned s0;
      set_threaded_via_setting(pass == 1);
      if (menu_is_up())
         command_event(CMD_EVENT_MENU_TOGGLE, NULL);
      /* Settle: the first frames after a driver change still build. */
      hwlane_pump(30);
      if (pass == 1)
         video_thread_wait_idle();
      s0            = hwlane_core_call("harness_core_hw_ring_sent");
      heap_calls    = 0;
      heap_own_only = true;
      heap_counting = true;
      hwlane_pump(300);
      if (pass == 1)
         video_thread_wait_idle();
      heap_counting = false;
      heap_own_only = false;
      calls[pass]   = heap_calls;
      CHECK(hwlane_core_call("harness_core_hw_ring_sent") - s0 >= 150,
            "hw frame-path heap (%s): the core handed over too few images",
            pass ? "threaded" : "unthreaded");
   }
   ring(0);
   set_threaded_via_setting(false);
   hwlane_pump(5);
   CHECK(calls[0] == 0, "hw frame path, unthreaded, made %lu heap calls"
         " over 300 frames", calls[0]);
   CHECK(calls[1] == 0, "hw frame path, threaded, made %lu heap calls"
         " over 300 frames", calls[1]);
   if (failures == had)
      fprintf(stderr, "[pass] hw frame-path heap lane (0 heap calls in 300"
            " frames with a semaphore each, threaded and not)\n");
#else
   fprintf(stderr, "[skip] hw frame-path heap lane (needs glibc, no"
         " allocator sanitizer)\n");
#endif
}

/* ------------------------------------------------------------------ */
/* Lane: a display element past the top                              */
/*   The menu draws a quad whose top reaches above the screen through */
/*   the display driver, unthreaded and under the wrapper. Its        */
/*   top-down y is negative, and a viewport or vertex the driver      */
/*   builds from it has to be too: on Vulkan a y outside             */
/*   viewportBoundsRange is VUID-VkViewport-y-01776, which the        */
/*   validation layer turns into a failure here.                      */
/* ------------------------------------------------------------------ */

static menu_ctx_driver_t         pastop_menu;
static const menu_ctx_driver_t  *pastop_inner;
static retro_atomic_int_t        pastop_draws;

static void pastop_frame(void *data, video_frame_info_t *video_info)
{
   static float white[16] = {
      1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f,
      1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f
   };
   gfx_display_t *p_disp = disp_get_ptr();
   unsigned h            = VIDEO_SCALE_H(video_info->dims);
   struct video_coords coords;
   gfx_display_ctx_draw_t draw;

   if (pastop_inner->frame)
      pastop_inner->frame(data, video_info);
   if (!p_disp->dispctx || !p_disp->dispctx->draw || h < 64)
      return;

   memset(&draw, 0, sizeof(draw));
   coords.vertices      = 4;
   coords.vertex        = NULL;
   coords.tex_coord     = NULL;
   coords.lut_tex_coord = NULL;
   coords.color         = white;
   /* 64x64, bottom-up origin, its top 24 px above the screen */
   draw.pos             = VIDEO_POS_PACK(16, (int)h + 24 - 64);
   draw.dims            = VIDEO_SCALE_PACK(64, 64);
   draw.coords          = &coords;
   draw.scale_factor    = 1.0f;
   gfx_display_draw(p_disp->dispctx, &draw, video_info->userdata,
         video_info->dims);
   retro_atomic_fetch_add_int(&pastop_draws, 1);
}

static void lane_display_past_top(void)
{
   unsigned had               = failures;
   struct menu_state *menu_st = menu_state_get_ptr();
   bool opened                = false;
   int unthreaded, threaded;

   /* No display driver to draw through either */
   if (real_driver() && !driver_makes_textures())
   {
      fprintf(stderr, "[skip] past-top lane (driver makes no textures)\n");
      return;
   }
   if (!menu_is_up())
   {
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
      opened = true;
   }
   CHECK(menu_is_up(), "past-top lane: menu not up");

   /* Swapped only while no video thread exists; the thread's creation
    * and join order it against the frames that read it. */
   set_threaded_via_setting(false);
   pastop_inner        = menu_st->driver_ctx;
   pastop_menu         = *pastop_inner;
   pastop_menu.frame   = pastop_frame;
   menu_st->driver_ctx = &pastop_menu;
   retro_atomic_store_release_int(&pastop_draws, 0);

   run_frames(10);
   unthreaded = retro_atomic_load_acquire_int(&pastop_draws);
   CHECK(unthreaded > 0, "past-top lane: no element drawn unthreaded");

   set_threaded_via_setting(true);
   run_frames(10);
   video_thread_wait_idle();
   set_threaded_via_setting(false);
   threaded = retro_atomic_load_acquire_int(&pastop_draws) - unthreaded;
   CHECK(threaded > 0, "past-top lane: no element drawn under the wrapper");
   CHECK(menu_st->driver_ctx == &pastop_menu,
         "past-top lane: a reinit replaced the menu driver");

   menu_st->driver_ctx = pastop_inner;
   if (opened)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);

   if (failures == had)
      fprintf(stderr, "[pass] display element past the top lane"
            " (%d draws unthreaded, %d under the wrapper)\n",
            unthreaded, threaded);
}

#define MOVIE_RING_FRAMES 132
static retro_atomic_int_t movie_ring_released[MOVIE_RING_FRAMES + 1];
static retro_atomic_int_t movie_ring_errors;
static retro_atomic_int_t movie_ring_geometry_errors;
static video_driver_t movie_ring_driver;
static video_poke_interface_t movie_ring_poke;
static const video_driver_t *movie_ring_inner;
static unsigned movie_ring_active;
static void movie_ring_release(void *owner, uint64_t done, uint64_t value)
{
   (void)owner;
   if (done != 88 || value > MOVIE_RING_FRAMES || !value
         || !retro_atomic_cas_int(&movie_ring_released[value], 0, 2))
      retro_atomic_fetch_add_int(&movie_ring_errors, 1);
}
static bool movie_ring_device(void *data, video_device_info_t *info)
{
   (void)data;
   memset(info, 0, sizeof(*info));
   info->import_formats = IMAGE_PIXFMT_NV12 | IMAGE_PIXFMT_P010;
   return true;
}
static enum video_texture_update movie_ring_import(void *data,
      const video_frame_import_t *frame)
{
   unsigned id;
   (void)data;
   if (!frame) { movie_ring_active = 0; return VIDEO_TEXTURE_UPDATE_DONE; }
   id = (unsigned)frame->image;
   if (sthread_get_thread_id(((thread_video_t*)video_state_get_ptr()->data)->thread)
            != sthread_get_current_thread_id()
         || frame->dims != VIDEO_SCALE_PACK(1920, 1080)
         || frame->wait_value != id || frame->done_value != id
         || frame->plane_views[0] != id + 1000 || frame->plane_views[1] != id + 2000
         || frame->array_slice != 7 || frame->crop_x != 2 || frame->crop_y != 4
         || frame->output_pixfmt != 0
         || frame->color.primaries != 9 || frame->color.matrix != 9
         || frame->color.transfer != (id % 2 ? 16 : 18)
         || frame->color.range != 1 || frame->color.max_cll != id + 100
         || frame->color.max_fall != id + 50
         || frame->color.mastering.present != VIDEO_MASTERING_DISPLAY_COMPLETE
         || frame->color.mastering.chromaticity[0] != 25000
         || frame->color.mastering.luminance_max != 10240000
         || frame->wait != 34 || frame->done != 88 || !id || id > MOVIE_RING_FRAMES)
   {
      retro_atomic_fetch_add_int(&movie_ring_errors, 1);
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   }
   if (!(id % 3)) return VIDEO_TEXTURE_UPDATE_DROPPED;
   if (!(id % 5)) return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (!retro_atomic_cas_int(&movie_ring_released[id], 0, 1))
      retro_atomic_fetch_add_int(&movie_ring_errors, 1);
   movie_ring_active = id;
   return VIDEO_TEXTURE_UPDATE_DONE;
}
static bool movie_ring_frame(void *data, const void *frame, unsigned dims,
      uint64_t count, unsigned pitch, const char *msg, video_frame_info_t *info)
{
   if (movie_ring_active && (frame || dims != VIDEO_SCALE_PACK(1920, 1080)))
      retro_atomic_fetch_add_int(&movie_ring_geometry_errors, 1);
   return movie_ring_inner->frame(data, NULL, dims, count, pitch, msg, info);
}
static uintptr_t movie_ring_replay(void *data)
{
   (void)data;
   video_driver_cached_frame();
   return 0;
}
static void lane_movie_ring(void)
{
   unsigned had = failures;
   unsigned i;
   video_hw_frame_t hw;
   thread_video_t *thr;
   const video_poke_interface_t *inner_poke;
   bool menu_was_up;
   set_threaded_via_setting(true);
   run_frames(3);
   menu_was_up = menu_is_up();
   if (menu_was_up) command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(2);
   video_thread_wait_idle();
   thr = (thread_video_t*)video_state_get_ptr()->data;
   if (!thr) return;
   movie_ring_inner = thr->driver; inner_poke = thr->poke;
   movie_ring_driver = *thr->driver; movie_ring_driver.frame = movie_ring_frame;
   if (inner_poke) movie_ring_poke = *inner_poke;
   else memset(&movie_ring_poke, 0, sizeof(movie_ring_poke));
   movie_ring_poke.get_device = movie_ring_device;
   movie_ring_poke.import_movie_frame = movie_ring_import;
   set_driver(thr, &movie_ring_driver); set_poke(thr, &movie_ring_poke);
   CHECK(video_driver_movie_refresh(NULL, NULL), "movie ring: capability missing");
   memset(&hw, 0, sizeof(hw));
   hw.width = 1920; hw.height = 1080; hw.pixfmt = IMAGE_PIXFMT_P010;
   hw.wait = 34; hw.done = 88; hw.abandon = movie_ring_release;
   hw.array_slice = 7; hw.crop_x = 2; hw.crop_y = 4;
   hw.color.primaries = hw.color.matrix = 9; hw.color.range = 1;
   hw.color.mastering.present = VIDEO_MASTERING_DISPLAY_COMPLETE;
   hw.color.mastering.chromaticity[0] = 25000;
   hw.color.mastering.luminance_max = 10240000;
   for (i = 1; i <= MOVIE_RING_FRAMES - 6; i++)
   {
      hw.image = i; hw.wait_value = hw.done_value = i;
      hw.color.transfer = i % 2 ? 16 : 18;
      hw.color.max_cll = i + 100; hw.color.max_fall = i + 50;
      hw.plane_views[0] = i + 1000; hw.plane_views[1] = i + 2000;
      if (!video_driver_movie_refresh(NULL, NULL))
         video_driver_movie_clear();
      CHECK(video_driver_movie_refresh(NULL, &hw), "movie ring: staging refused %u", i);
      if (thr->movie_next.pending)
         CHECK(!video_driver_movie_refresh(NULL, &hw), "movie ring: staging overwrite %u", i);
      else
         CHECK(!video_driver_movie_refresh(NULL, NULL), "movie ring: refusal not latched");
      video_driver_frame(NULL, 1920, 1080, 0);
   }
   video_thread_wait_idle();
   video_driver_movie_clear();
   for (i = MOVIE_RING_FRAMES - 5; i <= MOVIE_RING_FRAMES - 2; i++)
   {
      hw.image = hw.wait_value = hw.done_value = i;
      hw.color.transfer = i % 2 ? 16 : 18;
      hw.color.max_cll = i + 100; hw.color.max_fall = i + 50;
      hw.plane_views[0] = i + 1000; hw.plane_views[1] = i + 2000;
      CHECK(video_driver_movie_refresh(NULL, &hw), "movie ring: controlled stage %u", i);
      video_driver_frame(NULL, 1920, 1080, 0);
      video_thread_wait_idle();
      CHECK(video_driver_movie_refresh(NULL, NULL) == (i % 3 == 0 || i % 5 != 0),
            "movie ring: busy/refused readiness %u", i);
   }
   video_thread_run_blocking(movie_ring_replay, NULL);
   /* The accepted image before the busy/refused imports remains active.
    * A NULL repeat carries no CPU pixels and must retain movie geometry. */
   video_driver_frame(NULL, 1920, 1080, 0);
   video_thread_wait_idle();
   video_driver_movie_clear();
   CHECK(video_driver_movie_refresh(NULL, NULL), "movie ring: clear did not restore readiness");
   /* Clear releases a staged lease before its frame is published. */
   hw.image = hw.wait_value = hw.done_value = MOVIE_RING_FRAMES - 1;
   hw.color.transfer = hw.image % 2 ? 16 : 18;
   hw.color.max_cll = (unsigned)hw.image + 100;
   hw.color.max_fall = (unsigned)hw.image + 50;
   hw.plane_views[0] = hw.image + 1000; hw.plane_views[1] = hw.image + 2000;
   CHECK(video_driver_movie_refresh(NULL, &hw), "movie ring: stage before clear");
   video_driver_movie_clear();
   video_driver_frame(NULL, 1920, 1080, 0);
   video_thread_wait_idle();
   /* Teardown releases a lease that never reached the frame ring. */
   hw.image = hw.wait_value = hw.done_value = MOVIE_RING_FRAMES;
   hw.color.transfer = hw.image % 2 ? 16 : 18;
   hw.color.max_cll = (unsigned)hw.image + 100;
   hw.color.max_fall = (unsigned)hw.image + 50;
   hw.plane_views[0] = hw.image + 1000; hw.plane_views[1] = hw.image + 2000;
   CHECK(video_driver_movie_refresh(NULL, &hw), "movie ring: stage before teardown");
   set_driver(thr, movie_ring_inner); set_poke(thr, inner_poke);
   set_threaded_via_setting(false);
   for (i = 1; i <= MOVIE_RING_FRAMES; i++)
      CHECK(retro_atomic_load_acquire_int(&movie_ring_released[i]) != 0,
            "movie ring: lease %u not released", i);
   CHECK(!retro_atomic_load_acquire_int(&movie_ring_errors), "movie ring: ordering or duplicate release");
   CHECK(!retro_atomic_load_acquire_int(&movie_ring_geometry_errors),
         "movie ring: duplicate changed image or geometry");
   run_frames(2);
   if (menu_was_up && !menu_is_up()) command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   if (failures == had) fprintf(stderr, "[pass] threaded movie ring: metadata, backpressure, refusal recovery, clear and teardown\n");
}

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
/* ------------------------------------------------------------------ */
/* Lanes: screen presets' loads, without the wrapper                   */
/*   A screen's own preset loads on the driver's deferred path, begun  */
/*   from the lent preset, and the main thread never waits for one: a  */
/*   dropped load is let go on a later tick, a retired preset outlives */
/*   the load reading it, and one stepper at a time has the blob       */
/*   table, the main load's first.                                     */
/* ------------------------------------------------------------------ */

/* Frames as the frontend's main loop runs them: the steppers' tasks are
 * retired between them */
static void scrsh_run(unsigned n)
{
   unsigned i;
   for (i = 0; i < n; i++)
   {
      run_frames(1);
      task_queue_check();
   }
}

#if !defined(__APPLE__) && defined(HAVE_SLANG)
/* The offers ring through the link's --wrap (build.sh) */
#define HARNESS_WRAP_OFFERS 1
static retro_atomic_int_t scrsh_offers;
struct slang_blob;
void __real_slang_blob_offer(const char *key, struct slang_blob *vs,
      struct slang_blob *fs);
void __real_slang_blob_offers_release(void);

void __wrap_slang_blob_offer(const char *key, struct slang_blob *vs,
      struct slang_blob *fs)
{
   if (retro_atomic_load_acquire_int(&scrsh_stepping))
      retro_atomic_fetch_add_int(&scrsh_crossed, 1);
   retro_atomic_fetch_add_int(&scrsh_offers, 1);
   __real_slang_blob_offer(key, vs, fs);
}

void __wrap_slang_blob_offers_release(void)
{
   if (retro_atomic_load_acquire_int(&scrsh_stepping))
      retro_atomic_fetch_add_int(&scrsh_crossed, 1);
   if (     retro_atomic_load_acquire_int(&scrsh_wrap)
         && sthread_get_current_thread_id() == scrsh_front)
      retro_atomic_fetch_add_int(&scrsh_front_releases, 1);
   __real_slang_blob_offers_release();
}
#endif

static bool scrsh_begin(void *data, shader_load_deferred_t *d)
{
   unsigned i;
   int bit = d->lent ? SCRSH_HOLD_BEGIN : SCRSH_HOLD_MAIN_BEGIN;
   (void)data;
   if (d->lent)
   {
      retro_atomic_fetch_add_int(&scrsh_sink, (int)d->lent->passes);
      if (retro_atomic_load_acquire_int(&scrsh_screen_refuse))
      {
         retro_atomic_store_release_int(&scrsh_screen_refuse, 0);
         return false;
      }
   }
   else
   {
      if (retro_atomic_load_acquire_int(&scrsh_main_refuse))
      {
         retro_atomic_store_release_int(&scrsh_main_refuse, 0);
         return false;
      }
      retro_atomic_store_release_int(&scrsh_main_stepped, 0);
   }
   if (     sthread_get_current_thread_id() != scrsh_front
         && (retro_atomic_load_acquire_int(&scrsh_hold) & bit))
   {
      retro_atomic_store_release_int(&scrsh_holding, 1);
      for (i = 0; i < 3000 && (retro_atomic_load_acquire_int(&scrsh_hold)
               & bit); i++)
         retro_sleep(1);
      retro_atomic_store_release_int(&scrsh_holding, 0);
   }
   d->total_passes    = d->lent ? scrsh_passes : scrsh_main_passes;
   d->current_pass    = 0;
   d->step_any_thread = scrsh_any_thread;
   d->driver_data     = &scrsh_begun;
   retro_atomic_fetch_add_int(&scrsh_begun, 1);
   return true;
}

/* A pass a step; the finalizing step stores built for a screen's load.
 * A step with the load FAILED is the cancel step: the work goes. */
static bool scrsh_step(void *data, shader_load_deferred_t *d)
{
   unsigned i;
   int bit = d->lent ? SCRSH_HOLD_SCREEN : SCRSH_HOLD_MAIN;
   (void)data;
   if (d->lent)
      retro_atomic_fetch_add_int(&scrsh_sink, (int)d->lent->passes);
   if (sthread_get_current_thread_id() == scrsh_main)
   {
      for (i = 0; i < 200 && retro_atomic_load_acquire_int(&scrsh_probe)
            && !retro_atomic_load_acquire_int(&scrsh_stepping); i++)
         retro_sleep(1);
      if (retro_atomic_load_acquire_int(&scrsh_stepping))
      {
         if (     !d->lent && d->state == SHADER_LOAD_FAILED
               && !retro_atomic_load_acquire_int(&scrsh_main_stepped))
            retro_atomic_fetch_add_int(&scrsh_beside, 1);
         else
            retro_atomic_fetch_add_int(&scrsh_crossed, 1);
      }
   }
   if (d->state == SHADER_LOAD_FAILED)
   {
      if (d->lent && !d->driver_data)
         retro_atomic_fetch_add_int(&scrsh_cancel_ended, 1);
      if (d->driver_data)
      {
         d->driver_data = NULL;
         retro_atomic_fetch_add_int(&scrsh_cancels, 1);
         retro_atomic_fetch_add_int(&scrsh_ended, 1);
      }
      return false;
   }
   if (d->current_pass < d->total_passes)
   {
      if (sthread_get_current_thread_id() != scrsh_main)
      {
         if (retro_atomic_fetch_add_int(&scrsh_stepping, 1) > 0)
            retro_atomic_fetch_add_int(&scrsh_overlaps, 1);
         if (retro_atomic_load_acquire_int(&scrsh_hold) & bit)
         {
            retro_atomic_store_release_int(&scrsh_holding, 1);
            for (i = 0; i < 10000
                  && (retro_atomic_load_acquire_int(&scrsh_hold) & bit); i++)
               retro_sleep(1);
            retro_atomic_store_release_int(&scrsh_holding, 0);
            if (d->lent && retro_atomic_load_acquire_int(&scrsh_late))
            {
               retro_atomic_store_release_int(&video_state_get_ptr()
                     ->screen_shaders.report.built[d->screen_slot],
                     d->screen_gen);
               retro_atomic_store_release_int(&scrsh_late, 0);
            }
         }
         retro_atomic_fetch_add_int(&scrsh_stepping, -1);
      }
      else if (   retro_atomic_load_acquire_int(&scrsh_wrap)
               && (retro_atomic_load_acquire_int(&scrsh_hold) & bit))
      {
         /* a posted step, held on the video thread */
         retro_atomic_store_release_int(&scrsh_holding, 1);
         for (i = 0; i < (unsigned)retro_atomic_load_acquire_int(
                  &scrsh_hold_ms)
               && (retro_atomic_load_acquire_int(&scrsh_hold) & bit); i++)
            retro_sleep(1);
         retro_atomic_store_release_int(&scrsh_holding, 0);
      }
      if (!d->lent)
         retro_atomic_store_release_int(&scrsh_main_stepped, 1);
      d->current_pass++;
      return true;
   }
   if (!d->lent && retro_atomic_load_acquire_int(&scrsh_main_extra))
   {
      retro_atomic_fetch_add_int(&scrsh_main_extra, -1);
      return true;
   }
   d->state = SHADER_LOAD_DONE;
   if (d->lent)
      retro_atomic_store_release_int(&video_state_get_ptr()
            ->screen_shaders.report.built[d->screen_slot], d->screen_gen);
   else
      retro_atomic_fetch_add_int(&scrsh_main_done, 1);
   d->driver_data = NULL;
   retro_atomic_fetch_add_int(&scrsh_ended, 1);
   return false;
}

/* Behind the wrapper: reads each preset the frame's map lends, and as
 * a driver with no chain left lets go of the generations below it */
static bool scrsh_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   video_screen_shaders_report_t *report =
      &video_state_get_ptr()->screen_shaders.report;
   unsigned i, s;
   if (retro_atomic_load_acquire_int(&scrsh_hold) & SCRSH_HOLD_FRAME)
   {
      retro_atomic_store_release_int(&scrsh_frame_held, 1);
      for (i = 0; i < 3000 && (retro_atomic_load_acquire_int(&scrsh_hold)
               & SCRSH_HOLD_FRAME); i++)
         retro_sleep(1);
      retro_atomic_store_release_int(&scrsh_frame_held, 0);
   }
   for (s = 0; s < VIDEO_SCREEN_SHADERS_SLOTS; s++)
   {
      const struct video_shader *preset = video_info->views.own_preset[s];
      int gen                           = video_info->views.own_gen[s];
      if (preset)
      {
         retro_atomic_fetch_add_int(&scrsh_sink, (int)preset->passes);
         retro_atomic_fetch_add_int(&scrsh_frames_named, 1);
         gen--;
      }
      if (     gen > 0
            && !retro_atomic_load_acquire_int(&scrsh_keep)
            && gen > retro_atomic_load_acquire_int(&report->released[s]))
         retro_atomic_store_release_int(&report->released[s], gen);
   }
   return scrsh_inner->frame(data, frame, dims, frame_count, pitch, msg,
         video_info);
}

static uint32_t scrsh_flags(void *data)
{
   uint32_t flags = (scrsh_poke_base && scrsh_poke_base->get_flags)
         ? scrsh_poke_base->get_flags(data) : 0;
   return flags | (1u << GFX_CTX_FLAGS_VIDEO_VIEWS);
}

static void scrsh_get_poke(void *data, const video_poke_interface_t **iface)
{
   scrsh_poke_base = NULL;
   scrsh_inner->poke_interface(data, &scrsh_poke_base);
   if (scrsh_poke_base)
      scrsh_poke = *scrsh_poke_base;
   else
      memset(&scrsh_poke, 0, sizeof(scrsh_poke));
   scrsh_poke.get_flags = scrsh_flags;
   *iface               = &scrsh_poke;
}

/* Fills the wrapper's ring of posted commands while its thread is held */
static unsigned scrsh_ring_fill(thread_video_t *thr)
{
   unsigned n;
   for (n = 0; n < 4 * VIDEO_THREAD_DEFERRED_MAX; n++)
   {
      int head = retro_atomic_load_acquire_int(&thr->deferred_head);
      int tail = retro_atomic_load_acquire_int(&thr->deferred_tail);
      thread_packet_t *pkt;
      if (head - tail >= VIDEO_THREAD_DEFERRED_MAX)
         break;
      pkt         = &thr->deferred[head & (VIDEO_THREAD_DEFERRED_MAX - 1)];
      pkt->type   = CMD_POKE_SHOW_MOUSE;
      pkt->data.b = false;
      retro_atomic_store_release_int(&thr->deferred_head, head + 1);
   }
   return n;
}

/* On the video thread: the wrapper's ring taken away or put back */
static uintptr_t scrsh_ring_set(void *data)
{
   scrsh_thr->deferred = (thread_packet_t*)data;
   return 0;
}

/* Every screen load's begin and steps put off, as while the main load
 * has a step on the video thread */
static void scrsh_gate(bool on)
{
   retro_atomic_store_release_int(
         &video_state_get_ptr()->shader_deferred.busy, on ? 1 : 0);
}

static void scrsh_write(unsigned which, const char *name, const char *text)
{
   FILE *f;
   fill_pathname_join(scrsh_files[which], harness_dir, name,
         sizeof(scrsh_files[which]));
   if ((f = fopen(scrsh_files[which], "wb")))
   {
      fputs(text, f);
      fclose(f);
   }
}

static bool scrsh_views(void)
{
   static struct retro_video_view   views[2];
   static struct retro_video_screen screens[2];
   struct retro_video_views map;
   memset(views, 0, sizeof(views));
   views[0].width  = views[1].width  = 320;
   views[0].height = views[1].height = 120;
   views[1].y      = 120;
   views[1].screen = 1;
   memset(screens, 0, sizeof(screens));
   memset(&map, 0, sizeof(map));
   map.views       = views;
   map.num_views   = 2;
   map.flags       = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   map.screens     = screens;
   map.num_screens = 2;
   return runloop_environment_cb(RETRO_ENVIRONMENT_SET_VIDEO_VIEWS, &map);
}

/* The stub in the driver's place (behind the wrapper with scrsh_wrap
 * set), the two screens mapped, and with @tasks a task thread for the
 * steppers */
static void scrsh_lane_begin(bool any_thread, bool tasks)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   bool wrap = retro_atomic_load_acquire_int(&scrsh_wrap) != 0;
   set_threaded_via_setting(wrap);
   scrsh_run(2);
   if (wrap && (!video_st->thread_wrapper_active || !video_st->data))
   {
      CHECK(false, "screen shader lanes: no wrapper to run behind");
      retro_atomic_store_release_int(&scrsh_wrap, 0);
      wrap = false;
   }
   scrsh_saved_menu = menu_is_up();
   if (scrsh_saved_menu)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   scrsh_tasks = tasks;
   if (tasks)
   {
      settings->bools.threaded_data_runloop_enable = true;
      retroarch_init_task_queue();
   }
   scrsh_write(SCRSH_PASS, "screen_pass.slang", scrsh_pass);
   scrsh_write(SCRSH_A, "screen_a.slangp",
         "shaders = 1\nshader0 = screen_pass.slang\n");
   scrsh_write(SCRSH_B, "screen_b.slangp",
         "shaders = 1\nshader0 = screen_pass.slang\n");
   scrsh_write(SCRSH_MAIN, "screen_main.slangp",
         "shaders = 1\nshader0 = screen_pass.slang\n");
   scrsh_any_thread                    = any_thread;
   scrsh_passes                        = 2;
   scrsh_main_passes                   = 2;
   scrsh_reinit                        = false;
   scrsh_front                         = sthread_get_current_thread_id();
   scrsh_main                          = scrsh_front;
   retro_atomic_store_release_int(&scrsh_main_extra, 0);
   retro_atomic_store_release_int(&scrsh_crossed, 0);
   retro_atomic_store_release_int(&scrsh_probe, 0);
   retro_atomic_store_release_int(&scrsh_hold, 0);
   retro_atomic_store_release_int(&scrsh_holding, 0);
   retro_atomic_store_release_int(&scrsh_stepping, 0);
   retro_atomic_store_release_int(&scrsh_overlaps, 0);
   retro_atomic_store_release_int(&scrsh_begun, 0);
   retro_atomic_store_release_int(&scrsh_ended, 0);
   retro_atomic_store_release_int(&scrsh_cancels, 0);
   retro_atomic_store_release_int(&scrsh_main_done, 0);
   retro_atomic_store_release_int(&scrsh_late, 0);
   retro_atomic_store_release_int(&scrsh_main_stepped, 0);
   retro_atomic_store_release_int(&scrsh_main_refuse, 0);
   retro_atomic_store_release_int(&scrsh_beside, 0);
   retro_atomic_store_release_int(&scrsh_front_releases, 0);
   retro_atomic_store_release_int(&scrsh_frame_held, 0);
   retro_atomic_store_release_int(&scrsh_keep, 0);
   retro_atomic_store_release_int(&scrsh_frames_named, 0);
   retro_atomic_store_release_int(&scrsh_screen_refuse, 0);
   retro_atomic_store_release_int(&scrsh_cancel_ended, 0);
   retro_atomic_store_release_int(&scrsh_hold_ms, 3000);
   if (wrap)
   {
      thread_video_t *thr            = (thread_video_t*)video_st->data;
      video_thread_wait_idle();
      scrsh_thr                      = thr;
      scrsh_inner                    = thr->driver;
      scrsh_driver                   = *thr->driver;
      scrsh_driver.shader_load_begin = scrsh_begin;
      scrsh_driver.shader_load_step  = scrsh_step;
      scrsh_driver.frame             = scrsh_frame;
      scrsh_main                     = sthread_get_thread_id(thr->thread);
      if (scrsh_views_on)
         scrsh_driver.poke_interface = scrsh_get_poke;
      set_driver(thr, &scrsh_driver);
      if (scrsh_views_on)
         set_poke_from(thr, &scrsh_driver);
   }
   else
   {
      scrsh_saved_video              = video_st->current_video;
      scrsh_driver                   = *video_st->current_video;
      scrsh_driver.shader_load_begin = scrsh_begin;
      scrsh_driver.shader_load_step  = scrsh_step;
      video_st->current_video        = &scrsh_driver;
   }
   scrsh_saved_presets                 = video_st->screen_presets;
   video_st->screen_presets            = 1u << RARCH_SHADER_SLANG;
   scrsh_saved_enable                  = settings->bools.video_shader_enable;
   settings->bools.video_shader_enable = true;
   CHECK(scrsh_views(), "screen shader lanes: the map was refused");
}

/* The slot screen @s draws from, or VIDEO_SCREEN_SHADERS_SLOTS */
static unsigned scrsh_slot(unsigned s)
{
   const video_screen_shaders_t *store =
      &video_state_get_ptr()->screen_shaders;
   unsigned i;
   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
      if (store->slot[i].screens & (1u << s))
         break;
   return i;
}

static bool scrsh_built(unsigned s)
{
   video_screen_shaders_t *store = &video_state_get_ptr()->screen_shaders;
   unsigned i                    = scrsh_slot(s);
   return i < VIDEO_SCREEN_SHADERS_SLOTS
      && retro_atomic_load_acquire_int(&store->report.built[i])
         == store->slot[i].gen;
}

/* Whether generation @gen's preset is on the retired list */
static bool scrsh_retired(int gen)
{
   const video_screen_shaders_retired_t *retired;
   for (retired = video_state_get_ptr()->screen_shaders.retired; retired;
         retired = retired->next)
      if (retired->gen == gen)
         return true;
   return false;
}

static void scrsh_frames_until(bool (*done)(void), unsigned n)
{
   unsigned i;
   for (i = 0; i < n && !done(); i++)
   {
      scrsh_run(1);
      if (scrsh_tasks)
         retro_sleep(1);
   }
}

static bool scrsh_frame_built0(void)
{
   return scrsh_built(0);
}

static bool scrsh_frame_begun(void)
{
   return retro_atomic_load_acquire_int(&scrsh_begun) > scrsh_begun_from;
}

static bool scrsh_frame_retired0(void)
{
   return scrsh_slot(0) == VIDEO_SCREEN_SHADERS_SLOTS;
}

static bool scrsh_holding_now(void)
{
   return retro_atomic_load_acquire_int(&scrsh_holding) != 0;
}

static bool scrsh_let_go(void)
{
   return !video_state_get_ptr()->screen_shaders.retired
      && retro_atomic_load_acquire_int(&scrsh_begun)
         == retro_atomic_load_acquire_int(&scrsh_ended);
}

/* Every screen's file and load let go, the driver back */
static void scrsh_lane_end(const char *lane)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   video_screen_shaders_t *store  = &video_st->screen_shaders;
   unsigned i, s;
   bool wrap = retro_atomic_load_acquire_int(&scrsh_wrap) != 0;
   retro_atomic_store_release_int(&scrsh_hold, 0);
   retro_atomic_store_release_int(&scrsh_keep, 0);
   scrsh_gate(false);
   for (s = 0; s < 2; s++)
      video_driver_screen_set(s,
            VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER), NULL);
   video_screen_shaders_unload(store);
   for (i = 0; i < 2000 && !scrsh_let_go(); i++)
   {
      /* the driver has no chain left from any generation */
      for (s = 0; s < VIDEO_SCREEN_SHADERS_SLOTS; s++)
         retro_atomic_store_release_int(&store->report.released[s],
               store->next_gen);
      scrsh_run(1);
      if (scrsh_tasks)
         retro_sleep(1);
   }
   CHECK(!store->retired, "%s: a screen preset was left", lane);
   CHECK(retro_atomic_load_acquire_int(&scrsh_begun)
         == retro_atomic_load_acquire_int(&scrsh_ended),
         "%s: %d loads begun, %d let go", lane,
         retro_atomic_load_acquire_int(&scrsh_begun),
         retro_atomic_load_acquire_int(&scrsh_ended));
   video_driver_clear_views();
   scrsh_run(1);
   video_st->screen_prefs.dirty        = false;
   if (wrap && !scrsh_reinit)
   {
      video_thread_wait_idle();
      set_driver(scrsh_thr, scrsh_inner);
      if (scrsh_views_on)
         set_poke_from(scrsh_thr, scrsh_inner);
   }
   else if (!scrsh_reinit)
      video_st->current_video          = scrsh_saved_video;
   scrsh_views_on                      = false;
   scrsh_reinit                        = false;
   video_st->screen_presets            = scrsh_saved_presets;
   settings->bools.video_shader_enable = scrsh_saved_enable;
   runloop_state_get_ptr()->runtime_shader_preset_path[0] = '\0';
   if (scrsh_tasks)
   {
      task_queue_wait_timeout(NULL, NULL, 5000000);
      settings->bools.threaded_data_runloop_enable = false;
      retroarch_init_task_queue();
      scrsh_tasks = false;
   }
   for (i = 0; i < SCRSH_FILES; i++)
      remove(scrsh_files[i]);
   scrsh_run(2);
   if (wrap)
   {
      set_threaded_via_setting(false);
      retro_atomic_store_release_int(&scrsh_wrap, 0);
      scrsh_run(2);
   }
   if (scrsh_saved_menu && !menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
}

/* A slot's preset stays while a chain the stub built from it is held,
 * and while a load reads it after its release; then it goes */
static void lane_screen_shader_preset_alive(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   video_screen_shaders_t *store  = &video_st->screen_shaders;
   const unsigned shader          =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER);
   video_screen_values_t none;
   unsigned had = failures;
   unsigned slot;
   int gen, begun;

   memset(&none, 0, sizeof(none));
   none.shader = VIDEO_SCREEN_SHADER_NONE;
   scrsh_lane_begin(false, false);
   video_driver_screen_set_shader(0, scrsh_files[SCRSH_A]);
   scrsh_frames_until(scrsh_frame_built0, 20);
   CHECK(scrsh_built(0), "preset alive lane: screen 1's preset never "
         "built (%d loads begun)", retro_atomic_load_acquire_int(
         &scrsh_begun));
   if ((slot = scrsh_slot(0)) < VIDEO_SCREEN_SHADERS_SLOTS)
   {
      gen = store->slot[slot].gen;
      /* None: the slot retires while the stub holds its chain */
      video_driver_screen_set(0, shader, &none);
      scrsh_run(3);
      CHECK(scrsh_retired(gen), "preset alive lane: the preset went "
            "while a chain built from it was held");
      retro_atomic_store_release_int(&store->report.released[slot], gen);
      scrsh_run(2);
      CHECK(!scrsh_retired(gen), "preset alive lane: the preset outlived "
            "its release");
   }

   /* Released while its load still reads it */
   scrsh_passes = 8;
   begun        = retro_atomic_load_acquire_int(&scrsh_begun);
   scrsh_begun_from = begun;
   video_driver_screen_set_shader(0, scrsh_files[SCRSH_B]);
   scrsh_frames_until(scrsh_frame_begun, 20);
   CHECK(retro_atomic_load_acquire_int(&scrsh_begun) > begun,
         "preset alive lane: the second load never began");
   if ((slot = scrsh_slot(0)) < VIDEO_SCREEN_SHADERS_SLOTS)
   {
      gen = store->slot[slot].gen;
      retro_atomic_store_release_int(&store->report.released[slot], gen);
      video_driver_screen_set(0, shader, &none);
      scrsh_frames_until(scrsh_frame_retired0, 20);
      CHECK(scrsh_retired(gen), "preset alive lane: a preset was freed "
            "under the load reading it");
      CHECK(retro_atomic_load_acquire_int(&scrsh_ended)
            < retro_atomic_load_acquire_int(&scrsh_begun),
            "preset alive lane: the load ended before it was dropped");
      scrsh_run(2);
      CHECK(retro_atomic_load_acquire_int(&scrsh_cancels) == 1,
            "preset alive lane: %d cancel steps for the dropped load",
            retro_atomic_load_acquire_int(&scrsh_cancels));
      CHECK(!scrsh_retired(gen), "preset alive lane: the preset outlived "
            "its load");
   }
   scrsh_lane_end("preset alive lane");
   if (failures == had)
      fprintf(stderr, "[pass] screen preset alive lane (held by a chain, "
            "then by its load after the release)\n");
}

/* A load dropped while its step is held on the task thread: every tick
 * returns at once, and the load is let go on a later one */
static void lane_screen_shader_drop_no_wait(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   video_screen_shaders_t *store  = &video_st->screen_shaders;
   unsigned had = failures;
   unsigned slot;
   int gen;
#if defined(HARNESS_WRAP_OFFERS) && (defined(HAVE_RSLC) || defined(HAVE_GLSLANG))
   int offers;
#endif

   scrsh_lane_begin(true, true);
   if (!task_queue_is_threaded())
   {
      scrsh_lane_end("drop lane");
      fprintf(stderr, "[skip] screen preset drop lane (no task thread)\n");
      return;
   }
   retro_atomic_store_release_int(&scrsh_hold, SCRSH_HOLD_ALL);
   video_driver_screen_set_shader(0, scrsh_files[SCRSH_A]);
   scrsh_frames_until(scrsh_holding_now, 2000);
   CHECK(scrsh_holding_now(), "drop lane: the stepper never stepped");
   if ((slot = scrsh_slot(0)) < VIDEO_SCREEN_SHADERS_SLOTS)
   {
      gen = store->slot[slot].gen;
      /* Another file in its place, gone once parsed: its load begins
       * from the lent preset and its passes still compile ahead */
      video_driver_screen_set_shader(0, scrsh_files[SCRSH_B]);
      scrsh_run(5);
      remove(scrsh_files[SCRSH_B]);
#if defined(HARNESS_WRAP_OFFERS) && (defined(HAVE_RSLC) || defined(HAVE_GLSLANG))
      offers = retro_atomic_load_acquire_int(&scrsh_offers);
#endif
      CHECK(scrsh_holding_now(), "drop lane: a tick waited for the held "
            "step");
      CHECK(scrsh_retired(gen) && !retro_atomic_load_acquire_int(
            &scrsh_cancels), "drop lane: the load was let go under its "
            "held step");
      retro_atomic_store_release_int(&scrsh_hold, 0);
      scrsh_frames_until(scrsh_frame_built0, 2000);
      CHECK(retro_atomic_load_acquire_int(&scrsh_cancels) == 1,
            "drop lane: %d cancel steps for the dropped load",
            retro_atomic_load_acquire_int(&scrsh_cancels));
      CHECK(scrsh_built(0), "drop lane: the file in its place never "
            "built");
#if defined(HARNESS_WRAP_OFFERS) && (defined(HAVE_RSLC) || defined(HAVE_GLSLANG))
      CHECK(retro_atomic_load_acquire_int(&scrsh_offers) > offers,
            "drop lane: no pass of the file in its place compiled ahead");
#endif
      CHECK(!retro_atomic_load_acquire_int(&scrsh_overlaps)
            && !retro_atomic_load_acquire_int(&scrsh_crossed),
            "drop lane: two loads' steps at once");
   }
   scrsh_lane_end("drop lane");
   if (failures == had)
      fprintf(stderr, "[pass] screen preset drop lane (no tick waited "
            "for a held step; let go after it)\n");
}

/* Content closed while a stepper runs: let go without a wait, and the
 * old generation's late built store is not the next content's */
static void lane_screen_shader_unload_mid_load(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   video_screen_shaders_t *store  = &video_st->screen_shaders;
   unsigned had = failures;
   unsigned slot, i;
   int gen;

   scrsh_lane_begin(true, true);
   if (!task_queue_is_threaded())
   {
      scrsh_lane_end("unload lane");
      fprintf(stderr, "[skip] screen preset unload lane (no task thread)\n");
      return;
   }
   retro_atomic_store_release_int(&scrsh_hold, SCRSH_HOLD_ALL);
   retro_atomic_store_release_int(&scrsh_late, 1);
   video_driver_screen_set_shader(0, scrsh_files[SCRSH_A]);
   scrsh_frames_until(scrsh_holding_now, 2000);
   CHECK(scrsh_holding_now(), "unload lane: the stepper never stepped");
   if ((slot = scrsh_slot(0)) < VIDEO_SCREEN_SHADERS_SLOTS)
   {
      gen = store->slot[slot].gen;
      video_screen_shaders_unload(store);
      /* no chain of it is left: only its load holds it */
      retro_atomic_store_release_int(&store->report.released[slot], gen);
      scrsh_run(3);
      CHECK(scrsh_holding_now(), "unload lane: a tick waited for the held "
            "step");
      /* The next content's file */
      video_driver_screen_set_shader(0, scrsh_files[SCRSH_A]);
      scrsh_run(2);
      CHECK(scrsh_slot(0) == slot && store->slot[slot].gen > gen,
            "unload lane: the next file is not a new generation of slot "
            "%u", slot);
      /* The held step ends and stores built for the old generation; the
       * new load's steps are held */
      retro_atomic_store_release_int(&scrsh_hold, 0);
      for (i = 0; i < 2000 && retro_atomic_load_acquire_int(&scrsh_late);
            i++)
         retro_sleep(1);
      retro_atomic_store_release_int(&scrsh_hold, SCRSH_HOLD_ALL);
      CHECK(!retro_atomic_load_acquire_int(&scrsh_late),
            "unload lane: the held step never ended");
      for (i = 0; i < 20; i++)
      {
         scrsh_run(1);
         retro_sleep(1);
      }
      CHECK(video_screen_shaders_state(store, 0)
            == VIDEO_SCREEN_SHADER_STATE_LOADING,
            "unload lane: the old generation's built store was taken for "
            "the next content (state %d)",
            (int)video_screen_shaders_state(store, 0));
      CHECK(!scrsh_retired(gen), "unload lane: the old preset outlived "
            "its load");
      retro_atomic_store_release_int(&scrsh_hold, 0);
      scrsh_frames_until(scrsh_frame_built0, 2000);
      CHECK(video_screen_shaders_state(store, 0)
            == VIDEO_SCREEN_SHADER_STATE_RUNNING,
            "unload lane: the next content's file never built");
   }
   scrsh_lane_end("unload lane");
   if (failures == had)
      fprintf(stderr, "[pass] screen preset unload lane (let go without a "
            "wait; a late store not taken)\n");
}

static bool scrsh_turns_done(void)
{
   return scrsh_built(0) && scrsh_built(1)
      && retro_atomic_load_acquire_int(&scrsh_main_done)
      && video_state_get_ptr()->shader_deferred.state == SHADER_LOAD_IDLE;
}

/* The main load, up to the driver's begin: its preset is read on a task
 * and the tick after that begins it */
static bool scrsh_main_load(void)
{
   shader_load_deferred_t *d = &video_state_get_ptr()->shader_deferred;
   unsigned i;
   if (!video_shader_apply_shader(config_get_ptr(), RARCH_SHADER_SLANG,
            scrsh_files[SCRSH_MAIN], false))
      return false;
   for (i = 0; SHADER_LOAD_IS_BEGINNING(d) && i < 3000; i++)
   {
      task_queue_check();
      video_driver_shader_deferred_tick();
      if (SHADER_LOAD_IS_BEGINNING(d))
         retro_sleep(1);
   }
   return !SHADER_LOAD_IS_BEGINNING(d);
}

/* A main load and two screen loads in flight, the main one begun while
 * a screen's stepper holds a step: one stepper at a time */
static void lane_screen_shader_blob_turns(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned had = failures;

   scrsh_lane_begin(true, true);
   if (!task_queue_is_threaded())
   {
      scrsh_lane_end("blob turns lane");
      fprintf(stderr, "[skip] screen preset blob turns lane (no task "
            "thread)\n");
      return;
   }
   retro_atomic_store_release_int(&scrsh_hold, SCRSH_HOLD_ALL);
   video_driver_screen_set_shader(0, scrsh_files[SCRSH_A]);
   video_driver_screen_set_shader(1, scrsh_files[SCRSH_B]);
   scrsh_frames_until(scrsh_holding_now, 2000);
   CHECK(scrsh_holding_now(), "blob turns lane: no stepper stepped");
   scrsh_run(3);
   CHECK(!retro_atomic_load_acquire_int(&scrsh_overlaps),
         "blob turns lane: both screens' steppers at once");
   CHECK(scrsh_main_load(),
         "blob turns lane: the main load was refused");
   CHECK(video_st->shader_deferred.state == SHADER_LOAD_COMPILING,
         "blob turns lane: the main load did not begin deferred");
   CHECK(!retro_atomic_load_acquire_int(&scrsh_crossed),
         "blob turns lane: (b) the main load let go of the offers beside "
         "a screen load's step");
   scrsh_run(3);
   retro_sleep(20);
   CHECK(!retro_atomic_load_acquire_int(&scrsh_overlaps),
         "blob turns lane: the main load's stepper ran beside a screen's");
   retro_atomic_store_release_int(&scrsh_hold, 0);
   scrsh_frames_until(scrsh_turns_done, 3000);
   CHECK(scrsh_turns_done(), "blob turns lane: not every load finished "
         "(screens built %d %d, main %d)", scrsh_built(0), scrsh_built(1),
         retro_atomic_load_acquire_int(&scrsh_main_done));
   CHECK(!retro_atomic_load_acquire_int(&scrsh_overlaps)
         && !retro_atomic_load_acquire_int(&scrsh_crossed),
         "blob turns lane: %d steps met another stepper's, %d crossings",
         retro_atomic_load_acquire_int(&scrsh_overlaps),
         retro_atomic_load_acquire_int(&scrsh_crossed));
   scrsh_lane_end("blob turns lane");
   if (failures == had)
      fprintf(stderr, "[pass] screen preset blob turns lane (one stepper "
            "at a time, the main load begun mid-step)\n");
}

static bool scrsh_main_finished(void)
{
   return retro_atomic_load_acquire_int(&scrsh_main_done)
         > scrsh_main_done_from
      && video_state_get_ptr()->shader_deferred.state == SHADER_LOAD_IDLE;
}

static bool scrsh_cross_a_done(void)
{
   return scrsh_main_finished() && scrsh_built(0);
}

static bool scrsh_frame_built1(void)
{
   return scrsh_built(1);
}

static bool scrsh_crossed_now(void)
{
   return retro_atomic_load_acquire_int(&scrsh_crossed) != 0;
}

/* No load's offers or steps here meet another load's step on the task
 * thread: (a) a screen load's finalizing step once the main load's
 * stepper has started, (c) the main load's finalizing step once its
 * passes are through and a screen load's stepper could start */
static void lane_screen_shader_blob_cross(void)
{
   settings_t *settings = config_get_ptr();
   unsigned had = failures;

   scrsh_lane_begin(true, true);
   if (!task_queue_is_threaded())
   {
      scrsh_lane_end("blob cross lane");
      fprintf(stderr, "[skip] screen preset blob cross lane (no task "
            "thread)\n");
      return;
   }
   /* (a) screen 1's one pass held, the main load begun beside it, then
    * the main load's steps held */
   scrsh_passes = 1;
   retro_atomic_store_release_int(&scrsh_hold, SCRSH_HOLD_SCREEN);
   video_driver_screen_set_shader(0, scrsh_files[SCRSH_A]);
   scrsh_frames_until(scrsh_holding_now, 2000);
   CHECK(scrsh_holding_now(), "blob cross lane: screen 1's stepper never "
         "stepped");
   scrsh_main_done_from = retro_atomic_load_acquire_int(&scrsh_main_done);
   CHECK(scrsh_main_load(),
         "blob cross lane: the main load was refused");
   retro_atomic_store_release_int(&scrsh_probe, 1);
   retro_atomic_store_release_int(&scrsh_hold, SCRSH_HOLD_MAIN);
   scrsh_frames_until(scrsh_crossed_now, 50);
   CHECK(!retro_atomic_load_acquire_int(&scrsh_crossed),
         "blob cross lane: (a) a screen load's finalizing step or offers "
         "beside the main load's step");
   retro_atomic_store_release_int(&scrsh_hold, 0);
   scrsh_frames_until(scrsh_cross_a_done, 3000);
   CHECK(scrsh_cross_a_done(), "blob cross lane: (a) the loads never "
         "finished");

   /* (c) the main load's finalizing step asks for one more; screen 2's
    * file is picked while the main load's steps are held, and screen
    * steps are held once the main load's passes are through */
   scrsh_passes = 2;
   retro_atomic_store_release_int(&scrsh_crossed, 0);
   retro_atomic_store_release_int(&scrsh_main_extra, 1);
   retro_atomic_store_release_int(&scrsh_hold, SCRSH_HOLD_MAIN);
   scrsh_main_done_from = retro_atomic_load_acquire_int(&scrsh_main_done);
   CHECK(scrsh_main_load(),
         "blob cross lane: the second main load was refused");
   video_driver_screen_set_shader(1, scrsh_files[SCRSH_B]);
   scrsh_frames_until(scrsh_crossed_now, 5);
   retro_atomic_store_release_int(&scrsh_hold, SCRSH_HOLD_SCREEN);
   scrsh_frames_until(scrsh_main_finished, 3000);
   CHECK(scrsh_main_finished(), "blob cross lane: (c) the main load never "
         "finished");
   CHECK(!retro_atomic_load_acquire_int(&scrsh_crossed),
         "blob cross lane: (c) the main load's finalizing step or offers "
         "beside a screen load's step");
   retro_atomic_store_release_int(&scrsh_hold, 0);
   scrsh_frames_until(scrsh_frame_built1, 3000);
   CHECK(scrsh_built(1), "blob cross lane: (c) screen 2's file never "
         "built");
   CHECK(!retro_atomic_load_acquire_int(&scrsh_crossed)
         && !retro_atomic_load_acquire_int(&scrsh_overlaps),
         "blob cross lane: %d crossings, %d stepper overlaps",
         retro_atomic_load_acquire_int(&scrsh_crossed),
         retro_atomic_load_acquire_int(&scrsh_overlaps));
   retro_atomic_store_release_int(&scrsh_probe, 0);
   scrsh_lane_end("blob cross lane");
   if (failures == had)
      fprintf(stderr, "[pass] screen preset blob cross lane (no offers or "
            "steps beside another load's step)\n");
}

/* ------------------------------------------------------------------ */
/* Lanes: screen presets' loads behind the wrapper, and the teardown   */
/*   A screen load's begin and steps, its cancel too, are posted to    */
/*   the video thread and never waited for; one with no room in the    */
/*   ring is asked again. The video thread leaves the offers alone     */
/*   while another load's stepper has them. The driver's teardown ends */
/*   every screen load inside its own waits.                           */
/* ------------------------------------------------------------------ */

static bool scrsh_frame_held_now(void)
{
   return retro_atomic_load_acquire_int(&scrsh_frame_held) != 0;
}

static bool scrsh_load_busy(const shader_load_deferred_t *d)
{
   return retro_atomic_load_acquire_int(
         &((shader_load_deferred_t*)d)->busy) != 0;
}

/* The begin posted, then a begin and a step with the ring full */
static void lane_screen_shader_posted(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   video_screen_shaders_t *store  = &video_st->screen_shaders;
   shader_load_deferred_t *d;
   thread_packet_t *ring;
   unsigned had = failures;
   unsigned slot, i, pass, filled;
   int begun;

   retro_atomic_store_release_int(&scrsh_wrap, 1);
   scrsh_lane_begin(false, false);
   if (!retro_atomic_load_acquire_int(&scrsh_wrap))
   {
      scrsh_lane_end("posted lane");
      return;
   }

   /* A driver with no begin behind the wrapper builds in its frame:
    * nothing is begun for it and its file is not failed */
   scrsh_driver.shader_load_begin = NULL;
#ifdef HARNESS_WRAP_CALLOC
   begun = retro_atomic_load_acquire_int(&harness_load_callocs);
#endif
   video_driver_screen_set_shader(0, scrsh_files[SCRSH_A]);
   scrsh_run(4);
#ifdef HARNESS_WRAP_CALLOC
   CHECK(begun == retro_atomic_load_acquire_int(&harness_load_callocs),
         "posted lane: %d loads allocated for a driver with no begin "
         "behind the wrapper",
         retro_atomic_load_acquire_int(&harness_load_callocs) - begun);
#endif
   slot = scrsh_slot(0);
   CHECK(slot < VIDEO_SCREEN_SHADERS_SLOTS && !store->slot[slot].load
         && !store->slot[slot].failed
         && retro_atomic_load_acquire_int(&store->report.failed[slot])
            < store->slot[slot].gen,
         "posted lane: a file failed, or a load began, on a driver with "
         "no begin behind the wrapper");
   video_thread_wait_idle();

   /* The begin held on the video thread: the tick that posted it and
    * the ones after are back */
   retro_atomic_store_release_int(&scrsh_hold, SCRSH_HOLD_BEGIN);
   scrsh_driver.shader_load_begin = scrsh_begin;
   scrsh_frames_until(scrsh_holding_now, 200);
   for (i = 0; i < 5; i++)
      video_driver_screen_shaders_tick();
   slot = scrsh_slot(0);
   CHECK(scrsh_holding_now()
         && !retro_atomic_load_acquire_int(&scrsh_begun),
         "posted lane: the main thread waited for a screen preset's begin");
   CHECK(slot < VIDEO_SCREEN_SHADERS_SLOTS && store->slot[slot].load
         && scrsh_load_busy(store->slot[slot].load),
         "posted lane: no load marked busy while its begin is held");
   retro_atomic_store_release_int(&scrsh_hold, 0);
   scrsh_frames_until(scrsh_frame_built0, 2000);
   CHECK(scrsh_built(0), "posted lane: the posted begin's load never built");

   /* No room to post a begin: not sent, not failed, asked again */
   scrsh_gate(true);
   video_driver_screen_set_shader(1, scrsh_files[SCRSH_B]);
   scrsh_run(3);
   video_thread_wait_idle();
   retro_atomic_store_release_int(&scrsh_hold, SCRSH_HOLD_FRAME);
   scrsh_frames_until(scrsh_frame_held_now, 200);
   filled = scrsh_ring_fill(scrsh_thr);
   begun  = retro_atomic_load_acquire_int(&scrsh_begun);
   scrsh_gate(false);
   video_driver_screen_shaders_tick();
   slot = scrsh_slot(1);
   CHECK(scrsh_frame_held_now() && filled,
         "posted lane: a begin with no room to post it was waited for "
         "(%u commands filled the ring)", filled);
   CHECK(slot < VIDEO_SCREEN_SHADERS_SLOTS && !store->slot[slot].load
         && begun == retro_atomic_load_acquire_int(&scrsh_begun)
         && retro_atomic_load_acquire_int(&store->report.failed[slot])
            < store->slot[slot].gen,
         "posted lane: a begin with no room to post it was sent, or its "
         "file failed");
   retro_atomic_store_release_int(&scrsh_hold, 0);
   scrsh_frames_until(scrsh_frame_built1, 2000);
   CHECK(scrsh_built(1), "posted lane: the begin with no room was not "
         "asked again");

   /* No room to post a step: the load stays as it is, asked again */
   scrsh_passes     = 8;
   scrsh_begun_from = retro_atomic_load_acquire_int(&scrsh_begun);
   video_driver_screen_set_shader(1, scrsh_files[SCRSH_MAIN]);
   scrsh_frames_until(scrsh_frame_begun, 200);
   scrsh_gate(true);
   video_thread_wait_idle();
   slot = scrsh_slot(1);
   d    = slot < VIDEO_SCREEN_SHADERS_SLOTS ? store->slot[slot].load : NULL;
   CHECK(d && !scrsh_load_busy(d) && d->state == SHADER_LOAD_COMPILING,
         "posted lane: no load part way to leave without room");
   if (d && !scrsh_load_busy(d) && d->state == SHADER_LOAD_COMPILING)
   {
      pass = d->current_pass;
      retro_atomic_store_release_int(&scrsh_hold, SCRSH_HOLD_FRAME);
      scrsh_frames_until(scrsh_frame_held_now, 200);
      filled = scrsh_ring_fill(scrsh_thr);
      scrsh_gate(false);
      video_driver_screen_shaders_tick();
      CHECK(scrsh_frame_held_now() && filled,
            "posted lane: a step with no room to post it was waited for");
      CHECK(store->slot[slot].load == d && !scrsh_load_busy(d)
            && d->state == SHADER_LOAD_COMPILING && d->current_pass == pass,
            "posted lane: a step with no room to post it was sent");
      retro_atomic_store_release_int(&scrsh_hold, 0);
   }
   scrsh_gate(false);
   scrsh_frames_until(scrsh_frame_built1, 2000);
   CHECK(scrsh_built(1), "posted lane: the step with no room was not "
         "asked again");

   /* A begin the driver refuses on the video thread: failed, once */
   begun = retro_atomic_load_acquire_int(&scrsh_begun);
   retro_atomic_store_release_int(&scrsh_screen_refuse, 1);
   video_driver_screen_set_shader(0, scrsh_files[SCRSH_B]);
   scrsh_run(6);
   video_thread_wait_idle();
   slot = scrsh_slot(0);
   CHECK(!retro_atomic_load_acquire_int(&scrsh_screen_refuse)
         && slot < VIDEO_SCREEN_SHADERS_SLOTS && store->slot[slot].failed
         && !store->slot[slot].load
         && begun == retro_atomic_load_acquire_int(&scrsh_begun),
         "posted lane: a begin refused on the video thread was not "
         "failed, or was begun again");

   /* Nowhere to post to, for good (no ring): failed once, no load */
   ring = scrsh_thr->deferred;
   video_thread_run_blocking(scrsh_ring_set, NULL);
   video_driver_screen_set_shader(0, scrsh_files[SCRSH_A]);
   scrsh_run(4);
   slot = scrsh_slot(0);
   CHECK(slot < VIDEO_SCREEN_SHADERS_SLOTS && store->slot[slot].failed
         && !store->slot[slot].load
         && begun == retro_atomic_load_acquire_int(&scrsh_begun),
         "posted lane: a begin with nowhere to post to was not failed");
   video_thread_run_blocking(scrsh_ring_set, ring);
   scrsh_lane_end("posted lane");
   if (failures == had)
      fprintf(stderr, "[pass] screen preset posted lane (the begin "
            "posted; with the ring full asked again; refused or with "
            "no ring failed once)\n");
}

static bool scrsh_alive_gone(void)
{
   return !scrsh_retired(scrsh_alive_gen);
}

/* Behind the wrapper: a preset stays while a queued frame names it
 * and while the stub holds a chain from it. */
static void lane_screen_shader_alive_wrapped(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   video_screen_shaders_t *store  = &video_st->screen_shaders;
   const unsigned shader          =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER);
   video_screen_values_t none;
   unsigned had = failures;
   unsigned slot;

   memset(&none, 0, sizeof(none));
   none.shader = VIDEO_SCREEN_SHADER_NONE;
   retro_atomic_store_release_int(&scrsh_wrap, 1);
   scrsh_views_on = true;
   scrsh_lane_begin(false, false);
   if (!retro_atomic_load_acquire_int(&scrsh_wrap))
   {
      scrsh_lane_end("wrapped alive lane");
      return;
   }
   retro_atomic_store_release_int(&scrsh_keep, 1);
   video_driver_screen_set_shader(0, scrsh_files[SCRSH_A]);
   scrsh_frames_until(scrsh_frame_built0, 2000);
   CHECK(scrsh_built(0), "wrapped alive lane: screen 1's preset never "
         "built");
   if ((slot = scrsh_slot(0)) < VIDEO_SCREEN_SHADERS_SLOTS)
   {
      scrsh_alive_gen = store->slot[slot].gen;
      /* a frame naming the preset is held on the video thread, more
       * queue behind it, and the slot retires */
      video_thread_wait_idle();
      retro_atomic_store_release_int(&scrsh_hold, SCRSH_HOLD_FRAME);
      scrsh_frames_until(scrsh_frame_held_now, 200);
      video_driver_screen_set(0, shader, &none);
      scrsh_run(2);
      CHECK(scrsh_frame_held_now() && scrsh_retired(scrsh_alive_gen),
            "wrapped alive lane: the preset went while a queued frame "
            "named it");
      CHECK(retro_atomic_load_acquire_int(&scrsh_frames_named) > 0,
            "wrapped alive lane: no frame named the preset");
      retro_atomic_store_release_int(&scrsh_hold, 0);
      scrsh_run(4);
      video_thread_wait_idle();
      CHECK(scrsh_retired(scrsh_alive_gen), "wrapped alive lane: the "
            "preset went while a chain built from it was held");
      retro_atomic_store_release_int(&scrsh_keep, 0);
      scrsh_frames_until(scrsh_alive_gone, 200);
      CHECK(!scrsh_retired(scrsh_alive_gen), "wrapped alive lane: the "
            "preset outlived the driver's release");
   }
   scrsh_lane_end("wrapped alive lane");
   if (failures == had)
      fprintf(stderr, "[pass] screen preset alive lane behind the wrapper "
            "(a queued frame, then a held chain, then the release)\n");
}

/* Behind the wrapper: a load dropped while its posted step is held,
 * and its cancel step posted while the video thread is held again */
static void lane_screen_shader_drop_wrapped(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   video_screen_shaders_t *store  = &video_st->screen_shaders;
   unsigned had = failures;
   unsigned slot;
   int gen;

   retro_atomic_store_release_int(&scrsh_wrap, 1);
   scrsh_lane_begin(false, false);
   if (!retro_atomic_load_acquire_int(&scrsh_wrap))
   {
      scrsh_lane_end("wrapped drop lane");
      return;
   }
   scrsh_passes = 4;
   retro_atomic_store_release_int(&scrsh_hold, SCRSH_HOLD_SCREEN);
   video_driver_screen_set_shader(0, scrsh_files[SCRSH_A]);
   scrsh_frames_until(scrsh_holding_now, 200);
   CHECK(scrsh_holding_now(), "wrapped drop lane: no step reached the "
         "video thread");
   if ((slot = scrsh_slot(0)) < VIDEO_SCREEN_SHADERS_SLOTS)
   {
      gen = store->slot[slot].gen;
      video_driver_screen_set_shader(0, scrsh_files[SCRSH_B]);
      scrsh_run(5);
      CHECK(scrsh_holding_now(), "wrapped drop lane: a tick waited for "
            "the held step");
      CHECK(scrsh_retired(gen) && !retro_atomic_load_acquire_int(
            &scrsh_cancels), "wrapped drop lane: the load was let go "
            "under its held step");
      /* the step ends and a frame is held in its place: the cancel
       * step is posted past it */
      scrsh_gate(true);
      retro_atomic_store_release_int(&scrsh_hold, SCRSH_HOLD_FRAME);
      scrsh_frames_until(scrsh_frame_held_now, 200);
      scrsh_gate(false);
      video_driver_screen_shaders_tick();
      CHECK(scrsh_frame_held_now(), "wrapped drop lane: the tick waited "
            "for the dropped load's cancel step");
      CHECK(!retro_atomic_load_acquire_int(&scrsh_cancels),
            "wrapped drop lane: a cancel step ran past the held frame");
      retro_atomic_store_release_int(&scrsh_hold, 0);
      scrsh_frames_until(scrsh_frame_built0, 2000);
      CHECK(retro_atomic_load_acquire_int(&scrsh_cancels) == 1,
            "wrapped drop lane: %d cancel steps for the dropped load",
            retro_atomic_load_acquire_int(&scrsh_cancels));
      CHECK(scrsh_built(0), "wrapped drop lane: the file in its place "
            "never built");
   }
   scrsh_lane_end("wrapped drop lane");
   if (failures == had)
      fprintf(stderr, "[pass] screen preset drop lane behind the wrapper "
            "(no tick waited for a held step or for the cancel step)\n");
}

/* Left and Right held on a Shader row, behind the wrapper; with
 * @steppers the passes step on the task thread */
static void lane_screen_shader_churn_threaded(bool steppers)
{
   const unsigned shader =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER);
   video_screen_values_t none;
   unsigned had = failures;
   unsigned i, s;

   memset(&none, 0, sizeof(none));
   none.shader = VIDEO_SCREEN_SHADER_NONE;
   retro_atomic_store_release_int(&scrsh_wrap, 1);
   scrsh_lane_begin(steppers, steppers);
   if (     !retro_atomic_load_acquire_int(&scrsh_wrap)
         || (steppers && !task_queue_is_threaded()))
   {
      scrsh_lane_end("threaded churn lane");
      fprintf(stderr, "[skip] screen preset churn lane behind the wrapper "
            "(%s)\n", steppers ? "steppers" : "posted steps");
      return;
   }
   /* a pass and the finalizing step */
   scrsh_passes = 1;
   for (i = 0; i < 30; i++)
   {
      for (s = 0; s < 2; s++)
      {
         switch ((i + s) % 3)
         {
            case 0:
               video_driver_screen_set_shader(s, scrsh_files[SCRSH_A]);
               break;
            case 1:
               video_driver_screen_set_shader(s, scrsh_files[SCRSH_B]);
               break;
            default:
               video_driver_screen_set(s, shader, &none);
               break;
         }
      }
      scrsh_run(1 + i % 4);
   }
   scrsh_lane_end("threaded churn lane");
   CHECK(retro_atomic_load_acquire_int(&scrsh_begun) > 0,
         "threaded churn lane: no load began");
   CHECK(!retro_atomic_load_acquire_int(&scrsh_overlaps)
         && !retro_atomic_load_acquire_int(&scrsh_crossed)
         && !retro_atomic_load_acquire_int(&scrsh_front_releases),
         "threaded churn lane: %d steps met another stepper's, %d "
         "crossings, %d offers let go by the main thread",
         retro_atomic_load_acquire_int(&scrsh_overlaps),
         retro_atomic_load_acquire_int(&scrsh_crossed),
         retro_atomic_load_acquire_int(&scrsh_front_releases));
   if (failures == had)
      fprintf(stderr, "[pass] screen preset churn lane behind the wrapper "
            "(30 picks, %s; %d loads, none left)\n",
            steppers ? "steppers" : "posted steps",
            retro_atomic_load_acquire_int(&scrsh_begun));
}

static bool scrsh_beside_done(void)
{
   return scrsh_main_finished() && scrsh_built(0);
}

/* A second main load inside a held screen pass: asked for without a
 * wait, it follows the first one, whose cancel step waits for the
 * screen's, and nobody touches the offers meanwhile; behind the wrapper
 * those are the video thread's. */
static void lane_screen_shader_cancel_beside(bool wrap)
{
   const char *name = wrap ? "wrapped cancel lane" : "cancel lane";
   unsigned had     = failures;

   retro_atomic_store_release_int(&scrsh_wrap, wrap ? 1 : 0);
   scrsh_lane_begin(true, true);
   if (     !task_queue_is_threaded()
         || (wrap && !retro_atomic_load_acquire_int(&scrsh_wrap)))
   {
      scrsh_lane_end(name);
      fprintf(stderr, "[skip] screen preset %s\n", name);
      return;
   }
   retro_atomic_store_release_int(&scrsh_hold, SCRSH_HOLD_SCREEN);
   video_driver_screen_set_shader(0, scrsh_files[SCRSH_A]);
   scrsh_frames_until(scrsh_holding_now, 2000);
   CHECK(scrsh_holding_now(), "%s: the screen's stepper never stepped",
         name);
   scrsh_main_done_from = retro_atomic_load_acquire_int(&scrsh_main_done);
   CHECK(scrsh_main_load(),
         "%s: the first main load was refused", name);
   CHECK(video_shader_apply_shader(config_get_ptr(), RARCH_SHADER_SLANG,
         scrsh_files[SCRSH_MAIN], false)
         && video_state_get_ptr()->shader_deferred.next,
         "%s: the second main load does not follow the first", name);
   CHECK(scrsh_holding_now(), "%s: a main load waited for the screen's "
         "held step", name);
   CHECK(!retro_atomic_load_acquire_int(&scrsh_crossed),
         "%s: the offers were touched, or a step ran, beside the "
         "screen's step (%d)", name,
         retro_atomic_load_acquire_int(&scrsh_crossed));
   CHECK(!retro_atomic_load_acquire_int(&scrsh_cancels)
         && !retro_atomic_load_acquire_int(&scrsh_beside),
         "%s: %d cancel steps, %d beside the screen's step", name,
         retro_atomic_load_acquire_int(&scrsh_cancels),
         retro_atomic_load_acquire_int(&scrsh_beside));
   scrsh_run(3);
   CHECK(scrsh_holding_now()
         && !retro_atomic_load_acquire_int(&scrsh_crossed)
         && !retro_atomic_load_acquire_int(&scrsh_overlaps),
         "%s: the held release or stepper did not wait for the screen's "
         "step", name);
   retro_atomic_store_release_int(&scrsh_hold, 0);
   scrsh_frames_until(scrsh_beside_done, 3000);
   CHECK(scrsh_beside_done(), "%s: not every load finished (screen %d, "
         "main %d)", name, scrsh_built(0),
         retro_atomic_load_acquire_int(&scrsh_main_done));
   CHECK(!retro_atomic_load_acquire_int(&scrsh_crossed)
         && !retro_atomic_load_acquire_int(&scrsh_overlaps)
         && retro_atomic_load_acquire_int(&scrsh_cancels) == 1
         && !retro_atomic_load_acquire_int(&scrsh_beside),
         "%s: %d crossings, %d stepper overlaps, %d cancels beside", name,
         retro_atomic_load_acquire_int(&scrsh_crossed),
         retro_atomic_load_acquire_int(&scrsh_overlaps),
         retro_atomic_load_acquire_int(&scrsh_beside));
   CHECK(!retro_atomic_load_acquire_int(&scrsh_front_releases),
         "%s: the main thread let go of the offers under threaded video",
         name);
   scrsh_lane_end(name);
   if (failures == had)
      fprintf(stderr, "[pass] screen preset %s (a second main load "
            "inside a held screen pass)\n", name);
}

/* A picked file is read on a task: the pick opens nothing, the screen
 * waits for it as for a build, and one replaced while it is read is
 * dropped */
static void lane_screen_shader_read_later(void)
{
   video_screen_shaders_t *store = &video_state_get_ptr()->screen_shaders;
   unsigned had = failures;
   unsigned i;

   scrsh_lane_begin(true, true);
   if (!task_queue_is_threaded())
   {
      scrsh_lane_end("read later lane");
      fprintf(stderr, "[skip] screen preset read later lane\n");
      return;
   }
   video_driver_screen_set_shader(0, scrsh_files[SCRSH_B]);
   i = scrsh_slot(0);
   CHECK(i < VIDEO_SCREEN_SHADERS_SLOTS && store->slot[i].read
         && !store->slot[i].preset && !store->slot[i].failed,
         "read later lane: the pick parsed the file itself");
   video_driver_screen_set_shader(0, scrsh_files[SCRSH_A]);
   i = scrsh_slot(0);
   CHECK(i < VIDEO_SCREEN_SHADERS_SLOTS && store->slot[i].read,
         "read later lane: the second pick parsed the file itself");
   scrsh_frames_until(scrsh_frame_built0, 3000);
   i = scrsh_slot(0);
   CHECK(scrsh_built(0) && i < VIDEO_SCREEN_SHADERS_SLOTS
         && store->slot[i].preset && !store->slot[i].read
         && retro_atomic_load_acquire_int(&scrsh_begun) == 1,
         "read later lane: the second file was not the one built (%d "
         "loads)", retro_atomic_load_acquire_int(&scrsh_begun));
   scrsh_lane_end("read later lane");
   if (failures == had)
      fprintf(stderr, "[pass] screen preset read later lane (picked, "
            "replaced while read, built)\n");
}

static void scrsh_main_ticks(bool (*until)(void))
{
   unsigned i;
   for (i = 0; i < 3000 && !until(); i++)
   {
      task_queue_check();
      video_driver_shader_deferred_tick();
      retro_sleep(1);
   }
}

static bool scrsh_main_idle(void)
{
   shader_load_deferred_t *d = &video_state_get_ptr()->shader_deferred;
   return !retro_atomic_load_acquire_int(&d->busy)
      && d->state == SHADER_LOAD_IDLE;
}

static bool scrsh_main_stepped_now(void)
{
   shader_load_deferred_t *d = &video_state_get_ptr()->shader_deferred;
   return retro_atomic_load_acquire_int(&d->busy)
      || retro_atomic_load_acquire_int(&scrsh_main_stepped);
}

/* A main load replaced, then turned off, with tasks building into it:
 * neither waits, and no cancel step comes, not from a step posted ahead
 * either, before they are through */
static void lane_screen_shader_main_replaced(bool wrap, bool stepper)
{
   shader_load_deferred_t *d = &video_state_get_ptr()->shader_deferred;
   unsigned had = failures;
   unsigned i;

   retro_atomic_store_release_int(&scrsh_wrap, wrap ? 1 : 0);
   scrsh_lane_begin(stepper, true);
   if (     !task_queue_is_threaded()
         || (wrap && !retro_atomic_load_acquire_int(&scrsh_wrap)))
   {
      scrsh_lane_end("replaced lane");
      fprintf(stderr, "[skip] main load replaced lane\n");
      return;
   }
   scrsh_main_passes = 200;
   CHECK(scrsh_main_load(), "replaced lane: the load was refused");
   scrsh_main_ticks(scrsh_main_stepped_now);
   retro_atomic_fetch_add_int(&d->builds, 1);
   CHECK(video_shader_apply_shader(config_get_ptr(), RARCH_SHADER_SLANG,
            scrsh_files[SCRSH_MAIN], false) && d->next,
         "replaced lane: the second load does not follow the first");
   CHECK(video_shader_apply_shader(config_get_ptr(), RARCH_SHADER_NONE,
            NULL, false) && d->next && !*d->next->preset_path,
         "replaced lane: none does not follow in its place");
   for (i = 0; i < 30; i++)
   {
      task_queue_check();
      video_driver_shader_deferred_tick();
      retro_sleep(1);
   }
   CHECK(d->next && !retro_atomic_load_acquire_int(&scrsh_cancels),
         "replaced lane: %d cancel steps under a build",
         retro_atomic_load_acquire_int(&scrsh_cancels));
   retro_atomic_fetch_add_int(&d->builds, -1);
   scrsh_main_ticks(scrsh_main_idle);
   CHECK(scrsh_main_idle() && !d->next
         && retro_atomic_load_acquire_int(&scrsh_cancels) == 1
         && retro_atomic_load_acquire_int(&scrsh_begun) == 1,
         "replaced lane: %d loads begun, %d cancel steps",
         retro_atomic_load_acquire_int(&scrsh_begun),
         retro_atomic_load_acquire_int(&scrsh_cancels));
   scrsh_main_passes = 2;
   scrsh_lane_end("replaced lane");
   if (failures == had)
      fprintf(stderr, "[pass] main load replaced lane (%s, %s; not waited "
            "for, ended after its builds)\n", wrap ? "wrapped" : "unwrapped",
            stepper ? "stepper" : "posted steps");
}

/* The main load's begin is posted: no tick waits for it. One replaced
 * before its answer was looked at is ended by its cancel step; one the
 * driver refuses is set at once */
static void lane_screen_shader_main_begin_posted(void)
{
   shader_load_deferred_t *d = &video_state_get_ptr()->shader_deferred;
   unsigned had = failures;
   unsigned i;
   int begun;

   retro_atomic_store_release_int(&scrsh_wrap, 1);
   scrsh_lane_begin(true, true);
   if (     !task_queue_is_threaded()
         || !retro_atomic_load_acquire_int(&scrsh_wrap))
   {
      scrsh_lane_end("posted begin lane");
      fprintf(stderr, "[skip] main load posted begin lane\n");
      return;
   }
   scrsh_main_done_from = retro_atomic_load_acquire_int(&scrsh_main_done);
   begun = retro_atomic_load_acquire_int(&scrsh_begun);
   retro_atomic_store_release_int(&scrsh_hold, SCRSH_HOLD_MAIN_BEGIN);
   CHECK(video_shader_apply_shader(config_get_ptr(), RARCH_SHADER_SLANG,
            scrsh_files[SCRSH_MAIN], false),
         "posted begin lane: the load was refused");
   scrsh_main_ticks(scrsh_holding_now);
   for (i = 0; i < 5; i++)
      video_driver_shader_deferred_tick();
   CHECK(scrsh_holding_now() && d->begin == SHADER_LOAD_BEGIN_POSTED,
         "posted begin lane: a tick waited for the begin");
   /* replaced, twice: nor does that wait for the begin */
   CHECK(video_shader_apply_shader(config_get_ptr(), RARCH_SHADER_SLANG,
            scrsh_files[SCRSH_MAIN], false)
         && video_shader_apply_shader(config_get_ptr(), RARCH_SHADER_SLANG,
            scrsh_files[SCRSH_MAIN], false),
         "posted begin lane: the second load was refused");
   CHECK(scrsh_holding_now() && d->next,
         "posted begin lane: a replaced load waited for its begin");
   retro_atomic_store_release_int(&scrsh_hold, 0);
   scrsh_main_ticks(scrsh_main_finished);
   CHECK(retro_atomic_load_acquire_int(&scrsh_cancels) == 1,
         "posted begin lane: %d cancel steps for the replaced load",
         retro_atomic_load_acquire_int(&scrsh_cancels));
   scrsh_main_ticks(scrsh_main_finished);
   CHECK(scrsh_main_finished()
         && retro_atomic_load_acquire_int(&scrsh_begun) == begun + 2,
         "posted begin lane: the second load never finished");
   retro_atomic_store_release_int(&scrsh_main_refuse, 1);
   CHECK(video_shader_apply_shader(config_get_ptr(), RARCH_SHADER_SLANG,
            scrsh_files[SCRSH_MAIN], false),
         "posted begin lane: the third load was refused");
   scrsh_main_ticks(scrsh_main_idle);
   CHECK(scrsh_main_idle() && !SHADER_LOAD_IS_BEGINNING(d) && !d->parsed
         && !retro_atomic_load_acquire_int(&scrsh_main_refuse),
         "posted begin lane: a refused begin was left pending");
   scrsh_lane_end("posted begin lane");
   if (failures == had)
      fprintf(stderr, "[pass] main load posted begin lane (no tick waited; "
            "replaced, refused)\n");
}

/* A release held for a main load whose begin then failed is not the
 * next load's under threaded video: its stepper starts at once and the
 * main thread lets go of no offers */
static void lane_screen_shader_release_stale(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned had = failures;

   scrsh_lane_begin(true, true);
   if (!task_queue_is_threaded())
   {
      scrsh_lane_end("stale release lane");
      fprintf(stderr, "[skip] screen preset stale release lane\n");
      return;
   }
   retro_atomic_store_release_int(&scrsh_hold, SCRSH_HOLD_SCREEN);
   video_driver_screen_set_shader(0, scrsh_files[SCRSH_A]);
   scrsh_frames_until(scrsh_holding_now, 2000);
   CHECK(scrsh_holding_now(), "stale release lane: the screen's stepper "
         "never stepped");
   retro_atomic_store_release_int(&scrsh_main_refuse, 1);
   (void)scrsh_main_load();
   CHECK(!retro_atomic_load_acquire_int(&scrsh_main_refuse)
         && video_st->shader_deferred.state == SHADER_LOAD_IDLE,
         "stale release lane: the main load's begin was not refused");
   retro_atomic_store_release_int(&scrsh_hold, 0);
   scrsh_frames_until(scrsh_frame_built0, 2000);
   scrsh_lane_end("stale release lane");

   retro_atomic_store_release_int(&scrsh_wrap, 1);
   scrsh_lane_begin(true, true);
   if (retro_atomic_load_acquire_int(&scrsh_wrap))
   {
      scrsh_main_done_from =
         retro_atomic_load_acquire_int(&scrsh_main_done);
      CHECK(scrsh_main_load(),
            "stale release lane: the main load was refused");
      CHECK(video_st->shader_deferred.stepper != NULL,
            "stale release lane: the stepper was held for a release "
            "left from an earlier load");
      scrsh_frames_until(scrsh_main_finished, 3000);
      CHECK(scrsh_main_finished(), "stale release lane: the main load "
            "never finished");
      CHECK(!retro_atomic_load_acquire_int(&scrsh_front_releases),
            "stale release lane: the main thread let go of the offers "
            "under threaded video");
   }
   scrsh_lane_end("stale release lane");
   if (failures == had)
      fprintf(stderr, "[pass] screen preset stale release lane (a held "
            "release does not outlive its load)\n");
}

/* Threaded Video set with no wrapper installed, as a hardware core
 * the wrapper cannot take leaves it: loads run as without the setting */
static void lane_screen_shader_setting_unwrapped(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   video_screen_shaders_t *store  = &video_st->screen_shaders;
   const unsigned shader          =
      VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER);
   video_screen_values_t none;
   unsigned had = failures;
   unsigned slot;
   int begun;

   memset(&none, 0, sizeof(none));
   none.shader = VIDEO_SCREEN_SHADER_NONE;
   scrsh_lane_begin(false, false);
   *video_driver_get_threaded() = true;
   video_driver_screen_set_shader(0, scrsh_files[SCRSH_A]);
   scrsh_frames_until(scrsh_frame_built0, 200);
   CHECK(scrsh_built(0), "unwrapped setting lane: the preset never built "
         "(%d loads begun)", retro_atomic_load_acquire_int(&scrsh_begun));

   /* a dropped load gets its cancel step */
   scrsh_passes     = 8;
   scrsh_begun_from = retro_atomic_load_acquire_int(&scrsh_begun);
   video_driver_screen_set_shader(0, scrsh_files[SCRSH_B]);
   scrsh_frames_until(scrsh_frame_begun, 200);
   video_driver_screen_set(0, shader, &none);
   scrsh_run(4);
   CHECK(retro_atomic_load_acquire_int(&scrsh_cancels) == 1
         && retro_atomic_load_acquire_int(&scrsh_begun)
            == retro_atomic_load_acquire_int(&scrsh_ended),
         "unwrapped setting lane: %d cancel steps for the dropped load, "
         "%d loads begun, %d ended",
         retro_atomic_load_acquire_int(&scrsh_cancels),
         retro_atomic_load_acquire_int(&scrsh_begun),
         retro_atomic_load_acquire_int(&scrsh_ended));

   /* a begin the driver refuses is failed once, not begun again */
   begun = retro_atomic_load_acquire_int(&scrsh_begun);
   retro_atomic_store_release_int(&scrsh_screen_refuse, 1);
   video_driver_screen_set_shader(1, scrsh_files[SCRSH_MAIN]);
   scrsh_run(6);
   slot = scrsh_slot(1);
   CHECK(!retro_atomic_load_acquire_int(&scrsh_screen_refuse)
         && slot < VIDEO_SCREEN_SHADERS_SLOTS && store->slot[slot].failed
         && !store->slot[slot].load
         && begun == retro_atomic_load_acquire_int(&scrsh_begun),
         "unwrapped setting lane: a refused begin was not failed, or was "
         "begun again");
   *video_driver_get_threaded() = false;
   scrsh_lane_end("unwrapped setting lane");
   if (failures == had)
      fprintf(stderr, "[pass] screen preset unwrapped setting lane "
            "(Threaded Video set, no wrapper: built, dropped with its "
            "cancel step, a refused begin failed once)\n");
}

static bool scrsh_two_begun(void)
{
   return retro_atomic_load_acquire_int(&scrsh_begun) >= 2;
}

/* The driver's teardown with a screen load in flight. @kind 0: a
 * slot's, its stepper inside a step; 1: a dropped one waiting on the
 * retired list; 2: one stepping on the chain's thread; 3: as 0, with
 * the main load begun beside it; 4: two stepping on the chain's
 * thread; 5: one that ended on the video thread and no tick has let
 * go; 6: one whose posted step is held on the video thread through
 * the teardown. With @toggle the teardown is Threaded Video switched over, so
 * the setting no longer says what is installed. False when the case
 * could not run. */
static bool scrsh_teardown_case(bool wrap, unsigned kind, bool toggle)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   video_screen_shaders_t *store  = &video_st->screen_shaders;
   const video_screen_shaders_retired_t *retired;
   shader_load_deferred_t *d;
   int flags                      = DRIVER_VIDEO_MASK | DRIVER_INPUT_MASK;
   bool steppers                  = kind == 0 || kind == 1 || kind == 3;
   int cancels                    = 1;
   unsigned i, left = 0;

   retro_atomic_store_release_int(&scrsh_wrap, wrap ? 1 : 0);
   scrsh_lane_begin(steppers, steppers);
   if (     (steppers && !task_queue_is_threaded())
         || (wrap && !retro_atomic_load_acquire_int(&scrsh_wrap)))
   {
      scrsh_lane_end("teardown lane");
      fprintf(stderr, "[skip] screen preset teardown case (wrapper %d, "
            "kind %u, toggle %d)\n", wrap, kind, toggle);
      return false;
   }
   scrsh_passes     = kind == 5 ? 1 : 8;
   scrsh_begun_from = 0;
   if (steppers || kind == 6)
      retro_atomic_store_release_int(&scrsh_hold, SCRSH_HOLD_SCREEN);
   else if (kind == 5)
      retro_atomic_store_release_int(&scrsh_hold, SCRSH_HOLD_BEGIN);
   if (kind == 6)
      retro_atomic_store_release_int(&scrsh_hold_ms, 200);
   video_driver_screen_set_shader(0, scrsh_files[SCRSH_A]);
   if (kind == 4)
      video_driver_screen_set_shader(1, scrsh_files[SCRSH_B]);
   if (steppers)
      scrsh_frames_until(scrsh_holding_now, 2000);
   else if (kind == 5 || kind == 6)
      scrsh_frames_until(scrsh_holding_now, 200);
   else if (kind == 4)
      scrsh_frames_until(scrsh_two_begun, 200);
   else
      scrsh_frames_until(scrsh_frame_begun, 200);
   i = scrsh_slot(0);
   d = i < VIDEO_SCREEN_SHADERS_SLOTS ? store->slot[i].load : NULL;
   CHECK(d, "teardown lane (%d, %u, %d): no load in flight", wrap, kind,
         toggle);
   if (kind == 1)
   {
      video_driver_screen_set_shader(0, scrsh_files[SCRSH_B]);
      scrsh_run(3);
      CHECK(store->retired && store->retired->load,
            "teardown lane (%d, %u, %d): no dropped load waiting", wrap,
            kind, toggle);
   }
   else if (kind == 3)
   {
      CHECK(scrsh_main_load(),
            "teardown lane (%d, %u, %d): the main load was refused", wrap,
            kind, toggle);
      cancels = 2;
   }
   else if (kind == 4)
   {
      i = scrsh_slot(1);
      CHECK(i < VIDEO_SCREEN_SHADERS_SLOTS && store->slot[i].load,
            "teardown lane (%d, %u, %d): no second load in flight", wrap,
            kind, toggle);
      cancels = 2;
   }
   else if (kind == 5 && d)
   {
      /* its steps asked for by hand, up to the one that ends it */
      retro_atomic_store_release_int(&scrsh_hold, 0);
      for (i = 0; i < 2000; i++)
      {
         if (!scrsh_load_busy(d))
         {
            if (d->state != SHADER_LOAD_COMPILING)
               break;
            video_driver_screen_shaders_tick();
         }
         retro_sleep(1);
      }
      CHECK(!scrsh_load_busy(d) && d->state == SHADER_LOAD_DONE,
            "teardown lane (%d, %u, %d): the load did not end ahead of "
            "the teardown", wrap, kind, toggle);
      cancels = 0;
   }
   if (kind == 6)
      CHECK(scrsh_holding_now(), "teardown lane (%d, %u, %d): no step "
            "held on the video thread", wrap, kind, toggle);
   else
      retro_atomic_store_release_int(&scrsh_hold, 0);
   scrsh_reinit = true;
   if (toggle)
      set_threaded_via_setting(!wrap);
   else
      command_event(CMD_EVENT_REINIT, &flags);
   for (i = 0; i < VIDEO_SCREEN_SHADERS_SLOTS; i++)
      if (store->slot[i].load)
         left++;
   for (retired = store->retired; retired; retired = retired->next)
      if (retired->load)
         left++;
   CHECK(!left, "teardown lane (%d, %u, %d): %u loads outlived the "
         "driver", wrap, kind, toggle, left);
   CHECK(retro_atomic_load_acquire_int(&scrsh_begun)
         == retro_atomic_load_acquire_int(&scrsh_ended),
         "teardown lane (%d, %u, %d): %d loads begun, %d ended by the "
         "teardown", wrap, kind, toggle,
         retro_atomic_load_acquire_int(&scrsh_begun),
         retro_atomic_load_acquire_int(&scrsh_ended));
   CHECK(retro_atomic_load_acquire_int(&scrsh_cancels) == cancels
         && !retro_atomic_load_acquire_int(&scrsh_crossed)
         && !retro_atomic_load_acquire_int(&scrsh_beside)
         && !retro_atomic_load_acquire_int(&scrsh_cancel_ended),
         "teardown lane (%d, %u, %d): %d cancel steps (wanted %d), %d "
         "crossings, %d beside a step, %d on a load that had ended", wrap,
         kind, toggle, retro_atomic_load_acquire_int(&scrsh_cancels),
         cancels, retro_atomic_load_acquire_int(&scrsh_crossed),
         retro_atomic_load_acquire_int(&scrsh_beside),
         retro_atomic_load_acquire_int(&scrsh_cancel_ended));
   scrsh_lane_end("teardown lane");
   if (toggle)
   {
      set_threaded_via_setting(false);
      scrsh_run(2);
   }
   return true;
}

static void lane_screen_shader_teardown(void)
{
   /* wrapper, kind, toggle. The main load's cancel (kind 3) follows the
    * setting, so it is not toggled; two loads are in flight at once
    * only without the wrapper; kinds 5 and 6 are the video thread's */
   static const unsigned char cases[][3] = {
      {0, 0, 0}, {1, 0, 0}, {0, 0, 1}, {1, 0, 1},
      {0, 1, 0}, {1, 1, 0}, {0, 1, 1}, {1, 1, 1},
      {0, 2, 0}, {1, 2, 0}, {0, 2, 1}, {1, 2, 1},
      {0, 3, 0}, {1, 3, 0},
      {0, 4, 0}, {0, 4, 1},
      {1, 5, 0}, {1, 5, 1},
      {1, 6, 0}, {1, 6, 1}
   };
   unsigned had = failures;
   unsigned i, ran = 0;
   for (i = 0; i < ARRAY_SIZE(cases); i++)
      if (scrsh_teardown_case(cases[i][0] != 0, cases[i][1],
               cases[i][2] != 0))
         ran++;
   if (failures == had && ran == ARRAY_SIZE(cases))
      fprintf(stderr, "[pass] screen preset teardown lane (%u cases: a "
            "slot's load, a dropped one, posted ones, the main load "
            "beside, two at once, one already ended, one held on the "
            "video thread; by a restart and by a Threaded Video "
            "switch)\n", ran);
}
#endif

#include "hdr_surface.h"
#include "still_surface.h"
#include "surface_pitch.h"
#include "preview_surface.h"

#ifdef __APPLE__
/* ------------------------------------------------------------------ */
/* Lane: a Metal hardware core on the real driver                       */
/*   The core clears a texture per sync index to a color and hands it   */
/*   over (libretro_metal.h). What is on the screen has to be that      */
/*   color, and after the core changes it the new one, with threaded    */
/*   video off and on, and again after going back: the switches restart */
/*   the video and with it the core's context.                          */
/* ------------------------------------------------------------------ */

/* The core draws the color and it is what the screen shows */
static void hw_metal_shows(unsigned rgb, const char *name)
{
   unsigned dims          = 0;
   unsigned frames        = hwlane_core_call("harness_core_hw_metal_frames");
   uint8_t *pixels;
   void (*color)(unsigned) = (void (*)(unsigned))dylib_proc(
         runloop_state_get_ptr()->lib_handle, "harness_core_hw_metal_color");

   color(rgb);
   run_frames(12);
   frames = hwlane_core_call("harness_core_hw_metal_frames") - frames;
   CHECK(frames >= 6, "%s: the core drew only %u of 12 frames", name, frames);
   pixels = frame_mem_lane_read(&dims);
   CHECK(pixels != NULL, "%s: no read", name);
   if (pixels)
   {
      const uint8_t *p = pixels + ((size_t)(VIDEO_SCALE_H(dims) / 2)
            * VIDEO_SCALE_W(dims) + VIDEO_SCALE_W(dims) / 2) * 3;
      int blue  = (int)( rgb        & 0xff) - p[0];
      int green = (int)((rgb >>  8) & 0xff) - p[1];
      int red   = (int)((rgb >> 16) & 0xff) - p[2];
      CHECK(abs(red) <= 2 && abs(green) <= 2 && abs(blue) <= 2,
            "%s: %02x%02x%02x is on the screen, the core drew %06x", name,
            p[2], p[1], p[0], rgb);
      free(pixels);
   }
}

/* A video restart, with the core asking for its context to be kept
 * (cache_context) or not. Kept, it is told nothing and draws on with the
 * textures, the queue and the interface it has. */
static void hw_metal_restart(bool keep, unsigned rgb, const char *name)
{
   int flags         = DRIVER_VIDEO_MASK | DRIVER_INPUT_MASK;
   unsigned resets   = hwlane_core_call("harness_core_hw_metal_resets");
   unsigned destroys = hwlane_core_call("harness_core_hw_metal_destroys");

   video_state_get_ptr()->hw_render.cache_context = keep;
   command_event(CMD_EVENT_REINIT, &flags);
   resets   = hwlane_core_call("harness_core_hw_metal_resets") - resets;
   destroys = hwlane_core_call("harness_core_hw_metal_destroys") - destroys;
   CHECK(resets == (keep ? 0 : 1) && destroys == resets,
         "%s: a restart destroyed the context %u and reset it %u time(s), %s",
         name, destroys, resets, keep ? "kept" : "not kept");
   hw_metal_shows(rgb, name);
}

static void lane_hw_metal_mode(bool threaded, const char *name)
{
   static const unsigned colors[3] = { 0xc8285a, 0x2864c8, 0x50be3c };
   dylib_t lib = runloop_state_get_ptr()->lib_handle;
   unsigned c, mask, indices = 0;

   if (!lib || !dylib_proc(lib, "harness_core_hw_metal_color"))
   {
      CHECK(0, "%s: harness core lacks its exports", name);
      return;
   }
   set_threaded_via_setting(threaded);
   if (menu_is_up())
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(6);
   expect_wrapper(threaded, name);
   CHECK(hwlane_core_call("harness_core_hw_metal_active"),
         "%s: the core got no Metal interface", name);
   hwlane_core_call("harness_core_hw_metal_indices");

   for (c = 0; c < 3; c++)
      hw_metal_shows(colors[c], name);

   for (mask = hwlane_core_call("harness_core_hw_metal_indices"); mask;
         mask &= mask - 1)
      indices++;
   CHECK(indices > 1, "%s: the core rendered into the texture it had just "
         "handed over", name);

   hw_metal_restart(true,  colors[0], name);
   hw_metal_restart(true,  colors[1], name);
   hw_metal_restart(false, colors[2], name);
   /* The next mode change finds a core that keeps its context, holding an
    * interface that is not the one in front any more */
   video_state_get_ptr()->hw_render.cache_context = true;
}

static void lane_hw_metal(void)
{
   unsigned had    = failures;
   unsigned resets   = hwlane_core_call("harness_core_hw_metal_resets");
   unsigned destroys = hwlane_core_call("harness_core_hw_metal_destroys");
   lane_hw_metal_mode(false, "Metal hardware core lane, threaded off");
   lane_hw_metal_mode(true,  "Metal hardware core lane, threaded on");
   lane_hw_metal_mode(false, "Metal hardware core lane, threaded off again");
   resets   = hwlane_core_call("harness_core_hw_metal_resets") - resets;
   destroys = hwlane_core_call("harness_core_hw_metal_destroys") - destroys;
   CHECK(destroys == resets, "Metal hardware core lane: %u context resets, "
         "%u destroyed", resets, destroys);
   if (failures == had)
      fprintf(stderr, "[pass] Metal hardware core lane (%u context resets)\n",
            resets);
}
#endif

int main(int argc, char *argv[])
{
   char cfg_path[512];
   char dir[400];
   /* NULL past the last argument, as a real main()'s argv is: the
    * option parser reads up to that. */
   char *rarch_argv[8] = {0};
   int rarch_argc = 0;
   FILE *cfg;
   char core_path[512];
   unsigned cycles = argc > 1 ? (unsigned)atoi(argv[1]) : 10;

   lane_presentable_teardown();

   /* A scratch directory of our own. path_mkdir() rather than a
    * shell: on Windows system() is cmd.exe, which has no mkdir -p and
    * reads /tmp as a switch. TMPDIR, then TEMP (Windows), then /tmp. */
   {
      const char *tmp = getenv("TMPDIR");
      if (!tmp || !*tmp)
         tmp = getenv("TEMP");
      if (!tmp || !*tmp)
         tmp = "/tmp";
      snprintf(dir, sizeof(dir), "%s/threaded_video_harness_%ld",
            tmp, (long)getpid());
   }
   if (!path_mkdir(dir))
      return 1;
   strlcpy(harness_dir, dir, sizeof(harness_dir));

   snprintf(cfg_path, sizeof(cfg_path), "%s/harness.cfg", dir);
   if ((cfg = fopen(cfg_path, "wb")))
   {
      /* The null driver by default. A real driver from the
       * environment runs the same lanes through a real context: the
       * CI Vulkan lane names "vulkan" and runs on lavapipe under the
       * validation layer, so destroying an image or a buffer a frame
       * still reads is a logged validation error rather than luck. */
      fprintf(cfg, "video_driver = \"%s\"\n",
            getenv("HARNESS_VIDEO_DRIVER")
            ? getenv("HARNESS_VIDEO_DRIVER") : "null");
      if (getenv("HARNESS_HDR_MODE"))
      {
         fprintf(cfg, "video_hdr_enable = \"true\"\nvideo_hdr_mode = \"%s\"\n",
               getenv("HARNESS_HDR_MODE"));
         fprintf(cfg, "video_hdr_menu_nits = \"203\"\nvideo_hdr_expand_gamut = \"0\"\n");
      }
      /* The log-capture lane owns its sink without a power-profile writer. */
      fprintf(cfg, "gamemode_enable = \"false\"\n");
      fprintf(cfg, "audio_driver = \"null\"\n");
      fprintf(cfg, "input_driver = \"null\"\n");
      fprintf(cfg, "input_joypad_driver = \"null\"\n");
      fprintf(cfg, "menu_driver = \"%s\"\n",
            (getenv("HARNESS_STILL_ONLY") || getenv("HARNESS_PREVIEW_FILE")) ? "ozone" : "rgui");
      if (getenv("HARNESS_MENU_UPSCALE"))
         fprintf(cfg, "rgui_internal_upscale_level = \"%s\"\n",
               getenv("HARNESS_MENU_UPSCALE"));
      fprintf(cfg, "video_threaded = \"false\"\n");
      fprintf(cfg, "video_vsync = \"false\"\n");
      fprintf(cfg, "menu_pause_libretro = \"true\"\n");
      /* The window is never the active one - the harness is run from
       * a terminal, and on macOS the application never becomes key -
       * and the default pauses the core while it is not (that is the
       * "Paused" in the corner). Every lane counts frames the core
       * ran; a paused core runs none. */
      fprintf(cfg, "pause_nonactive = \"false\"\n");
      fprintf(cfg, "config_save_on_exit = \"false\"\n");
      /* Tunable from the environment so the task worker can be kept
       * out of the process: TSan's registry never observes that
       * thread finishing when the frontend is booted from a foreign
       * main(), and the join at exit spins inside libtsan. The
       * shipping binary exits cleanly under TSan with the same tree,
       * and the wrapper under test does not depend on this. */
      fprintf(cfg, "threaded_data_runloop_enable = \"%s\"\n",
            getenv("HARNESS_THREADED_TASKS") ? "true" : "false");
      fclose(cfg);
   }

   /* Frontend logging on request: the CI Vulkan lane reads the
    * validation layer's reports off RARCH_ERR and fails on any. */
   if (getenv("HARNESS_VERBOSE"))
      verbosity_enable();

   config_file_set_io_default(config_file_io_filestream());
   rtime_init();
   retroarch_config_init();
   retroarch_ctl(RARCH_CTL_STATE_FREE, NULL);
   frontend_driver_init_first(NULL);

#ifdef HARNESS_WRAP_CALLOC
   lane_driver_struct_alloc();
#endif

   rarch_argv[rarch_argc++] = (char*)"retroarch";
   rarch_argv[rarch_argc++] = (char*)"--config";
   rarch_argv[rarch_argc++] = cfg_path;
   /* The harness core, built next to this binary by build.sh. Either
    * separator: Windows argv[0] carries backslashes. */
   {
      const char *slash = strrchr(argv[0], '/');
#ifdef _WIN32
      const char *bslash = strrchr(argv[0], '\\');
      if (bslash && (!slash || bslash > slash))
         slash = bslash;
#endif
      {
         int dirlen = slash ? (int)(slash - argv[0]) : 1;
         snprintf(core_path, sizeof(core_path), "%.*s/harness_core.so",
               dirlen, slash ? argv[0] : ".");
      }
   }
   rarch_argv[rarch_argc++] = (char*)"-L";
   rarch_argv[rarch_argc++] = core_path;
   /* Frontend logging on request: a real driver under the validation
    * layer reports through RARCH_ERR, and the CI Vulkan lane reads
    * those lines. */
   if (getenv("HARNESS_VERBOSE"))
      rarch_argv[rarch_argc++] = (char*)"-v";

   CHECK(!(video_driver_views_status() & VIDEO_VIEWS_CAP_BLENDS),
         "stack caps: compositor support before video init");
   if (!retroarch_main_init(rarch_argc, rarch_argv))
   {
      fprintf(stderr, "FAIL: retroarch_main_init failed\n");
      return 1;
   }
#ifdef _WIN32
   /* As the program does next: it destroys a window no driver takes */
   ui_companion_driver_init_first(false, false, 0);
#endif
   {
      const char *requested = getenv("HARNESS_VIDEO_DRIVER");
      const char *actual    = video_driver_get_ident();
      if (requested && (!actual || strcmp(requested, actual)))
      {
         fprintf(stderr, "FAIL: requested video driver %s, initialized %s\n",
               requested, actual ? actual : "none");
         failures++;
         goto shutdown;
      }
   }

   if (getenv("HARNESS_MENU_UPSCALE"))
   {
      unsigned requested = (unsigned)strtoul(getenv("HARNESS_MENU_UPSCALE"), NULL, 10);
      CHECK(config_get_ptr()->uints.menu_rgui_internal_upscale_level == requested,
            "requested RGUI upscale %u, initialized %u", requested,
            config_get_ptr()->uints.menu_rgui_internal_upscale_level);
   }

   /* The core starts without content and the menu closed. Run it,
    * then open the menu, which is the state the reported sequence
    * starts from. */
   run_frames(5);
   CHECK(runloop_state_get_ptr()->current_core_type != CORE_TYPE_DUMMY,
         "harness core did not start (dummy core running)");
   CHECK(!menu_is_up(), "menu up after starting a core");
   command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   run_frames(5);
   CHECK(menu_is_up(), "menu did not open");
   expect_wrapper(false, "boot");

   if (getenv("HARNESS_PREVIEW_FILE"))
   {
      lane_preview_surface(getenv("HARNESS_PREVIEW_FILE"));
      goto shutdown;
   }

   if (getenv("HARNESS_SURFACE_4K_ONLY"))
   {
      lane_surface_4k();
      goto shutdown;
   }

   if (getenv("HARNESS_SURFACE_PITCH_ONLY"))
   {
      lane_surface_pitch();
      goto shutdown;
   }

   if (getenv("HARNESS_STILL_ONLY"))
   {
      lane_still_surface();
      goto shutdown;
   }

   if (getenv("HARNESS_SCREENSHOT_ONLY"))
   {
      lane_screenshot_begin();
      goto shutdown;
   }
   if (getenv("HARNESS_RECORD_ONLY"))
   {
      lane_record_format();
      lane_record_order();
      lane_record_lend();
      lane_record_fit();
      goto shutdown;
   }
   if (getenv("HARNESS_HDR_MODE"))
   {
      lane_hdr_surface();
      goto shutdown;
   }

   if (getenv("HARNESS_MOVIE_GPU_ONLY"))
   {
      lane_surface_import();
      lane_movie_gpu();
      goto shutdown;
   }

   if (getenv("HARNESS_MOVIE_ONLY"))
   {
      lane_movie_ring();
      goto shutdown;
   }

#ifdef __APPLE__
   if (getenv("HARNESS_CORE_HW_METAL"))
   {
      lane_hw_metal();
      goto shutdown;
   }
#endif

   /* The harness core as a hardware core: its own lanes, alone. */
   if (getenv("HARNESS_CORE_HW_VULKAN"))
   {
      if (hwlane_core_call("harness_core_hw_cached"))
      {
         lane_hw_cached_context();
         lane_hw_cached_queue_lock();
      }
      else
      {
         lane_hw_ring_sync();
         lane_hw_frame_path_heap();
#ifdef HAVE_TEMPORAL_UPSCALER
         lane_hw_ring_upscaler();
#endif
         lane_hw_max_geometry();
         lane_hw_image_lifetime(core_path);
      }
      goto shutdown;
   }

   if (getenv("HARNESS_RECORD_GPU_LEASE"))
   {
      record_gpu_stop_in_flight();
      goto shutdown;
   }
   if (getenv("HARNESS_READ_LEND_ONLY"))
   {
      lane_cached_framebuffer();
      goto shutdown;
   }
   if (getenv("HARNESS_SCREEN_SHADERS_ONLY"))
   {
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
      lane_screen_shader_preset_alive();
      lane_screen_shader_drop_no_wait();
      lane_screen_shader_unload_mid_load();
      lane_screen_shader_blob_turns();
      lane_screen_shader_blob_cross();
#ifdef HAVE_THREADS
      lane_screen_shader_posted();
      lane_screen_shader_alive_wrapped();
      lane_screen_shader_drop_wrapped();
      lane_screen_shader_churn_threaded(false);
      lane_screen_shader_churn_threaded(true);
      lane_screen_shader_cancel_beside(true);
      lane_screen_shader_release_stale();
      lane_screen_shader_main_begin_posted();
      lane_screen_shader_read_later();
      lane_screen_shader_main_replaced(true, false);
      lane_screen_shader_main_replaced(true, true);
      lane_screen_shader_main_replaced(false, true);
#endif
      lane_screen_shader_cancel_beside(false);
      lane_screen_shader_setting_unwrapped();
      lane_screen_shader_teardown();
#endif
      goto shutdown;
   }
   if (getenv("HARNESS_MENU_ONLY"))
   {
      lane_menu_texture();
      goto shutdown;
   }
   if (getenv("HARNESS_CAPACITY_ONLY"))
   {
      lane_max_geometry_live();
      goto shutdown;
   }
   if (getenv("HARNESS_PIXEL_ONLY"))
   {
      lane_pixel_format();
      goto shutdown;
   }
   if (getenv("HARNESS_PACING_ONLY"))
   {
      lane_display_pacing();
      lane_first_present_hold();
      lane_vblank_pacing();
      lane_blocking_present();
      lane_pacing_queue_drain();
      lane_pacing_fast_display();
      lane_pacing_after_stall();
      lane_pacing_rate();
      lane_display_frame_time();
      goto shutdown;
   }
   if (getenv("HARNESS_GEOMETRY_ONLY"))
   {
      set_threaded_via_setting(false);
      lane_viewport_snapshot_borrow();
      lane_environment_debug_logging();
      lane_square_pixel_geometry();
      lane_aspect_hint_changes();
      lane_av_info_recording();
      lane_av_info_silent_audio();
      lane_av_info_changes();
      lane_max_geometry_capacity();
      lane_reinit_frame_ownership();
      lane_nonblock_queue();
      lane_geometry_burst();
      lane_reentrant_from_frame();
      goto shutdown;
   }
   if (getenv("HARNESS_LAYER_LEND_ONLY"))
   {
      test_layer_lend();
      goto shutdown;
   }
   if (getenv("HARNESS_LAYER_UPLOAD_ALPHA_ONLY"))
   {
      test_layer_upload_alpha();
      goto shutdown;
   }
   if (getenv("HARNESS_STACK_CAPS_ONLY"))
   {
      test_stack_caps();
#ifdef HAVE_SLANG
      test_stack_hdr_caps();
#endif
      goto shutdown;
   }
#ifdef HAVE_VIDEO_WINDOWS
   if (getenv("HARNESS_WINDOW_RESTRICTION_ONLY"))
   {
      lane_window_layout_lent();
      test_window_redraw_restriction();
      goto shutdown;
   }
#endif
   if (getenv("HARNESS_STACK_REDRAW_ONLY"))
   {
      /* The fixture's texture handles are only meaningful to its
       * stub. A real backend would try to draw with them. */
      if (real_driver())
         CHECK(false, "stack redraw requires the default test driver");
      else
      {
         test_stack_redraw();
         test_cached_views(false);
         test_cached_views(true);
      }
      goto shutdown;
   }
#if defined(HAVE_VULKAN) && defined(HAVE_WAYLAND)
   if (getenv("HARNESS_VULKAN_DEFERRED_ONLY"))
   {
      CHECK(real_driver() && !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "vulkan"),
            "Vulkan no-slot test requires the Vulkan driver");
      if (real_driver() && !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "vulkan"))
         lane_vulkan_deferred_frame();
      goto shutdown;
   }
#endif
   lane_line_separation();
   lane_vp_params_publish();
   lane_toggle_cycle(cycles);
   lane_reinit_under_wrapper(cycles / 2 + 1);
   lane_stub_frame_switch();
#ifdef HAVE_GFX_WIDGETS
   lane_threaded_off_in_flight();
#endif
   lane_toggle_in_game(cycles);
   lane_driver_pacing();
   lane_swap_count();
   lane_replay_swap_count();
   lane_stats_snapshot();
   lane_stat_text_bounds();
   lane_viewport_publish();
   if (!real_driver())
      lane_record_reader();
   record_gpu_stop_in_flight();
   if (!real_driver())
      lane_pixel_format();
   lane_context_api_behind_wrapper();
   lane_headset_calls();
   lane_headset_target_rate();
   lane_shader_params();
   lane_async_texture_load();
   lane_retire_job();
   if (!real_driver())
      lane_present_repeat();
   lane_every_command_replies();
   lane_second_ring_waiter();
   if (!real_driver())
   {
      set_threaded_via_setting(false);
      lane_viewport_snapshot_borrow();
      lane_environment_debug_logging();
      lane_square_pixel_geometry();
      lane_aspect_hint_changes();
      lane_av_info_recording();
      lane_av_info_silent_audio();
      lane_av_info_changes();
      lane_max_geometry_capacity();
      lane_reinit_frame_ownership();
   }
   if (real_driver() && video_state_get_ptr()->max_geometry_capacity)
      lane_max_geometry_live();
   lane_nonblock_queue();
   lane_geometry_burst();
   lane_reentrant_from_frame();
#if defined(HAVE_VULKAN) && defined(HAVE_WAYLAND)
   if (real_driver() && !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "vulkan"))
      lane_vulkan_deferred_frame();
#endif
   lane_window_thread_present();
   lane_paused_focus();
   lane_paused_alive_nowait();
   lane_async_done_main_thread();
   lane_async_compressed_load();
   if (!real_driver())
      lane_display_phase();
   lane_command_runs_once();
   lane_concurrent_posters();
   lane_font_marshal();
   if (real_driver())
      lane_display_past_top();
   if (!real_driver())
      lane_menu_texture();
   if (!real_driver())
   {
      lane_display_pacing();
      lane_first_present_hold();
      lane_vblank_pacing();
      lane_blocking_present();
      lane_pacing_queue_drain();
      lane_pacing_fast_display();
      lane_pacing_after_stall();
      lane_pacing_rate();
      lane_display_frame_time();
   }
   if (!real_driver())
      lane_cached_framebuffer();
   lane_zero_copy();
   lane_zero_copy_ring_full();
   lane_paused_lent_repeat();
   if (real_driver())
      lane_lent_window_paused();
   if (     real_driver()
         && (  !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "vulkan")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "gl")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "gl1")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "glcore")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "sdl2")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "sdl3")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "x11")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "xvideo")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "gdi")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "d3d8")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "d3d9_hlsl")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "d3d10")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "d3d11")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "d3d12")))
   {
      lane_paused_kept_frame();
      lane_threaded_kept_frame();
   }
   if (getenv("HARNESS_VIDEO_DRIVER")
         && (  !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "x11")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "xvideo")))
      lane_idle_menu_kept();
   if (     real_driver()
         && (  !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "vulkan")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "d3d12")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "gl")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "glcore")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "metal")))
      lane_frame_mem();
   /* Where the readback draws what the driver last uploaded (gl1's
    * draws nothing without the cached frame) */
   if (     real_driver()
         && (  !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "vulkan")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "gl")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "glcore")))
      lane_frame_lag();
   lane_pacing_flag_follows_wrapper();
   lane_surface_update();
   lane_surface_external();
   lane_surface_lend();
   lane_surface_pitch();
   lane_surface_planar();
   lane_surface_import();
   lane_movie_gpu();
#if defined(HAVE_OPENGL) && defined(HAVE_GL_TEXTURE_LEND)
   if (real_driver() && !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "gl"))
      lane_gl2_linear();
#endif
#if defined(HAVE_OPENGL) && defined(HAVE_GLSL)
   if (real_driver() && !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "gl"))
      lane_gl2_views_from_init();
#endif
   if (real_driver())
      lane_surface_4k();
   /* The one driver that batches and counts its upload submissions */
   if (real_driver() && !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "vulkan"))
      lane_upload_batch();
   lane_overlay_textures();
   lane_driver_reloads();
   if (real_driver())
      lane_x11_event_pump();
   if (real_driver())
      lane_x11_wsi_connection();
   if (     real_driver()
         && (  !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "vulkan")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "d3d10")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "d3d11")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "metal")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "d3d12")))
      lane_gpu_readback();
   if (     real_driver()
         && (  !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "vulkan")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "gl1")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "gl")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "glcore")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "d3d8")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "d3d9_hlsl")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "d3d10")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "d3d11")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "d3d12")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "metal")))
      lane_screenshot_begin();
   if (     real_driver()
         && (  !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "vulkan")
            || !strncmp(getenv("HARNESS_VIDEO_DRIVER"), "d3d", 3)
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "gl1")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "glcore")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "sdl2")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "sdl3")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "x11")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "xvideo")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "gdi")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "metal")))
      lane_record_format();
   if (     real_driver()
         && (  !strncmp(getenv("HARNESS_VIDEO_DRIVER"), "d3d", 3)
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "vulkan")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "gl")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "gl1")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "glcore")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "sdl2")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "sdl3")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "x11")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "xvideo")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "gdi")))
   {
      lane_record_order();
      lane_record_lend();
      lane_record_fit();
   }
   if (     real_driver()
         && (  !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "gl1")
            || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "metal")))
      lane_record_game_only(true);
   if (     real_driver()
         && (   !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "sdl2")
             || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "sdl3")))
      lane_record_game_only(false);
   if (real_driver())
      lane_x11_grabbed_mouse();
   if (     real_driver()
         && (   !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "gl")
             || !strcmp(getenv("HARNESS_VIDEO_DRIVER"), "glcore")))
      lane_gl_fp16_set_full();
   if (!real_driver())
   {
      lane_waiter_call();
      lane_frame_path_heap();
      lane_resize_under_wrapper();
      lane_dupe_under_wrapper();
      lane_dupe_skip(false);
      lane_dupe_skip(true);
#ifdef HARNESS_WRAP_CLOCK
      lane_handoff_clock();
#endif
#if defined(__linux__) && !defined(ANDROID)
      lane_timer_slack();
#endif
#if defined(HARNESS_WRAP_CLOCK) && defined(CPU_FEATURES_PERF_COUNTER_CHEAP)
      lane_pacing_clock();
#endif
      lane_view_count_shrink();
      lane_views_layout_kept();
#ifdef HAVE_VIDEO_WINDOWS
      lane_window_layout_lent();
      test_window_redraw_restriction();
      test_window_rearranged();
#endif
      lane_movie_ring();
      lane_suppress_screensaver();
      lane_window_answers();
      lane_presentable_refresh();
      lane_size_pair_round_trip();
      lane_screen_image_restart();
      test_stack_caps();
#ifdef HAVE_SLANG
      test_stack_hdr_caps();
#endif
      test_stack_redraw();
      test_cached_views(false);
      test_cached_views(true);
      test_layer_lend();
      test_layer_upload_alpha();
      lane_screen_images();
      lane_screen_images_every_frame();
      lane_screen_images_heap();
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
      lane_screen_shader_preset_alive();
      lane_screen_shader_drop_no_wait();
      lane_screen_shader_unload_mid_load();
      lane_screen_shader_blob_turns();
      lane_screen_shader_blob_cross();
#ifdef HAVE_THREADS
      lane_screen_shader_posted();
      lane_screen_shader_alive_wrapped();
      lane_screen_shader_drop_wrapped();
      lane_screen_shader_churn_threaded(false);
      lane_screen_shader_churn_threaded(true);
      lane_screen_shader_cancel_beside(true);
      lane_screen_shader_release_stale();
      lane_screen_shader_main_begin_posted();
      lane_screen_shader_read_later();
      lane_screen_shader_main_replaced(true, false);
      lane_screen_shader_main_replaced(true, true);
      lane_screen_shader_main_replaced(false, true);
#endif
      lane_screen_shader_cancel_beside(false);
      lane_screen_shader_setting_unwrapped();
      lane_screen_shader_teardown();
#endif
   }
   else
      fprintf(stderr, "[skip] null-driver instrumented lanes (real driver: %s)\n",
            getenv("HARNESS_VIDEO_DRIVER"));

shutdown:
   /* Orderly shutdown: the teardown barriers are part of what is
    * under test. */
   set_threaded_via_setting(true);
   run_frames(3);
#ifdef HAVE_COCOA
   /* main_exit() terminates the Cocoa application; the status has
    * to be in place before it. */
   harness_cocoa_exit_status(failures ? 1 : 0);
#endif
   main_exit(NULL);

   /* The scratch directory holds the config and nothing else. */
   remove(cfg_path);
   rmdir(dir);

   if (failures)
   {
      fprintf(stderr, "%u failure(s)\n", failures);
      return 1;
   }
   fprintf(stderr, "all lanes passed (frontend accepted %llu core frames)\n", (unsigned long long)core_frames());
   return 0;
}
