/* Menu list build timing tool.
 *
 * Links the shipping RetroArch objects (see build.sh) with only main()
 * replaced, brings the menu up headless and opens two large lists the
 * way a user does: a local folder of BENCH_FILES files, a playlist of
 * BENCH_ENTRIES entries and a database view of as many records.  Each list is driven frame by frame
 * through menu_driver_iterate() until it is complete; the tool reports
 * the time to the first frame, the longest single frame, the frame
 * count and the total.  Timing lives here, never in shipping code.
 *
 *   samples/menu/list_build_bench/build.sh
 *   samples/menu/list_build_bench/list_build_bench [rgui|xmb|ozone|...]
 *         [rounds] [archive to browse into, e.g. a .zip or .7z]
 *
 * --check [archive] instead opens each list, presses OK on a row past
 * the first batch and Back, and fails unless the cursor comes back to
 * that row once the list has filled in again.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <file/file_path.h>
#include <boolean.h>
#include "../../../menu/menu_rows.h"
#include <string/stdstring.h>
#include <time/rtime.h>
#include <file/config_file.h>
#include <features/features_cpu.h>
#include <queues/task_queue.h>
#include "../../../tasks/tasks_internal.h"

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

static menu_rows_t *selection_buf(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   return menu_st->entries.list
      ? MENU_LIST_GET_SELECTION(menu_st->entries.list, 0) : NULL;
}

static bool list_loading(void)
{
   menu_rows_t *buf = selection_buf();
   size_t i;
   if (menu_dirwalk_pending() || menu_displaylist_filebrowser_pending()
         || menu_displaylist_staged_pending() || menu_dbinfo_load_in_progress(NULL)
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
   menu_rows_t *stack = MENU_LIST_GET(menu_st->entries.list, 0);
   menu_displaylist_filebrowser_deinit();
   menu_dirwalk_cancel();
   while (stack && stack->size > 1)
      menu_rows_pop(stack, NULL);
   task_queue_wait_timeout(NULL, NULL, 5000000);
}

static void bench_folder_as(const char *what, const char *dir)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   retro_time_t t;
   printf("opening %s\n", what);
   t = cpu_features_get_time_usec();
   generic_action_ok_displaylist_push(NULL, dir,
         MENU_ENUM_LABEL_FAVORITES_STR, FILE_TYPE_DIRECTORY, 0, 0,
         ACTION_OK_DL_CONTENT_LIST);
   menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(),
         config_get_ptr(), MENU_ACTION_NOOP, cpu_features_get_time_usec());
   drive(what, cpu_features_get_time_usec() - t);
   back_to_main();
}

static void bench_folder(const char *dir)
{
   bench_folder_as("folder", dir);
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

/* A .rdb of BENCH_ENTRIES named records, written as libretrodb does:
 * msgpack maps, a nil, then the metadata map. */
typedef struct { unsigned char *d; size_t len, cap; } bench_buf_t;
static void bench_put(bench_buf_t *b, const void *p, size_t n)
{
   if (b->len + n > b->cap)
   {
      size_t want = b->cap ? b->cap * 2 : 256;
      while (want < b->len + n)
         want *= 2;
      b->d   = (unsigned char*)realloc(b->d, want);
      b->cap = want;
   }
   memcpy(b->d + b->len, p, n);
   b->len += n;
}
static void bench_byte(bench_buf_t *b, unsigned char v) { bench_put(b, &v, 1); }
static void bench_str(bench_buf_t *b, const char *s)
{
   size_t n = strlen(s);
   if (n < 32)
      bench_byte(b, (unsigned char)(0xa0 | n));
   else
   {
      bench_byte(b, 0xd9);
      bench_byte(b, (unsigned char)n);
   }
   bench_put(b, s, n);
}
static int bench_write_rdb(const char *path)
{
   bench_buf_t body, meta;
   unsigned char hdr[16];
   unsigned long long off;
   unsigned i;
   FILE *f;
   memset(&body, 0, sizeof(body));
   memset(&meta, 0, sizeof(meta));
   for (i = 0; i < BENCH_ENTRIES; i++)
   {
      char name[64];
      unsigned k = (i * 2654435761u) % BENCH_ENTRIES;
      snprintf(name, sizeof(name), "Game Title %05u (USA)", k);
      bench_byte(&body, 0x81);
      bench_str(&body, "name");
      bench_str(&body, name);
   }
   bench_byte(&body, 0xc0);
   bench_byte(&meta, 0x81);
   bench_str(&meta, "count");
   bench_byte(&meta, 0xcd);
   bench_byte(&meta, (unsigned char)(BENCH_ENTRIES >> 8));
   bench_byte(&meta, (unsigned char)BENCH_ENTRIES);
   off = 16 + (unsigned long long)body.len;
   memcpy(hdr, "RARCHDB", 7);
   hdr[7] = 0;
   for (i = 0; i < 8; i++)
      hdr[8 + i] = (unsigned char)(off >> (56 - 8 * i));
   if (!(f = fopen(path, "wb")))
      return 0;
   fwrite(hdr, 1, sizeof(hdr), f);
   fwrite(body.d, 1, body.len, f);
   fwrite(meta.d, 1, meta.len, f);
   fclose(f);
   free(body.d);
   free(meta.d);
   return 1;
}

static void bench_database(const char *rdb_name)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *buf           = selection_buf();
   retro_time_t t;
   printf("opening database\n");
   menu_dbinfo_cache_free();
   /* The Database Manager row OK is pressed on. */
   menu_entries_append(buf, rdb_name,
         MENU_ENUM_LABEL_DATABASE_MANAGER_LIST_STR,
         MENU_ENUM_LABEL_DATABASE_MANAGER_LIST, FILE_TYPE_RDB, 0, 0, NULL);
   t = cpu_features_get_time_usec();
   generic_action_ok_displaylist_push(rdb_name, NULL,
         MENU_ENUM_LABEL_DATABASE_MANAGER_LIST_STR, 0, 0, 0,
         ACTION_OK_DL_DATABASE_MANAGER_LIST);
   menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(),
         config_get_ptr(), MENU_ACTION_NOOP, cpu_features_get_time_usec());
   drive("database", cpu_features_get_time_usec() - t);
   back_to_main();
}

static void check_frame(enum menu_action action)
{
   task_queue_check();
   menu_driver_iterate(menu_state_get_ptr(), disp_get_ptr(), anim_get_ptr(),
         config_get_ptr(), action, cpu_features_get_time_usec());
}

static void check_settle(void)
{
   unsigned n = 0;
   check_frame(MENU_ACTION_NOOP);
   while (list_loading() && n++ < 200000)
      check_frame(MENU_ACTION_NOOP);
   task_queue_wait_timeout(NULL, NULL, 200000);
   for (n = 0; n < 5; n++)
      check_frame(MENU_ACTION_NOOP);
}

static const char *check_path(size_t i)
{
   menu_rows_t *buf = selection_buf();
   if (!buf || i >= buf->size)
      return "";
   return buf->list[i].path ? buf->list[i].path : "";
}

/* OK on row @at of the open list, then Back: the cursor must come back
 * to the same row once the list has filled in again. */
static unsigned check_back_keeps_row(const char *what, size_t at)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *stack         = MENU_LIST_GET(menu_st->entries.list, 0);
   size_t depth;
   bool kept;
   char want[512];
   check_settle();
   depth = stack->size;
   if (!selection_buf() || selection_buf()->size <= at)
   {
      printf("FAIL %s: %u rows, not past %u\n", what,
            selection_buf() ? (unsigned)selection_buf()->size : 0,
            (unsigned)at);
      back_to_main();
      return 1;
   }
   menu_st->selection_ptr = at;
   if (menu_st->driver_ctx->navigation_set)
      menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
   strlcpy(want, check_path(at), sizeof(want));
   check_frame(MENU_ACTION_OK);
   check_settle();
   if (stack->size != depth + 1)
   {
      printf("FAIL %s: OK on row %u opened nothing\n", what, (unsigned)at);
      back_to_main();
      return 1;
   }
   check_frame(MENU_ACTION_CANCEL);
   check_settle();
   kept = menu_st->selection_ptr == at
      && string_is_equal(check_path(menu_st->selection_ptr), want);
   printf("%s %s: OK on row %u and Back came to row %u of %u\n",
         kept ? "pass" : "FAIL", what, (unsigned)at,
         (unsigned)menu_st->selection_ptr,
         selection_buf() ? (unsigned)selection_buf()->size : 0);
   back_to_main();
   return kept ? 0 : 1;
}

static void check_open_database(const char *rdb_name)
{
   menu_dbinfo_cache_free();
   menu_entries_append(selection_buf(), rdb_name,
         MENU_ENUM_LABEL_DATABASE_MANAGER_LIST_STR,
         MENU_ENUM_LABEL_DATABASE_MANAGER_LIST, FILE_TYPE_RDB, 0, 0, NULL);
   generic_action_ok_displaylist_push(rdb_name, NULL,
         MENU_ENUM_LABEL_DATABASE_MANAGER_LIST_STR, 0, 0, 0,
         ACTION_OK_DL_DATABASE_MANAGER_LIST);
   menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
}

/* A frame as the menu runs one: the work, then the rest of 1/60 s, so
 * the per-frame window opens again as it does at 60 Hz */
static void check_paced_frame(void)
{
   retro_time_t t = cpu_features_get_time_usec(), d;
   check_frame(MENU_ACTION_NOOP);
   if ((d = cpu_features_get_time_usec() - t) < 16667)
      usleep((useconds_t)(16667 - d));
}

/* The database view's load abandoned after each number of frames it
 * takes: in the read, the sort and the moves into order alike. Every
 * stop must leave each record freed once (run under valgrind or ASan
 * to see it), and the view must load whole after. */
static unsigned check_database_cancel(const char *rdb_name)
{
   unsigned frames = 0, k, i;
   size_t rows;
   /* The steps under the frame budget are the main thread's */
   bool threaded = task_queue_is_threaded();
   if (threaded)
      task_queue_unset_threaded();
   check_open_database(rdb_name);
   check_paced_frame();
   while (list_loading() && frames < 400)
   {
      check_paced_frame();
      frames++;
   }
   back_to_main();
   for (k = 0; k <= frames; k++)
   {
      check_open_database(rdb_name);
      for (i = 0; i <= k; i++)
         check_paced_frame();
      menu_dbinfo_cancel_task();
      back_to_main();
      for (i = 0; i < 4; i++)
         task_queue_check();
   }
   check_open_database(rdb_name);
   check_settle();
   rows = selection_buf() ? selection_buf()->size : 0;
   printf("%s database cancel: stopped after 0 to %u frames, then %u rows\n",
         rows == BENCH_ENTRIES ? "pass" : "FAIL", frames, (unsigned)rows);
   back_to_main();
   if (threaded)
      task_queue_set_threaded();
   return rows == BENCH_ENTRIES ? 0 : 1;
}

static unsigned check_lists(const char *folder, const char *lpl,
      const char *rdb_name, const char *archive)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   unsigned failures          = 0;
   generic_action_ok_displaylist_push(NULL, folder,
         MENU_ENUM_LABEL_FAVORITES_STR, FILE_TYPE_DIRECTORY, 0, 0,
         ACTION_OK_DL_CONTENT_LIST);
   failures += check_back_keeps_row("folder", 15000);
   generic_action_ok_displaylist_push(lpl, NULL,
         MENU_ENUM_LABEL_PLAYLIST_COLLECTION_ENTRY_STR,
         FILE_TYPE_PLAYLIST_COLLECTION, 0, 0,
         ACTION_OK_DL_PLAYLIST_COLLECTION);
   failures += check_back_keeps_row("playlist", 15000);
   menu_dbinfo_cache_free();
   menu_entries_append(selection_buf(), rdb_name,
         MENU_ENUM_LABEL_DATABASE_MANAGER_LIST_STR,
         MENU_ENUM_LABEL_DATABASE_MANAGER_LIST, FILE_TYPE_RDB, 0, 0, NULL);
   generic_action_ok_displaylist_push(rdb_name, NULL,
         MENU_ENUM_LABEL_DATABASE_MANAGER_LIST_STR, 0, 0, 0,
         ACTION_OK_DL_DATABASE_MANAGER_LIST);
   menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   failures += check_back_keeps_row("database", 15000);
   failures += check_database_cancel(rdb_name);
   if (archive)
   {
      generic_action_ok_displaylist_push(NULL, archive,
            MENU_ENUM_LABEL_FAVORITES_STR, FILE_TYPE_DIRECTORY, 0, 0,
            ACTION_OK_DL_CONTENT_LIST);
      failures += check_back_keeps_row("archive", 3000);
   }
   return failures;
}

int main(int argc, char *argv[])
{
   static char cfg_path[640], lpl[640], rdb[640];
   char dir[512], folder[600], name[700];
   char *rarch_argv[4];
   bool check              = argc > 1 && string_is_equal(argv[1], "--check");
   const char *menu_driver = check ? "rgui" : argc > 1 ? argv[1] : "rgui";
   const char *archive     = check ? (argc > 2 ? argv[2] : NULL)
                                   : (argc > 3 ? argv[3] : NULL);
   unsigned i, rounds = !check && argc > 2 ? (unsigned)atoi(argv[2]) : 3;
   unsigned failures       = 0;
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
   snprintf(rdb, sizeof(rdb), "%s/Bench.rdb", dir);
   bench_write_rdb(rdb);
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
         "playlist_directory = \"%s\"\n"
         "content_database_path = \"%s\"\n", menu_driver, dir, dir);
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

   if (check)
   {
      failures = check_lists(folder, lpl, "Bench.rdb", archive);
      rounds   = 0;
   }
   for (i = 0; i < rounds; i++)
   {
      bench_folder(folder);
      bench_playlist(lpl);
      bench_database("Bench.rdb");
      if (archive)
         bench_folder_as("archive", archive);
   }

   for (i = 0; i < BENCH_FILES; i++)
   {
      snprintf(name, sizeof(name), "%s/Game Title %05u (USA)%s", folder,
            i % 7 ? i : i - 1, i % 7 ? ".sfc" : ".zip");
      remove(name);
   }
   remove(lpl);
   remove(rdb);
   remove(cfg_path);
   rmdir(folder);
   rmdir(dir);
   if (check && failures)
      printf("%u failure(s)\n", failures);
   return failures ? 1 : 0;
}
