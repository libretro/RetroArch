/* The menu's video filter rows get the video driver the frames they
 * make: a chosen filter's scale and pixel format, and the core's or
 * the filter's format as Video Filter Enable turns it off and on.
 *
 * Links the shipping RetroArch objects with only main() replaced and
 * boots the frontend on a 240x160 RGB565 core (built next to this
 * binary by build.sh, with the Normal2x and Normal4x plugins and
 * widen32, a test filter giving XRGB8888 at twice the size). The rows are driven
 * through the menu's own entry points. A copy of the live video
 * driver's table is put in place before each step: a driver set up
 * again finds the real table, so the copy being gone says the driver
 * was rebuilt.
 *
 * With the null driver (the default), which cannot take a new frame
 * format in place:
 *  - choosing Normal4x sets the driver up again for its scale; Enable
 *    off and on with it is instant, its output keeping the core's
 *    format;
 *  - choosing widen32 sets the driver up again for 32-bit frames, and
 *    so does each turn of Enable, Normal2x after it (frames of the same
 *    size in the core's format), widen32 again, and removing it;
 *  - with a driver that says it takes a new format in place (a stand-in
 *    set_frame_format on the poke table), each change is told to it
 *    with the format and scale the frames now have, nothing is set up
 *    again, and a change the frames do not make tells it nothing.
 *
 * With the null driver a stand-in poke lends memory for the filter to
 * draw into: taken when cached, and when not only for a filter that
 * says it never reads it. A frame drawn again, as under the menu, is
 * filtered once more at most.
 *
 * HARNESS_VIDEO_DRIVER=gl, glcore, vulkan or (on macOS) metal, under a
 * display (Xvfb on Linux), runs the same steps on that driver, which
 * takes them in place: nothing is set up again, and after each step
 * the picture read back from the screen is the one the driver draws
 * once set up again for it.
 * HARNESS_THREADED=1 runs it under the threaded video wrapper, and
 * HARNESS_SHADER=1 with a two-pass GLSL preset on gl (twopass.glslp).
 *
 * Requires a completed non-Qt build:
 *
 *   ./configure --disable-qt && make
 *   samples/gfx/video_filter_menu/build.sh
 *   samples/gfx/video_filter_menu/video_filter_menu_test
 *   HARNESS_VIDEO_DRIVER=vulkan xvfb-run -a \
 *      samples/gfx/video_filter_menu/video_filter_menu_test
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <boolean.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include <time/rtime.h>
#include <queues/task_queue.h>
#include <string/stdstring.h>
#include <compat/strl.h>
#include <retro_atomic.h>
#include <retro_timers.h>
#include <rthreads/rthreads.h>

#include "../../../configuration.h"
#include "../../../retroarch.h"
#include "../../../runloop.h"
#include "../../../command.h"
#include "../../../audio/audio_driver.h"
#include "../../../core_info.h"
#include "../../../frontend/frontend_driver.h"
#include "../../../frontend/frontend.h"
#include "../../../verbosity.h"
#include "../../../gfx/video_driver.h"
#include "../../../gfx/video_shader_parse.h"
#ifdef HAVE_THREADS
#include "../../../gfx/video_thread_wrapper.h"
#endif
#include "../../../menu/menu_driver.h"
#include "../../../menu/menu_setting.h"
#include "../../../msg_hash_lbl_str.h"
#include "../../../record/record_driver.h"
#include "../../../core_instance.h"

static unsigned failures = 0;

#define CHECK(cond, what) \
   do { \
      if (!(cond)) \
      { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, what); \
         failures++; \
      } \
   } while (0)

static char filter_dir[512];
/* A driver that takes new frame formats in place */
static bool real_driver;

/* ------------------------------------------------------------------ */

static video_driver_t hooked_video;
extern audio_driver_t audio_null;
static unsigned audio_inits;
static unsigned before_audio;
static core_info_t *before_core;

static void *harness_audio_init(const char *device, unsigned rate,
      unsigned latency, unsigned *new_rate)
{
   (void)device;
   (void)rate;
   (void)latency;
   (void)new_rate;
   audio_inits++;
   return NULL;
}

static void hook_install(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   before_audio = audio_inits;
   core_info_get_current_core(&before_core);
   hooked_video            = *video_st->current_video;
   video_st->current_video = &hooked_video;
}

/* The driver was set up again since hook_install() */
static bool driver_rebuilt(void)
{
   return video_state_get_ptr()->current_video != &hooked_video;
}

static bool menu_is_up(void)
{
   return (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE) != 0;
}

#ifdef __APPLE__
/* threaded_video's harness_cocoa.m: the harness runs inside Cocoa's
 * application, which needs its run loop turned each frame */
void harness_cocoa_pump(void);
void harness_cocoa_exit_status(int status);
#endif

static void pump(unsigned n)
{
   unsigned i;
   for (i = 0; i < n; i++)
   {
      runloop_iterate();
      task_queue_check();
#ifdef __APPLE__
      harness_cocoa_pump();
#endif
   }
}

static void menu_open(bool open)
{
   if (menu_is_up() != open)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   pump(1);
}

static bool filter_out_rgb32(void)
{
   return ((uint32_t)retro_atomic_load_relaxed_int(
            &video_state_get_ptr()->flags) & VIDEO_FLAG_STATE_OUT_RGB32)
      ? true : false;
}

/* A filter picked in the file browser, as the browser's OK sets it */
static void choose_filter(const char *name)
{
   char path[600];
   rarch_setting_t *setting = menu_setting_find(MENU_ENUM_LABEL_VIDEO_FILTER_STR);
   if (!setting)
   {
      CHECK(0, "no Video Filter row");
      return;
   }
   snprintf(path, sizeof(path), "%s/%s", filter_dir, name);
   strlcpy(setting->value.target.string, path, setting->size);
   menu_setting_generic(setting, 0, false);
}

/* Video Filter Enable flipped with the right button on its row */
static void toggle_enable(void)
{
   rarch_setting_t *setting = menu_setting_find(
         MENU_ENUM_LABEL_VIDEO_FILTER_ENABLE_STR);
   if (!setting)
   {
      CHECK(0, "no Video Filter Enable row");
      return;
   }
   menu_action_handle_setting(setting, setting->type, MENU_ACTION_RIGHT, false);
}

/* Remove Video Filter, as its menu entry's OK does */
static void remove_filter(void)
{
   config_get_ptr()->paths.path_softfilter_plugin[0] = '\0';
   video_driver_filter_free();
   video_driver_filter_apply();
}

/* ------------------------------------------------------------------ */
/* The picture on the screen                                          */
/* ------------------------------------------------------------------ */

static uint8_t *read_screen(size_t *len)
{
   struct video_viewport vp;
   video_driver_state_t *video_st = video_state_get_ptr();
   uint8_t *buf;

   *len = 0;
#ifdef HAVE_THREADS
   if (video_st->thread_wrapper_active)
      video_thread_wait_idle();
#endif
   memset(&vp, 0, sizeof(vp));
   video_driver_get_viewport_info(&vp);
   *len = (size_t)VIDEO_SCALE_W(vp.dims) * VIDEO_SCALE_H(vp.dims) * 3;
   if (!*len || !video_st->current_video->read_viewport)
      return NULL;
   if (!(buf = (uint8_t*)malloc(*len)))
      return NULL;
   if (!video_st->current_video->read_viewport(video_st->data, buf, false))
   {
      free(buf);
      return NULL;
   }
   return buf;
}

/* The core's frames drawn as the driver now takes them, against the
 * same drawn by the driver set up again for them. */
static void check_screen(const char *step)
{
   char what[256];
   size_t len_a, len_b;
   uint8_t *a, *b;

   menu_open(false);
   pump(6);
   a = read_screen(&len_a);
   command_event(CMD_EVENT_REINIT, NULL);
   pump(6);
   b = read_screen(&len_b);
   menu_open(true);

   snprintf(what, sizeof(what), "%s: the screen could not be read", step);
   CHECK(a && b, what);
   if (a && b)
   {
      size_t i, diff = 0;
      snprintf(what, sizeof(what),
            "%s: the viewport changed size across the reinit", step);
      CHECK(len_a == len_b, what);
      for (i = 0; i < len_a && i < len_b; i++)
         if (a[i] != b[i])
            diff++;
      snprintf(what, sizeof(what),
            "%s: %lu of %lu bytes on the screen differ from the driver "
            "set up again", step, (unsigned long)diff,
            (unsigned long)len_a);
      CHECK(diff == 0, what);
   }
   free(a);
   free(b);
}

/* A step: the driver is set up again where it cannot take the change,
 * kept where it can, and its picture matches a fresh setup. */
static void step_done(const char *step, bool needs_setup)
{
   char what[256];
   core_info_t *after_core = NULL;
   core_info_get_current_core(&after_core);
   CHECK(audio_inits == before_audio, "filter change must retain audio");
   CHECK(before_core == after_core, "filter change must retain core metadata");
   if (real_driver)
   {
      snprintf(what, sizeof(what), "%s: the driver was set up again", step);
      CHECK(!driver_rebuilt(), what);
      check_screen(step);
   }
   else if (needs_setup)
   {
      snprintf(what, sizeof(what),
            "%s: the driver was not set up again for its frames", step);
      CHECK(driver_rebuilt(), what);
      menu_open(false);
      pump(4);
      menu_open(true);
   }
   else
   {
      snprintf(what, sizeof(what),
            "%s: the driver was set up again for frames it takes as is",
            step);
      CHECK(!driver_rebuilt(), what);
   }
   hook_install();
}

/* ------------------------------------------------------------------ */
/* Lanes                                                              */
/* ------------------------------------------------------------------ */

static void lane_steps(void)
{
   settings_t *settings = config_get_ptr();
   unsigned had         = failures;

   hook_install();
   choose_filter("Normal4x.filt");
   CHECK(video_state_get_ptr()->state_filter && !filter_out_rgb32()
         && video_state_get_ptr()->state_scale >= 4,
         "Normal4x: the filter is not loaded");
   step_done("Normal4x chosen", true);

   toggle_enable();
   CHECK(!settings->bools.video_filter_enable, "Normal4x: Enable did not turn off");
   step_done("Normal4x, Enable off", false);
   toggle_enable();
   CHECK(settings->bools.video_filter_enable, "Normal4x: Enable did not turn on");
   step_done("Normal4x, Enable on", false);

   choose_filter("widen32.filt");
   CHECK(video_state_get_ptr()->state_filter && filter_out_rgb32(),
         "widen32: the filter is not loaded with 32-bit output");
   step_done("widen32 chosen", true);

   toggle_enable();
   CHECK(!settings->bools.video_filter_enable, "widen32: Enable did not turn off");
   step_done("widen32, Enable off", true);
   toggle_enable();
   CHECK(settings->bools.video_filter_enable, "widen32: Enable did not turn on");
   step_done("widen32, Enable on", true);

   /* The same size, the other format, both ways */
   choose_filter("Normal2x.filt");
   CHECK(video_state_get_ptr()->state_filter && !filter_out_rgb32(),
         "Normal2x: the filter is not loaded");
   step_done("Normal2x chosen after widen32", true);
   choose_filter("widen32.filt");
   step_done("widen32 chosen after Normal2x", true);

   remove_filter();
   CHECK(!video_state_get_ptr()->state_filter, "the filter was not removed");
   step_done("widen32 removed", true);

   if (failures == had)
      fprintf(stderr, "[pass] filter steps on %s%s: %s\n",
            settings->arrays.video_driver,
            video_state_get_ptr()->thread_wrapper_active ? " (threaded)" : "",
            real_driver
            ? "taken in place, the screen as after a fresh setup"
            : "set up again for a new format or a larger scale only");
}

#ifdef HAVE_THREADS
/* Under the threaded wrapper a filter swap does not wait for the video
 * thread: the frames staged with the old filter carry it, and the video
 * thread frees it behind them. A frame is held in the driver on the
 * video thread while the main thread swaps; the hold records whether
 * the swap came back while it held, and gives up after 2 s so a swap
 * that waits fails the check rather than the run. */
static video_driver_t        hold_driver;
static const video_driver_t *hold_inner;
static retro_atomic_int_t    hold_armed;
static retro_atomic_int_t    hold_holding;
static retro_atomic_int_t    hold_swapped;
static bool                  hold_swapped_while_held;

static bool hold_frame(void *data, const void *frame, unsigned dims,
      uint64_t frame_count, unsigned pitch, const char *msg,
      video_frame_info_t *video_info)
{
   if (retro_atomic_exchange_int(&hold_armed, 0))
   {
      unsigned waited;
      retro_atomic_store_release_int(&hold_holding, 1);
      for (waited = 0; waited < 2000
            && !retro_atomic_load_acquire_int(&hold_swapped); waited++)
         retro_sleep(1);
      hold_swapped_while_held =
         retro_atomic_load_acquire_int(&hold_swapped) != 0;
      retro_atomic_store_release_int(&hold_holding, 0);
   }
   return hold_inner->frame(data, frame, dims, frame_count, pitch, msg,
         video_info);
}

/* The video thread's driver table, swapped on that thread */
static uintptr_t hold_install(void *data)
{
   thread_video_t *thr = (thread_video_t*)video_state_get_ptr()->data;
   thr->driver         = (const video_driver_t*)data;
   return 0;
}

static void lane_swap_unwaited(void)
{
   unsigned had        = failures;
   thread_video_t *thr;
   unsigned n;

   if (!video_state_get_ptr()->thread_wrapper_active)
      return;

   /* Sets the driver up again: the wrapper is taken after */
   choose_filter("Normal4x.filt");
   menu_open(false);
   pump(4);
   if (!(thr = (thread_video_t*)video_state_get_ptr()->data))
      return;

   video_thread_wait_idle();
   hold_inner        = thr->driver;
   hold_driver       = *thr->driver;
   hold_driver.frame = hold_frame;
   video_thread_run_blocking(hold_install, &hold_driver);

   retro_atomic_store_release_int(&hold_holding, 0);
   retro_atomic_store_release_int(&hold_swapped, 0);
   retro_atomic_store_release_int(&hold_armed, 1);
   /* The core's frames go on until the video thread holds one */
   for (n = 0; n < 200 && !retro_atomic_load_acquire_int(&hold_holding); n++)
   {
      pump(1);
      retro_sleep(1);
   }
   CHECK(retro_atomic_load_acquire_int(&hold_holding),
         "swap lane: no frame reached the video thread");
   /* The same format at a smaller scale: nothing is set up again */
   choose_filter("Normal2x.filt");
   retro_atomic_store_release_int(&hold_swapped, 1);
   while (retro_atomic_load_acquire_int(&hold_holding))
      retro_sleep(1);
   video_thread_wait_idle();
   video_thread_run_blocking(hold_install, (void*)hold_inner);

   CHECK(video_state_get_ptr()->state_filter && !filter_out_rgb32(),
         "swap lane: Normal2x is not loaded");
   CHECK(hold_swapped_while_held,
         "swap lane: the filter swap waited for the frame being drawn");

   /* The frames staged with Normal4x are drawn, then it goes */
   pump(6);
   remove_filter();
   pump(4);
   menu_open(true);

   if (failures == had)
      fprintf(stderr, "[pass] filter swap lane: no wait on the video "
            "thread\n");
}
#endif

/* The stand-in for a driver that takes frame formats in place */
static video_poke_interface_t fake_poke;
static unsigned fake_calls;
static bool     fake_rgb32;
static unsigned fake_scale;

static bool fake_set_frame_format(void *data, bool rgb32, unsigned input_scale)
{
   (void)data;
   fake_calls++;
   fake_rgb32 = rgb32;
   fake_scale = input_scale;
   return true;
}

static void fake_expect(const char *step, unsigned calls, bool rgb32,
      unsigned scale)
{
   char what[256];
   snprintf(what, sizeof(what),
         "%s: told %u times (want %u), last 32-bit %d scale %u "
         "(want %d, %u)", step, fake_calls, calls, fake_rgb32,
         fake_scale, rgb32, scale);
   CHECK(     fake_calls == calls
         && (!calls || (fake_rgb32 == rgb32 && fake_scale == scale)), what);
   snprintf(what, sizeof(what), "%s: the driver was set up again", step);
   CHECK(!driver_rebuilt(), what);
}

static void lane_told_in_place(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   unsigned had                   = failures;

   /* From the core's own frames, at scale 1 (240x160 in 256) */
   if (video_st->state_filter)
      remove_filter();
   if (!settings->bools.video_filter_enable)
      toggle_enable();
   command_event(CMD_EVENT_REINIT, NULL);
   menu_open(true);

   if (video_st->poke)
      fake_poke               = *video_st->poke;
   fake_poke.set_frame_format = fake_set_frame_format;
   video_st->poke             = &fake_poke;
   fake_calls                 = 0;
   hook_install();

   choose_filter("widen32.filt");       /* 480x320 in 512 */
   fake_expect("widen32 chosen", 1, true, 2);
   toggle_enable();
   fake_expect("widen32, Enable off", 2, false, 2);
   toggle_enable();
   fake_expect("widen32, Enable on", 3, true, 2);
   remove_filter();
   fake_expect("widen32 removed", 4, false, 2);
   choose_filter("Normal4x.filt");      /* 960x640 in 1024 */
   fake_expect("Normal4x chosen", 5, false, 4);
   toggle_enable();
   fake_expect("Normal4x, Enable off", 5, false, 4);
   toggle_enable();
   fake_expect("Normal4x, Enable on", 5, false, 4);

   menu_open(false);
   pump(4);
   menu_open(true);

   if (failures == had)
      fprintf(stderr, "[pass] a driver taking frame formats in place is "
            "told each change once, with what the frames now are\n");
}

/* A filter draws straight into memory the driver lends, at the driver's
 * pitch, while that memory reads back at cached speed; otherwise into
 * the frontend's own buffer. */
#define LEND_PITCH (512 * sizeof(uint32_t))
static uint32_t     lend_mem[512 * 400];
static unsigned     lend_flags;
static unsigned     lend_access;
static bool         lend_none;
static const void  *lend_seen;
static unsigned     lend_seen_pitch;
static bool (*lend_inner)(void*, const void*, unsigned, uint64_t, unsigned,
      const char*, video_frame_info_t*);

static bool lend_framebuffer(void *data, struct retro_framebuffer *fb)
{
   (void)data;
   fb->data         = lend_mem;
   fb->pitch        = LEND_PITCH;
   fb->format       = RETRO_PIXEL_FORMAT_XRGB8888;
   fb->memory_flags = lend_flags;
   lend_access      = fb->access_flags;
   return !lend_none && fb->width <= 512 && fb->height <= 400;
}

static bool lend_frame(void *data, const void *frame, unsigned dims,
      uint64_t frame_count, unsigned pitch, const char *msg,
      video_frame_info_t *video_info)
{
   lend_seen       = frame;
   lend_seen_pitch = pitch;
   /* As a driver does when it copies out the memory it lent */
   if (frame == lend_mem)
      video_driver_cached_frame_retire();
   return lend_inner(data, frame, dims, frame_count, pitch, msg, video_info);
}

static void lend_drain(void)
{
   pump(4);
#ifdef HAVE_THREADS
   if (video_state_get_ptr()->thread_wrapper_active)
      video_thread_wait_idle();
#endif
}

/* The cached frame drawn again */
static void lend_redraw(void)
{
   lend_seen = NULL;
   video_driver_cached_frame();
#ifdef HAVE_THREADS
   if (video_state_get_ptr()->thread_wrapper_active)
      video_thread_wait_idle();
#endif
}

static void lane_filter_lent(bool write_only)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned had = failures;
   unsigned info_dims;
   size_t info_pitch;
   bool info_cpu;
   size_t i;
   bool drawn   = false;

   uint32_t *kept;

   /* 480x320, XRGB8888 */
   choose_filter(write_only ? "widen32w.filt" : "widen32.filt");
   menu_open(false);
   pump(2);
   if (video_st->thread_wrapper_active)
   {
#ifdef HAVE_THREADS
      /* Drawn on the video thread, into what its driver lends */
      thread_video_t *thr = (thread_video_t*)video_st->data;
      video_thread_wait_idle();
      if (thr->poke)
         fake_poke = *thr->poke;
      fake_poke.get_current_software_framebuffer = lend_framebuffer;
      thr->poke  = &fake_poke;
      lend_inner = thr->driver->frame;
      hold_driver       = *thr->driver;
      hold_driver.frame = lend_frame;
      video_thread_run_blocking(hold_install, &hold_driver);
#endif
   }
   else
   {
      hook_install();
      fake_poke                                  = *video_st->poke;
      fake_poke.get_current_software_framebuffer = lend_framebuffer;
      video_st->poke                             = &fake_poke;
      lend_inner                                 = hooked_video.frame;
      hooked_video.frame                         = lend_frame;
   }

   memset(lend_mem, 0, sizeof(lend_mem));
   lend_flags = RETRO_MEMORY_TYPE_CACHED;
   lend_drain();
   CHECK(lend_seen == lend_mem, "a filter draws into cached lent memory");
   CHECK(lend_seen_pitch == LEND_PITCH, "at the pitch the driver lent");
   for (i = 0; i < sizeof(lend_mem) / sizeof(lend_mem[0]); i++)
      drawn = drawn || lend_mem[i];
   CHECK(drawn, "and the picture is there");
   CHECK(video_driver_cached_frame_info(&info_dims, &info_pitch, &info_cpu),
         "and the driver's retire leaves the core's cached frame");

   CHECK(((lend_access & RETRO_MEMORY_ACCESS_READ) != 0) != write_only,
         "the driver is told whether the filter reads");

   lend_flags = 0;
   lend_drain();
   if (write_only)
      CHECK(lend_seen == lend_mem,
            "uncached lent memory does for a filter that only writes it");
   else
   {
      CHECK(lend_seen == video_st->state_buffer,
            "uncached lent memory is left alone");
      CHECK(lend_seen_pitch == 480 * sizeof(uint32_t),
            "and the frontend's buffer is packed");
   }

   /* Drawn again, with a mark in the buffer the filter would undo */
   kept      = (uint32_t*)video_st->state_buffer;
   lend_redraw();
   CHECK(lend_seen == kept, "a frame drawn again is in memory that stays");
   lend_redraw();
   kept[7]  ^= 0xffffff;
   lend_mem[7] = kept[7];
   lend_redraw();
   CHECK(lend_seen == kept && kept[7] == lend_mem[7],
         "and is not filtered every time");
   lend_none = true;
   lend_drain();
   CHECK(lend_seen == kept && kept[7] != lend_mem[7],
         "and the core's next frame is");
   lend_none = false;
   /* The driver's own tables again */
   command_event(CMD_EVENT_REINIT, NULL);

   menu_open(true);
   if (failures == had)
      fprintf(stderr, "[pass] a filter that %s draws where the driver "
            "lends, and once for a frame drawn again\n",
            write_only ? "only writes" : "may read");
}

#ifdef CORE_INSTANCE_HAVE_CONSOLES
/* A session's consoles in one frame of 4x4 cells, 2 px apart, presented
 * once per iteration: drawn where the driver lends (its own lends here,
 * the wrapper's slots under it), each lend scribbled over as it is
 * handed out, since a lend is write-only and rotates. */
#define SESSION_LEND_PITCH (16 * sizeof(uint32_t))
static uint32_t     session_lend_mem[2][16 * 4];
static bool       (*session_lend_inner)(void*, struct retro_framebuffer*);
static unsigned     session_lends;
static void        *session_lent;
static bool         session_decline;
static bool       (*session_frame_inner)(void*, const void*, unsigned,
      uint64_t, unsigned, const char*, video_frame_info_t*);
static const void  *session_got;
static unsigned     session_got_pitch;
static unsigned     session_frames;
static const void  *session_drawn;
static unsigned     session_drawn_pitch;
static unsigned     session_rec_frames;
static unsigned     session_rec_dims;
static uint32_t     session_px[2][4 * 4];
static uint32_t   (*session_flags_inner)(void*);
static unsigned     session_views;
static unsigned     session_view_w;

/* Views on, so each present lays its frame's views out */
static uint32_t session_flags(void *data)
{
   uint32_t flags = session_flags_inner ? session_flags_inner(data) : 0;
   BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS);
   return flags;
}

static bool session_lend(void *data, struct retro_framebuffer *fb)
{
   bool lent;
   if (session_decline)
      return false;
   if (session_lend_inner)
      lent = session_lend_inner(data, fb);
   else
   {
      fb->data         = session_lend_mem[session_lends & 1];
      fb->pitch        = SESSION_LEND_PITCH;
      fb->format       = RETRO_PIXEL_FORMAT_XRGB8888;
      fb->memory_flags = RETRO_MEMORY_TYPE_CACHED;
      lent             = fb->width <= 16 && fb->height <= 4;
   }
   if (lent)
   {
      memset(fb->data, 0xa5, fb->pitch * fb->height);
      session_lent = fb->data;
      session_lends++;
   }
   return lent;
}

static bool session_frame(void *data, const void *frame, unsigned dims,
      uint64_t frame_count, unsigned pitch, const char *msg,
      video_frame_info_t *video_info)
{
   session_got       = frame;
   session_got_pitch = pitch;
   session_views     = video_info->views.num_views;
   session_view_w    = video_info->views.views[1].width;
   session_frames++;
   if (!video_state_get_ptr()->thread_wrapper_active)
   {
      session_drawn       = frame;
      session_drawn_pitch = pitch;
   }
   return session_frame_inner(data, frame, dims, frame_count, pitch, msg,
         video_info);
}

#ifdef HAVE_THREADS
/* The driver under the wrapper, on the video thread */
static bool session_inner_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count, unsigned pitch, const char *msg,
      video_frame_info_t *video_info)
{
   session_drawn       = frame;
   session_drawn_pitch = pitch;
   return hold_inner->frame(data, frame, dims, frame_count, pitch, msg,
         video_info);
}
#endif

static bool session_record(void *data, const struct record_video_data *video)
{
   (void)data;
   session_rec_frames++;
   session_rec_dims = video->dims;
   return true;
}

static const record_driver_t session_recorder = {
   NULL, NULL, session_record, NULL, NULL, "session", NULL, NULL
};

/* Console k hands over a w x h frame of @value */
static void session_send(unsigned k, uint32_t value, unsigned w,
      unsigned h)
{
   unsigned i;
   for (i = 0; i < w * h; i++)
      session_px[k][i] = value;
   video_driver_frame_slot[CORE_INSTANCE_CONSOLE_SLOT(k)](session_px[k],
         w, h, w * sizeof(uint32_t));
}

static void session_dupe(unsigned k)
{
   video_driver_frame_slot[CORE_INSTANCE_CONSOLE_SLOT(k)](NULL, 4, 2,
         4 * sizeof(uint32_t));
}

static void session_present(void)
{
   session_got = &session_got;
   video_driver_session_present();
#ifdef HAVE_THREADS
   if (video_state_get_ptr()->thread_wrapper_active)
      video_thread_wait_idle();
#endif
}

static uint32_t session_at(const void *frame, unsigned pitch, unsigned x,
      unsigned y)
{
   return ((const uint32_t*)((const uint8_t*)frame + y * pitch))[x];
}

/* A 4x2 frame of @value at column x0, the rest of its cell zero */
static bool cell_is(const void *frame, unsigned pitch, unsigned x0,
      uint32_t value)
{
   unsigned x, y;
   if (!frame)
      return false;
   for (y = 0; y < 4; y++)
      for (x = x0; x < x0 + 4; x++)
         if (session_at(frame, pitch, x, y) != (y < 2 ? value : 0))
            return false;
   return true;
}

static bool cols_zero(const void *frame, unsigned pitch, unsigned x0,
      unsigned n)
{
   unsigned x, y;
   if (!frame)
      return false;
   for (y = 0; y < 4; y++)
      for (x = x0; x < x0 + n; x++)
         if (session_at(frame, pitch, x, y))
            return false;
   return true;
}

/* Pixel @p of @size as a pointer reads it */
static int16_t session_norm(unsigned p, unsigned size)
{
   return (int16_t)((int)(p * 0xfffeu / size) - 0x7fff);
}
#endif

static void lane_session_present(void)
{
#ifndef CORE_INSTANCE_HAVE_CONSOLES
   fprintf(stderr, "[skip] session present: no sessions in this build\n");
#else
   video_driver_state_t *video_st     = video_state_get_ptr();
   recording_state_t *rec_st          = recording_state_get_ptr();
   const video_views_map_t *views     = &video_st->views;
   bool threaded                      = false;
   struct retro_video_view screens[5];
   struct retro_video_views four;
   struct retro_video_views five;
   const void *lent_before;
   const void *last_got;
   unsigned frames_before;
   unsigned prev;
   unsigned i;
   int16_t x, y, x0, y0;
   unsigned had                       = failures;

   /* Frames are sent by hand: the core's own would be console 0's */
   if (video_st->state_filter)
      remove_filter();
   video_st->pix_fmt = RETRO_PIXEL_FORMAT_XRGB8888;
   command_event(CMD_EVENT_REINIT, NULL);

   hook_install();
   session_frame_inner = hooked_video.frame;
   hooked_video.frame  = session_frame;
   if (video_st->poke)
      fake_poke = *video_st->poke;
   else
      memset(&fake_poke, 0, sizeof(fake_poke));
   session_lend_inner  = NULL;
#ifdef HAVE_THREADS
   if (video_st->thread_wrapper_active)
   {
      thread_video_t *thr = (thread_video_t*)video_st->data;
      threaded            = true;
      session_lend_inner  = fake_poke.get_current_software_framebuffer;
      video_thread_wait_idle();
      hold_inner          = thr->driver;
      hold_driver         = *thr->driver;
      hold_driver.frame   = session_inner_frame;
      video_thread_run_blocking(hold_install, &hold_driver);
   }
#endif
   fake_poke.get_current_software_framebuffer = session_lend;
   session_flags_inner                        = fake_poke.get_flags;
   fake_poke.get_flags                        = session_flags;
   video_st->poke                             = &fake_poke;

   video_driver_session_size(2, VIDEO_SCALE_PACK(4, 4));
   CHECK(   video_st->session_frame_dims == VIDEO_SCALE_PACK(10, 4)
         && video_st->session_origins[1] == VIDEO_POS_PACK(6, 0),
         "session present: the cells are not side by side");
   video_driver_session_begin(2);

   /* 1 */
   rec_st->data   = &session_rec_frames;
   rec_st->driver = &session_recorder;
   session_send(0, 0x11, 4, 2);
   session_send(1, 0x22, 4, 2);
   session_present();
   rec_st->data   = NULL;
   rec_st->driver = NULL;
   CHECK(session_lends == 1 && session_got == session_lent
         && (!threaded || session_drawn == session_got),
         "session present: the lend was not presented in place");
   CHECK(   cell_is(session_drawn, session_drawn_pitch, 0, 0x11)
         && cell_is(session_drawn, session_drawn_pitch, 6, 0x22)
         && cols_zero(session_drawn, session_drawn_pitch, 4, 2),
         "session present: a borrow missed its cell");
   CHECK(   session_rec_frames == 1
         && session_rec_dims == VIDEO_SCALE_PACK(10, 4),
         "session present: the session frame was not recorded once");
   CHECK(   views->num_views == 2 && views->views[1].x == 6
         && views->unit[1] == 1,
         "session present: the merged map is wrong");
   CHECK(session_views == 2 && session_view_w == 4,
         "session present: the frame's views are not the merged map");

   /* console 2 sends a 2x2 frame */
   session_dupe(0);
   session_send(1, 0x22, 2, 2);
   session_present();
   CHECK(views->views[1].width == 2 && views->views[1].height == 2,
         "session present: a smaller frame kept its old rectangle");
   CHECK(session_view_w == 2,
         "session present: the frame's views kept a smaller frame's old "
         "rectangle");
   session_dupe(0);
   session_send(1, 0x22, 4, 2);
   session_present();

   /* 2: console 1 sends 0x33, console 2 a duplicate */
   lent_before = session_lent;
   session_send(0, 0x33, 4, 2);
   session_dupe(1);
   session_present();
   CHECK(   session_lent != lent_before && session_got == session_lent
         && cell_is(session_drawn, session_drawn_pitch, 0, 0x33)
         && cell_is(session_drawn, session_drawn_pitch, 6, 0x22),
         "session present: a NULL console was not copied into the fresh "
         "lend");

   /* 3: both duplicates */
   session_dupe(0);
   session_dupe(1);
   session_present();
   CHECK(session_got == NULL,
         "session present: no fresh frame did not present a dupe");

   /* 4: lends declined */
   session_decline = true;
   session_send(0, 0x33, 4, 2);
   session_present();
   session_decline = false;
   CHECK(   session_got && session_got == video_st->session_fallback
         && cell_is(session_got, session_got_pitch, 0, 0x33),
         "session present: a declined lend did not fall back");

   /* 5: pause and the menu redraw the session frame */
   frames_before = session_frames;
   last_got      = session_got;
   video_driver_cached_frame();
   CHECK(session_frames == frames_before + 1 && session_got == last_got,
         "session present: the cached frame was not the session frame");

   x  = x0 = session_norm(8, 10);
   y  = y0 = session_norm(1, 4);
   CHECK(video_driver_session_point(1, &x, &y) && x >= -1 && x <= 1,
         "session present: a point on console 2 was not routed");
   CHECK(!video_driver_session_point(0, &x0, &y0),
         "session present: a point on console 2 answered console 1");

   for (i = 0; i < 5; i++)
   {
      screens[i].x            = 0;
      screens[i].y            = 0;
      screens[i].width        = 1;
      screens[i].height       = 1;
      screens[i].screen       = i;
      screens[i].eye          = RETRO_VIDEO_VIEW_EYE_NONE;
      screens[i].aspect_ratio = 0.0f;
   }
   memset(&four, 0, sizeof(four));
   four.views     = screens;
   four.num_views = 4;
   five           = four;
   five.num_views = 5;
   prev           = video_st->session_maps[1].num_views;
   CHECK(video_driver_session_set_views(0, &four),
         "session present: console 1's four screens were refused");
   CHECK(   !video_driver_session_set_views(1, &five)
         && video_st->session_maps[1].num_views == prev,
         "session present: a ninth screen was taken");

   video_driver_session_end();
   CHECK(!video_st->session_fallback && !video_st->session_consoles,
         "session present: the session's end kept its frame");
#ifdef HAVE_THREADS
   if (threaded)
   {
      video_thread_wait_idle();
      video_thread_run_blocking(hold_install, (void*)hold_inner);
   }
#endif
   video_st->pix_fmt = RETRO_PIXEL_FORMAT_RGB565;
   command_event(CMD_EVENT_REINIT, NULL);

   if (failures == had)
      fprintf(stderr, "[pass] session present: two consoles' frames in "
            "their cells of one %s frame, once per iteration\n",
            threaded ? "wrapper-lent" : "lent");
#endif
}

/* ------------------------------------------------------------------ */

/* A core of 10 bits a channel has the picture the same core has with 8,
 * with a filter and without, before and after Enable is turned. All of it
 * while the core's frames are recorded, which the driver has no part in:
 * the screen is read at the first go. */
static uint8_t *ten_bits_screen(unsigned fmt, unsigned step, size_t *len)
{
   dylib_t lib = runloop_state_get_ptr()->lib_handle;
   bool (*set_format)(unsigned) = lib ? (bool (*)(unsigned))dylib_proc(lib,
         "filter_core_set_format") : NULL;
   video_driver_state_t *video_st = video_state_get_ptr();
   bool filtered                  = step == 1 || step == 3;
   uint8_t *screen;

   *len = 0;
   CHECK(set_format && set_format(fmt), "10 bits: the format was refused");
   if (!set_format)
      return NULL;
   if (video_st->state_filter)
      remove_filter();
   if (!config_get_ptr()->bools.video_filter_enable)
      toggle_enable();
   command_event(CMD_EVENT_REINIT, NULL);
   pump(2);
   if (step)
      choose_filter("Normal2x.filt");
   if (step > 1)
      toggle_enable();
   if (step > 2)
      toggle_enable();
   CHECK((video_st->state_filter != NULL) == (step != 0),
         "10 bits: the filter is not loaded");
   CHECK(config_get_ptr()->bools.video_filter_enable == (step != 2),
         "10 bits: Enable is not as it was set");
   if (filtered)
      CHECK(!video_st->source_10bit,
            "10 bits: the driver was set up for what the filter is given");
   menu_open(false);
   pump(6);
   screen = read_screen(len);
   menu_open(true);
   return screen;
}

static void lane_ten_bits(void)
{
   static const char *const steps[] = {
      "no filter", "Normal2x", "Enable off", "Enable on again" };
   recording_state_t *record_st = recording_state_get_ptr();
   bool enable                  = record_st->enable;
   unsigned had                 = failures;
   unsigned step;

   hook_install();
   record_st->enable = true;
   for (step = 0; step < 4; step++)
   {
      char what[256];
      size_t i, len_a, len_b, off = 0;
      uint8_t *a = ten_bits_screen(RETRO_PIXEL_FORMAT_XRGB8888, step, &len_a);
      uint8_t *b = ten_bits_screen(RETRO_PIXEL_FORMAT_XRGB2101010, step, &len_b);
      if (real_driver)
      {
         snprintf(what, sizeof(what), "10 bits, %s: the screen could not be "
               "read", steps[step]);
         CHECK(a && b && len_a == len_b, what);
      }
      if (a && b && len_a == len_b)
         for (i = 0; i < len_a; i++)
            if (abs((int)a[i] - (int)b[i]) > 1)
               off++;
      snprintf(what, sizeof(what), "10 bits, %s: %u of %u samples are not "
            "as with 8", steps[step], (unsigned)off, (unsigned)len_a);
      CHECK(!off, what);
      free(a);
      free(b);
   }
   record_st->enable = enable;
   if (failures == had)
      fprintf(stderr, "[pass] 10 bits a channel, filtered and not\n");
}

int main(int argc, char *argv[])
{
   char cfg_path[512];
   char dir[400];
   char core_path[512];
   char *rarch_argv[8] = {0};
   int rarch_argc      = 0;
   int dirlen;
   const char *base;
   const char *slash;
   const char *drv     = getenv("HARNESS_VIDEO_DRIVER");
   FILE *cfg;
   (void)argc;

   if (!drv || !*drv)
      drv = "null";
   real_driver = !string_is_equal(drv, "null");

   {
      const char *tmp = getenv("TMPDIR");
      if (!tmp || !*tmp)
         tmp = getenv("TEMP");
      if (!tmp || !*tmp)
         tmp = "/tmp";
      snprintf(dir, sizeof(dir), "%s/video_filter_menu_%ld",
            tmp, (long)getpid());
   }
   if (!path_mkdir(dir))
      return 1;

   /* The core and the filters, built next to this binary */
   slash = strrchr(argv[0], '/');
#ifdef _WIN32
   {
      const char *bslash = strrchr(argv[0], '\\');
      if (bslash && (!slash || bslash > slash))
         slash = bslash;
   }
#endif
   dirlen = slash ? (int)(slash - argv[0]) : 1;
   base   = slash ? argv[0] : ".";
   snprintf(core_path, sizeof(core_path), "%.*s/filter_core.so",
         dirlen, base);
   snprintf(filter_dir, sizeof(filter_dir), "%.*s/filters",
         dirlen, base);

   snprintf(cfg_path, sizeof(cfg_path), "%s/harness.cfg", dir);
   if (!(cfg = fopen(cfg_path, "wb")))
      return 1;
   fprintf(cfg, "video_driver = \"%s\"\n", drv);
   fprintf(cfg, "audio_driver = \"null\"\n");
   fprintf(cfg, "input_driver = \"null\"\n");
   fprintf(cfg, "input_joypad_driver = \"null\"\n");
   fprintf(cfg, "menu_driver = \"rgui\"\n");
   fprintf(cfg, "video_threaded = \"%s\"\n",
         string_is_equal(getenv("HARNESS_THREADED"), "1") ? "true" : "false");
   fprintf(cfg, "video_vsync = \"false\"\n");
   fprintf(cfg, "video_fullscreen = \"false\"\n");
   fprintf(cfg, "video_smooth = \"false\"\n");
   fprintf(cfg, "video_shader_enable = \"%s\"\n",
         string_is_equal(getenv("HARNESS_SHADER"), "1") ? "true" : "false");
   fprintf(cfg, "video_font_enable = \"false\"\n");
   fprintf(cfg, "video_filter_enable = \"true\"\n");
   fprintf(cfg, "video_filter_dir = \"%s\"\n", filter_dir);
   fprintf(cfg, "menu_pause_libretro = \"true\"\n");
   fprintf(cfg, "menu_enable_widgets = \"false\"\n");
   fprintf(cfg, "config_save_on_exit = \"false\"\n");
   fprintf(cfg, "savestate_auto_save = \"false\"\n");
   fprintf(cfg, "menu_show_load_content_animation = \"false\"\n");
   fprintf(cfg, "libretro_info_path = \"%s\"\n", dir);
   fclose(cfg);

   if (getenv("HARNESS_VERBOSE"))
      verbosity_enable();

   audio_null.init = harness_audio_init;
   config_file_set_io_default(config_file_io_filestream());
   rtime_init();
   retroarch_config_init();
   retroarch_ctl(RARCH_CTL_STATE_FREE, NULL);
   frontend_driver_init_first(NULL);
   runloop_msg_queue_init();

   rarch_argv[rarch_argc++] = (char*)"retroarch";
   rarch_argv[rarch_argc++] = (char*)"--config";
   rarch_argv[rarch_argc++] = cfg_path;
   rarch_argv[rarch_argc++] = (char*)"-L";
   rarch_argv[rarch_argc++] = core_path;
   if (getenv("HARNESS_VERBOSE"))
      rarch_argv[rarch_argc++] = (char*)"-v";

   if (!retroarch_main_init(rarch_argc, rarch_argv))
   {
      fprintf(stderr, "FAIL: retroarch_main_init failed\n");
      return 1;
   }
   pump(5);
   if (runloop_state_get_ptr()->current_core_type == CORE_TYPE_DUMMY)
   {
      fprintf(stderr, "FAIL: the harness core did not start\n");
      return 1;
   }
   if (!string_is_equal(config_get_ptr()->arrays.video_driver, drv))
   {
      fprintf(stderr, "FAIL: video driver %s did not come up (%s)\n",
            drv, config_get_ptr()->arrays.video_driver);
      return 1;
   }
   /* gl: the steps with a two-pass preset, the render chain's passes
    * made again around the frame textures */
   if (string_is_equal(getenv("HARNESS_SHADER"), "1"))
   {
#ifdef HAVE_GLSL
      char preset[600];
      snprintf(preset, sizeof(preset), "%.*s/twopass.glslp", dirlen, base);
      if (!video_shader_apply_shader(config_get_ptr(),
               RARCH_SHADER_GLSL, preset, false))
      {
         fprintf(stderr, "FAIL: the preset %s did not load\n", preset);
         return 1;
      }
      pump(2);
#else
      fprintf(stderr, "FAIL: HARNESS_SHADER requires GLSL support\n");
      return 1;
#endif
   }
   menu_open(true);
   if (!menu_is_up())
   {
      fprintf(stderr, "FAIL: the menu did not open\n");
      return 1;
   }

   lane_steps();
#ifdef HAVE_THREADS
   lane_swap_unwaited();
#endif
   if (!real_driver)
   {
      lane_told_in_place();
      lane_filter_lent(false);
      lane_filter_lent(true);
      lane_session_present();
   }

   lane_ten_bits();

#ifdef __APPLE__
   /* main_exit() terminates the Cocoa application; the status goes
    * with it */
   harness_cocoa_exit_status(failures ? 1 : 0);
#endif
   main_exit(NULL);

   remove(cfg_path);
   {
      char leftover[600];
      snprintf(leftover, sizeof(leftover), "%s/core_info.cache", dir);
      remove(leftover);
   }
   path_rmdir(dir);

   if (failures)
   {
      fprintf(stderr, "%u failure(s)\n", failures);
      return 1;
   }
   fprintf(stderr, "[pass] video_filter_menu\n");
   return 0;
}
