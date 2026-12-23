/* The task queue's pushes against the widgets' owner.
 *
 * Under the threaded video wrapper the widgets are made, updated and
 * freed on the video thread. The main thread's gather never touches a
 * widget: each push sends what the task looks like to the owner, which
 * finds the widget by the key the task carries. The gather retires and
 * frees a task while the owner may still be applying its updates, so
 * an update holds nothing of the task's.
 *
 * Each round runs a titled task from its first push to its retirement
 * on the main thread while a second thread applies the updates and
 * frees the widgets, as the video thread does. Built under
 * ThreadSanitizer: anything the two sides share without ordering is a
 * reported race; under ASan, an update reaching into a task already
 * retired is a use after free. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <queues/task_queue.h>

static unsigned snapshots;
#define task_get_progress_snapshot(t, s) (++snapshots, task_get_progress_snapshot(t, s))
#define task_get_progress_snapshot_buffered(t, s, b, n) \
   (++snapshots, task_get_progress_snapshot_buffered(t, s, b, n))
#include "../../../gfx/gfx_widgets.c"
#undef task_get_progress_snapshot_buffered
#undef task_get_progress_snapshot

#include <rthreads/rthreads.h>

#define ROUNDS 300

static video_driver_state_t fake_video_st;
static retro_atomic_int_t   stop;
static unsigned             pushes;
static unsigned             spawned;
static unsigned             passes;
static bool                 retired;

static void progress_handler(retro_task_t *task)
{
   task_set_progress(task, (int8_t)(passes * 30));
   if (++passes == 3)
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void retired_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   (void)task; (void)task_data; (void)user_data; (void)err;
   retired = true;
}

/* What runloop_task_msg_queue_push() does with widgets active */
static void msg_push(retro_task_t *task, const char *msg,
      unsigned prio, unsigned duration, bool flush)
{
   pushes++;
   (void)prio;
   (void)flush;
   gfx_widgets_msg_queue_push(task, msg, duration, MESSAGE_QUEUE_CATEGORY_INFO);
}

/* The owner's frame: apply what was sent; the widgets made go
 * straight back, as if shown and expired. */
static void owner_frame(void)
{
   gfx_widgets_task_cmds_apply(&dispwidget_st);
   spawned += dispwidget_st.task_pending_size;
   gfx_widgets_task_pending_discard(&dispwidget_st);
}

static void owner_runs(void *unused)
{
   (void)unused;
   while (!retro_atomic_load_acquire_int(&stop))
      owner_frame();
}

/* Keep the last drained command in use while the producer sends
 * another. A falling count must not hand that slot out again. */
static bool test_command_reuse(void)
{
   gfx_widgets_task_cmd_t *cmd;
   gfx_widgets_task_cmd_t *extra;
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(gfx_widgets_task_slots); i++)
   {
      cmd = gfx_widgets_task_cmd_alloc(&dispwidget_st);
      if (!cmd || cmd->heap_owned)
         return false;
      cmd->title = cmd->error = NULL;
      cmd->seq = i;
      mpsc_stack_push(&dispwidget_st.task_cmds, &cmd->link);
   }
   cmd = gfx_widgets_task_cmds_take(&dispwidget_st);
   for (i = 0; i + 1 < ARRAY_SIZE(gfx_widgets_task_slots); i++)
   {
      gfx_widgets_task_cmd_t *next;
      if (!cmd || cmd->seq != i)
         return false;
      next = TASK_CMD_NEXT(cmd);
      gfx_widgets_task_cmd_free(&dispwidget_st, cmd);
      cmd = next;
   }
   extra = gfx_widgets_task_cmd_alloc(&dispwidget_st);
   if (!cmd || cmd->seq != i || !extra || !extra->heap_owned)
      return false;
   extra->title = extra->error = NULL;
   gfx_widgets_task_cmd_free(&dispwidget_st, cmd);
   gfx_widgets_task_cmd_free(&dispwidget_st, extra);

   cmd = gfx_widgets_task_cmd_alloc(&dispwidget_st);
   if (!cmd || cmd->heap_owned)
      return false;
   cmd->title = cmd->error = NULL;
   gfx_widgets_task_cmd_free(&dispwidget_st, cmd);
   return true;
}

enum completion_case
{
   TITLE_UNCHANGED, TITLE_QUEUED, TITLE_CHANGED, TITLE_DISCARDED,
   TITLE_WITH_ERROR, TITLE_LOST_AFTER_PUSH, TITLE_ON_WORKER
};

static bool test_completion(enum completion_case scenario)
{
   retro_task_t task;
   char error[] = "failed";
   char title[] = "running";
   char final_title[] = "finished";
   disp_widget_msg_t *widget;
   bool stable;
   memset(&task, 0, sizeof(task));
   task.ident = 42;
   fake_video_st.thread_wrapper_active = scenario == TITLE_ON_WORKER
         || scenario == TITLE_LOST_AFTER_PUSH;
   task_set_title(&task, title);
   if (scenario == TITLE_WITH_ERROR)
      task_set_error(&task, error);
   stable = task_get_text_gen(&task) == task_get_text_gen(&task);
   gfx_widgets_msg_queue_push(&task, NULL, 60, MESSAGE_QUEUE_CATEGORY_INFO);
   if (scenario != TITLE_QUEUED)
      gfx_widgets_task_cmds_apply(&dispwidget_st);
   if (scenario == TITLE_DISCARDED)
      gfx_widgets_task_pending_discard(&dispwidget_st);
   if (scenario == TITLE_CHANGED)
      task_set_title(&task, final_title);
   snapshots = 0;
   task_set_flags(&task, RETRO_TASK_FLG_FINISHED, true);
   gfx_widgets_msg_queue_push(&task, NULL, 60, MESSAGE_QUEUE_CATEGORY_INFO);
   if (scenario == TITLE_LOST_AFTER_PUSH)
      gfx_widgets_task_pending_discard(&dispwidget_st);
   if (stable && fake_video_st.thread_wrapper_active
         && strcmp(gfx_widgets_completion_title, title))
      return false;
   gfx_widgets_task_cmds_apply(&dispwidget_st);
   /* The next burst can immediately overwrite the loan. */
   gfx_widgets_completion_title[0] = '\0';
   if (snapshots != (unsigned)(!stable || scenario != TITLE_UNCHANGED)
         || dispwidget_st.task_pending_size != 1)
      return false;
   widget = dispwidget_st.task_pending[0];
   if (!(widget->flags & DISPWIDG_FLAG_TASK_FINISHED)
         || (scenario == TITLE_WITH_ERROR && !(widget->flags & DISPWIDG_FLAG_TASK_ERROR))
         || strcmp(widget->msg, scenario == TITLE_CHANGED ? final_title : title))
      return false;
   gfx_widgets_task_pending_discard(&dispwidget_st);
   return true;
}

int main(void)
{
   unsigned i;
   sthread_t *owner;

   if (!test_command_reuse())
   {
      printf("FAIL  task command reuse across a partial drain\n");
      return 1;
   }

   fake_video_st.thread_wrapper_active = true;
   dispwidget_st.video_st              = &fake_video_st;
   task_queue_init(false, msg_push);

   if (!test_completion(TITLE_UNCHANGED)
         || !test_completion(TITLE_QUEUED)
         || !test_completion(TITLE_CHANGED)
         || !test_completion(TITLE_DISCARDED)
         || !test_completion(TITLE_WITH_ERROR)
         || !test_completion(TITLE_LOST_AFTER_PUSH)
         || !test_completion(TITLE_ON_WORKER))
   {
      printf("FAIL  task completion snapshot or final text\n");
      return 1;
   }

   owner = sthread_create(owner_runs, NULL);
   if (!owner)
      return 1;

   for (i = 0; i < ROUNDS; i++)
   {
      retro_task_t *task = task_init();
      if (!task)
         return 1;
      task->handler      = progress_handler;
      task->callback     = retired_cb;
      task->title        = strdup("a task");
      passes             = 0;
      retired            = false;
      task_queue_push(task);
      while (!retired)
         task_queue_check();
   }

   retro_atomic_store_release_int(&stop, 1);
   sthread_join(owner);
   owner_frame();

   if (     !spawned
         || retro_atomic_load_acquire_int(&dispwidget_st.task_cmds_count))
   {
      printf("FAIL  %u widgets made, %d updates left unapplied\n", spawned,
            (int)retro_atomic_load_acquire_int(&dispwidget_st.task_cmds_count));
      return 1;
   }

   /* A muted task with a title and nothing on screen: its retirement
    * push carries no text and must not send for a widget. */
   {
      retro_task_t *task = task_init();
      if (!task)
         return 1;
      task->handler      = progress_handler;
      task->callback     = retired_cb;
      task->title        = strdup("muted");
      task->flags       |= RETRO_TASK_FLG_MUTE;
      snapshots          = 0;
      passes             = 2;
      retired            = false;
      task_queue_push(task);
      while (!retired)
         task_queue_check();
      if (snapshots || retro_atomic_load_acquire_int(&dispwidget_st.task_cmds_count))
      {
         printf("FAIL  unattached muted task took a snapshot or queued an update\n");
         return 1;
      }
   }

   task_queue_deinit();
   printf("ok    %u tasks pushed and retired while their widgets were "
         "made and freed on another thread (%u pushes, %u widgets)\n",
         ROUNDS, pushes, spawned);
   return 0;
}
