/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (gfx_widgets_sanitize_test.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* Sanitizer sweep for gfx/gfx_widgets.c.
 *
 * Third of the sanitize samples, and unlike gfx_animation_sanitize
 * this one pins no defect: gfx_widgets.c came back clean on all four
 * sanitizers the first time it was run.  It is here as a tripwire
 * rather than a regression test, on the same reasoning as any other
 * clean sweep -- the value is in the next change, not this one.
 *
 * The focus is the message queue, because it has the same shape as
 * the gfx_animation ticker bug that prompted this: a caller-supplied
 * string, internal fixed buffers, and arithmetic that has to keep
 * glyphs and bytes apart.  So it gets multi-byte text, over-long
 * text, text with nothing to word-wrap on, an embedded newline, and
 * empty strings, across every message category.
 *
 * Two details that decide whether this sweeps anything at all.
 *
 * The font metrics in stubs_retroarch.c return a non-zero,
 * proportional width.  A zero-width font makes every "does this fit"
 * test in gfx_widgets.c succeed and the layout paths are never
 * entered -- the sweep would pass having exercised nothing.
 *
 * gfx_widgets_init() returns false without doing anything if
 * gfx_display_init_first_driver() fails, and the first run of this
 * did exactly that: pushes=0, frames=0, and every check below
 * vacuously satisfied.  Hence the assertions on those counters at the
 * bottom.
 *
 * Run it three ways:
 *
 *     make sweep
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../gfx/gfx_widgets.h"
#include "../../../gfx/gfx_display.h"
#include "../../../gfx/gfx_animation.h"
#include "../../../gfx/video_driver.h"

static int failures;
static int pushes;
static int iterations;

#define CHECK(cond, msg) \
   do { if (!(cond)) { fprintf(stderr, "FAIL: %s\n", (msg)); failures++; } } while (0)

static gfx_display_t   s_disp;
static gfx_animation_t s_anim;
static char            s_settings[1 << 18];

static bool widgets_up(void)
{
   memset(&s_disp, 0, sizeof(s_disp));
   memset(&s_anim, 0, sizeof(s_anim));
   memset(s_settings, 0, sizeof(s_settings));

   return gfx_widgets_init(&s_disp, &s_anim, s_settings,
         (uintptr_t)&s_disp, false, VIDEO_SCALE_PACK(1920, 1080), false,
         "/tmp/nonexistent-assets", NULL);
}

/* A frame's worth of work: iterate, then draw.
 *
 * gfx_widgets_frame() takes a video_frame_info_t and dereferences it,
 * its ->disp_userdata and that pointer's ->dispctx without checking
 * any of them.  The real caller in video_driver.c always supplies all
 * three, so this mirrors that rather than treating it as a defect. */
static void pump(int frames)
{
   int i;
   for (i = 0; i < frames; i++)
   {
      video_frame_info_t video_info;

      gfx_widgets_iterate(&s_disp, s_settings,
            VIDEO_SCALE_PACK(1920, 1080), false,
            "/tmp/nonexistent-assets", NULL, false);

      memset(&video_info, 0, sizeof(video_info));
      video_info.disp_userdata    = &s_disp;
      video_info.widgets_userdata = dispwidget_get_ptr();
      video_info.dims             = VIDEO_SCALE_PACK(1920, 1080);

      gfx_widgets_frame(&video_info);
      iterations++;
   }
}

static void push(const char *msg, enum message_queue_category category)
{
   gfx_widgets_msg_queue_push(NULL, msg, 1000, category);
   pushes++;
}

/* ------------------------------------------------------------------
 * Inputs
 * ------------------------------------------------------------------ */
static const char *const msgs[] =
{
   "",
   "x",
   "a short message",
   "a message long enough to need wrapping across more than one line "
      "of a widget that is only so wide, and then some more after that",
   /* Multi-byte: three bytes per glyph. */
   "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x81\xae\xe3\x83\xa1\xe3\x83"
      "\x83\xe3\x82\xbb\xe3\x83\xbc\xe3\x82\xb8",
   /* Multi-byte and long: the combination the ticker bug needed. */
   "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa"
      "\x9e\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe6\x97\xa5\xe6\x9c\xac"
      "\xe8\xaa\x9e\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe6\x97\xa5\xe6"
      "\x9c\xac\xe8\xaa\x9e\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e",
   /* No spaces at all: nothing for the wrapper to break on. */
   "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
   /* A newline in the middle. */
   "first line\nsecond line that is rather longer than the first one"
};

#define N_MSGS ((int)(sizeof(msgs) / sizeof(msgs[0])))

static void test_push_and_expire(void)
{
   int i;

   if (!widgets_up())
   {
      fputs("FAIL: gfx_widgets_init() refused\n", stderr);
      failures++;
      return;
   }

   for (i = 0; i < N_MSGS; i++)
   {
      push(msgs[i], MESSAGE_QUEUE_CATEGORY_INFO);
      pump(3);
   }

   pump(30);
   gfx_widgets_deinit(false);
}

/* Exercise the category flags with every message. */
static void test_categories(void)
{
   int i, j;

   if (!widgets_up())
      return;

   for (i = 0; i < N_MSGS; i++)
      for (j = MESSAGE_QUEUE_CATEGORY_INFO; j <= MESSAGE_QUEUE_CATEGORY_SUCCESS; j++)
      {
         push(msgs[i], (enum message_queue_category)j);
         pump(2);
      }

   pump(20);
   gfx_widgets_deinit(false);
}

/* Overflow the queue: more messages than it can hold, so the eviction
 * and free paths run. */
static void test_queue_overflow(void)
{
   dispgfx_widget_t *widgets = dispwidget_get_ptr();
   uint32_t seq;
   int i;

   if (!widgets_up())
      return;

   seq = widgets->msg_seq;
   for (i = 0; i < MSG_QUEUE_PENDING_MAX; i++)
      push("queued", MESSAGE_QUEUE_CATEGORY_INFO);
   CHECK(widgets->msg_seq == seq + MSG_QUEUE_PENDING_MAX,
         "all pending slots are usable");
   push("overflow", MESSAGE_QUEUE_CATEGORY_INFO);
   CHECK(widgets->msg_seq == seq + MSG_QUEUE_PENDING_MAX,
         "overflow leaves the sequence unchanged");
   pump(1);
   push("refill", MESSAGE_QUEUE_CATEGORY_INFO);
   CHECK(widgets->msg_seq == seq + MSG_QUEUE_PENDING_MAX + 1,
         "producer can reuse a consumed slot");

   for (i = 0; i < 256; i++)
   {
      push(msgs[i % N_MSGS], MESSAGE_QUEUE_CATEGORY_INFO);
      if ((i & 7) == 0)
         pump(1);
   }

   pump(60);
   gfx_widgets_deinit(false);
}

/* init/deinit repeatedly, with messages outstanding at teardown. */
static void test_init_deinit_cycles(void)
{
   int c, i;

   for (c = 0; c < 8; c++)
   {
      if (!widgets_up())
         return;

      for (i = 0; i < N_MSGS; i++)
         push(msgs[i], MESSAGE_QUEUE_CATEGORY_INFO);

      pump(2);
      /* Deliberately does not wait for them to expire. */
      gfx_widgets_deinit((c & 1) ? true : false);
   }
}

static bool shown(const char *msg)
{
   size_t i;
   dispgfx_widget_t *p_dispwidget = dispwidget_get_ptr();

   for (i = 0; i < p_dispwidget->current_msgs_size; i++)
      if (     p_dispwidget->current_msgs[i]
            && p_dispwidget->current_msgs[i]->msg
            && !strcmp(p_dispwidget->current_msgs[i]->msg, msg))
         return true;
   return false;
}

/* A message queued but not shown yet when the video driver goes. */
static void test_queued_across_reinit(void)
{
   gfx_widgets_deinit(false);
   if (!widgets_up())
      return;
   push("queued, persisting", MESSAGE_QUEUE_CATEGORY_INFO);
   gfx_widgets_deinit(true);
   if (!widgets_up())
      return;
   pump(1);
   CHECK(shown("queued, persisting"),
         "a queued message was lost in a reinit that keeps the widgets");

   push("queued, not persisting", MESSAGE_QUEUE_CATEGORY_INFO);
   gfx_widgets_deinit(false);
   if (!widgets_up())
      return;
   pump(1);
   CHECK(!shown("queued, not persisting"),
         "a queued message outlived widgets that do not persist");
   gfx_widgets_deinit(false);
}

/* An icon draw carries its size to the display driver as one packed
 * word. Asymmetric dimensions, so a transposition cannot pass. */
extern unsigned stub_draw_dims;
extern unsigned stub_draw_count;
extern bool stub_borrowed_mvp;
extern bool stub_zero_mvp;

static void *test_default_mvp(void *data)
{
   return data;
}

static void test_icon_draw_size(void)
{
   gfx_display_ctx_driver_t dispctx;
   unsigned before;
   math_matrix_4x4 base = {0};

   if (!widgets_up())
      return;

   memset(&dispctx, 0, sizeof(dispctx));
   dispctx.handles_transform = true;
   s_disp.dispctx            = &dispctx;

   before          = stub_draw_count;
   stub_draw_dims  = 0;
   /* A texture handle of 0 is the one early return; any non-zero
    * value reaches the descriptor. */
   gfx_widgets_draw_icon(NULL, &s_disp, VIDEO_SCALE_PACK(640,
         480), VIDEO_SCALE_PACK(64, 16),
         (uintptr_t)1, 8.0f, 8.0f, 0.0f, 1.0f, 0.0f, NULL);

   CHECK(stub_draw_count > before, "the icon draw never reached the driver");
   CHECK(VIDEO_SCALE_W(stub_draw_dims) == 64,
         "the icon draw's width did not survive the packed word");
   CHECK(VIDEO_SCALE_H(stub_draw_dims) == 16,
         "the icon draw's height did not survive the packed word");

   CHECK(stub_zero_mvp, "driver-handled transforms keep the zero matrix");
   dispctx.handles_transform = false;
   dispctx.get_default_mvp = test_default_mvp;
   base.data[0] = 1.0f;
   gfx_widgets_draw_icon(&base, &s_disp, VIDEO_SCALE_PACK(640, 480),
         VIDEO_SCALE_PACK(64, 16), 1, 0, 0, 0, 1, 0, NULL);
   CHECK(stub_borrowed_mvp, "unrotated icon borrows the driver matrix");
   gfx_widgets_draw_icon(&base, &s_disp, VIDEO_SCALE_PACK(640, 480),
         VIDEO_SCALE_PACK(64, 16), 1, 0, 0, 1, 0, 1, NULL);
   CHECK(!stub_borrowed_mvp, "rotated icon uses a private matrix");
   gfx_widgets_draw_icon(NULL, &s_disp, VIDEO_SCALE_PACK(640, 480),
         VIDEO_SCALE_PACK(64, 16), 1, 0, 0, 0, 1, 0, NULL);
   CHECK(stub_zero_mvp, "missing driver matrix keeps the zero fallback");

   s_disp.dispctx = NULL;
   gfx_widgets_deinit(false);
}

/* Under the threaded video wrapper the widgets' fonts are the video
 * thread's. Deinit takes the worker away and hands the fonts back to
 * that thread rather than freeing them here or waiting on it. */
extern unsigned stub_fonts_freed;
extern unsigned stub_fonts_retired;

static void test_worker_deinit(void)
{
   static int fonts[3];
   dispgfx_widget_t *p_dispwidget = dispwidget_get_ptr();

   video_state_get_ptr()->thread_wrapper_active = true;
   if (!widgets_up())
   {
      CHECK(0, "gfx_widgets_init() refused under the worker");
      video_state_get_ptr()->thread_wrapper_active = false;
      return;
   }
   CHECK(retro_atomic_load_acquire_int(&p_dispwidget->worker),
         "the widgets did not go to the worker");

   /* What the worker's layout would have built */
   p_dispwidget->gfx_widget_fonts.regular.font   = (font_data_t*)&fonts[0];
   p_dispwidget->gfx_widget_fonts.bold.font      = (font_data_t*)&fonts[1];
   p_dispwidget->gfx_widget_fonts.msg_queue.font = (font_data_t*)&fonts[2];
   stub_fonts_freed   = 0;
   stub_fonts_retired = 0;

   gfx_widgets_deinit(false);

   CHECK(!retro_atomic_load_acquire_int(&p_dispwidget->worker),
         "the worker kept the widgets");
   CHECK(stub_fonts_retired == 3,
         "the worker's fonts were not handed back to it");
   CHECK(stub_fonts_freed == 0,
         "the worker's fonts were freed off its thread");
   CHECK(!p_dispwidget->gfx_widget_fonts.regular.font
         && !p_dispwidget->gfx_widget_fonts.bold.font
         && !p_dispwidget->gfx_widget_fonts.msg_queue.font,
         "a handed-back font is still referenced");

   video_state_get_ptr()->thread_wrapper_active = false;
}

/* The worker animates the widgets by the time the frame carries, which
 * video_driver_frame() read for it, and reads no clock of its own */
extern retro_time_t stub_widgets_anim_time;
extern unsigned stub_clock_reads;

static void test_worker_frame_time(void)
{
   static video_frame_info_t frame;

   video_state_get_ptr()->thread_wrapper_active = true;
   CHECK(widgets_up(), "worker widgets initialize");
   memset(&frame, 0, sizeof(frame));
   frame.dims                = VIDEO_SCALE_PACK(960, 540);
   frame.widget_scale_factor = 1.0f;
   frame.widget_dir_assets   = "/tmp/nonexistent-assets";
   frame.widget_path_font    = "";
   frame.menu_ticker_speed   = 1.0f;
   frame.frame_time          = 123456789;
   stub_widgets_anim_time    = 0;
   stub_clock_reads          = 0;
   gfx_widgets_worker_step(&frame, "", 0);
   CHECK(stub_widgets_anim_time == frame.frame_time,
         "the worker animates by the frame's time");
   CHECK(stub_clock_reads == 0, "the worker step reads no clock");
   gfx_widgets_deinit(false);
   video_state_get_ptr()->thread_wrapper_active = false;
}

#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
extern bool stub_win32_modal_active;

static void test_modal_scale(void)
{
   static video_frame_info_t frame;
   dispgfx_widget_t *widgets = dispwidget_get_ptr();

   video_state_get_ptr()->thread_wrapper_active = true;
   CHECK(widgets_up(), "modal widgets initialize");
   memset(&frame, 0, sizeof(frame));
   frame.dims                = VIDEO_SCALE_PACK(960, 540);
   frame.widget_scale_factor = 1.0f;
   frame.widget_dir_assets   = "/tmp/nonexistent-assets";
   frame.widget_path_font    = "";
   frame.menu_ticker_speed   = 1.0f;
   stub_win32_modal_active   = true;
   gfx_widgets_worker_step(&frame, "", 0);
   CHECK(widgets->last_scale_factor == 1.0f,
         "first modal frame initializes its scale");

   frame.dims                = VIDEO_SCALE_PACK(1280, 720);
   frame.widget_scale_factor = 1.5f;
   gfx_widgets_worker_step(&frame, "", 0);
   CHECK(widgets->last_video_dims == frame.dims,
         "modal layout follows the window dimensions");
   CHECK(widgets->last_scale_factor == 1.0f,
         "modal resize preserves the initialized scale");

   stub_win32_modal_active = false;
   gfx_widgets_worker_step(&frame, "", 0);
   CHECK(widgets->last_scale_factor == 1.5f,
         "modal release applies the final scale");
   gfx_widgets_deinit(false);
   video_state_get_ptr()->thread_wrapper_active = false;
}
#endif

extern int stub_media_startup_token;
extern unsigned stub_widget_flushes;

static void test_media_startup(void)
{
   unsigned before;
   CHECK(widgets_up(), "startup widgets initialize");
   before = stub_widget_flushes;
   stub_media_startup_token = 2;
   pump(1);
   stub_media_startup_token = 3;
   pump(1);
   CHECK(stub_widget_flushes == before, "startup widgets remain hidden");
   stub_media_startup_token = 0;
   pump(1);
   CHECK(stub_widget_flushes > before, "widgets resume after startup");
   gfx_widgets_deinit(false);
}

static void test_layout_dims(void)
{
   const float crt = 4.0f / 3.0f;
   CHECK(gfx_widgets_layout_dims(VIDEO_SCALE_PACK(2560, 240), crt)
         == VIDEO_SCALE_PACK(320, 240), "a super resolution lays out at 4:3");
   CHECK(gfx_widgets_layout_dims(VIDEO_SCALE_PACK(1920, 224), crt)
         == VIDEO_SCALE_PACK(299, 224), "whatever its line count");
   CHECK(gfx_widgets_layout_dims(VIDEO_SCALE_PACK(2560, 480), crt)
         == VIDEO_SCALE_PACK(640, 480), "or an interlaced one");
   CHECK(gfx_widgets_layout_dims(VIDEO_SCALE_PACK(256, 224), crt)
         == VIDEO_SCALE_PACK(256, 224), "a native mode is left alone");
   CHECK(gfx_widgets_layout_dims(VIDEO_SCALE_PACK(384, 224), crt)
         == VIDEO_SCALE_PACK(384, 224), "a wide native mode too");
   CHECK(gfx_widgets_layout_dims(VIDEO_SCALE_PACK(1920, 1080), crt)
         == VIDEO_SCALE_PACK(1920, 1080), "a 16:9 panel is left alone");
   CHECK(gfx_widgets_layout_dims(VIDEO_SCALE_PACK(2560, 240), 0.0f)
         == VIDEO_SCALE_PACK(2560, 240), "no aspect, no change");
}

static void test_plain_message_storage(void)
{
   static const char *const labels[] = { "Short", "Two\nlines", "one two three four" };
   unsigned i;
   for (i = 0; i < 3; i++)
   {
      dispgfx_widget_t *widgets = dispwidget_get_ptr();
      disp_widget_msg_t *msg;
      uintptr_t original;
      unsigned head;
      if (!widgets_up())
      {
         CHECK(false, "widget init for plain message storage");
         return;
      }
      pump(1);
      widgets->msg_queue_default_rect_width = i == 2 ? 80 : 90;
      head = retro_atomic_load_acquire_int(&widgets->msg_queue_head);
      push(labels[i], MESSAGE_QUEUE_CATEGORY_INFO);
      msg = widgets->msg_queue[head & (MSG_QUEUE_PENDING_MAX - 1)];
      if (!msg || !msg->msg)
      {
         CHECK(false, "plain message queued");
         gfx_widgets_deinit(false);
         return;
      }
      CHECK(msg->msg == (char*)(msg + 1),
            "plain text shares the widget allocation");
      original = (uintptr_t)msg->msg;
      pump(1);
      if (widgets->current_msgs_size != 1 || widgets->current_msgs[0] != msg)
      {
         CHECK(false, "plain message reached the display");
         gfx_widgets_deinit(false);
         return;
      }
      if (i < 2)
         CHECK((uintptr_t)msg->msg == original && !strcmp(msg->msg, labels[i]),
               "fitting message retains its queued text");
      else
         CHECK(strchr(msg->msg, '\n') != NULL, "wide message still wraps");
      CHECK(!!(msg->flags & DISPWIDG_FLAG_SMALL) == (i == 0),
            "explicit and wrapped line breaks use the larger widget");
      CHECK(msg->msg_len == strlen(msg->msg), "measured byte length");
      gfx_widgets_deinit(false);
   }
}

int main(void)
{
   task_queue_init(false, NULL);
   test_plain_message_storage();
   test_push_and_expire();
   test_categories();
   test_queue_overflow();
   test_init_deinit_cycles();
   test_queued_across_reinit();
   test_icon_draw_size();
   test_worker_deinit();
   test_worker_frame_time();
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
   test_modal_scale();
#endif
   test_media_startup();
   test_layout_dims();

   printf("pushes=%d frames=%d\n", pushes, iterations);

   /* Asserted, not printed: a build where init refused would otherwise
    * sweep nothing and report success. */
   CHECK(pushes > 0,     "no message was ever pushed");
   CHECK(iterations > 0, "no frame was ever iterated");

   task_queue_deinit();

   if (failures)
   {
      fprintf(stderr, "%d check(s) failed\n", failures);
      return 1;
   }
   puts("ALL OK");
   return 0;
}
