#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <rthreads/rthreads.h>
#include <retro_timers.h>
#include <features/features_cpu.h>
#include <queues/task_queue.h>
#ifdef HAVE_GCD
/* before malloc is renamed below */
#include <dispatch/dispatch.h>
#include <pthread.h>
#endif

static unsigned fail_allocation;
static void *snapshot_malloc(size_t size)
{
   if (fail_allocation && --fail_allocation == 0)
      return NULL;
   return malloc(size);
}

/* Only the initial regular pass test advances this clock. Restore
 * real time before creating any workers. */
static retro_time_t test_now;
static retro_time_t snapshot_clock(void)
{
   retro_time_t now = test_now;
   if (!now)
      return cpu_features_get_time_usec();
   test_now += 10;
   return now;
}

#define cpu_features_get_time_usec snapshot_clock
/* Exercise allocation failure in the production copy routine. */
#define malloc snapshot_malloc
#include "../../../queues/task_queue.c"
#undef malloc
#undef cpu_features_get_time_usec

static void test_task_state_storage(void)
{
   retro_task_t *t;
   unsigned char *state;

   fail_allocation = 1;
   assert(!task_init_with_state((size_t)-1));
   assert(fail_allocation == 1);
   assert(!task_init_with_state(17));
   assert(!fail_allocation);

   fail_allocation = 2;
   t = task_init_with_state(17);
   assert(t && t->state == (void*)(t + 1) && fail_allocation == 1);
   fail_allocation = 0;
   state = (unsigned char*)t->state;
   memset(state, 0x5a, 17);
   assert(!t->next && !t->handler && !task_get_flags(t));
   free(t);

   t = task_init_with_state(0);
   assert(t && !t->state);
   free(t);
}

static unsigned timed_visits;
static void timed_handler(retro_task_t *task)
{
   static const unsigned order[] = {0, 2, 1};
   assert(timed_visits < 3);
   assert((size_t)task->user_data == order[timed_visits]);
   timed_visits++;
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static bool retrieve_timed(retro_task_t *task, void *out)
{
   size_t id = (size_t)task->user_data;
   *(long double*)out = (long double)id;
   return id != 1;
}

static void test_retrieve(void)
{
   task_retriever_data_t query = {0};
   task_retriever_info_t *cursor;
   query.handler      = timed_handler;
   query.func         = retrieve_timed;
   query.element_size = (size_t)-1;
   fail_allocation = 1;
   task_queue_retrieve(&query);
   assert(!query.list && fail_allocation == 1);

   /* Fail the first allocation, reject the middle task and keep the last. */
   query.element_size = sizeof(long double);
   task_queue_retrieve(&query);
   assert(!fail_allocation && query.list && !query.list->next);
   assert(*(long double*)query.list->data == 2);
   task_queue_retriever_info_free(query.list);
   query.list = NULL;

   fail_allocation = 4;
   task_queue_retrieve(&query);
   assert(fail_allocation == 1);
   fail_allocation = 0;
   cursor = query.list;
   assert(*(long double*)task_queue_retriever_info_next(&cursor) == 0);
   assert(*(long double*)task_queue_retriever_info_next(&cursor) == 2);
   assert(!task_queue_retriever_info_next(&cursor));
   task_queue_retriever_info_free(query.list);
}

static void test_regular_deadlines(void)
{
   unsigned i;
   task_queue_init(false, NULL);
   task_queue_set_budget(100, 0, 20);
   for (i = 0; i < 3; i++)
   {
      retro_task_t *t = task_init();
      assert(t);
      t->handler = timed_handler;
      t->user_data = (void*)(size_t)i;
      t->when = i ? 110 : 99;
      task_queue_push(t);
   }
   test_retrieve();
   /* At 100 the first task runs. At 110 the second is not yet due.
    * At 120 the budget expires, leaving the third ahead on ties. */
   test_now = 100;
   task_queue_check();
   assert(test_now == 130 && timed_visits == 1);
   task_queue_check();
   /* Only the two-task retirement starts and checks the clock. */
   assert(test_now == 170 && timed_visits == 3);
   test_now = 0;
   task_queue_set_budget(0, 0, 0);
   task_queue_deinit();
}

static unsigned regular_updates;
static void regular_progress_push(retro_task_t *task, const char *msg,
      unsigned prio, unsigned duration, bool flush)
{
   (void)prio;
   (void)duration;
   (void)flush;
   regular_updates++;
   assert(msg && *msg);
   assert(task_get_progress(task) == (int8_t)(regular_updates * 25));
   assert(((task_get_flags(task) & RETRO_TASK_FLG_FINISHED) != 0)
         == (regular_updates == 3));
}

static void regular_progress_handler(retro_task_t *task)
{
   int8_t progress = task_get_progress(task) + 25;
   task_set_progress(task, progress);
   if (progress == 75)
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void test_regular_progress(void)
{
   retro_task_t *task;
   unsigned i;
   task_queue_init(false, regular_progress_push);
   task = task_init();
   assert(task);
   task->title = strdup("regular progress");
   assert(task->title);
   task->progress = 0;
   task->handler = regular_progress_handler;
   regular_updates = 0;
   task_queue_push(task);
   for (i = 1; i <= 3; i++)
   {
      task_queue_check();
      assert(regular_updates == i);
   }
   task_queue_check();
   assert(regular_updates == 3);
   task_queue_deinit();
}

static unsigned completion_updates;
static void completion_push(retro_task_t *task, const char *msg,
      unsigned prio, unsigned duration, bool flush)
{
   (void)prio;
   (void)duration;
   (void)flush;
   assert(msg && !*msg);
   assert(task_get_flags(task) & RETRO_TASK_FLG_FINISHED);
   assert(task_get_progress(task) == 37);
   completion_updates++;
}

static void finish_muted(retro_task_t *task)
{
   task_set_progress(task, 37);
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void push_muted_finisher(void)
{
   retro_task_t *t = task_init();
   assert(t);
   t->handler = finish_muted;
   task_set_flags(t, RETRO_TASK_FLG_MAIN_THREAD | RETRO_TASK_FLG_MUTE, true);
   task_queue_push(t);
}

/* All handlers finish on the first check. The remaining checks must
 * still deliver one terminal notification per retirement. */
static void test_retirement_progress(void)
{
   unsigned i;
   task_queue_init(true, completion_push);
   task_queue_set_budget(0, 1, 0);
   completion_updates = 0;
   for (i = 0; i < 4; i++)
      push_muted_finisher();
   for (i = 1; i <= 4; i++)
   {
      task_queue_check();
      assert(completion_updates == i);
   }
   task_queue_check();
   assert(completion_updates == 4);

   /* One callback left over and one new finish share a time budget. */
   push_muted_finisher();
   push_muted_finisher();
   task_queue_check();
   assert(completion_updates == 5);
   push_muted_finisher();
   task_queue_set_budget(1000000, 0, 0);
   task_queue_check();
   assert(completion_updates == 7);
   task_queue_set_budget(0, 0, 0);
   task_queue_deinit();
}

static unsigned untitled_updates;
static void untitled_progress(retro_task_t *task)
{
   assert(task_get_progress(task) == 37);
   assert(untitled_updates == 0 || completion_updates == untitled_updates - 1);
   untitled_updates++;
}

#ifdef TASK_QUEUE_LF
static bool match_live_or_deferred(retro_task_t *task, void *ud)
{
   assert(ud);
   if (retro_atomic_load_acquire_ptr(&task_live))
      assert(retro_atomic_load_acquire_int(&task_ep_readers[0])
            || retro_atomic_load_acquire_int(&task_ep_readers[1]));
   return task == ud;
}

static void test_empty_live_search(void)
{
   retro_task_t *t = task_init();
   task_finder_data_t find;
   task_retriever_data_t query = {0};
   assert(t);
   t->handler = finish_muted;
   task_set_flags(t, RETRO_TASK_FLG_MAIN_THREAD, true);
   find.func = match_live_or_deferred;
   find.userdata = t;
   task_queue_init(true, NULL);
   assert(!task_queue_find(&find));
#ifdef TASK_PUSH_DEFER
   /* The main thread must still search held pushes with no live head. */
   task_queue_defer(t);
   assert(task_queue_find(&find));
   task_queue_push_deferred();
#else
   task_queue_push(t);
#endif
   assert(task_queue_find(&find));
   query.handler      = finish_muted;
   query.func         = retrieve_timed;
   query.element_size = sizeof(long double);
   task_queue_retrieve(&query);
   assert(query.list && !query.list->next);
   task_queue_check();
   find.userdata = NULL;
   assert(!task_queue_find(&find));
   task_queue_deinit();
   assert(*(long double*)query.list->data == 0);
   task_queue_retriever_info_free(query.list);
}

static void test_live_untitled_progress(void)
{
   retro_task_t *t = task_init();
   assert(t);
   task_queue_init(true, completion_push);
   completion_updates = untitled_updates = 0;
   t->handler = finish_muted;
   t->progress_cb = untitled_progress;
   task_set_progress(t, 37);
   task_set_flags(t, RETRO_TASK_FLG_MAIN_THREAD, true);
   task_queue_push(t);
   task_queue_check();
   /* One callback during the live walk, one before the final push. */
   assert(untitled_updates == 2 && completion_updates == 1);
   task_queue_deinit();
}
#endif

static void yield_untitled(retro_task_t *task)
{
   task_set_progress(task, 37);
}

static void test_regular_untitled_progress(void)
{
   retro_task_t *t = task_init();
   assert(t);
   task_queue_init(false, completion_push);
   completion_updates = untitled_updates = 0;
   t->handler = yield_untitled;
   t->progress_cb = untitled_progress;
   task_queue_push(t);
   task_queue_check();
   assert(untitled_updates == 1 && completion_updates == 0);
   task_set_flags(t, RETRO_TASK_FLG_MUTE, true);
   task_queue_check();
   assert(untitled_updates == 1 && completion_updates == 0);
   task_set_flags(t, RETRO_TASK_FLG_MUTE, false);
   t->handler = finish_muted;
   task_queue_check();
   assert(untitled_updates == 2 && completion_updates == 1);
   task_queue_deinit();
}

static void test_suppressed_completion(bool threaded)
{
   retro_task_t task;
   unsigned mute, title;
   task_queue_init(threaded, completion_push);
   for (mute = 0; mute < 2; mute++)
      for (title = 0; title < 2; title++)
      {
         if (!mute && title)
            continue;
         memset(&task, 0, sizeof(task));
         task.title = title ? "muted title" : NULL;
         task.progress = 37;
         task.flags = mute ? RETRO_TASK_FLG_MUTE : 0;
         task.frontend_userdata = &task;
         task.progress_cb = untitled_progress;
         untitled_updates = 0;
         completion_updates = 0;
         task_queue_push_progress(&task);
         assert(completion_updates == 0);
         /* Finished, with or without anything attached: the frontend
          * owns that link and is the one to read it, so the empty
          * retirement push goes out either way */
         task.flags |= RETRO_TASK_FLG_FINISHED;
         task.frontend_userdata = NULL;
         task_queue_push_progress(&task);
         assert(completion_updates == 1);
         task.frontend_userdata = &task;
         task_queue_push_progress(&task);
         assert(completion_updates == 2);
         assert(untitled_updates == (mute ? 0u : 3u));
      }
   task_queue_deinit();
}

static slock_t *gate_lock;
static scond_t *gate_cond;
static unsigned stage;
static retro_task_t task;

static char *copy_string(const char *s)
{
   size_t len = strlen(s) + 1;
   char *copy = (char*)malloc(len);
   assert(copy);
   memcpy(copy, s, len);
   return copy;
}

static void free_snapshot(task_progress_snapshot_t *snapshot)
{
   free(snapshot->title);
   free(snapshot->error);
}

static void replace_properties(void *unused)
{
   (void)unused;
   slock_lock(gate_lock);
   while (!stage)
      scond_wait(gate_cond, gate_lock);
   slock_unlock(gate_lock);
   task_free_title(&task);
   task_set_title(&task, copy_string("replacement title"));
   task_free_error(&task);
   task_set_error(&task, copy_string("replacement error"));
   task_set_progress(&task, 100);
   task_set_flags(&task, RETRO_TASK_FLG_FINISHED, true);
   slock_lock(gate_lock);
   stage = 2;
   scond_signal(gate_cond);
   slock_unlock(gate_lock);
}

static void churn_properties(void *unused)
{
   unsigned i;
   (void)unused;
   for (i = 0; i < 10000; i++)
   {
      task_free_title(&task);
      task_set_title(&task, copy_string("concurrent title"));
      task_free_error(&task);
      task_set_error(&task, copy_string("concurrent error"));
      task_set_progress(&task, (int8_t)(i % 101));
   }
}

/* The progress reports gather() makes - formatting, and the push into
 * the frontend's message path - run without running_lock held: a
 * frontend push that takes its time must not hold up a thread queueing
 * a task. Here the push for a titled task queues another task from a
 * second thread and waits for that to return. */
static retro_task_t *report_task;
static retro_atomic_int_t report_release;
static int report_probed;
static retro_atomic_int_t report_pushed;
static bool report_pushed_in_time;
static sthread_t *report_thread;

static void report_quick_handler(retro_task_t *task)
{
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void report_hold_handler(retro_task_t *task)
{
   if (retro_atomic_load_acquire_int(&report_release))
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void report_queue_other(void *unused)
{
   retro_task_t *other = task_init();
   (void)unused;
   assert(other);
   other->handler = report_quick_handler;
   task_queue_push(other);
   retro_atomic_store_release_int(&report_pushed, 1);
}

static void report_push(retro_task_t *task, const char *msg,
      unsigned prio, unsigned duration, bool flush)
{
   unsigned i;
   (void)msg;
   (void)prio;
   (void)duration;
   (void)flush;
   if (task != report_task || report_probed)
      return;
   report_probed = 1;
   report_thread = sthread_create(report_queue_other, NULL);
   assert(report_thread);
   for (i = 0; i < 1000
         && !retro_atomic_load_acquire_int(&report_pushed); i++)
   {
      slock_t *l = slock_new();
      scond_t *c = scond_new();
      slock_lock(l);
      scond_wait_timeout(c, l, 1000);
      slock_unlock(l);
      scond_free(c);
      slock_free(l);
   }
   report_pushed_in_time = retro_atomic_load_acquire_int(&report_pushed) != 0;
}

static void test_report_outside_running_lock(void)
{
   unsigned i;
   task_queue_init(true, report_push);
   report_task = task_init();
   assert(report_task);
   report_task->title   = strdup("held task");
   report_task->handler = report_hold_handler;
   retro_atomic_store_release_int(&report_release, 0);
   report_probed        = 0;
   retro_atomic_store_release_int(&report_pushed, 0);
   task_queue_push(report_task);
   for (i = 0; i < 2000 && !report_probed; i++)
      task_queue_check();
   assert(report_probed);
   sthread_join(report_thread);
   if (!report_pushed_in_time)
   {
      printf("FAIL: a task push waited on the frontend's progress report\n");
      exit(1);
   }
   retro_atomic_store_release_int(&report_release, 1);
   task_queue_wait(NULL, NULL);
   task_queue_deinit();
}

/* More tasks running than one pass reports on: each pass reports the
 * next batch along, so every task is reported within a few passes. */
#define MANY_TASKS 80
static retro_task_t *many[MANY_TASKS];
static unsigned many_seen[MANY_TASKS];

static void many_push(retro_task_t *task, const char *msg,
      unsigned prio, unsigned duration, bool flush)
{
   unsigned i;
   (void)msg;
   (void)prio;
   (void)duration;
   (void)flush;
   for (i = 0; i < MANY_TASKS; i++)
      if (many[i] == task)
         many_seen[i]++;
}

static void test_report_many(void)
{
   unsigned i, pass, unseen = 0;
   task_queue_init(true, many_push);
   retro_atomic_store_release_int(&report_release, 0);
   for (i = 0; i < MANY_TASKS; i++)
   {
      many[i] = task_init();
      assert(many[i]);
      many[i]->title   = strdup("one of many");
      many[i]->handler = report_hold_handler;
      many_seen[i]     = 0;
      task_queue_push(many[i]);
   }
   /* Three passes cover 80 tasks at 32 a pass. */
   for (pass = 0; pass < 3; pass++)
      task_queue_check();
   for (i = 0; i < MANY_TASKS; i++)
      if (!many_seen[i])
         unseen++;
   if (unseen)
   {
      printf("FAIL: %u of %u running tasks never reported\n",
            unseen, MANY_TASKS);
      exit(1);
   }
   retro_atomic_store_release_int(&report_release, 1);
   task_queue_wait(NULL, NULL);
   task_queue_deinit();
}

/* A handler replacing its title over and over while the checking
 * thread formats its progress from it: the report never reads a title
 * the handler has freed, and never a torn one. */
#define RETITLE_REPORTS 300
static retro_atomic_int_t retitle_reports;
static unsigned retitle_bad;

static void retitle_handler(retro_task_t *task)
{
   unsigned i;
   for (i = 0; i < 64; i++)
   {
      task_free_title(task);
      task_set_title(task, copy_string("retitled"));
   }
   if (retro_atomic_load_acquire_int(&retitle_reports) >= RETITLE_REPORTS)
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void retitle_push(retro_task_t *task, const char *msg,
      unsigned prio, unsigned duration, bool flush)
{
   (void)task;
   (void)prio;
   (void)duration;
   (void)flush;
   if (!msg || !strstr(msg, "retitled"))
      retitle_bad++;
   retro_atomic_fetch_add_int(&retitle_reports, 1);
}

static void test_report_while_retitled(void)
{
   retro_task_t *task;
   unsigned i;
   task_queue_init(true, retitle_push);
   retro_atomic_int_init(&retitle_reports, 0);
   retitle_bad = 0;
   task = task_init();
   assert(task);
   task->title   = strdup("retitled");
   task->handler = retitle_handler;
   task->flags  |= RETRO_TASK_FLG_PARALLEL;
   task_queue_push(task);
   for (i = 0; i < 1000000
         && retro_atomic_load_acquire_int(&retitle_reports)
            < RETITLE_REPORTS; i++)
      task_queue_check();
   task_queue_wait(NULL, NULL);
   task_queue_deinit();
   if (retitle_bad
         || retro_atomic_load_acquire_int(&retitle_reports)
            < RETITLE_REPORTS)
   {
      printf("FAIL: %u of %d reports lost the title being replaced\n",
            retitle_bad, retro_atomic_load_acquire_int(&retitle_reports));
      exit(1);
   }
}

/* Flags and progress take no lock: threads flipping their own bit
 * must not lose each other's update, and a snapshot that shows a task
 * finished must show the error it set first. */
#define FLAG_ROUNDS 20000
#define DONE_TASKS  2000
static retro_task_t flag_task;
static retro_task_t done_tasks[DONE_TASKS];

static void flip_flag(void *bit)
{
   unsigned i;
   uint8_t flag = *(const uint8_t*)bit;
   for (i = 0; i < FLAG_ROUNDS; i++)
   {
      task_set_flags(&flag_task, flag, false);
      task_set_flags(&flag_task, flag, true);
   }
}

static void finish_with_error(void *unused)
{
   unsigned i;
   (void)unused;
   for (i = 0; i < DONE_TASKS; i++)
   {
      task_set_error(&done_tasks[i], copy_string("failed"));
      task_set_flags(&done_tasks[i], RETRO_TASK_FLG_FINISHED, true);
   }
}

static void test_scalar_publication(void)
{
   static uint8_t bit_a = RETRO_TASK_FLG_MUTE;
   static uint8_t bit_b = RETRO_TASK_FLG_ALTERNATIVE_LOOK;
   task_progress_snapshot_t snapshot;
   sthread_t *a, *b;
   unsigned i;

   task_queue_init(true, NULL);
   task_set_flags(&flag_task, RETRO_TASK_FLG_CANCELLED, true);
   a = sthread_create(flip_flag, &bit_a);
   b = sthread_create(flip_flag, &bit_b);
   assert(a && b);
   for (i = 0; i < FLAG_ROUNDS; i++)
      assert(task_get_flags(&flag_task) & RETRO_TASK_FLG_CANCELLED);
   sthread_join(a);
   sthread_join(b);
   if (task_get_flags(&flag_task) != (RETRO_TASK_FLG_CANCELLED
            | RETRO_TASK_FLG_MUTE | RETRO_TASK_FLG_ALTERNATIVE_LOOK))
   {
      printf("FAIL: a concurrent flag update was lost (0x%x)\n",
            (unsigned)task_get_flags(&flag_task));
      exit(1);
   }

   a = sthread_create(finish_with_error, NULL);
   assert(a);
   for (i = 0; i < DONE_TASKS; )
   {
      assert(task_get_progress_snapshot(&done_tasks[i], &snapshot));
      if (snapshot.flags & RETRO_TASK_FLG_FINISHED)
      {
         if (!snapshot.error)
         {
            printf("FAIL: a finished task was seen without its error\n");
            exit(1);
         }
         i++;
      }
      free_snapshot(&snapshot);
   }
   sthread_join(a);
   for (i = 0; i < DONE_TASKS; i++)
      task_free_error(&done_tasks[i]);
   task_queue_deinit();
}

#ifdef TASK_QUEUE_LF
/* Interleave immediate arrivals (-1) with a sorted run, a wake and
 * an earlier deadline. Wake first, then FIFO within each deadline. */
static void test_timer_inbox(void)
{
   static const int offset[] = {2, 5, 1, -1, 2, -1, 3, 5, -1, 5, 0, 2};
   static const unsigned order[] = {10, 2, 0, 4, 11, 1, 7, 9};
   static const unsigned ready[] = {6, 3, 5, 8};
   retro_time_t base = cpu_features_get_time_usec() + 60000000;
   retro_atomic_ptr_t inbox;
   retro_task_t *items[12];
   retro_task_t *list = NULL;
   unsigned i, released = 0;
   struct task_timer_wakes wakes = { RETRO_ATOMIC_INT_INITIALIZER(0), 0 };
   retro_atomic_ptr_init(&inbox, NULL);
   for (i = 0; i < 12; i++)
   {
      retro_task_t *t = items[i] = task_init();
      assert(t);
      task_set_flags(t, RETRO_TASK_FLG_MAIN_THREAD, true);
      t->when = offset[i] < 0 ? 0 : base + offset[i];
      t->parked = t->when != 0;
      if (i == 6)
         retro_atomic_store_release_int(&t->wake, 1);
      if (i < 2)
         task_timed_insert(&list, t);
      else
         task_stack_push(&inbox, t);
   }
   assert(task_timers_run(task_stack_take(&inbox), &list, &wakes,
         &released) == base);
   assert(released == 4 && task_main_ready.back == items[8]);
   for (i = 0; i < 4; i++)
   {
      retro_task_t *t = task_queue_get(&task_main_ready);
      assert(t == items[ready[i]] && !t->when && !t->parked);
   }
   assert(!task_main_ready.front);
   task_main_ready.back = NULL;
   for (i = 0; i < 8; i++)
   {
      assert(list == items[order[i]]);
      list = list->next;
   }
   assert(!list);
   for (i = 0; i < 12; i++)
      free(items[i]);
}

/* An immediate batch follows ready work. A wake in a later batch
 * takes priority within that batch, without overtaking ready work. */
static void test_main_inbox(void)
{
   static const unsigned order[] = {0, 1, 2, 4, 3, 5};
   retro_task_t *items[6];
   unsigned i;
   for (i = 0; i < 6; i++)
   {
      items[i] = task_init();
      assert(items[i]);
      task_set_flags(items[i], RETRO_TASK_FLG_MAIN_THREAD, true);
      if (i == 4)
         retro_atomic_store_release_int(&items[i]->wake, 1);
      if (!i)
         task_queue_put(&task_main_ready, items[i]);
      else
         task_stack_push(&task_main_inbox, items[i]);
      if (i == 2 || i == 5)
         task_main_timers_run();
   }
   assert(!task_main_timed && task_main_ready.back == items[5]);
   for (i = 0; i < 6; i++)
   {
      retro_task_t *t = task_queue_get(&task_main_ready);
      assert(t == items[order[i]]);
      free(t);
   }
   assert(!task_main_ready.front);
   task_main_ready.back = NULL;
}

static unsigned handoff_calls;

static void yield_for_handoff(retro_task_t *task)
{
   if (++handoff_calls > 2)
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void test_ready_handoff(void)
{
   retro_task_t *items[2];
   unsigned i;
   task_queue_init(true, NULL);
   handoff_calls = 0;
   for (i = 0; i < 2; i++)
   {
      items[i] = task_init();
      assert(items[i]);
      items[i]->handler = yield_for_handoff;
      task_set_flags(items[i], RETRO_TASK_FLG_MAIN_THREAD, true);
      task_queue_push(items[i]);
   }
   task_queue_check();
   assert(handoff_calls == 2);
   assert(task_main_ready.front == items[0] && task_main_ready.back == items[1]);
   assert(items[0]->next == items[1] && !items[1]->next);
   task_queue_unset_threaded();
   task_queue_check();
   assert(!task_main_ready.front && !task_main_ready.back);
   assert(handoff_calls == 4);
   task_queue_deinit();
}

static retro_task_t *rescheduled[5];
static retro_time_t reschedule_base;
static unsigned reschedule_calls;

static void reschedule_handler(retro_task_t *t)
{
   static const unsigned offsets[] = {2, 2, 1, 3, 3};
   unsigned i = reschedule_calls++;
   if (i >= 5)
   {
      task_set_flags(t, RETRO_TASK_FLG_FINISHED, true);
      return;
   }
   assert(t == rescheduled[i]);
   if (i == 3)
   {
      task_queue_wake(rescheduled[2]->ident);
      task_queue_check();
   }
   t->when = reschedule_base + offsets[i];
}

static void test_nested_reschedule(void)
{
   static const unsigned order[] = {0, 1, 3, 4};
   retro_task_t *t;
   unsigned i;
   task_queue_init(true, NULL);
   reschedule_base = cpu_features_get_time_usec() + 60000000;
   for (i = 0; i < 5; i++)
   {
      t = rescheduled[i] = task_init();
      assert(t);
      t->handler = reschedule_handler;
      task_set_flags(t, RETRO_TASK_FLG_MAIN_THREAD, true);
      task_queue_push(t);
   }
   task_queue_check();
   assert(reschedule_calls == 5);
   assert(task_main_ready.front == rescheduled[2]);
   assert(!task_main_ready.front->next);
   t = task_main_timed;
   for (i = 0; i < 4; i++)
   {
      assert(t == rescheduled[order[i]]);
      t = t->next;
   }
   assert(!t);
   task_queue_reset();
   task_queue_check();
   assert(reschedule_calls == 10);
   task_queue_deinit();
}

static unsigned reset_retired;

static void reset_handler(retro_task_t *task)
{
   assert(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED);
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void reset_callback(retro_task_t *task, void *data, void *user,
      const char *error)
{
   (void)task;
   (void)data;
   (void)user;
   (void)error;
   reset_retired++;
}

static void test_reset_wakes(void)
{
   unsigned i;
   int main_seq, worker_seq;
   retro_time_t until;
   task_queue_init(true, NULL);
   main_seq = retro_atomic_load_acquire_int(&task_main_wakes.sequence);
   worker_seq = retro_atomic_load_acquire_int(&task_keeper_wakes.sequence);
   task_queue_reset();
   assert(retro_atomic_load_acquire_int(&task_main_wakes.sequence) == main_seq);
   assert(retro_atomic_load_acquire_int(&task_keeper_wakes.sequence) == worker_seq);

   for (i = 0; i < 32; i++)
   {
      retro_task_t *t = task_init();
      assert(t);
      t->handler = reset_handler;
      t->callback = reset_callback;
      t->when = cpu_features_get_time_usec() + 60000000;
      if (i & 1)
         task_set_flags(t, RETRO_TASK_FLG_MAIN_THREAD, true);
      task_queue_push(t);
   }
   task_queue_check();
   task_queue_reset();
   assert(retro_atomic_load_acquire_int(&task_main_wakes.sequence) == main_seq + 1);
   assert(retro_atomic_load_acquire_int(&task_keeper_wakes.sequence) == worker_seq + 1);
   until = cpu_features_get_time_usec() + 5000000;
   while (reset_retired < 32 && cpu_features_get_time_usec() < until)
   {
      task_queue_check();
      retro_sleep(1);
   }
   assert(reset_retired == 32);
   task_queue_deinit();
}

/* Include a duplicate, a miss and a held push in the same detached
 * batch. Find a colliding pair among more tasks than buckets. */
static void test_cancel_pair(void)
{
   retro_task_t *tasks[6];
   unsigned i;
   task_queue_init(true, NULL);
   for (i = 0; i < 6; i++)
   {
      retro_task_t *t = tasks[i] = task_init();
      assert(t);
      t->handler = reset_handler;
      task_set_flags(t, RETRO_TASK_FLG_MAIN_THREAD, true);
      if (i < 4)
         task_queue_push(t);
      else
         task_queue_defer(t);
   }

   /* A pair of live tasks, then a duplicate and a live/held pair. */
   assert(task_queue_defer_cancel(tasks[0]->ident));
   assert(task_queue_defer_cancel(tasks[2]->ident));
   task_queue_cancel_deferred();
   for (i = 0; i < 6; i++)
      assert(!!(task_get_flags(tasks[i]) & RETRO_TASK_FLG_CANCELLED)
            == (i == 0 || i == 2));

   assert(task_queue_defer_cancel(tasks[1]->ident));
   assert(task_queue_defer_cancel(tasks[1]->ident));
   task_queue_cancel_deferred();
   assert(task_get_flags(tasks[1]) & RETRO_TASK_FLG_CANCELLED);

   assert(task_queue_defer_cancel(tasks[4]->ident));
   assert(task_queue_defer_cancel(tasks[3]->ident));
   task_queue_cancel_deferred();
   for (i = 0; i < 6; i++)
      assert(!!(task_get_flags(tasks[i]) & RETRO_TASK_FLG_CANCELLED)
            == (i != 5));

   assert(task_queue_defer_cancel(tasks[5]->ident));
   assert(task_queue_defer_cancel(tasks[5]->ident + 1));
   task_queue_cancel_deferred();
   assert(task_get_flags(tasks[5]) & RETRO_TASK_FLG_CANCELLED);
   task_queue_reset();
   task_queue_wait(NULL, NULL);
   task_queue_deinit();
}

static void test_small_cancels(bool threaded)
{
   retro_task_t *tasks[8];
   unsigned i;
   task_queue_init(threaded, NULL);
   for (i = 0; i < 8; i++)
   {
      retro_task_t *t = tasks[i] = task_init();
      assert(t);
      t->handler = reset_handler;
      task_set_flags(t, RETRO_TASK_FLG_MAIN_THREAD, true);
      if (i < 6)
         task_queue_push(t);
      else
         task_queue_defer(t);
   }

   /* Three distinct IDs, including one held across a switch. */
   assert(task_queue_defer_cancel(tasks[6]->ident));
   assert(task_queue_defer_cancel(tasks[1]->ident));
   assert(task_queue_defer_cancel(tasks[5]->ident));
   task_queue_cancel_deferred();
   for (i = 0; i < 8; i++)
      assert(!!(task_get_flags(tasks[i]) & RETRO_TASK_FLG_CANCELLED)
            == (i == 1 || i == 5 || i == 6));

   /* A repeated ID, a missing ID and a held push. */
   assert(task_queue_defer_cancel(tasks[0]->ident));
   assert(task_queue_defer_cancel(tasks[7]->ident + 1));
   assert(task_queue_defer_cancel(tasks[0]->ident));
   assert(task_queue_defer_cancel(tasks[7]->ident));
   task_queue_cancel_deferred();
   for (i = 0; i < 8; i++)
      assert(!!(task_get_flags(tasks[i]) & RETRO_TASK_FLG_CANCELLED)
            == (i < 2 || i >= 5));
   task_queue_reset();
   task_queue_wait(NULL, NULL);
   task_queue_deinit();
}

static void test_cancel_batch(bool threaded)
{
   retro_task_t *tasks[TASK_CANCEL_BUCKETS + 1];
   retro_task_t *held;
   unsigned seen[TASK_CANCEL_BUCKETS] = {0};
   unsigned first = 0, second, i;
   /* A stride equal to the table size used to collapse every ID
    * into one chain. */
   for (i = 1; i < TASK_CANCEL_BUCKETS; i++)
      if (task_cancel_bucket(1 + i * TASK_CANCEL_BUCKETS) != task_cancel_bucket(1))
         break;
   assert(i < TASK_CANCEL_BUCKETS);
   task_queue_init(threaded, NULL);
   for (i = 0; i <= TASK_CANCEL_BUCKETS; i++)
   {
      retro_task_t *t = tasks[i] = task_init();
      assert(t);
      t->handler = reset_handler;
      task_set_flags(t, RETRO_TASK_FLG_MAIN_THREAD, true);
      task_queue_push(t);
   }
   for (second = 0; second <= TASK_CANCEL_BUCKETS; second++)
   {
      unsigned bucket = task_cancel_bucket(tasks[second]->ident);
      if (seen[bucket])
      {
         first = seen[bucket] - 1;
         break;
      }
      seen[bucket] = second + 1;
   }
   assert(second <= TASK_CANCEL_BUCKETS);
   held = task_init();
   assert(held);
   held->handler = reset_handler;
   task_queue_defer(held);
   assert(task_queue_defer_cancel(tasks[first]->ident));
   assert(task_queue_defer_cancel(tasks[second]->ident));
   assert(task_queue_defer_cancel(tasks[first]->ident));
   assert(task_queue_defer_cancel(held->ident));
   assert(task_queue_defer_cancel(held->ident + 1));
   task_queue_cancel_deferred();
   assert(task_get_flags(held) & RETRO_TASK_FLG_CANCELLED);
   for (i = 0; i <= TASK_CANCEL_BUCKETS; i++)
      assert(!!(task_get_flags(tasks[i]) & RETRO_TASK_FLG_CANCELLED)
            == (i == first || i == second));
   task_queue_reset();
   task_queue_wait(NULL, NULL);
   task_queue_deinit();
}

static void check_cancel_slots_free(void)
{
   unsigned i;
   for (i = 0; i < TASK_CANCEL_SLOTS + TASK_CANCEL_OVERFLOW; i++)
      assert(!retro_atomic_load_acquire_int(TASK_CANCEL_BUSY(i)));
}

static void test_cancel_slot(void)
{
   unsigned i;
   task_queue_init(false, NULL);
   fail_allocation = 1;
   for (i = 1; i <= TASK_CANCEL_SLOTS; i++)
      assert(task_queue_defer_cancel(i));
   assert(fail_allocation == 1);
   /* One aligned block visits every overflow slot exactly once. */
   for (i = 0; i < TASK_CANCEL_OVERFLOW; i++)
      assert(task_queue_defer_cancel(TASK_CANCEL_OVERFLOW + i));
   assert(fail_allocation == 1);
   assert(!task_queue_defer_cancel(1 + TASK_CANCEL_SLOTS));
   assert(!fail_allocation);
   task_queue_deinit();
   check_cancel_slots_free();

   task_queue_init(false, NULL);
   /* The low twelve bits alone cannot distinguish these requests. */
   fail_allocation = 1;
   for (i = 0; i < TASK_CANCEL_SLOTS + TASK_CANCEL_OVERFLOW; i++)
      assert(task_queue_defer_cancel(1 + i * 4096u));
   assert(fail_allocation == 1);
   task_queue_cancel_deferred();
   check_cancel_slots_free();

   /* Identical low 18 bits must not force all requests through
    * the same five overflow slots. */
   fail_allocation = 1;
   for (i = 0; i < TASK_CANCEL_OVERFLOW; i++)
      assert(task_queue_defer_cancel(1u + ((uint32_t)i << 18)));
   assert(fail_allocation == 1);
   task_queue_cancel_deferred();
   check_cancel_slots_free();

   /* Fill adjacent overflow slots. A repeat can still find
    * a free slot outside that group without allocating. */
   fail_allocation = 1;
   for (i = 1; i <= TASK_CANCEL_SLOTS; i++)
      assert(task_queue_defer_cancel(i));
   for (i = 0; i < TASK_CANCEL_PROBES; i++)
      assert(task_queue_defer_cancel(TASK_CANCEL_OVERFLOW + i));
   assert(task_queue_defer_cancel(TASK_CANCEL_OVERFLOW + 3));
   assert(fail_allocation == 1);
   task_queue_cancel_deferred();
   check_cancel_slots_free();

   /* IDs spaced sixteen apart fill the primary slots. */
   fail_allocation = 1;
   for (i = 0; i < TASK_CANCEL_SLOTS; i++)
      assert(task_queue_defer_cancel(3 + i * TASK_CANCEL_SLOTS));
   assert(fail_allocation == 1);
   /* Repeated IDs use distinct overflow slots up to the probe limit. */
   for (i = 0; i < TASK_CANCEL_PROBES; i++)
      assert(task_queue_defer_cancel(3 + TASK_CANCEL_SLOTS));
   assert(fail_allocation == 1);
   assert(!task_queue_defer_cancel(3 + TASK_CANCEL_SLOTS));
   assert(!fail_allocation);
   task_queue_cancel_deferred();
   check_cancel_slots_free();

   /* Occupy the primary slot and all overflow probes for one ID.
    * One more duplicate must take the heap fallback. */
   assert(task_queue_defer_cancel(3));
   assert(task_queue_defer_cancel(3 + TASK_CANCEL_SLOTS));
   for (i = 0; i <= TASK_CANCEL_PROBES; i++)
      assert(task_queue_defer_cancel(3 + TASK_CANCEL_SLOTS));
   task_queue_cancel_deferred();
   check_cancel_slots_free();
   assert(task_queue_defer_cancel(3));
   task_queue_cancel_deferred();
   check_cancel_slots_free();
   task_queue_deinit();
}

#define CANCEL_PRODUCERS 4
#define CANCEL_PER_PRODUCER 64
static uint32_t cancel_ids[CANCEL_PRODUCERS][CANCEL_PER_PRODUCER];

static void cancel_producer(void *data)
{
   uint32_t *ids = (uint32_t*)data;
   unsigned i;
   for (i = 0; i < CANCEL_PER_PRODUCER; i++)
      assert(task_queue_cancel_ident(ids[i]));
}

static void test_concurrent_cancels(void)
{
   sthread_t *threads[CANCEL_PRODUCERS];
   unsigned i, j;
   task_queue_init(false, NULL);
   for (i = 0; i < CANCEL_PRODUCERS; i++)
   {
      for (j = 0; j < CANCEL_PER_PRODUCER; j++)
      {
         retro_task_t *t = task_init();
         assert(t);
         cancel_ids[i][j] = t->ident;
         t->handler = reset_handler;
         task_queue_push(t);
      }
      threads[i] = sthread_create(cancel_producer, cancel_ids[i]);
      assert(threads[i]);
   }
   for (i = 0; i < CANCEL_PRODUCERS; i++)
   {
      task_queue_cancel_deferred();
      sthread_join(threads[i]);
   }
   /* reset_handler checks every cancellation before finishing. */
   task_queue_wait(NULL, NULL);
   check_cancel_slots_free();
   task_queue_deinit();
}

static unsigned cleaned;

static void delayed_cleanup(retro_task_t *t)
{
   (void)t;
   cleaned++;
}

static void hold_batch(unsigned count)
{
   int e = task_ep_enter();
   unsigned before = cleaned;
   while (count--)
   {
      retro_task_t *t = task_init();
      assert(t);
      t->cleanup = delayed_cleanup;
      task_ep_retire(t);
   }
   task_queue_check();
   task_queue_check();
   assert(cleaned == before);
   task_ep_leave(e);
}

/* No live or finished tasks, only a title pinned by a reader. */
static void test_idle_title_cleanup(void)
{
   char *title = strdup("held title");
   int e;
   assert(title);
   task_queue_init(true, NULL);
   e = task_ep_enter();
   task_str_retire(title);
   task_queue_check();
   task_queue_check();
   assert(!retro_atomic_load_acquire_ptr(&task_str_retired));
   assert(task_str_limbo[e & 1]);
   assert(!strcmp(title, "held title"));
   task_ep_leave(e);
   task_queue_check();
   assert(!task_str_limbo[0] && !task_str_limbo[1]);
   task_queue_deinit();
}

/* Draining the stack must not release a slot while a reader still
 * pins its string. Only the overflow string needs a heap node. */
static void test_string_slots(void)
{
   unsigned round, i;
   char *held[TASK_STR_SLOTS + 1];
   task_queue_init(true, NULL);
   for (round = 0; round < 2; round++)
   {
      int e = task_ep_enter();
      fail_allocation = 2;
      for (i = 0; i < TASK_STR_SLOTS + 1; i++)
      {
         held[i] = strdup("held");
         assert(held[i]);
         task_str_retire(held[i]);
         if (i == TASK_STR_SLOTS - 1)
         {
            assert(fail_allocation == 2);
            task_ep_advance();
         }
      }
      assert(fail_allocation == 1);
      fail_allocation = 0;
      task_ep_advance();
      for (i = 0; i < TASK_STR_SLOTS + 1; i++)
         assert(!strcmp(held[i], "held"));
      task_ep_leave(e);
      task_ep_advance();
      task_ep_advance();
      for (i = 0; i < TASK_STR_SLOTS; i++)
         assert(!retro_atomic_load_acquire_ptr(&task_str_slots[i].s));
   }
   task_queue_deinit();
}

static void test_delayed_cleanup(void)
{
   task_queue_init(true, NULL);
   task_queue_set_budget(0, 2, 0);
   hold_batch(7);
   task_queue_check();
   assert(cleaned == 2);
   task_queue_check();
   assert(cleaned == 4);
   task_queue_wait(NULL, NULL);
   assert(cleaned == 7);

   hold_batch(8);
   task_queue_check();
   assert(cleaned == 9);
   /* Let a second epoch become eligible before the first drains. */
   {
      int e = task_ep_enter();
      retro_task_t *t = task_init();
      assert(t);
      t->cleanup = delayed_cleanup;
      task_ep_retire(t);
      task_queue_check();
      task_ep_leave(e);
   }
   task_queue_check();
   assert(cleaned == 13);
   task_queue_deinit();
   assert(cleaned == 16);
   task_queue_set_budget(0, 0, 0);
}

/* Exercise both the cached and unknown predecessor paths, including
 * a prepend between removals and a task returned by a runner switch. */
static void test_live_unlink(void)
{
   retro_task_t *items[8];
   retro_task_t *cur;
   unsigned i;
   int e;
   for (i = 0; i < 8; i++)
   {
      items[i] = task_init();
      assert(items[i]);
      task_live_insert(items[i]);
   }
   e = task_ep_enter();
   task_live_unlink(items[0]);
   for (i = 1; i < 7; i++)
      assert(items[i]->live_prev == items[i + 1]);
   task_live_unlink(items[4]);
   assert(TASK_LIVE_NEXT(items[4]) == items[3]);
   assert(items[3]->live_prev == items[5]);
   task_ep_leave(e);

   task_live_insert(items[4]);
   task_live_unlink(items[7]);
   task_live_unlink(items[4]);
   task_live_unlink(items[3]);
   cur = (retro_task_t*)retro_atomic_load_acquire_ptr(&task_live);
   assert(cur == items[6] && !cur->live_prev);
   assert(TASK_LIVE_NEXT(cur) == items[5]);
   assert(TASK_LIVE_NEXT(items[5]) == items[2]);
   assert(TASK_LIVE_NEXT(items[2]) == items[1]);
   assert(!TASK_LIVE_NEXT(items[1]));
   task_live_unlink(items[1]);
   task_live_unlink(items[2]);
   task_live_unlink(items[5]);
   task_live_unlink(items[6]);
   assert(!retro_atomic_load_acquire_ptr(&task_live));
   for (i = 0; i < 8; i++)
      free(items[i]);
}

/* Exercise carries between runs and ties spanning the backlog. */
static void test_finished_runs(void)
{
   static retro_task_t items[257];
   static const unsigned sizes[] = { 8, 9, 16, 17, 63, 64, 65, 127, 257 };
   unsigned i, j, k, split;
   for (k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++)
      for (split = 0; split <= 7; split += 7)
      {
         retro_task_t *last = NULL;
         for (i = 0; i < sizes[k]; i++)
         {
            items[i].when = (i * 13 + i / 7) % 17;
            if (i < split)
               task_queue_put(&task_retire, &items[i]);
            else
               task_stack_push(&task_finished_stack, &items[i]);
         }
         retro_atomic_store_release_int(&tasks_finished_count,
               (int)(sizes[k] - split + 1));
         task_collect_finished(task_stack_detach(&task_finished_stack));
         assert(retro_atomic_load_acquire_int(&tasks_finished_count) == 1);
         retro_atomic_store_release_int(&tasks_finished_count, 0);
         for (j = 0; j < 17; j++)
            for (i = 0; i < sizes[k]; i++)
               if (items[i].when == j)
               {
                  last = task_queue_get(&task_retire);
                  assert(last == &items[i]);
               }
         assert(!task_retire.front && task_retire.back == last);
         task_retire.back = NULL;
      }
}
#endif

/* Compare every split of five tasks with three possible timestamps
 * against stable insertion, including an earlier retirement backlog. */
static void test_finished_batches(void)
{
   static retro_task_t items[5];
   unsigned split, pattern, i, j;
   for (split = 0; split <= 5; split++)
      for (pattern = 0; pattern < 243; pattern++)
      {
         unsigned value = pattern;
         task_queue_t dst = {NULL, NULL};
         task_queue_t src = {NULL, NULL};
         retro_task_t *last = NULL;
         for (i = 0; i < 5; i++)
         {
            items[i].when = value % 3;
            value /= 3;
            task_queue_put(i < split ? &dst : &src, &items[i]);
         }
         task_queue_merge_sorted(&dst, &src);
         assert(!src.front && !src.back);
         for (j = 0; j < 3; j++)
            for (i = 0; i < 5; i++)
               if (items[i].when == j)
               {
                  last = task_queue_get(&dst);
                  assert(last == &items[i]);
               }
         assert(!dst.front && dst.back == last);
#ifdef TASK_QUEUE_LF
         /* One worker has counted a finish but has not published it. */
         retro_atomic_store_release_int(&tasks_finished_count, 6 - split);
         for (i = 0; i < split; i++)
            task_queue_put(&task_retire, &items[i]);
         for (; i < 5; i++)
            task_stack_push(&task_finished_stack, &items[i]);
         task_collect_finished(task_stack_detach(&task_finished_stack));
         assert(retro_atomic_load_acquire_int(&tasks_finished_count) == 1);
         retro_atomic_store_release_int(&tasks_finished_count, 0);
         assert(task_retire.back == last);
         for (j = 0; j < 3; j++)
            for (i = 0; i < 5; i++)
               if (items[i].when == j)
               {
                  last = task_queue_get(&task_retire);
                  assert(last == &items[i]);
               }
         assert(!task_retire.front);
         task_retire.back = NULL;
#endif
      }
}

static void test_progress_format(void)
{
   static char title[1100];
   static char expected[1200];
   static char actual[TASK_PROGRESS_MSG_SIZE];
   /* Exact fit and either side for failure, 1-3 digits and ellipsis. */
   static const unsigned lengths[] = {
      0, 7, 1009, 1010, 1011, 1016, 1017, 1018, 1019, 1020,
      1021, 1022, 1023, 1024, 1099
   };
   unsigned i;
   int progress;
   for (i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++)
   {
      memset(title, '%', lengths[i]);
      title[lengths[i]] = '\0';
      for (progress = -128; progress <= 127; progress++)
      {
         bool percent = progress >= 0 && progress <= 100;
         if (percent)
            snprintf(expected, sizeof(expected), "%i%%: %s", progress, title);
         else
            snprintf(expected, sizeof(expected), "%s...", title);
         expected[sizeof(actual) - 1] = '\0';
         assert(task_queue_msg_format(actual, title, progress, false) == percent);
         assert(!strcmp(expected, actual));
      }
      snprintf(expected, sizeof(expected), "Task failed: %s", title);
      expected[sizeof(actual) - 1] = '\0';
      task_queue_msg_format(actual, title, 100, true);
      assert(!strcmp(expected, actual));
   }
}

int main(void)
{
   task_progress_snapshot_t snapshot;
   sthread_t *thread;
   unsigned i;

   test_task_state_storage();
   test_regular_deadlines();
   task_queue_init(true, NULL);
   assert(task_queue_is_threaded());
   gate_lock = slock_new();
   gate_cond = scond_new();
   assert(gate_lock && gate_cond);
   task_set_title(&task, copy_string("original title"));
   task_set_error(&task, copy_string("original error"));
   task_set_progress(&task, 25);

   thread = sthread_create(replace_properties, NULL);
   assert(thread);
   assert(task_get_progress_snapshot(&task, &snapshot));
   slock_lock(gate_lock);
   stage = 1;
   scond_signal(gate_cond);
   for (i = 0; stage != 2 && i < 5; i++)
      scond_wait_timeout(gate_cond, gate_lock, 1000000);
   assert(stage == 2);
   slock_unlock(gate_lock);

   /* The worker replaced and freed both source strings while the
    * frontend retained its snapshot; it must still see the old values. */
   assert(strcmp(snapshot.title, "original title") == 0);
   assert(snapshot.title_len == sizeof("original title") - 1);
   assert(strcmp(snapshot.error, "original error") == 0);
   assert(snapshot.progress == 25);
   assert(!(snapshot.flags & RETRO_TASK_FLG_FINISHED));
   free_snapshot(&snapshot);
   sthread_join(thread);

   {
      char buf[sizeof("replacement title")];
      assert(task_get_progress_snapshot_buffered(&task, &snapshot,
               buf, sizeof(buf)));
      assert(snapshot.title == buf && !strcmp(buf, "replacement title"));
      assert(!strcmp(snapshot.error, "replacement error"));
      free(snapshot.error);
      assert(task_get_progress_snapshot_buffered(&task, &snapshot,
               buf, sizeof(buf) - 1));
      assert(snapshot.title != buf && !strcmp(snapshot.title, "replacement title"));
      free_snapshot(&snapshot);
      /* Only the error needs an allocation. Failure must not free buf. */
      fail_allocation = 1;
      assert(!task_get_progress_snapshot_buffered(&task, &snapshot,
               buf, sizeof(buf)));
      assert(!snapshot.title && !snapshot.error && !snapshot.title_len);
      assert(snapshot.flags & RETRO_TASK_FLG_FINISHED);
   }

   for (i = 1; i <= 2; i++)
   {
      fail_allocation = i;
      assert(!task_get_progress_snapshot(&task, &snapshot));
      assert(!snapshot.title && !snapshot.error && !snapshot.title_len);
      assert(snapshot.flags & RETRO_TASK_FLG_FINISHED);
      assert(snapshot.progress == 100);
   }
   fail_allocation = 0;
   task_free_title(&task);
   task_free_error(&task);
   assert(task_get_progress_snapshot(&task, &snapshot));
   assert(!snapshot.title && !snapshot.error && !snapshot.title_len);
   free_snapshot(&snapshot);

   thread = sthread_create(churn_properties, NULL);
   assert(thread);
   for (i = 0; i < 10000; i++)
   {
      assert(task_get_progress_snapshot(&task, &snapshot));
      if (snapshot.title)
         assert(strcmp(snapshot.title, "concurrent title") == 0);
      if (snapshot.error)
         assert(strcmp(snapshot.error, "concurrent error") == 0);
      assert(snapshot.progress >= 0 && snapshot.progress <= 100);
      free_snapshot(&snapshot);
   }
   sthread_join(thread);
   task_free_title(&task);
   task_free_error(&task);
   scond_free(gate_cond);
   slock_free(gate_lock);
   task_queue_deinit();

   /* The same API is available without a threaded runner. */
   task_queue_init(false, NULL);
   task_set_title(&task, copy_string("unthreaded"));
   assert(task_get_progress_snapshot(&task, &snapshot));
   task_free_title(&task);
   assert(strcmp(snapshot.title, "unthreaded") == 0);
   free_snapshot(&snapshot);
   /* The cached byte count saturates without truncating the title. */
   for (i = 0; i < 3; i++)
   {
      size_t len = (size_t)UINT16_MAX - 1 + i;
      char *title = (char*)malloc(len + 1);
      assert(title);
      memset(title, 'x', len);
      title[len] = '\0';
      task_set_title(&task, title);
      assert(task_get_progress_snapshot(&task, &snapshot));
      assert(snapshot.title_len == (len < UINT16_MAX ? len : UINT16_MAX));
      assert(strlen(snapshot.title) == len);
      task_free_title(&task);
      free_snapshot(&snapshot);
   }
   task_queue_deinit();
   test_regular_progress();
   test_retirement_progress();
#ifdef TASK_QUEUE_LF
   test_timer_inbox();
   test_main_inbox();
   test_ready_handoff();
   test_nested_reschedule();
   test_reset_wakes();
   test_cancel_pair();
   test_small_cancels(false);
   test_small_cancels(true);
   test_cancel_batch(false);
   test_cancel_batch(true);
   test_cancel_slot();
   test_concurrent_cancels();
   test_empty_live_search();
   test_live_untitled_progress();
   test_live_unlink();
   test_finished_runs();
   test_idle_title_cleanup();
   test_string_slots();
   test_delayed_cleanup();
#endif
   test_finished_batches();
   test_progress_format();
   test_regular_untitled_progress();
   test_suppressed_completion(false);
   test_suppressed_completion(true);
   test_report_outside_running_lock();
   test_report_many();
   test_scalar_publication();
   test_report_while_retitled();
   puts("task progress snapshot tests passed");
   return 0;
}
