/* Menu list build timing tool.
 *
 * Links the shipping RetroArch objects (see build.sh) with only main()
 * replaced, brings the menu up headless and opens two large lists the
 * way a user does: a local folder of BENCH_FILES files and a playlist
 * of BENCH_ENTRIES entries.  Each list is driven frame by frame
 * through menu_driver_iterate() until it is complete; the tool reports
 * the time to the first frame, the longest single frame, the frame
 * count and the total.  Timing lives here, never in shipping code.
 *
 *   samples/menu/list_build_bench/build.sh
 *   samples/menu/list_build_bench/list_build_bench [rgui|xmb|ozone|...]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <file/file_path.h>
#include <boolean.h>
#include <lists/file_list.h>
#include <string/stdstring.h>
#include <time/rtime.h>
#include <file/config_file.h>
#include <features/features_cpu.h>
#include <queues/task_queue.h>

#include "../../../msg_hash.h"
#include "../../../msg_hash_lbl_str.h"
#include "../../../menu/menu_defines.h"
#include "../../../menu/menu_driver.h"
#include "../../../menu/menu_entries.h"
#include "../../../menu/menu_dirwalk.h"
#include "../../../menu/menu_cbs.h"
#include "../../../menu/menu_displaylist.h"
#include "../../../configuration.h"
#include "../../../retroarch.h"
#include "../../../gfx/gfx_display.h"
#include "../../../gfx/gfx_animation.h"
#include "../../../frontend/frontend_driver.h"

#ifndef BENCH_FILES
#define BENCH_FILES   20000
#endif
#ifndef BENCH_ENTRIES
#define BENCH_ENTRIES 30000
#endif

static file_list_t *selection_buf(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   return menu_st->entries.list
      ? MENU_LIST_GET_SELECTION(menu_st->entries.list, 0) : NULL;
}

static bool list_loading(void)
{
   file_list_t *buf = selection_buf();
   size_t i;
   if (menu_dirwalk_pending() || menu_displaylist_filebrowser_pending()
         || menu_displaylist_playlist_pending()
         || (menu_state_get_ptr()->frame_work & MENU_FRAME_WORK_PLAYLIST))
      return true;
   for (i = 0; buf && i < buf->size; i++)
      if (string_is_equal(buf->list[i].path, msg_hash_to_str(MSG_LOADING)))
         return true;
   return false;
}

/* Frames until the list is complete, as the menu would run them. */
static void drive(const char *what, retro_time_t first)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   settings_t *settings       = config_get_ptr();
   retro_time_t total = first, worst = first;
   retro_time_t wall  = cpu_features_get_time_usec();
   unsigned frames = 1, spins = 0;
   while (list_loading() && spins < 10000000)
   {
      retro_time_t t = cpu_features_get_time_usec(), d;
      task_queue_check();
      menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(), settings,
            MENU_ACTION_NOOP, cpu_features_get_time_usec());
      d = cpu_features_get_time_usec() - t;
      spins++;
      /* Frames spent only waiting on a worker are not build work. */
      if (d < 50)
         continue;
      total += d;
      if (d > worst)
         worst = d;
      frames++;
   }
   wall = cpu_features_get_time_usec() - wall + first;
   printf("%-9s rows %6u  first frame %7.2f ms  longest %7.2f ms"
         "  work frames %4u  work %7.2f ms  until complete %7.2f ms\n", what,
         selection_buf() ? (unsigned)selection_buf()->size : 0,
         first / 1000.0, worst / 1000.0, frames, total / 1000.0,
         wall / 1000.0);
}

static void back_to_main(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   file_list_t *stack = MENU_LIST_GET(menu_st->entries.list, 0);
   menu_displaylist_filebrowser_deinit();
   menu_dirwalk_cancel();
   while (stack && stack->size > 1)
      file_list_pop(stack, NULL);
   task_queue_wait_timeout(NULL, NULL, 5000000);
}

static void bench_folder(const char *dir)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   retro_time_t t;
   printf("opening folder\n");
   t = cpu_features_get_time_usec();
   generic_action_ok_displaylist_push(NULL, dir,
         MENU_ENUM_LABEL_FAVORITES_STR, FILE_TYPE_DIRECTORY, 0, 0,
         ACTION_OK_DL_CONTENT_LIST);
   menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(),
         config_get_ptr(), MENU_ACTION_NOOP, cpu_features_get_time_usec());
   drive("folder", cpu_features_get_time_usec() - t);
   back_to_main();
}

static void bench_playlist(const char *lpl)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   retro_time_t t;
   printf("opening playlist\n");
   t = cpu_features_get_time_usec();
   generic_action_ok_displaylist_push(lpl, NULL,
         MENU_ENUM_LABEL_PLAYLIST_COLLECTION_ENTRY_STR,
         FILE_TYPE_PLAYLIST_COLLECTION, 0, 0,
         ACTION_OK_DL_PLAYLIST_COLLECTION);
   menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(),
         config_get_ptr(), MENU_ACTION_NOOP, cpu_features_get_time_usec());
   drive("playlist", cpu_features_get_time_usec() - t);
   back_to_main();
}

int main(int argc, char *argv[])
{
   static char cfg_path[640], lpl[640];
   char dir[512], folder[600], name[700];
   char *rarch_argv[4];
   const char *menu_driver = argc > 1 ? argv[1] : "rgui";
   unsigned i, rounds = argc > 2 ? (unsigned)atoi(argv[2]) : 3;
   FILE *f;

   snprintf(dir, sizeof(dir), "/tmp/list_bench_%ld", (long)getpid());
   snprintf(folder, sizeof(folder), "%s/roms", dir);
   path_mkdir(folder);
   for (i = 0; i < BENCH_FILES; i++)
   {
      /* Every seventh name shares a stem, so duplicate hints have work. */
      snprintf(name, sizeof(name), "%s/Game Title %05u (USA)%s", folder,
            i % 7 ? i : i - 1, i % 7 ? ".sfc" : ".zip");
      if ((f = fopen(name, "wb")))
         fclose(f);
   }
   snprintf(lpl, sizeof(lpl), "%s/Bench.lpl", dir);
   if ((f = fopen(lpl, "wb")))
   {
      fprintf(f, "{\n  \"version\": \"1.5\",\n  \"items\": [\n");
      for (i = 0; i < BENCH_ENTRIES; i++)
         fprintf(f, "    {\"path\": \"/roms/Game Title %05u (USA).sfc\","
               " \"label\": \"Game Title %05u (USA)\", \"core_path\": \"DETECT\","
               " \"core_name\": \"DETECT\", \"crc32\": \"DETECT\","
               " \"db_name\": \"Bench.lpl\"}%s\n", i, i,
               i + 1 < BENCH_ENTRIES ? "," : "");
      fprintf(f, "  ]\n}\n");
      fclose(f);
   }
   snprintf(cfg_path, sizeof(cfg_path), "%s/bench.cfg", dir);
   if (!(f = fopen(cfg_path, "wb")))
      return 1;
   fprintf(f, "video_driver = \"null\"\naudio_driver = \"null\"\n"
         "input_driver = \"null\"\ninput_joypad_driver = \"null\"\n"
         "menu_driver = \"%s\"\nvideo_threaded = \"false\"\n"
         "menu_pix16_boot_screen = \"false\"\n"
         "menu_pix16_start_screen = \"false\"\n"
         "menu_pix16_screen_asked = \"true\"\n"
         "menu_navigation_browser_filter_supported_extensions_enable = \"false\"\n"
         "playlist_directory = \"%s\"\n", menu_driver, dir);
   fclose(f);

   rarch_argv[0] = (char*)"retroarch";
   rarch_argv[1] = (char*)"--menu";
   rarch_argv[2] = (char*)"--config";
   rarch_argv[3] = cfg_path;
   config_file_set_io_default(config_file_io_filestream());
   rtime_init();
   retroarch_config_init();
   retroarch_ctl(RARCH_CTL_STATE_FREE, NULL);
   frontend_driver_init_first(NULL);
   if (!retroarch_main_init(4, rarch_argv) || !selection_buf())
      return 1;
   setvbuf(stdout, NULL, _IONBF, 0);
   config_get_ptr()->uints.menu_file_browser_extension_display =
      MENU_FILE_BROWSER_EXTENSION_DISPLAY_DUPLICATES_ONLY;
   printf("%s, %u files, %u playlist entries, threaded tasks %d\n",
         menu_driver_ident(), BENCH_FILES, BENCH_ENTRIES,
         (int)task_queue_is_threaded());

   for (i = 0; i < rounds; i++)
   {
      bench_folder(folder);
      bench_playlist(lpl);
   }

   for (i = 0; i < BENCH_FILES; i++)
   {
      snprintf(name, sizeof(name), "%s/Game Title %05u (USA)%s", folder,
            i % 7 ? i : i - 1, i % 7 ? ".sfc" : ".zip");
      remove(name);
   }
   remove(lpl);
   remove(cfg_path);
   rmdir(folder);
   rmdir(dir);
   return 0;
}
