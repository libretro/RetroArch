/* Sanitizer sweep and regression test for the alternative-look task
 * bar in gfx/gfx_widgets.c.
 *
 * gfx_widgets_sanitize covers the regular message path.  Nothing
 * covered the task path, which is where alternative_look, msg_new and
 * the transition animation live, and where the Online Updater spends
 * its whole life -- task_core_updater.c and task_database.c both set
 * RETRO_TASK_FLG_ALTERNATIVE_LOOK.
 *
 * The check: two alternative-look task widgets alive at once must not
 * be drawn at the same y.  gfx_widgets_msg_queue_move() assigns each
 * widget its own offset_y, so a second concurrent task has somewhere
 * to go; the question is whether draw_task_msg honours it.
 *
 * The draw_text stub records every (text, x, y) the widget code
 * emits, which is what makes that observable from outside a static
 * function.
 *
 *     make sweep
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <queues/task_queue.h>
#include <rthreads/rthreads.h>
#include <string/stdstring.h>

#include "../../../configuration.h"
#include "../../../gfx/gfx_widgets.h"
#include "../../../input/remote_retropad_bar.h"
#include "../../../gfx/gfx_display.h"
#include "../../../gfx/gfx_animation.h"
#include <compat/strl.h>

static int failures;
static int pushes;
static int iterations;

#define CHECK(cond, msg) \
   do { if (!(cond)) { fprintf(stderr, "FAIL: %s\n", (msg)); failures++; } } while (0)

static gfx_display_t   s_disp;
static gfx_animation_t s_anim;
static char            s_settings[1 << 18];

/* Filled by the recording draw_text stub in stubs_retroarch.c. */
extern uint32_t last_measured_color;
extern void  text_record_reset(void);
extern int   text_record_count(void);
extern unsigned measured_draws;
extern const char *text_record_text(int i);
extern float text_record_y(int i);
extern float text_record_x(int i);

static bool widgets_up(void)
{
   memset(&s_disp, 0, sizeof(s_disp));
   memset(&s_anim, 0, sizeof(s_anim));
   memset(s_settings, 0, sizeof(s_settings));

   return gfx_widgets_init(&s_disp, &s_anim, s_settings,
         (uintptr_t)&s_disp, false, VIDEO_SCALE_PACK(1920, 1080), false,
         "/tmp/nonexistent-assets", NULL);
}

static uint8_t stack_position, stack_count;
static uint8_t volume_position, volume_height = 100, volume_rounding;
static unsigned volume_color = ICON_COLOR_BLUE;
static bool capture_quads;
static unsigned quad_count, empty_quads, faded_quads, last_quad_width;
static bool capture_bar, volume_preview;
static uint8_t volume_sample;
static unsigned bar_draws, bar_overlap;
static unsigned bar_pixels[96][384];

void test_volume_quad(int x, int y, unsigned w, unsigned h, const float *color)
{
   unsigned i, j, rgb;
   if (capture_quads)
   {
      quad_count++;
      last_quad_width = w;
      if (!w || !h)
         empty_quads++;
      if (color[3] == 0.5f && color[15] == 0.5f)
         faded_quads++;
   }
   if (!capture_bar || h == 96)
      return;
   bar_draws++;
   if (x < 0 || y < 0 || w > 384 || h > 96 || x + w > 384 || y + h > 96)
   {
      CHECK(false, "volume bar inside panel");
      return;
   }
   rgb = ((unsigned)(color[0] * 255 + 0.5f) << 16)
       | ((unsigned)(color[1] * 255 + 0.5f) << 8)
       | (unsigned)(color[2] * 255 + 0.5f);
   for (j = y; j < y + h; j++)
      for (i = x; i < x + w; i++)
      {
         if (bar_pixels[j][i])
            bar_overlap++;
         bar_pixels[j][i] = 0xff000000u | rgb;
      }
}

static bool tracker_preview;
static unsigned tracker_position = 5;
static unsigned unlock_preview;
static unsigned shot_position;
static bool shot_preview;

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
      video_info.widget_tracker_preview = tracker_preview;
      video_info.widget_tracker_position = tracker_position;
      video_info.widget_tracker_score_color = 0x179abc;
      video_info.widget_tracker_progress_color = 0x987654;
      video_info.widget_unlock_preview = unlock_preview;
      video_info.widget_unlock_title_color = 0x123456;
      video_info.widget_unlock_name_color = 0xabcdef;
      video_info.widget_shot_placing = shot_preview;
      video_info.widget_shot_position = shot_position;
      video_info.widget_shot_title_color = 0x888888;
      video_info.widget_shot_name_color = 0x3478ef;
      video_info.widget_volume_preview = volume_preview;
      video_info.widget_volume_placing = volume_sample != 0;
      video_info.widget_notification_placing = stack_count != 0;
      video_info.widget_preview_sample = stack_count ? stack_count - 1 : volume_sample;
      video_info.widget_core_message_color = 0x1267ab;
      video_info.widget_notification_color = 0x7cb432;
      video_info.widget_notification_position = stack_position;
      video_info.widget_volume_position = volume_position;
      video_info.widget_volume_height = volume_height;
      video_info.widget_volume_rounding = volume_rounding;
      video_info.widget_volume_color = volume_color;
      video_info.dims             = VIDEO_SCALE_PACK(1920, 1080);

      gfx_widgets_frame(&video_info);
      iterations++;
   }
}

/* The widget a task's updates reach, on screen or waiting for room:
 * the owner finds it by the key the task carries. */
static disp_widget_msg_t *task_widget(const retro_task_t *task)
{
   size_t i;
   dispgfx_widget_t *p = dispwidget_get_ptr();
   uintptr_t key       = (uintptr_t)task->frontend_userdata;
   if (!key)
      return NULL;
   for (i = 0; i < p->current_msgs_size; i++)
      if (p->current_msgs[i] && p->current_msgs[i]->task_key == key)
         return p->current_msgs[i];
   for (i = 0; i < p->task_pending_size; i++)
      if (p->task_pending[i]->task_key == key)
         return p->task_pending[i];
   return NULL;
}

static void task_push(retro_task_t *task)
{
   gfx_widgets_msg_queue_push(task, NULL, 0, MESSAGE_QUEUE_CATEGORY_INFO);
   pushes++;
}

static void harness_task_init(retro_task_t *task, uint32_t ident,
      char *title, int8_t progress, bool alternative)
{
   memset(task, 0, sizeof(*task));
   task->ident    = ident;
   task->progress = progress;
   task->style    = TASK_STYLE_NEGATIVE;
   if (alternative)
      task->flags |= RETRO_TASK_FLG_ALTERNATIVE_LOOK;
   /* never pushed, so through the setter, which publishes it */
   task_set_title(task, title);
}

/* Find the y a given string was drawn at.  Returns -1.0f if it was
 * never drawn this frame. */
static float y_of(const char *needle)
{
   int i;
   for (i = 0; i < text_record_count(); i++)
      if (string_is_equal(text_record_text(i), needle))
         return text_record_y(i);
   return -1.0f;
}

/* ------------------------------------------------------------------
 * The Online Updater shape: a download task and an extract task alive
 * at the same time, both alternative-look.
 * ------------------------------------------------------------------ */
static void test_two_concurrent_task_bars(bool reject)
{
   extern bool stub_stack_font, stub_finish_animation, stub_reject_animation;
   extern gfx_animation_ctx_entry_t stub_stack_move;
   int i;
   char title_a[64];
   char title_b[64];
   retro_task_t task_a;
   retro_task_t task_b;
   float y_a, y_b;

   stub_stack_font = true;
   stub_finish_animation = true;
   stub_reject_animation = reject;
   stub_stack_move.cb = NULL;

   if (!widgets_up())
   {
      fputs("FAIL: gfx_widgets_init() refused\n", stderr);
      failures++;
      return;
   }

   strlcpy_lit(title_a, "Downloading: database-rdb.zip", sizeof(title_a));
   strlcpy_lit(title_b, "Extracting database-rdb.zip",   sizeof(title_b));

   harness_task_init(&task_a, 1, title_a, 80, true);
   harness_task_init(&task_b, 2, title_b, 24, true);

   task_push(&task_a);
   task_push(&task_b);
   for (i = 0; i < 2; i++)
   {
      pump(1);
      CHECK(!!stub_stack_move.cb == !reject, "accepted move owns completion");
      if (stub_stack_move.cb)
      {
         stub_stack_move.cb(stub_stack_move.userdata);
         stub_stack_move.cb = NULL;
      }
   }

   text_record_reset();
   pump(1);

   y_a = y_of(title_a);
   y_b = y_of(title_b);
   CHECK(y_a >= 0 && y_b >= 0 && y_a < 1080 && y_b < 1080 &&
         (y_a > y_b ? y_a - y_b : y_b - y_a) >=
            dispwidget_get_ptr()->gfx_widget_fonts.msg_queue.line_height,
         "both task bars stack on screen without overlapping text");
   for (i = 0; i < text_record_count(); i++)
      CHECK(text_record_x(i) >= 0 && text_record_x(i) < 1920, "task text inside viewport");
   if (dispwidget_get_ptr()->current_msgs_size == 2)
   {
      disp_widget_msg_t *first = dispwidget_get_ptr()->current_msgs[0];
      disp_widget_msg_t *second = dispwidget_get_ptr()->current_msgs[1];
      first->task_progress = 0;
      second->task_progress = 100;
      capture_quads = true;
      quad_count = empty_quads = faded_quads = 0;
      text_record_reset();
      pump(1);
      CHECK(quad_count == 2 && !empty_quads, "one solid quad per endpoint");
      CHECK(y_of("0%") >= 0 && y_of("100%") >= 0, "endpoint labels remain visible");
      second->alpha = 0.5f;
      quad_count = 0;
      pump(1);
      CHECK(quad_count == 3 && faded_quads == 2, "fading full bar retains both layers");
      second->alpha = 1.0f;
      capture_quads = false;
   }
   if (reject && dispwidget_get_ptr()->current_msgs_size == 2)
   {
      dispwidget_get_ptr()->current_msgs[0]->flags |= DISPWIDG_FLAG_EXPIRED;
      pump(2);
      CHECK(dispwidget_get_ptr()->current_msgs_size == 1, "failed fade retires message");
   }

   /* Let both go, then run the free path. */
   task_a.flags |= RETRO_TASK_FLG_FINISHED;
   task_b.flags |= RETRO_TASK_FLG_FINISHED;
   task_a.progress = 100;
   task_b.progress = 100;
   task_push(&task_a);
   task_push(&task_b);
   pump(60);

   gfx_widgets_deinit(false);
   stub_stack_font = stub_finish_animation = stub_reject_animation = false;
}

/* Title churn on a live task: msg / msg_new lifetime, both looks. */
static void test_title_churn(bool alternative)
{
   int i;
   char title[96];
   retro_task_t task;

   if (!widgets_up())
      return;

   harness_task_init(&task, 7, title, 0, alternative);

   for (i = 0; i < 64; i++)
   {
      snprintf(title, sizeof(title),
            (i & 1) ? "Downloading: item-%d.zip" : "Extracting item-%d.zip", i);
      /* A title rewritten in place is published again, as a task
       * changing its title does through the setters */
      task_set_title(&task, title);
      task.progress = (int8_t)(i % 101);
      task_push(&task);
      pump(2);
      {
         disp_widget_msg_t *w = task_widget(&task);
         CHECK(w && (alternative || !i || w->msg_new),
               "title churn: missing widget or transition");
         if (w)
         {
            CHECK(w->msg && w->msg_len == strlen(w->msg),
                  "title churn: current title length");
            CHECK(!w->msg_new || w->layout.msg_new_len == strlen(w->msg_new),
                  "title churn: incoming title length");
         }
      }
   }

   /* Multi-byte title, and one with nothing to wrap on. */
   strlcpy_lit(title,
         "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x81\xae\xe3\x83\xa1"
         "\xe3\x83\x83\xe3\x82\xbb\xe3\x83\xbc\xe3\x82\xb8", sizeof(title));
   task_set_title(&task, title);
   task_push(&task);
   pump(4);

   memset(title, 'a', sizeof(title) - 1);
   title[sizeof(title) - 1] = '\0';
   task_set_title(&task, title);
   task_push(&task);
   pump(4);

   task.flags |= RETRO_TASK_FLG_FINISHED;
   task_push(&task);
   pump(60);

   gfx_widgets_deinit(false);
}

/* A running task pushes every frame. What it has not changed is not
 * sent again: no copy of its title, no update at all when nothing
 * moved; a progress step or a new title still reaches its widget. */
static void test_unchanged_not_resent(void)
{
   char title[64];
   char title2[64];
   retro_task_t task;
   dispgfx_widget_t *p;
   disp_widget_msg_t *w;
   int before, i;
   bool stable;

   if (!widgets_up())
   {
      fputs("FAIL: gfx_widgets_init() refused\n", stderr);
      failures++;
      return;
   }
   p = dispwidget_get_ptr();

   strlcpy_lit(title,  "Scanning directory", sizeof(title));
   strlcpy_lit(title2, "Scanning directory: disc 2", sizeof(title2));
   harness_task_init(&task, 9, title, 10, false);

   task_push(&task);
   pump(2);
   CHECK(task_widget(&task) != NULL, "unchanged: no widget for the task");

   /* Without the lock-free runner every read differs and every push
    * copies, as before */
   stable = task_get_text_gen(&task) == task_get_text_gen(&task);
   before = retro_atomic_load_acquire_int(&p->task_cmds_count);
   for (i = 0; i < 8; i++)
      task_push(&task);
   if (stable)
      CHECK(retro_atomic_load_acquire_int(&p->task_cmds_count) == before,
            "unchanged: a task that changed nothing was sent again");

   task_set_progress(&task, 11);
   task_push(&task);
   if (stable)
      CHECK(retro_atomic_load_acquire_int(&p->task_cmds_count) == before + 1,
            "unchanged: a progress step was not sent once");
   pump(1);
   w = task_widget(&task);
   CHECK(w && w->task_progress == 11,
         "unchanged: the widget did not take the progress step");

   task_set_title(&task, title2);
   task_push(&task);
   pump(2);
   w = task_widget(&task);
   CHECK(w && string_is_equal(w->msg_new ? w->msg_new : w->msg, title2),
         "unchanged: a new title did not reach the widget");

   task.flags |= RETRO_TASK_FLG_FINISHED;
   task_push(&task);
   pump(60);

   gfx_widgets_deinit(false);
}

static void test_task_backlog(void)
{
   dispgfx_widget_t *widgets = dispwidget_get_ptr();
   retro_task_t task;
   disp_widget_msg_t *widget;
   char title[] = "Downloading";
   char updated[] = "Extracting files";
   int i, pending;

   if (!widgets_up())
   {
      CHECK(false, "task backlog init");
      return;
   }
   harness_task_init(&task, 17, title, 0, false);
   for (i = 0; i < 100; i++)
   {
      task_set_progress(&task, i);
      task_push(&task);
   }
   pending = retro_atomic_load_acquire_int(&widgets->task_cmds_count);
   CHECK(pending > 0 && pending < 100, "progress backlog reached");
   task_set_title(&task, updated);
   task_push(&task);
   CHECK(retro_atomic_load_acquire_int(&widgets->task_cmds_count) == pending,
         "changed title deferred during backlog");
   task_set_flags(&task, RETRO_TASK_FLG_FINISHED, true);
   task_push(&task);
   CHECK(retro_atomic_load_acquire_int(&widgets->task_cmds_count) == pending + 1,
         "completion bypasses backlog");
   pump(2);
   widget = task_widget(&task);
   CHECK(widget && (widget->flags & DISPWIDG_FLAG_TASK_FINISHED),
         "completion reaches widget");
   CHECK(widget && string_is_equal(widget->msg_new ? widget->msg_new
         : widget->msg, updated), "completion carries the deferred title");
   gfx_widgets_deinit(false);
}

/* Tear down with task widgets still outstanding: no widget may go on
 * answering to a task afterwards. */
static void test_deinit_with_live_tasks(void)
{
   int c, i;
   char titles[4][64];
   retro_task_t tasks[4];

   for (c = 0; c < 8; c++)
   {
      if (!widgets_up())
         return;

      for (i = 0; i < 4; i++)
      {
         snprintf(titles[i], sizeof(titles[i]), "task %d round %d", i, c);
         harness_task_init(&tasks[i], (uint32_t)(i + 1), titles[i],
               (int8_t)(i * 25), (i & 1) ? true : false);
         task_push(&tasks[i]);
      }

      pump(3);
      gfx_widgets_deinit((c & 1) ? true : false);

      /* Gone, or cut loose: the tasks' keys must find nothing. */
      for (i = 0; i < 4; i++)
         CHECK(task_widget(&tasks[i]) == NULL,
               "a widget still answered to its task after deinit");
   }
}

static void completion_push(retro_task_t *task, const char *msg,
      unsigned prio, unsigned duration, bool flush)
{
   CHECK(msg && !*msg, "suppressed completion produced notification text");
   (void)prio;
   (void)flush;
   gfx_widgets_msg_queue_push(task, msg, duration, MESSAGE_QUEUE_CATEGORY_INFO);
   pushes++;
}

static void finish_silent_task(retro_task_t *task)
{
   if (!(task_get_flags(task) & RETRO_TASK_FLG_MUTE))
      task_free_title(task);
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void test_suppressed_completion(void)
{
   unsigned muted;
   task_queue_deinit();
   task_queue_init(false, completion_push);
   for (muted = 0; muted < 2; muted++)
   {
      retro_task_t *task;
      disp_widget_msg_t *widget;
      if (!widgets_up())
         break;
      task = task_init();
      CHECK(task != NULL, "could not allocate completion task");
      if (!task)
         break;
      task_set_title(task, strdup("finishing task"));
      task->progress = 37;
      task->handler = finish_silent_task;
      task_push(task);
      pump(2);
      widget = task_widget(task);
      CHECK(widget != NULL, "completion task has no widget");
      if (muted)
         task_set_flags(task, RETRO_TASK_FLG_MUTE, true);
      task_queue_push(task);
      task_queue_check();
      /* task has been retired; its last update is the owner's to apply */
      pump(2);
      if (widget)
         CHECK(widget->flags & DISPWIDG_FLAG_TASK_FINISHED,
               "widget never learned its task had finished");
      gfx_widgets_deinit(false);
   }
}

/* No extraction progress is published during the delay. The widget
 * must already belong to the new task before any frame is iterated. */
extern uintptr_t stub_last_killed_animation_tag;

static void test_delayed_handoff(void)
{
   unsigned displayed, publish;
   for (displayed = 0; displayed < 2; displayed++)
      for (publish = 0; publish < 2; publish++)
      {
         retro_task_t download, extraction;
         disp_widget_msg_t *widget;
         if (!widgets_up())
            return;
         harness_task_init(&download, 100, "download", 100, true);
         download.flags |= RETRO_TASK_FLG_FINISHED | RETRO_TASK_FLG_CANCELLED;
         task_set_error(&download, (char*)"old download error");
         task_push(&download);
         widget = NULL;
         if (displayed)
         {
            pump(2);
            widget = task_widget(&download);
            CHECK(widget != NULL, "download has no handoff widget");
            if (!widget)
            {
               gfx_widgets_deinit(false);
               continue;
            }
            CHECK(widget->flags & DISPWIDG_FLAG_EXPIRATION_TIMER_STARTED,
                  "finished download did not arm expiration");
         }
         harness_task_init(&extraction, 101, "extraction", 0, true);
         stub_last_killed_animation_tag = 0;
#ifdef WIDGET_HANDOFF_DEFECT
         extraction.frontend_userdata = download.frontend_userdata;
         download.frontend_userdata = NULL;
#else
         gfx_widgets_task_transfer(&download, &extraction);
#endif
         /* The owner's next frame takes the handoff before anything
          * else: with nothing displayed yet, the download's update and
          * the handoff arrive together. */
         pump(1);
         if (displayed)
            CHECK(stub_last_killed_animation_tag ==
                  (uintptr_t)&widget->expiration_timer,
                  "handoff did not cancel the old expiration callback");
         CHECK(!download.frontend_userdata, "download kept ownership");
         CHECK(!displayed || task_widget(&extraction) == widget,
               "handoff moved the task to another widget");
         widget = task_widget(&extraction);
         CHECK(widget != NULL, "extraction has no handoff widget");
         if (!widget)
         {
            gfx_widgets_deinit(false);
            continue;
         }
         CHECK(widget->task_ident == 101,
               "handoff waits for extraction progress to bind its owner");
         CHECK(!(widget->flags & (DISPWIDG_FLAG_TASK_FINISHED |
                     DISPWIDG_FLAG_TASK_CANCELLED | DISPWIDG_FLAG_TASK_ERROR |
                     DISPWIDG_FLAG_EXPIRATION_TIMER_STARTED)),
               "handoff retained download lifetime state");
         /* The download pushing once more gets a widget of its own */
         task_push(&download);
         pump(1);
         CHECK(task_widget(&download) != widget
               && !(widget->flags & DISPWIDG_FLAG_TASK_FINISHED),
               "the old owner's push reached the widget it handed on");
         pump(180);
         CHECK(!(widget->flags & DISPWIDG_FLAG_EXPIRATION_TIMER_STARTED),
               "delayed extraction armed inherited expiration");
         if (publish)
         {
            extraction.progress = 37;
            task_push(&extraction);
            pump(1);
            CHECK(task_widget(&extraction) == widget
                  && widget->task_progress == 37,
                  "extraction progress did not update the inherited widget");
         }
         gfx_widgets_deinit(false);
         CHECK(task_widget(&extraction) == NULL,
               "teardown left a widget answering to extraction");
      }
}

static void test_progress_labels(bool alternative)
{
   retro_task_t task;
   disp_widget_msg_t *widget;
   extern unsigned error_measures;
   extern bool wide_error_label;
   float error_x;
   char title[] = "Progress";
   int i;

   if (!widgets_up())
   {
      CHECK(false, "progress widget init");
      return;
   }
   harness_task_init(&task, 101, title, 0, alternative);
   task_push(&task);
   pump(4);
   widget = task_widget(&task);
   CHECK(widget, "progress widget created");
   if (widget)
   {
      for (i = -1; i <= 101; i++)
      {
         char expected[16];
         widget->task_progress = (int8_t)i;
         text_record_reset();
         pump(1);
         CHECK(y_of(title) >= 0, "progress title drawn");
         CHECK((last_measured_color >> 8) == 0x7cb432,
               "task titles and percentages use notification RGB");
         CHECK(measured_draws == (unsigned)text_record_count(),
               "task titles and percentages supply byte lengths");
         if (i < 0 || i > 100)
            CHECK(text_record_count() == 1, "unknown progress hides percentage");
         else
         {
            snprintf(expected, sizeof(expected), "%d%%", i);
            CHECK(y_of(expected) >= 0, "percentage matches progress");
         }
      }
      /* Provide concrete metrics in the stub display. A full-width
       * updater bar must stay pinned while a compact row moves. */
      dispwidget_get_ptr()->msg_queue_task_text_start_x = 40;
      dispwidget_get_ptr()->msg_queue_rect_start_x = 12;
      stack_position = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT;
      text_record_reset();
      pump(1);
      CHECK(text_record_count() > 0 && (alternative
            ? text_record_x(0) == 40 : text_record_x(0) > 960),
            "only compact task bars follow the notification anchor");
      stack_position = 0;
      widget->task_progress = 100;
      widget->flags |= DISPWIDG_FLAG_TASK_FINISHED;
      text_record_reset();
      pump(1);
      CHECK(text_record_count() == 1 && y_of(title) >= 0,
            "completed task hides percentage");
      widget->flags |= DISPWIDG_FLAG_TASK_ERROR;
      text_record_reset();
      pump(1);
      CHECK(y_of("Long translated error") >= 0, "full translated error label");
      error_x = text_record_x(1);
      error_measures = 0;
      text_record_reset();
      pump(1);
      CHECK(!error_measures, "unchanged error label reuses metrics");
      wide_error_label = true;
      text_record_reset();
      pump(1);
      CHECK(y_of("Wide translated error") >= 0
            && text_record_x(1) == error_x + (alternative ? 0 : 64),
            "compact error label reserves translated pixel width");
      wide_error_label = false;
   }
   gfx_widgets_deinit(false);
}

static void test_notification_storage(void)
{
   unsigned pass;
   char text[257];
   memset(text, 'x', sizeof(text));
   text[256] = '\0';
   for (pass = 0; pass < 2; pass++)
   {
      unsigned i;
      if (!widgets_up())
      {
         CHECK(false, "notification storage init");
         return;
      }
      for (i = 0; i < MSG_QUEUE_PENDING_MAX; i++)
      {
         disp_widget_msg_t *queued;
         size_t len = i ? 255 : 256;
         text[0] = 'A' + i;
         gfx_widgets_push_notification(text, len, 3000, MESSAGE_QUEUE_CATEGORY_INFO);
         queued = dispwidget_get_ptr()->msg_queue[i];
         CHECK(queued && strlen(queued->msg) == len, "bounded notification copy");
         CHECK(queued && !!(queued->flags & DISPWIDG_FLAG_POOLED) ==
               (i > 0 && i <= 2 * MSG_QUEUE_ONSCREEN_MAX), "pool and overflow storage");
      }
      CHECK(dispwidget_get_ptr()->msg_queue[1]->msg[0] == 'B', "pending text stays owned");
      pump(4);
      gfx_widgets_deinit(false);
   }
}

static void test_plain_message(bool wrap)
{
   char text[] = "Alpha Bravo";
   disp_widget_msg_t *queued;
   char *owned;
   if (!widgets_up())
   {
      CHECK(false, "plain message widget init");
      return;
   }
   pump(1);
   CHECK(dispwidget_get_ptr()->msg_queue_task_text_start_x < 1920,
         "missing font keeps task text origin inside viewport");
   if (wrap)
      dispwidget_get_ptr()->msg_queue_default_rect_width = 70;
   if (wrap)
      gfx_widgets_push_notification(text, sizeof(text) - 1, 3000,
            MESSAGE_QUEUE_CATEGORY_INFO);
   else
      gfx_widgets_msg_queue_push(NULL, text, 3000, MESSAGE_QUEUE_CATEGORY_INFO);
   queued = dispwidget_get_ptr()->msg_queue[0];
   owned = queued->msg;
   text[0] = 'X';
   text_record_reset();
   pump(4);
   CHECK(queued->msg == owned, "wrapping keeps the queued buffer");
   CHECK((last_measured_color >> 8) == 0x7cb432,
         "plain and wrapped notifications use notification RGB");
   CHECK(measured_draws > 0, "plain message supplies byte length");
   CHECK(y_of(wrap ? "Alpha\nBravo" : "Alpha Bravo") >= 0,
         "plain message retains queued text across frames");
   dispwidget_get_ptr()->msg_queue_regular_text_start = 40;
   dispwidget_get_ptr()->msg_queue_task_text_start_x = 40;
   dispwidget_get_ptr()->msg_queue_rect_start_x = 12;
   stack_position = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM;
   text_record_reset();
   pump(1);
   CHECK(text_record_count() && text_record_x(0) > 750 && text_record_x(0) < 1100,
         "centered notification moves the text with its background");
   stack_position = 0;
   gfx_widgets_deinit(false);
}

static void test_stack_preview(void)
{
   extern unsigned stub_timer_starts;
   if (!widgets_up())
   {
      CHECK(false, "notification preview init");
      return;
   }
   pump(1);
   stub_timer_starts = 0;
   for (stack_count = 1; stack_count <= 4; stack_count++)
   {
      text_record_reset();
      pump(1);
      CHECK(text_record_count() == stack_count + (stack_count > 1),
            "preview draws requested messages and task percentage");
      CHECK(!dispwidget_get_ptr()->current_msgs_size && !stub_timer_starts,
            "preview leaves the notification queue and timers idle");
   }
   stack_count = 0;
   text_record_reset();
   pump(1);
   CHECK(!text_record_count(), "notification samples disappear on editor exit");
   gfx_widgets_deinit(false);
}

static void test_remote_bar_labels(void)
{
   extern bool alternate_edit_label;
   extern unsigned remote_measures;
   video_frame_info_t info;
   if (!widgets_up())
   {
      CHECK(false, "remote bar widget init");
      return;
   }
   pump(1);
   memset(&info, 0, sizeof(info));
   info.disp_userdata = &s_disp;
   info.widgets_userdata = dispwidget_get_ptr();
   info.dims = VIDEO_SCALE_PACK(1920, 1080);
   info.remote_pad_bar = REMOTE_BAR_OPEN | REMOTE_BAR_CONNECTED;
   remote_measures = 0;
   text_record_reset();
   gfx_widgets_frame(&info);
   info.remote_pad_bar |= REMOTE_BAR_EDIT << REMOTE_BAR_FOCUS_SHIFT;
   gfx_widgets_frame(&info);
   CHECK(remote_measures == 1 && y_of("Edit") >= 0,
         "focus change reuses remote bar metrics");
   alternate_edit_label = true;
   text_record_reset();
   gfx_widgets_frame(&info);
   CHECK(remote_measures == 2 && y_of("Modify") >= 0,
         "remote bar follows language changes");
   gfx_widgets_iterate(&s_disp, s_settings, info.dims, false,
         "/tmp/nonexistent-assets", "alternate.ttf", false);
   gfx_widgets_frame(&info);
   CHECK(remote_measures == 3, "font reload refreshes remote bar metrics");
   alternate_edit_label = false;
   gfx_widgets_deinit(false);
}

static void test_status_handoff(void)
{
   extern char stub_status[NAME_MAX_LENGTH];
   extern size_t stub_status_len;
   video_frame_info_t info;
   char line[NAME_MAX_LENGTH + 2];
   size_t len;

   memset(&info, 0, sizeof(info));
   info.fps_show = true;
   for (len = NAME_MAX_LENGTH - 2; len < sizeof(line); len++)
   {
      size_t stored = len < NAME_MAX_LENGTH ? len : NAME_MAX_LENGTH - 1;
      memset(line, 'x', len);
      line[len] = 0;
      gfx_widgets_status_text_to_frame(&info, line, len);
      CHECK(line[0] == 'x', "worker preserves the borrowed status line");
      CHECK(stub_status_len == stored && strlen(stub_status) == stored,
            "worker status count matches bounded copy");
   }
   info.notifications_hidden = true;
   stub_status_len = 0;
   strcpy(line, "hidden");
   gfx_widgets_status_text_to_frame(&info, line, 6);
   CHECK(!strcmp(line, "hidden") && !stub_status_len,
         "hidden status stays off the worker and remains intact");
}

static void test_status_length(void)
{
   video_frame_info_t info;
   dispgfx_widget_t *widgets;
   extern unsigned borrowed_pause_draws;
   extern unsigned status_measures, pause_measures;
   float saved_line_height;
   extern bool alternate_pause_label;
   char long_line[NAME_MAX_LENGTH + 2];
   const char label[] = "60 FPS";
   if (!widgets_up())
   {
      CHECK(false, "status widget init");
      return;
   }
   pump(1);
   widgets = dispwidget_get_ptr();
   memset(&info, 0, sizeof(info));
   info.disp_userdata    = &s_disp;
   info.widgets_userdata = widgets;
   info.dims             = VIDEO_SCALE_PACK(1920, 1080);
   info.fps_show         = true;
   info.video_st_flags   = VIDEO_FLAG_WIDGETS_PAUSED;
   borrowed_pause_draws  = 0;
   status_measures = pause_measures = 0;
   gfx_widgets_update_status(widgets, label, sizeof(label) - 1);
   text_record_reset();
   gfx_widgets_frame(&info);
   CHECK(borrowed_pause_draws == 1, "pause indicator borrows translation");
   CHECK(y_of(label) >= 0, "status panel draws cached label");
   gfx_widgets_update_status(widgets, label, sizeof(label) - 1);
   gfx_widgets_frame(&info);
   CHECK(pause_measures == 1, "pause label reuses width");
   CHECK(status_measures == 1, "unchanged panel reuses width");
   {
      int saved_width = widgets->status_text_width;
      unsigned saved_height = widgets->simple_widget_height;
      widgets->simple_widget_height = 30;
      info.widget_status_position = 2;
      widgets->status_text_width = 1918 - 2 * widgets->simple_widget_padding;
      text_record_reset();
      gfx_widgets_frame(&info);
      CHECK(y_of("Paused") > y_of(label), "wide centered bar clears pause label");
      widgets->status_text_width = saved_width;
      text_record_reset();
      gfx_widgets_frame(&info);
      CHECK(y_of("Paused") == y_of(label), "short centered bar leaves pause at top");
      info.widget_playback_position = 6;
      info.widget_status_position = 6;
      info.widget_playback_color = 0x123456;
      text_record_reset();
      gfx_widgets_frame(&info);
      CHECK(y_of("Paused") == y_of(label) - 30, "bottom indicator clears status");
      CHECK(last_measured_color == 0x123456ff, "playback text tint");
      info.fps_show = false;
      info.widget_playback_placing = true;
      {
         static const char *const modes[] = { "Paused", "Fast forward", "Rewind", "Slow motion" };
         unsigned mode;
         for (mode = 0; mode < 4; mode++)
         {
            info.widget_preview_sample = mode;
            text_record_reset();
            gfx_widgets_frame(&info);
            CHECK(text_record_count() == 1 && y_of(modes[mode]) > 540 &&
                  text_record_x(0) < 960, "playback preview overrides live pause");
         }
      }
      info.widget_playback_placing = false;
      info.widget_preview_sample = 0;
      info.video_st_flags |= VIDEO_FLAG_WIDGETS_FASTMOTION;
      text_record_reset();
      gfx_widgets_frame(&info);
      CHECK(text_record_count() == 2 && text_record_x(0) < text_record_x(1),
            "left playback indicators grow inward");
      info.widget_playback_position = 3;
      text_record_reset();
      gfx_widgets_frame(&info);
      CHECK(text_record_count() == 2 && text_record_x(0) > text_record_x(1),
            "right playback indicators grow inward");
      info.video_st_flags = VIDEO_FLAG_WIDGETS_PAUSED;
      widgets->simple_widget_height = saved_height;
   }
   info.widget_status_position = 7;
   info.widget_status_placing = true;
   info.fps_show = false;
   text_record_reset();
   gfx_widgets_frame(&info);
   CHECK(y_of("FPS:  60.00 || MEM: 128.00/4096.00MB") > 540, "status sample at bottom");
   info.widget_preview_sample = 1;
   text_record_reset();
   gfx_widgets_frame(&info);
   CHECK(y_of("FPS:  60.00") > 540, "FPS-only preview");
   info.widget_preview_sample = 2;
   text_record_reset();
   gfx_widgets_frame(&info);
   CHECK(y_of("MEM: 128.00/4096.00MB") > 540, "memory-only preview");
   CHECK(widgets->status_preview_width[0] > widgets->status_preview_width[2] &&
         widgets->status_preview_width[2] > widgets->status_preview_width[1],
         "each preview has its own measured width");
   info.widget_status_placing = false;
   /* The recording font has no line metrics of its own. */
   saved_line_height = widgets->gfx_widget_fonts.regular.line_height;
   widgets->gfx_widget_fonts.regular.line_height = 24;
   info.widget_stats_placing = true;
   text_record_reset();
   gfx_widgets_frame(&info);
   CHECK(y_of("Audio: 48000 Hz") > y_of("Video: 1920 x 1080"), "statistics lines");
   widgets->gfx_widget_fonts.regular.line_height = saved_line_height;
   info.widget_stats_placing = false;
   info.fps_show = true;
   text_record_reset();
   gfx_widgets_frame(&info);
   CHECK(y_of(label) > 540 && status_measures == 1, "live status cache survives preview");
   gfx_widgets_update_status(widgets, "59 FPS", sizeof(label) - 1);
   gfx_widgets_frame(&info);
   CHECK(status_measures == 2, "same-length edit refreshes width");
   gfx_widgets_iterate(&s_disp, s_settings, info.dims, false,
         "/tmp/nonexistent-assets", "alternate.ttf", false);
   gfx_widgets_frame(&info);
   CHECK(status_measures == 3, "font reload refreshes width");
   CHECK(pause_measures == 2, "font reload refreshes pause width");
   alternate_pause_label = true;
   text_record_reset();
   gfx_widgets_frame(&info);
   CHECK(pause_measures == 3 && y_of("Pause") >= 0,
         "language change refreshes pause text and width");
   alternate_pause_label = false;

   memset(long_line, 'x', sizeof(long_line) - 1);
   long_line[sizeof(long_line) - 1] = 0;
   gfx_widgets_update_status(widgets, long_line, sizeof(long_line) - 1);
   widgets->status_text_width = 123;
   long_line[NAME_MAX_LENGTH - 1] = 'z';
   gfx_widgets_update_status(widgets, long_line, sizeof(long_line) - 1);
   CHECK(widgets->status_text_width == 123,
         "truncated suffix preserves status width");
   long_line[NAME_MAX_LENGTH - 2] = 'y';
   gfx_widgets_update_status(widgets, long_line, sizeof(long_line) - 1);
   CHECK(!widgets->status_text_width
         && widgets->gfx_widgets_status_text[NAME_MAX_LENGTH - 2] == 'y',
         "last visible character refreshes status width");
   gfx_widgets_update_status(widgets, "", 0);
   gfx_widgets_deinit(false);
}

static void progress_burst(void *data)
{
   unsigned i;
   unsigned priority = *(unsigned*)data;
   for (i = 0; i < 4096; i++)
      gfx_widget_set_progress_message(priority == 3 ? "High" : "Low",
            100, priority, (int8_t)(i % 101));
}

static void check_progress_layout(unsigned width, unsigned quads, unsigned fill)
{
   video_frame_info_t info = {0};
   dispgfx_widget_t *widgets = dispwidget_get_ptr();
   unsigned dims = widgets->last_video_dims;
   unsigned padding = widgets->simple_widget_padding;
   float height = widgets->gfx_widget_fonts.regular.line_height;
   info.disp_userdata = &s_disp;
   info.dims = widgets->last_video_dims = VIDEO_SCALE_PACK(width, 120);
   widgets->simple_widget_padding = 10;
   widgets->gfx_widget_fonts.regular.line_height = 20;
   gfx_widget_progress_message.layout(widgets, false, NULL, NULL);
   quad_count = empty_quads = last_quad_width = 0;
   capture_quads = true;
   gfx_widget_progress_message.frame(&info, widgets);
   capture_quads = false;
   CHECK(quad_count == quads && !empty_quads && last_quad_width == fill,
         "progress geometry fits after resize");
   widgets->last_video_dims = dims;
   widgets->simple_widget_padding = padding;
   widgets->gfx_widget_fonts.regular.line_height = height;
   gfx_widget_progress_message.layout(widgets, false, NULL, NULL);
}

static void test_progress_priority(void)
{
   extern unsigned stub_timer_starts;
   extern size_t last_measured_draw_len;
   extern gfx_timer_ctx_entry_t *stub_capture_timer;
   extern gfx_animation_ctx_entry_t *stub_capture_fade;
   gfx_timer_ctx_entry_t timer = {0};
   gfx_animation_ctx_entry_t fade = {0};
   char label[300] = "Winner";
   if (!widgets_up())
   {
      CHECK(false, "progress widget init");
      return;
   }
   stub_timer_starts = 0;
   gfx_widget_set_progress_message("Older", 100, 2, 20);
   gfx_widget_set_progress_message(label, 100, 2, 40);
   gfx_widget_set_progress_message("Lower", 100, 1, 60);
   memset(label, 'x', sizeof(label) - 1);
   label[sizeof(label) - 1] = 0;
   text_record_reset();
   pump(1);
   CHECK(y_of("Winner") >= 0 && stub_timer_starts == 1,
         "latest highest priority wins with one timer");
   check_progress_layout(224, 3, 80);
   check_progress_layout(124, 3, 40);
   check_progress_layout(22, 2, 2);
   check_progress_layout(16, 1, 16);
   gfx_widget_set_progress_message("Blocked", 100, 1, 80);
   text_record_reset();
   pump(1);
   CHECK(y_of("Winner") >= 0 && stub_timer_starts == 1,
         "lower priority cannot restart active progress");
   stub_capture_timer = &timer;
   gfx_widget_set_progress_message(label, 100, 2, -1);
   pump(1);
   CHECK(last_measured_draw_len == 255 && stub_timer_starts == 2,
         "equal priority replaces with bounded progress text");
   stub_capture_timer = NULL;
   stub_capture_fade = &fade;
   if (timer.cb)
      timer.cb(timer.userdata);
   stub_capture_fade = NULL;
   if (fade.cb)
      fade.cb(fade.userdata);
   {
      extern bool stub_reject_animation;
      memcpy(label + 254, "\xe2\x82\xac", 3);
      timer.cb = NULL;
      stub_capture_timer = &timer;
      gfx_widget_set_progress_message(label, 100, 1, 100);
      pump(1);
      stub_capture_timer = NULL;
      CHECK(last_measured_draw_len == 254, "progress text drops incomplete UTF-8");
      check_progress_layout(224, 3, 200);
      stub_reject_animation = true;
      if (timer.cb)
         timer.cb(timer.userdata);
      stub_reject_animation = false;
   }
   gfx_widget_set_progress_message("After fade", 100, 0, 0);
   text_record_reset();
   pump(1);
   CHECK(y_of("After fade") >= 0, "rejected fade releases active priority");
   check_progress_layout(224, 2, 204);
   {
      unsigned high = 3, low = 1;
      sthread_t *writer = sthread_create(progress_burst, &high);
      CHECK(writer != NULL, "start concurrent progress writer");
      progress_burst(&low);
      if (writer)
         sthread_join(writer);
      text_record_reset();
      pump(1);
      CHECK(y_of("High") >= 0, "highest priority survives concurrent bursts");
   }
   gfx_widget_set_progress_message("Pending", 100, 3, 100);
   gfx_widgets_deinit(false);
}

static void notification_burst(void *data)
{
   unsigned i;
   const char *text = (const char*)data;
   for (i = 0; i < 4096; i++)
   {
      gfx_widget_set_generic_message(text, 100);
      gfx_widget_set_libretro_message(text, 100);
   }
}

static void test_notification_burst(void)
{
   extern bool stub_finish_animation;
   char first[] = "First writer";
   char second[] = "Second writer";
   unsigned i;
   sthread_t *writer;
   if (!widgets_up())
   {
      CHECK(false, "notification widgets init");
      return;
   }
   stub_finish_animation = true;
   writer = sthread_create(notification_burst, first);
   CHECK(writer != NULL, "start concurrent notification writer");
   notification_burst(second);
   for (i = 0; i < 8; i++)
   {
      text_record_reset();
      pump(1);
   }
   if (writer)
      sthread_join(writer);
   gfx_widget_set_generic_message("Final generic", 100);
   gfx_widget_set_libretro_message("Final core", 100);
   text_record_reset();
   pump(2);
   CHECK(y_of("Final generic") >= 0 && y_of("Final core") >= 0,
         "both widgets accept replacements after concurrent bursts");
   stub_finish_animation = false;
   gfx_widgets_deinit(false);
}

static void test_leaderboard_updates(void)
{
   extern bool stub_badge_pending;
   extern unsigned leaderboard_measures, score_measures, progress_measures;
   extern bool narrow_score_digit;
   video_frame_info_t info = {0};
   char progress[] = "1/10";
   unsigned i;
   if (!widgets_up())
   {
      CHECK(false, "leaderboard widget init");
      return;
   }
   pump(1);
   {
      char score[] = "01:23.45";
      score_measures = 0;
      gfx_widgets_set_leaderboard_display(1, score);
      score[0] = 'X';
      text_record_reset();
      pump(1);
      CHECK(text_record_count() == 1 && y_of("01:23.45") >= 0,
            "tabular score uses one draw and owns producer text");
      gfx_widgets_set_leaderboard_display(2, "222");
      gfx_widgets_set_leaderboard_display(3, "333");
      gfx_widgets_set_leaderboard_display(4, "444");
      gfx_widgets_set_leaderboard_display(5, "555");
      gfx_widgets_set_leaderboard_display(2, NULL);
      gfx_widgets_set_leaderboard_display(3, "345");
      text_record_reset();
      pump(1);
      CHECK(text_record_count() == 3 && y_of("345") >= 0 && y_of("444") >= 0
            && y_of("01:23.45") >= 0 && score_measures == 1,
            "score replacement and middle removal preserve remaining rows");
      narrow_score_digit = true;
      gfx_widget_leaderboard_display.layout(dispwidget_get_ptr(), false, NULL, NULL);
      text_record_reset();
      pump(1);
      CHECK(y_of("1") >= 0 && y_of("01:23.45") < 0 && score_measures == 2,
            "proportional digits retain individual centering after layout");
      narrow_score_digit = false;
      dispwidget_get_ptr()->gfx_widget_fonts.regular.metrics_generation++;
      text_record_reset();
      pump(1);
      CHECK(y_of("01:23.45") >= 0 && score_measures == 3,
            "font generation refreshes visible score widths");
      gfx_widgets_clear_leaderboard_displays();
      pump(1);
      CHECK(!gfx_widget_leaderboard_display.visible(), "clear releases all visible scores");
      for (i = 0; i < 32; i++)
         gfx_widgets_set_leaderboard_display(1, "123456789012345678901234567890");
      text_record_reset();
      pump(1);
      CHECK(y_of("12345678901234567890123") >= 0, "burst preserves bounded score length");
      gfx_widget_leaderboard_display.context_destroy();
      CHECK(!gfx_widget_leaderboard_display.visible(), "context loss retires retained score");
   }
   progress_measures = 0;
   gfx_widget_set_achievement_progress("12345", progress);
   progress[0] = 'X';
   text_record_reset();
   pump(1);
   CHECK(y_of("1/10") >= 0, "progress owns producer text");
   gfx_widgets_set_leaderboard_display(12, "456");
   tracker_preview = true;
   for (tracker_position = 0; tracker_position < 6; tracker_position++)
   {
      float score, progress_y;
      text_record_reset();
      pump(1);
      score = y_of("01:23.45");
      progress_y = y_of("7/10");
      CHECK(score >= 0 && progress_y >= 0 && text_record_count() == 2,
            "tracker preview hides live rows");
      CHECK(tracker_position < 3 ? score >= 90 && score < progress_y
            : score > progress_y && score < 1080, "tracker stack grows inward");
      CHECK((unsigned)(text_record_x(0) / 640) == tracker_position % 3,
            "tracker preview column");
      CHECK(last_measured_color == 0x987654ff, "preview progress color");
   }
   tracker_position = 5;
   i = score_measures;
   gfx_widget_leaderboard_display.layout(dispwidget_get_ptr(), false, NULL, NULL);
   text_record_reset();
   pump(1);
   CHECK(score_measures == i + 1 && y_of("01:23.45") >= 0,
         "tracker preview refreshes its measurements on layout");
   tracker_preview = false;
   text_record_reset();
   pump(1);
   CHECK(y_of("456") > y_of("1/10") && y_of("1/10") >= 0, "live rows survive preview");
   gfx_widgets_clear_leaderboard_displays();
   stub_badge_pending = true;
   gfx_widget_set_achievement_progress("54321", "2/10");
   text_record_reset();
   pump(1);
   CHECK(y_of("1/10") >= 0 && y_of("2/10") < 0, "pending badge keeps visible caption");
   CHECK(!progress_measures, "waiting progress text is not measured");
   stub_badge_pending = false;
   text_record_reset();
   pump(1);
   CHECK(progress_measures == 1, "committed progress measured once");
   CHECK(y_of("2/10") >= 0, "badge resolution commits waiting caption");

   /* Publish the replacement after iterate but before the old frame expires. */
   gfx_widget_set_achievement_progress("54321", "3/10");
   info.disp_userdata = &s_disp;
   info.dims = VIDEO_SCALE_PACK(1920, 1080);
   info.frame_time = 3000000;
   gfx_widget_leaderboard_display.frame(&info, dispwidget_get_ptr());
   text_record_reset();
   pump(1);
   CHECK(y_of("3/10") >= 0, "expiry cannot hide a newer pending update");
   for (i = 0; i < 32; i++)
      gfx_widget_set_achievement_progress("54321", "Burst");
   gfx_widget_set_achievement_progress(NULL, NULL);
   pump(1);
   CHECK(!gfx_widget_leaderboard_display.visible(), "burst followed by clear");
   CHECK(progress_measures == 1, "superseded burst skips all width queries");

   leaderboard_measures = 0;
   gfx_widget_set_cheevos_set_loading(true);
   text_record_reset();
   pump(130);
   CHECK(y_of("RA ") >= 0 && y_of("RA ...") >= 0 && leaderboard_measures == 1,
         "loading dots share the full label width");
   gfx_widget_set_cheevos_disconnect(true);
   pump(3);
   CHECK(y_of("! RA !") >= 0 && leaderboard_measures == 2, "disconnect width cached");
   gfx_widget_leaderboard_display.layout(dispwidget_get_ptr(), false, NULL, NULL);
   pump(2);
   CHECK(leaderboard_measures == 3, "layout invalidates status width");
   gfx_widgets_deinit(false);
}

static void achievement_burst(void *data)
{
   unsigned i;
   for (i = 0; i < 500; i++)
      gfx_widgets_push_achievement((const char*)data, "Details", "12345");
}

static void test_achievement_queue(void)
{
   extern bool stub_reject_animation, stub_reject_timer;
   extern gfx_timer_ctx_entry_t *stub_capture_timer;
   extern size_t last_measured_draw_len;
   gfx_timer_ctx_entry_t timer = {0};
   char title[] = "Unlock 0";
   char subtitle[400];
   unsigned i;
   if (!widgets_up())
   {
      CHECK(false, "achievement widget init");
      return;
   }
   pump(1);
   for (unlock_preview = 1; unlock_preview <= 6; unlock_preview++)
   {
      int n;
      float y;
      text_record_reset();
      pump(1);
      y = y_of("First Steps");
      CHECK(unlock_preview <= 3 ? y >= 90 && y < 540 : y >= 540 && y <= 1080,
            "achievement preview respects toolbar and top/bottom setting");
      for (n = 0; n < text_record_count(); n++)
         if (string_is_equal(text_record_text(n), "First Steps"))
         {
            float x = text_record_x(n);
            CHECK(x >= 0 && x < 1920 && (int)(x / 640) == (int)((unlock_preview - 1) % 3),
                  "achievement preview follows horizontal anchor");
         }
      CHECK(last_measured_color == 0xabcdefff, "achievement preview name color");
      CHECK(!gfx_widget_achievement_popup.visible(), "preview does not enqueue unlocks");
   }
   unlock_preview = 0;
   memset(subtitle, 'a', sizeof(subtitle) - 1);
   subtitle[sizeof(subtitle) - 1] = 0;
   stub_reject_animation = true;
   stub_capture_timer = &timer;
   for (i = 0; i < 9; i++)
   {
      title[7] = '0' + i;
      gfx_widgets_push_achievement(title, i == 2 ? subtitle : "Details", "12345");
   }
   title[7] = 'X';
   subtitle[0] = 0;
   for (i = 0; i < 8; i++)
   {
      char expected[] = "Unlock 0";
      expected[7] = '0' + i;
      text_record_reset();
      pump(1);
      CHECK(y_of(expected) >= 0, "queued unlock keeps FIFO order and caller text");
      CHECK(last_measured_draw_len == (i == 2 ? sizeof(subtitle) - 1 : 7),
            "achievement subtitle keeps its original length");
      if (!i)
      {
         unlock_preview = 4;
         text_record_reset();
         pump(1);
         CHECK(y_of("First Steps") >= 0 && y_of(expected) < 0, "preview masks live unlock");
         unlock_preview = 0;
         text_record_reset();
         pump(1);
         CHECK(y_of(expected) >= 0, "preview preserves live unlock");
      }
      CHECK(timer.cb, "rejected slide still starts achievement timer");
      if (timer.cb)
         timer.cb(timer.userdata);
      timer.cb = NULL;
   }
   stub_capture_timer = NULL;
   pump(1);
   CHECK(!gfx_widget_achievement_popup.visible(), "full ring drops excess unlock");
   stub_reject_timer = true;
   gfx_widgets_push_achievement("No timer", "Details", "12345");
   gfx_widgets_push_achievement("Second", "Details", "12345");
   pump(3);
   CHECK(!gfx_widget_achievement_popup.visible(), "failed timers drain without stalling");
   {
      char first[] = "First producer";
      char second[] = "Second producer";
      sthread_t *writer = sthread_create(achievement_burst, first);
      CHECK(writer != NULL, "start concurrent unlock producer");
      achievement_burst(second);
      pump(4);
      if (writer)
         sthread_join(writer);
      pump(10);
      CHECK(!gfx_widget_achievement_popup.visible(), "concurrent burst drains and releases slots");
   }
   stub_reject_timer = stub_reject_animation = false;
   gfx_widgets_push_achievement("Active", "Details", "12345");
   pump(1);
   CHECK(gfx_widget_achievement_popup.visible(), "new unlock follows rejected timers");
   gfx_widgets_push_achievement("Pending", "Details", "12345");
   gfx_widgets_deinit(false);
}

static void test_screenshot_handoff(void)
{
   extern unsigned stub_shot_submits, stub_shot_tickers, stub_animation_attempts;
   settings_t *settings = config_get_ptr();
   unsigned flash = settings->uints.notification_show_screenshot_flash;
   bool show = settings->bools.notification_show_screenshot;
   extern gfx_surface_t *stub_shot_next;
   extern bool stub_reject_timer, stub_reject_animation;
   char caption[] = "First slot";
   char long_name[241];
   gfx_widget_font_data_t *font = &dispwidget_get_ptr()->gfx_widget_fonts.regular;
   float old_height;
   unsigned old_width;
   if (!widgets_up())
   {
      CHECK(false, "screenshot widget init");
      return;
   }
   pump(1);
   old_height = font->line_height;
   old_width = font->glyph_width;
   font->line_height = 24;
   font->glyph_width = 10;
   stub_shot_submits = stub_shot_tickers = 0;
   shot_preview = true;
   for (shot_position = 1; shot_position <= 3; shot_position++)
   {
      float y;
      text_record_reset();
      pump(1);
      y = y_of("RetroArch.png");
      CHECK(y >= 90 && y < 1080 && (shot_position == 1 ? y < 190 :
            shot_position == 2 ? y > 490 && y < 590 : y >= 984),
            "screenshot preview respects toolbar and vertical anchors");
      CHECK(last_measured_color == 0x3478efff, "screenshot preview filename color");
   }
   CHECK(!stub_shot_submits && !gfx_widget_screenshot.visible(),
         "preview needs no screenshot request");
   shot_preview = false;
   shot_position = 3;
   settings->uints.notification_show_screenshot_flash = NOTIFICATION_SHOW_SCREENSHOT_FLASH_NORMAL;
   settings->bools.notification_show_screenshot = false;
   stub_animation_attempts = 0;
   stub_reject_animation = true;
   gfx_widget_screenshot_taken(NULL, "One", "unused");
   gfx_widget_screenshot_taken(NULL, "Two", "unused");
   pump(1);
   CHECK(stub_animation_attempts == 1 && !stub_shot_submits && !gfx_widget_screenshot.visible(),
         "flash-only burst attempts one flash and skips decode");
   stub_reject_animation = false;
   settings->uints.notification_show_screenshot_flash = NOTIFICATION_SHOW_SCREENSHOT_FLASH_OFF;
   settings->bools.notification_show_screenshot = true;
   gfx_widget_state_slot_show(NULL, "Cancelled", "delayed");
   gfx_widget_state_slot_show(NULL, NULL, NULL);
   pump(1);
   CHECK(!stub_shot_submits && !gfx_widget_screenshot.visible(),
         "same-frame dismissal cancels pending decode");
   gfx_widget_state_slot_show(NULL, "Old", "unused");
   gfx_widget_state_slot_show(NULL, "Older", "unused");
   gfx_widget_state_slot_show(NULL, caption, "ready");
   caption[0] = 'X';
   text_record_reset();
   pump(1);
   CHECK(stub_shot_submits == 1 && y_of("First slot") >= 888 && last_measured_color == TEXT_COLOR_INFO,
         "burst retains latest caption independently of caller");
   gfx_widget_screenshot_taken(NULL, "Next slot", "delayed");
   text_record_reset();
   pump(2);
   CHECK(stub_shot_submits == 2 && y_of("First slot") >= 0 && y_of("Next slot") < 0,
         "pending slot keeps displayed caption");
   if (stub_shot_next)
      stub_shot_next->decoding = false;
   text_record_reset();
   pump(1);
   CHECK(y_of("Next slot") >= 984 && y_of("First slot") < 0 && !stub_shot_tickers,
         "ready slot swaps caption without short-text ticker");
   shot_preview = true;
   shot_position = 1;
   text_record_reset();
   pump(1);
   CHECK(y_of("RetroArch.png") >= 90 && y_of("Next slot") < 0, "preview hides live shot");
   shot_preview = false;
   text_record_reset();
   pump(1);
   CHECK(y_of("Next slot") >= 0 && y_of("Next slot") < 96 && stub_shot_submits == 2,
         "live shot survives the preview without reloading");
   memset(long_name, 'a', sizeof(long_name) - 1);
   long_name[sizeof(long_name) - 1] = 0;
   gfx_widget_state_slot_show(NULL, long_name, "ready");
   pump(1);
   CHECK(stub_shot_tickers == 1, "long captions still scroll");
   stub_reject_timer = stub_reject_animation = true;
   gfx_widget_state_slot_show(NULL, "Rejected", "ready");
   pump(1);
   CHECK(!gfx_widget_screenshot.visible(), "refused slide releases displayed slot");
   stub_reject_timer = stub_reject_animation = false;
   gfx_widget_state_slot_show(NULL, "Pending", "delayed");
   pump(1);
   gfx_widget_state_slot_show(NULL, NULL, NULL);
   pump(1);
   CHECK(!gfx_widget_screenshot.visible(), "dismiss while decoding");
   settings->uints.notification_show_screenshot_flash = flash;
   settings->bools.notification_show_screenshot = show;
   font->line_height = old_height;
   font->glyph_width = old_width;
   gfx_widgets_deinit(false);
}

static void test_rejected_message_animations(void)
{
   extern bool stub_reject_animation, stub_reject_timer;
   extern gfx_timer_ctx_entry_t *stub_capture_timer;
   unsigned i;
   if (!widgets_up())
   {
      CHECK(false, "message recovery init");
      return;
   }
   pump(1);
   stub_reject_animation = true;
   for (i = 0; i < 2; i++)
   {
      const gfx_widget_t *widget = i ? &gfx_widget_libretro_message : &gfx_widget_generic_message;
      void (*post)(const char*, unsigned) = i
            ? gfx_widget_set_libretro_message : gfx_widget_set_generic_message;
      gfx_timer_ctx_entry_t timer = {0};
      stub_capture_timer = &timer;
      post("Recovery", 200);
      text_record_reset();
      pump(2);
      CHECK(widget->visible() && y_of("Recovery") >= 0 && timer.cb,
            "rejected slide starts the normal display timer");
      if (timer.cb)
         timer.cb(timer.userdata);
      CHECK(!widget->visible(), "rejected fade returns to idle");
      stub_capture_timer = NULL;
      stub_reject_timer = true;
      post("No timer", 200);
      pump(2);
      CHECK(!widget->visible(), "refused timer and fade cannot strand a message");
      stub_reject_timer = false;
   }
   stub_reject_timer = true;
   gfx_widget_set_progress_message("No timer", 200, 3, 10);
   gfx_widgets_push_notification("No timer", 8, 200, MESSAGE_QUEUE_CATEGORY_INFO);
   pump(2);
   CHECK(!gfx_widget_progress_message.visible(), "progress timer failure releases priority");
   CHECK(!dispwidget_get_ptr()->current_msgs_size, "failed timer retires queued notification");
   gfx_widget_volume_update_and_show(0.0f, true);
   pump(1);
   CHECK(!gfx_widget_volume.visible(), "volume recovers from rejected timer and fade");
   stub_reject_timer = false;
   {
      extern unsigned stub_animation_attempts;
      gfx_timer_ctx_entry_t timer = {0};
      stub_capture_timer = &timer;
      gfx_widget_volume_update_and_show(0.0f, false);
      pump(1);
      stub_capture_timer = NULL;
      CHECK(timer.cb && gfx_widget_volume.visible(), "volume shows again after refusal");
      stub_animation_attempts = 0;
      if (timer.cb)
         timer.cb(timer.userdata);
      CHECK(stub_animation_attempts == 1 && !gfx_widget_volume.visible(),
            "a single fade controls both volume layers");
   }
   gfx_widget_set_progress_message("Recovered", 200, 1, 50);
   text_record_reset();
   pump(1);
   CHECK(y_of("Recovered") >= 0, "new lower priority progress can display");
   stub_reject_animation = false;
   gfx_widgets_deinit(false);
}

static void test_generic_message(void)
{
   extern bool stub_finish_animation;
   extern size_t last_measured_draw_len;
   char message[640] = "Newest";
   if (!widgets_up())
   {
      CHECK(false, "generic widget init");
      return;
   }
   stub_finish_animation = true;
   gfx_widget_set_generic_message_fixed("Load ", "Old", "", "100%", 100);
   gfx_widget_set_generic_message_progress("89%");
   gfx_widget_set_generic_message(message, 200);
   memset(message, 'x', sizeof(message) - 1);
   message[sizeof(message) - 1] = 0;
   text_record_reset();
   pump(2);
   CHECK(y_of("Newest") >= 0 && y_of("89%") < 0, "generic replacement clears label");
   gfx_widget_set_generic_message_progress("42%");
   text_record_reset();
   pump(1);
   CHECK(y_of("Newest") >= 0 && y_of("42%") < 0, "generic plain text ignores progress");
   gfx_widget_set_generic_message_fixed("Load ", "Shader", "", "100%", 100);
   gfx_widget_set_generic_message_progress("10%");
   gfx_widget_set_generic_message_progress("25%");
   text_record_reset();
   pump(1);
   CHECK(y_of("Load Shader") >= 0 && y_of("25%") >= 0, "generic fixed text and latest label");
   gfx_widget_set_generic_message_progress(NULL);
   text_record_reset();
   pump(1);
   CHECK(y_of("Load Shader") >= 0 && y_of("25%") < 0, "generic clear keeps title");
   gfx_widget_set_generic_message(message, 100);
   pump(1);
   CHECK(last_measured_draw_len == 511, "generic text stays bounded");
   gfx_widget_set_generic_message_fixed("Load ", "Pending", "", "", 100);
   stub_finish_animation = false;
   gfx_widgets_deinit(false);
}

static void test_libretro_message(void)
{
   extern bool stub_finish_animation;
   extern unsigned superseded_measures;
   extern size_t last_measured_draw_len;
   char message[640] = "Newest";
   if (!widgets_up())
   {
      CHECK(false, "libretro widget init");
      return;
   }
   superseded_measures = 0;
   stub_finish_animation = true;
   gfx_widget_set_libretro_message("Older", 100);
   gfx_widget_set_libretro_message(message, 200);
   memset(message, 'x', sizeof(message) - 1);
   message[sizeof(message) - 1] = 0;
   text_record_reset();
   pump(2);
   CHECK(y_of("Newest") >= 0 && y_of("Older") < 0,
         "latest queued text survives caller reuse and redraw");
   CHECK(!superseded_measures, "skip superseded message layout");
   CHECK((last_measured_color >> 8) == 0x1267ab, "core message uses configured RGB during animation");
   gfx_widget_set_libretro_message(message, 300);
   pump(1);
   CHECK(last_measured_draw_len == 511, "draw bounded libretro text");
   gfx_widget_set_libretro_message("Pending", 400);
   stub_finish_animation = false;
   gfx_widgets_deinit(false);
}

static void test_volume_icons(void)
{
   extern bool stub_capture_icons, stub_decline_pause;
   extern unsigned stub_icon_count, stub_icon_files, stub_icon_pixels;
   extern unsigned stub_icon_ink[MENU_WIDGETS_ICON_LAST];
   stub_icon_pixels = 0;
   stub_capture_icons = true;
   if (!widgets_up())
   {
      CHECK(false, "volume icon init");
      stub_capture_icons = false;
      return;
   }
   CHECK(stub_icon_count == MENU_WIDGETS_ICON_LAST && !stub_icon_files,
         "shared icons render without disk assets");
   CHECK(stub_icon_ink[MENU_WIDGETS_ICON_VOLUME_MUTE] &&
         stub_icon_ink[MENU_WIDGETS_ICON_VOLUME_MIN] &&
         stub_icon_ink[MENU_WIDGETS_ICON_VOLUME_MIN] < stub_icon_ink[MENU_WIDGETS_ICON_VOLUME_MED] &&
         stub_icon_ink[MENU_WIDGETS_ICON_VOLUME_MED] < stub_icon_ink[MENU_WIDGETS_ICON_VOLUME_MAX],
         "volume icons add waves with gain");
   CHECK(stub_icon_pixels == MENU_WIDGETS_ICON_LAST * 256u * 256u,
         "full HD keeps native icon resolution");
   gfx_widget_volume_update_and_show(-3.0f, false);
   pump(1);
   CHECK(stub_icon_count == MENU_WIDGETS_ICON_LAST, "volume change reuses icons");
   dispwidget_get_ptr()->active = true;
   stub_icon_pixels = 0;
   dispwidget_get_ptr()->last_video_dims = VIDEO_SCALE_PACK(1280, 720);
   gfx_widgets_reload_assets();
   CHECK(stub_icon_pixels == MENU_WIDGETS_ICON_LAST * 128u * 128u,
         "720p uses half-size icon uploads");
   stub_icon_pixels = 0;
   dispwidget_get_ptr()->last_video_dims = VIDEO_SCALE_PACK(480, 854);
   gfx_widgets_reload_assets();
   CHECK(stub_icon_pixels == MENU_WIDGETS_ICON_LAST * 64u * 64u,
         "portrait icon size follows the short edge");
   dispwidget_get_ptr()->active = false;
   CHECK(stub_icon_count == 3 * MENU_WIDGETS_ICON_LAST && !stub_icon_files,
         "asset reload regenerates shared icons once");
   stub_icon_pixels = 0;
   gfx_widgets_iterate(&s_disp, s_settings, VIDEO_SCALE_PACK(1280, 720), false,
         "/tmp/nonexistent-assets", NULL, false);
   gfx_widgets_iterate(&s_disp, s_settings, VIDEO_SCALE_PACK(480, 854), false,
         "/tmp/nonexistent-assets", NULL, false);
   gfx_widgets_iterate(&s_disp, s_settings, VIDEO_SCALE_PACK(480, 854), false,
         "/tmp/nonexistent-assets", NULL, false);
   CHECK(!stub_icon_pixels, "transient growth does not start an upload batch");
   stub_decline_pause = true;
   {
      unsigned i;
      for (i = 0; i < MENU_WIDGETS_ICON_LAST + 2; i++)
      {
         unsigned before = stub_icon_count;
         pump(1);
         CHECK(stub_icon_count <= before + 1, "resize upgrades at most one icon per frame");
      }
   }
   stub_decline_pause = false;
   pump(3);
   CHECK(stub_icon_pixels == (MENU_WIDGETS_ICON_LAST - 1) * 256u * 256u &&
         !stub_icon_files, "declined upgrade waits for a new layout");
   gfx_widgets_iterate(&s_disp, s_settings, VIDEO_SCALE_PACK(1920, 1081), false,
         "/tmp/nonexistent-assets", NULL, false);
   pump(MENU_WIDGETS_ICON_LAST + 2);
   CHECK(stub_icon_pixels == MENU_WIDGETS_ICON_LAST * 256u * 256u,
         "next resize retries only the declined icon");
   gfx_widgets_iterate(&s_disp, s_settings, VIDEO_SCALE_PACK(640, 480), false,
         "/tmp/nonexistent-assets", NULL, false);
   pump(3);
   CHECK(stub_icon_count == 4 * MENU_WIDGETS_ICON_LAST && !stub_icon_files,
         "shrinking and restoring the window reuses the larger icons");
   dispwidget_get_ptr()->active = true;
   dispwidget_get_ptr()->last_video_dims = VIDEO_SCALE_PACK(640, 480);
   gfx_widgets_reload_assets();
   dispwidget_get_ptr()->active = false;
   pump(2);
   CHECK(stub_icon_count == 5 * MENU_WIDGETS_ICON_LAST + 1,
         "first full-size icon uploaded");
   stub_icon_pixels = 0;
   gfx_widgets_iterate(&s_disp, s_settings, VIDEO_SCALE_PACK(1280, 720), false,
         "/tmp/nonexistent-assets", NULL, false);
   gfx_widgets_iterate(&s_disp, s_settings, VIDEO_SCALE_PACK(1280, 720), false,
         "/tmp/nonexistent-assets", NULL, false);
   CHECK(stub_icon_pixels == 128u * 128u,
         "unfinished batch follows the smaller window");
   gfx_widgets_iterate(&s_disp, s_settings, VIDEO_SCALE_PACK(640, 480), false,
         "/tmp/nonexistent-assets", NULL, false);
   gfx_widgets_iterate(&s_disp, s_settings, VIDEO_SCALE_PACK(640, 480), false,
         "/tmp/nonexistent-assets", NULL, false);
   CHECK(stub_icon_pixels == 128u * 128u,
         "returning to compact size cancels outstanding uploads");
   pump(2);
   CHECK(stub_icon_pixels == 128u * 128u + 256u * 256u,
         "growth resumes one upload at a time before teardown");
   gfx_widgets_deinit(false);
   stub_capture_icons = false;
}

static void test_volume_labels(void)
{
   extern unsigned stub_timer_starts;
   unsigned i;
   if (!widgets_up())
   {
      CHECK(false, "volume widget init");
      return;
   }
   pump(1);
   stub_timer_starts = 0;
   volume_preview = true;
   text_record_reset();
   pump(2);
   CHECK(y_of("50%") >= 0 && !stub_timer_starts,
         "volume sample draws without starting a timer");
   volume_sample = 5;
   text_record_reset();
   pump(1);
   CHECK(y_of("250%") >= 0 && !stub_timer_starts, "preview boosted gain");
   volume_sample = 6;
   text_record_reset();
   pump(1);
   CHECK(text_record_count() == 1 && y_of("stub message") >= 0 && !stub_timer_starts,
         "preview mute without changing live volume");
   volume_sample = 0;
   volume_preview = false;
   text_record_reset();
   pump(1);
   CHECK(y_of("50%") < 0 && !stub_timer_starts, "leaving preview hides sample immediately");
   volume_preview = true;
   volume_sample = 6;
   for (i = 0; i < 4096; i++)
      gfx_widget_volume_update_and_show(-3.5f, (i & 1) != 0);
   gfx_widget_volume_update_and_show(6.0f, true);
   gfx_widget_volume_update_and_show(-6.0f, false);
   text_record_reset();
   pump(1);
   CHECK(stub_timer_starts == 1, "one volume timer per batch");
   CHECK(y_of("-6.0 dB") >= 0 && y_of("50%") >= 0, "real volume takes priority over muted preview");
   volume_preview = false;
   volume_sample = 0;
   text_record_reset();
   pump(1);
   CHECK(stub_timer_starts == 1, "idle frame leaves timer alone");
   CHECK(y_of("-6.0 dB") >= 0 && y_of("50%") >= 0, "volume persists");
   gfx_widget_volume_update_and_show(6.0f, true);
   text_record_reset();
   pump(1);
   CHECK(text_record_count() == 1 && y_of("stub message") >= 0,
         "mute hides previous labels");
   gfx_widget_volume_update_and_show(6.0f, false);
   text_record_reset();
   pump(1);
   CHECK(y_of("+6.0 dB") >= 0 && y_of("199%") >= 0, "unmute shows gain");
   gfx_widget_volume_update_and_show(0.0f, false);
   text_record_reset();
   pump(1);
   CHECK(y_of("+0.0 dB") >= 0 && y_of("100%") >= 0, "unity gain");
   /* The stub has no speaker texture. Check the muted text fallback
    * and all eight anchors without another volume event. */
   gfx_widget_volume_update_and_show(0.0f, true);
   dispwidget_get_ptr()->gfx_widget_fonts.regular.line_height = 24;
   gfx_widget_volume.layout(dispwidget_get_ptr(), false, NULL, NULL);
   for (i = 1; i <= 8; i++)
   {
      static const int col[] = {0, 0, 1, 2, 0, 2, 0, 1, 2};
      static const int row[] = {0, 0, 0, 0, 1, 1, 2, 2, 2};
      float x, y;
      volume_position = (uint8_t)i;
      text_record_reset();
      pump(1);
      CHECK(text_record_count() == 1, "one mute label");
      x = text_record_x(0);
      y = text_record_y(0);
      CHECK(x >= 0 && x < 1920 && (int)x / 640 == col[i], "volume anchor column");
      CHECK(y >= 0 && y < 1080 && (int)y / 360 == row[i], "volume anchor row");
   }
   gfx_widget_volume_update_and_show(0.0f, false);
   text_record_reset();
   pump(1);
   CHECK(text_record_count() == 2 && text_record_x(0) >= 1536 &&
         text_record_x(1) >= 1536 && y_of("100%") >= 984 &&
         y_of("+0.0 dB") >= 984, "both gain labels move to bottom right");
   volume_position = 0;
   capture_bar = true;
   gfx_widget_volume_update_and_show(-6.0f, false);
   pump(1);
   CHECK(bar_draws == 2 && bar_pixels[60][100] == (0xff000000u | ICON_COLOR_BLUE),
         "default bar keeps two quads and blue fill");
   volume_height = 150;
   volume_rounding = 100;
   volume_color = 0x116633;
   memset(bar_pixels, 0, sizeof(bar_pixels));
   pump(1);
   CHECK(bar_pixels[57][100] == 0xff116633 && bar_pixels[74][100] == 0xff116633 &&
         !bar_pixels[56][100] && !bar_pixels[75][100], "custom color and thickness");
   CHECK(!bar_pixels[57][0] && bar_pixels[66][0], "rounded volume cap");
   for (i = 0; i < 384; i++)
   {
      CHECK(bar_pixels[57][i] == bar_pixels[74][i], "mirrored caps");
      if (i > 12 && i < 372)
         CHECK(bar_pixels[66][i] != 0, "continuous volume fill");
   }
   memset(bar_pixels, 0, sizeof(bar_pixels));
   gfx_widget_volume_update_and_show(3.0f, false);
   pump(1);
   CHECK(bar_pixels[66][100] == (0xff000000u | ICON_COLOR_YELLOW) &&
         bar_pixels[66][300] == 0xff116633, "boost keeps warning color");
   CHECK(!bar_overlap, "volume bands never overlap");
   capture_bar = false;
   volume_height = 100;
   volume_rounding = 0;
   volume_color = ICON_COLOR_BLUE;
   gfx_widgets_deinit(false);
}

int main(void)
{
   task_queue_init(false, NULL);
   test_notification_storage();
   test_plain_message(false);
   test_plain_message(true);
   test_stack_preview();
   test_remote_bar_labels();
   test_status_handoff();
   test_status_length();
   test_progress_priority();
   test_notification_burst();
   test_leaderboard_updates();
   test_achievement_queue();
   test_screenshot_handoff();
   test_rejected_message_animations();
   test_generic_message();
   test_libretro_message();
   test_volume_icons();
   test_volume_labels();
   test_progress_labels(false);
   test_progress_labels(true);
   test_two_concurrent_task_bars(false);
   test_two_concurrent_task_bars(true);
   test_title_churn(true);
   test_title_churn(false);
   test_deinit_with_live_tasks();
   test_suppressed_completion();
   test_delayed_handoff();
   test_unchanged_not_resent();
   test_task_backlog();

   printf("pushes=%d frames=%d\n", pushes, iterations);

   CHECK(pushes > 0,     "no task was ever pushed");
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
