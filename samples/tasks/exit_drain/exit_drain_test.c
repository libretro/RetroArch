/* In-flight tasks retire before the exit path tears anything down.
 *
 * Links the shipping RetroArch objects with only main() replaced and
 * drives retroarch_drain_tasks_for_exit() - the first thing
 * main_exit() now runs - against the task queue's own machinery:
 * task_queue_deinit() abandons whatever is still queued (the worker
 * breaks out mid-queue; nothing runs remaining handlers, finish
 * callbacks, or cleanup callbacks), and the exit path used to reach
 * it only after the drivers were gone.
 *
 * Lanes:
 *  - a cancellation-aware task (its handler winds down when it sees
 *    RETRO_TASK_FLG_CANCELLED) must have its finish and cleanup
 *    callbacks run by the drain;
 *  - a task that completes on its own before the drain must retire
 *    through the same gather;
 *  - a scheduled-for-later task must skip its future work when
 *    cancellation advances it for cleanup; it must not hold the drain;
 *  - MUSIC_FIXTURE opens a real music stream and requires its
 *    voice and feeder to retire promptly at quit.
 *
 * The old-order lane (MODE=old) skips the drain and goes straight
 * to task_queue_deinit() the way the exit path used to: the
 * cancellation-aware task's callbacks never run, which is the
 * abandonment this change demotes from rule to fallback.
 *
 * Requires a completed non-Qt build:
 *
 *   ./configure --disable-qt && make
 *   samples/tasks/exit_drain/build.sh
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <boolean.h>
#include <time/rtime.h>
#include <file/config_file.h>
#include <streams/file_stream.h>
#include <queues/task_queue.h>
#include <features/features_cpu.h>
#include <retro_timers.h>

#include "../../../configuration.h"
#include "../../../retroarch.h"
#include "../../../audio/audio_driver.h"
#include "../../../gfx/gfx_music_player.h"
#include "../../../frontend/frontend_driver.h"
#include "../../sample_fixture.h"

/* A headless sink still opens the real frontend mixer. The stock null
 * driver has no init callback and therefore never starts that mixer. */
extern audio_driver_t audio_null;
static int sink_token;
static void *sink_init(const char *device, unsigned rate, unsigned latency,
      unsigned *new_rate)
{ (void)device; (void)latency; *new_rate = rate; return &sink_token; }
static ssize_t sink_write(void *data, const void *buf, size_t size)
{ (void)data; (void)buf; return (ssize_t)size; }
static bool sink_true(void *data) { (void)data; return true; }
static bool sink_start(void *data, bool shutdown)
{ (void)data; (void)shutdown; return true; }
static void sink_nonblock(void *data, bool nonblock) { (void)data; (void)nonblock; }
static void sink_free(void *data) { (void)data; }
static bool sink_float(void *data) { (void)data; return false; }

static unsigned failures = 0;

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

/* Witnesses, one per lane. */
static volatile int aware_finished   = 0;
static volatile int aware_callback   = 0;
static volatile int aware_cleanup    = 0;
static volatile int quick_callback   = 0;
static volatile int deferred_touched = 0;

/* Cancellation-aware: polls its flag between chunks, like a
 * transfer. Capped so the old-order lane - which never cancels -
 * models a long task rather than an unbounded one: deinit joins
 * the worker mid-handler, and an uncappable spin would turn the
 * abandonment being demonstrated into a hang of the harness. */
static void aware_handler(retro_task_t *task)
{
   int spins = 0;
   while (   !(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
          && spins++ < 8000)
      retro_sleep(1);
   aware_finished = 1;
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void aware_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   (void)task; (void)task_data; (void)user_data; (void)error;
   aware_callback = 1;
}

static void aware_cleanup_cb(retro_task_t *task)
{
   (void)task;
   aware_cleanup = 1;
}

/* Completes on its own, immediately. */
static void quick_handler(retro_task_t *task)
{
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void quick_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   (void)task; (void)task_data; (void)user_data; (void)error;
   quick_callback = 1;
}

/* Scheduled for later: must not hold the drain. */
static void deferred_handler(retro_task_t *task)
{
   if (!(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
      deferred_touched = 1;
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

/* A detachable task on a worker of its own, in a call that takes no
 * notice of anything for longer than the drain and the deinit wait */
static void stuck_handler(retro_task_t *task)
{
   retro_sleep(8000);
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static retro_task_t *make_task(retro_task_handler_t handler,
      retro_task_callback_t cb, retro_task_handler_t cleanup)
{
   retro_task_t *t = task_init();
   if (!t)
      return NULL;
   t->handler  = handler;
   t->callback = cb;
   t->cleanup  = cleanup;
   return t;
}

int main(int argc, char *argv[])
{
   char fixture_dir[512];
   static char cfg_path[640];
   char *rarch_argv[8];
   int rarch_argc  = 0;
   bool old_order  = false;
   retro_task_t *t;
   retro_time_t t0;
   retro_time_t drain_us = 0;

   (void)argc;
   (void)argv;

   {
      const char *mode = getenv("MODE");
      old_order = (mode && strcmp(mode, "old") == 0);
   }

   if (!sample_fixture_make(fixture_dir, sizeof(fixture_dir), "exit_drain"))
      return 1;

   rarch_argv[rarch_argc++] = (char*)"retroarch";
   rarch_argv[rarch_argc++] = (char*)"--menu";
   rarch_argv[rarch_argc++] = (char*)"--config";
   rarch_argv[rarch_argc++] = cfg_path;

   config_file_set_io_default(config_file_io_filestream());
   rtime_init();
   retroarch_config_init();
   retroarch_ctl(RARCH_CTL_STATE_FREE, NULL);
   frontend_driver_init_first(NULL);
   {
      FILE *cfg;
      snprintf(cfg_path, sizeof(cfg_path), "%s/harness.cfg",
            fixture_dir);
      if ((cfg = fopen(cfg_path, "wb")))
      {
         fprintf(cfg, "video_driver = \"null\"\n");
         fprintf(cfg, "audio_driver = \"null\"\n");
         fprintf(cfg, "input_driver = \"null\"\n");
         fprintf(cfg, "input_joypad_driver = \"null\"\n");
         fprintf(cfg, "menu_driver = \"rgui\"\n");
         fprintf(cfg, "threaded_data_runloop_enable = \"true\"\n");
         fclose(cfg);
      }
   }

   audio_null.init = sink_init;
   audio_null.write = sink_write;
   audio_null.stop = sink_true;
   audio_null.start = sink_start;
   audio_null.alive = sink_true;
   audio_null.set_nonblock_state = sink_nonblock;
   audio_null.free = sink_free;
   audio_null.use_float = sink_float;

   if (!retroarch_main_init(rarch_argc, rarch_argv))
   {
      fprintf(stderr, "FAIL: retroarch_main_init failed\n");
      return 1;
   }

#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   /* Windowable viewer formats force the feeder even for small fixtures.
    * Resident formats must also release their mixer voice at quit. */
   if (!old_order && getenv("MUSIC_FIXTURE"))
   {
      gfx_music_player_t *music = gfx_music_player_new(getenv("MUSIC_FIXTURE"));
      retro_time_t deadline = cpu_features_get_time_usec() + 2000000;
      bool ready = false;
      CHECK(music != NULL, "Music viewer did not open");
      while (music && cpu_features_get_time_usec() < deadline)
      {
         task_queue_check();
         if (gfx_music_player_pause(music, false)) { ready = true; break; }
         retro_sleep(1);
      }
      CHECK(ready, "Music viewer never acquired its mixer voice");
      if (getenv("MUSIC_DURATION_US"))
      {
         gfx_media_playback_state_t state;
         int64_t expected = (int64_t)strtol(getenv("MUSIC_DURATION_US"), NULL, 10);
         memset(&state, 0, sizeof(state));
         CHECK(gfx_music_player_state(music, &state), "Music state unavailable");
         CHECK(state.duration_us >= expected - 100000
               && state.duration_us <= expected + 100000,
               "Music duration was %ld us, expected %ld us",
               (long)state.duration_us, (long)expected);
      }
      t0 = cpu_features_get_time_usec();
      retroarch_drain_tasks_for_exit();
      drain_us = cpu_features_get_time_usec() - t0;
      CHECK(drain_us < 500000, "Music held quit for %ld us", (long)drain_us);
      CHECK(!gfx_music_player_pause(music, false), "Music voice survived shutdown");
      gfx_music_player_close(music);
      printf("exit_drain: Music stopped and tasks retired in %ld us\n", (long)drain_us);
   }
#else
   CHECK(!getenv("MUSIC_FIXTURE"), "Music regression requires menu and mixer");
#endif

   /* The in-flight population at "quit": one cancellation-aware,
    * one already finishing, one scheduled for later. */
   t = make_task(aware_handler, aware_cb, aware_cleanup_cb);
   CHECK(t != NULL, "fixture: task_init failed");
   if (t) task_queue_push(t);

   t = make_task(quick_handler, quick_cb, NULL);
   if (t) task_queue_push(t);

   t = make_task(deferred_handler, NULL, NULL);
   if (t)
   {
      t->when = cpu_features_get_time_usec() + 30 * 1000 * 1000;
      task_queue_push(t);
   }

   if (!old_order && (t = make_task(stuck_handler, NULL, NULL)))
   {
      t->flags           |= RETRO_TASK_FLG_MUTE | RETRO_TASK_FLG_PARALLEL
         | RETRO_TASK_FLG_DETACHABLE;
      t->parallel_workers = 1;
      task_queue_push(t);
   }

   /* Let the worker pick the aware task up so cancellation lands on
    * a running handler, the harder case. */
   retro_sleep(50);

   if (!old_order)
   {
      t0 = cpu_features_get_time_usec();
      retroarch_drain_tasks_for_exit();
      drain_us = cpu_features_get_time_usec() - t0;

      CHECK(aware_finished == 1,
            "the cancellation-aware handler never wound down");
      CHECK(aware_callback == 1,
            "the aware task's finish callback did not run");
      CHECK(aware_cleanup == 1,
            "the aware task's cleanup callback did not run");
      CHECK(quick_callback == 1,
            "the completing task's callback did not run");
      CHECK(deferred_touched == 0,
            "the scheduled-for-later task ran during the drain");
      CHECK(drain_us < 2 * 1000 * 1000,
            "a deferred 'when' or a detachable task held the drain (%ld us)",
            (long)drain_us);
   }

   /* The old path abandons queued work here. On the drain path the
    * cancellation callbacks have already retired their resources. */
   t0 = cpu_features_get_time_usec();
   task_queue_deinit();
   CHECK(old_order || cpu_features_get_time_usec() - t0 < 3 * 1000 * 1000,
         "a detachable task held the deinit");

   if (old_order)
   {
      CHECK(aware_callback == 0 && aware_cleanup == 0,
            "old order: expected abandonment, but callbacks ran");
      printf("exit_drain: old order abandons, as documented\n");
   }
   else
      printf("exit_drain: all lanes passed (drain %ld us)\n",
            (long)drain_us);

   sample_fixture_remove(fixture_dir);

   if (failures)
   {
      fprintf(stderr, "FAILURES (%u)\n", failures);
      return 1;
   }
   return 0;
}
