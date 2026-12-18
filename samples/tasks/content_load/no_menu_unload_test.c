/* Early staged unload in a frontend built without a menu. */
#include <stdio.h>

#include <file/config_file.h>
#include <file/file_path.h>
#include <queues/task_queue.h>
#include <time/rtime.h>
#ifdef HAVE_NETWORKING
#include <retro_timers.h>
#include <string/stdstring.h>
#endif

#include "../../../command.h"
#include "../../../configuration.h"
#include "../../../core_session.h"
#ifdef HAVE_CORE_LOAD_CHECK
#include "harness_trust.h"
#endif
#include "../../../frontend/frontend.h"
#include "../../../frontend/frontend_driver.h"
#ifdef HAVE_NETWORKING
#include "../../../network/netplay/netplay.h"
#endif
#include "../../../paths.h"
#include "../../../retroarch.h"
#include "../../../runloop.h"
#include "../../../tasks/task_content.h"
#include "../../../verbosity.h"

#ifdef HAVE_MENU
#error This test requires a frontend configured with --disable-menu
#endif

static unsigned replies;
static bool failed;
#ifdef HAVE_NETWORKING
static bool refused_netplay;
#endif

static void complete(retro_task_t *task, void *data, void *user, const char *error)
{
   (void)task;
   (void)data;
   (void)user;
   replies++;
   failed = error && !core_session_up();
#ifdef HAVE_NETWORKING
   refused_netplay = string_is_equal(error, msg_hash_to_str(MSG_SESSION_NETPLAY));
#endif
}

static void pump(void)
{
   runloop_iterate();
   task_queue_check();
}

int main(int argc, char **argv)
{
   char *boot[] = { (char*)"retroarch", (char*)"-c", NULL,
      (char*)"-L", NULL, NULL, NULL };
   const char *roms[2];
   content_ctx_info_t info = {0};
   frontend_ctx_driver_t *frontend;
   unsigned i;

   if (argc != 5)
      return 2;
   boot[2] = argv[1];
   boot[4] = argv[2];
   boot[5] = argv[3];
   roms[0] = argv[3];
   roms[1] = argv[4];

   config_file_set_io_default(config_file_io_filestream());
   rtime_init();
   retroarch_config_init();
   retroarch_ctl(RARCH_CTL_STATE_FREE, NULL);
   frontend_driver_init_first(NULL);
   runloop_msg_queue_init();
#ifdef HAVE_CORE_LOAD_CHECK
   {
      size_t key_count;
      if (core_sig_builtin_keys(&key_count) && !harness_trust_core("fixture-trust", argv[2]))
         return 3;
   }
#endif
   frontend         = frontend_state_get_ptr()->current_frontend_ctx;
   info.argc        = 6;
   info.argv        = boot;
   info.environ_get = frontend ? frontend->environment_get : NULL;
   if (!task_push_load_content_from_cli(NULL, NULL, &info,
            CORE_TYPE_PLAIN, NULL, NULL))
      return 3;

#ifdef HAVE_NETWORKING
   {
      const char *replacement[2];
      replacement[0] = argv[4];
      replacement[1] = argv[3];
      if (!task_push_load_session_with_core(argv[2], replacement, 2, NULL, complete, NULL))
         return 8;
      for (i = 0; i < 600 && !runloop_is_content_switching() && !replies; i++)
      {
         task_queue_check();
         if (task_queue_is_threaded())
            retro_sleep(1);
      }
      if (i == 600 || replies || !runloop_is_inited() || core_session_pending()
            || !netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_SERVER, NULL))
         return 9;
      for (i = 0; i < 600 && task_content_load_pending(); i++)
         pump();
      netplay_driver_ctl(RARCH_NETPLAY_CTL_DISABLE, NULL);
      for (i = 0; i < 10; i++)
         pump();
      if (replies != 1 || !refused_netplay || task_content_load_pending()
            || runloop_is_content_switching() || core_session_pending()
            || !runloop_is_inited()
            || runloop_state_get_ptr()->current_core_type != CORE_TYPE_PLAIN
            || !string_is_equal(path_basename(path_get(RARCH_PATH_CONTENT)),
                  path_basename(argv[3])))
      {
         fprintf(stderr, "Netplay guard: replies=%u refused=%d inited=%d core=%u content=%s\n",
               replies, (int)refused_netplay, (int)runloop_is_inited(),
               (unsigned)runloop_state_get_ptr()->current_core_type,
               path_get(RARCH_PATH_CONTENT));
         return 10;
      }
      puts("PASS: netplay after validation kept the running game");
      replies = 0;
      failed  = false;
   }
#endif

   /* The config stays: without it the reload would take the build's
    * default drivers, which need a display this test does not have. */
   dir_clear(RARCH_DIR_SAVEFILE);
   dir_clear(RARCH_DIR_SAVESTATE);
   verbosity_disable();
   if (!task_push_load_session_with_core(argv[2], roms, 2, NULL, complete, NULL))
      return 4;
   for (i = 0; i < 600 && !(runloop_is_content_switching() && !core_session_pending()); i++)
      pump();
   if (i == 600 || replies || !command_event(CMD_EVENT_UNLOAD_CORE, NULL)
         || !command_event(CMD_EVENT_UNLOAD_CORE, NULL))
      return 5;
   for (i = 0; i < 600; i++)
   {
      pump();
      if (core_session_pending())
         return 6;
      if (i >= 10 && !task_content_load_pending())
         break;
   }
   if (i == 600 || replies != 1 || !failed || runloop_is_content_switching()
         || runloop_state_get_ptr()->current_core_type != CORE_TYPE_DUMMY)
      return 7;
   main_exit(NULL);
   puts("PASS: early no-menu unload completed once with failure");
   return 0;
}
