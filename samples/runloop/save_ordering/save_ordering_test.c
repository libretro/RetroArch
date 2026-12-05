/* Save items in the shipping frontend: load and unload order.
 *
 * Links the real retroarch.c and loads save_core, a core with two
 * frontend-owned items that logs every call it gets: each item is
 * filled and told before the first retro_run(), and written after
 * retro_unload_game() and before retro_deinit(). Further lanes cover
 * items a later SET moves, changes or drops, states and replays, the
 * search for a missing save, a missing save folder and what Save
 * Backups lists.
 *
 * Usage: save_ordering_test <run dir>
 * The run dir is created, and emptied again at the end. On Linux
 * nothing else is written: XDG_CONFIG_HOME, which holds the recovery
 * folder, points into it, and no playlist is written. No sound, MIDI
 * or input device is opened; a build without the test drivers skips. */


#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include <boolean.h>
#include <compat/strl.h>
#include <dynamic/dylib.h>
#include <encodings/crc32.h>
#include <features/features_cpu.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include <lists/dir_list.h>
#include <lists/string_list.h>
#include <queues/message_queue.h>
#include <queues/task_queue.h>
#include <streams/file_stream.h>
#if defined(HAVE_COMPRESSION)
#include <streams/rzip_stream.h>
#endif
#include <string/stdstring.h>
#include <time/rtime.h>
#include <vfs/vfs_implementation.h>
#include <retro_dirent.h>
#include <retro_timers.h>
#include <retro_atomic.h>
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif

#ifdef __MACH__
#include <TargetConditionals.h>
#endif

#include "../../../runloop.h"
#include "../../../retroarch.h"
#include "../../../save_backups.h"
#include "../../../save_find.h"
#include "../../../save_items.h"
#include "../../../command.h"
#include "../../../content.h"
#include "../../../core_session.h"
#include "../../../configuration.h"
#include "../../../defaults.h"
#include "../../../file_path_special.h"
#include "../../../paths.h"
#include "../../../playlist.h"
#include "../../../frontend/frontend_driver.h"
#ifdef HAVE_GFX_WIDGETS
#include "../../../gfx/gfx_widgets.h"
#endif
#include "../../../input/input_driver.h"
#include "../../../record/record_driver.h"
#include "../../../tasks/task_content.h"
#include "../../../tasks/tasks_internal.h"
#include "../../../verbosity.h"
#ifdef HAVE_NETWORKING
#include "../../../network/netplay/netplay.h"
#endif

#if defined(_WIN32)
#define CORE_NAME "save_core.dll"
#elif defined(__APPLE__)
#define CORE_NAME "save_core.dylib"
#else
#define CORE_NAME "save_core.so"
#endif

#define SRM_SIZE 48
#define EEP_SIZE 8
#define CARD_SIZE 16
#define CARDS 3
/* The save RAM of an old core: no item adds to it */
#define OLD_SRM_SIZE 32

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


typedef const char *(*core_log_t)(void);
typedef unsigned char *(*core_wram_t)(void);
typedef void (*core_late_t)(unsigned frames, const char *path,
      int after_rollback);
typedef unsigned (*core_count_t)(void);
typedef void (*core_again_t)(void);
typedef void (*core_busy_t)(int on);
typedef void (*core_fps_t)(double rate);
typedef void (*core_version_t)(const char *version);

static core_log_t   core_log;
static core_wram_t  core_wram;
static core_wram_t  core_card;
static core_wram_t  core_eep;
static core_late_t  core_late;
static core_count_t core_unserializes;
static core_again_t core_again;
static core_busy_t  core_busy;
static core_count_t core_asks;
static core_count_t core_eep_ready;
static core_again_t core_snap_arm;
static core_fps_t   core_fps;
static core_busy_t  core_state_pad;
static core_version_t core_version;
static core_busy_t  core_boot_type;
static size_t log_mark;
/* The late lane's files: first card, moved card, run-ahead. */
static char cards[CARDS][PATH_MAX_LENGTH];
static unsigned char card_bytes[CARDS][CARD_SIZE];
static unsigned char changed[CARD_SIZE];
static char dir[PATH_MAX_LENGTH];
static char core_path[PATH_MAX_LENGTH];
static char a_srm[PATH_MAX_LENGTH];
static char a_eep[PATH_MAX_LENGTH];
static char b_srm[PATH_MAX_LENGTH];
static char b_eep[PATH_MAX_LENGTH];
static unsigned char pattern[SRM_SIZE];

static bool content_running(void)
{
   return (content_get_flags() & CONTENT_ST_FLAG_IS_INITED)
      && runloop_state_get_ptr()->current_core_type != CORE_TYPE_DUMMY;
}

static bool switched(void)
{
   return !runloop_state_get_ptr()->content_switching
      && content_running()
      && strstr(core_log(), "load b.bin");
}

static bool b_ran(void)
{
   return strstr(core_log() + log_mark, "run\n") != NULL;
}

static bool registered(void)
{
   return strstr(core_log() + log_mark, "run after\n") != NULL;
}

static bool closed(void)
{
   return !content_running() && !runloop_state_get_ptr()->content_switching;
}

static void iterate_once(void)
{
   runloop_iterate();
   task_queue_check();
}

/* Discovery holds the content's saves, or they load at the next pass */
static bool saves_pending(void)
{
   uint8_t hold = runloop_state_get_ptr()->save_load_hold;
   return (hold & SAVE_LOAD_HOLD_DISCOVERY) || hold == SAVE_LOAD_HOLD_PENDING;
}

/* Passes of the frontend's main loop, until @done or 600 of them; and
 * on while saves_pending(), 10 s at most: discovery's task runs when
 * its thread is scheduled, not within a count of passes. */
static void run_until(bool (*done)(void))
{
   unsigned i       = 0;
   retro_time_t end = cpu_features_get_time_usec() + 10000000;
   for (;;)
   {
      if (saves_pending())
      {
         if (cpu_features_get_time_usec() >= end)
            break;
      }
      else if ((done && done()) || i++ >= 600)
         break;
      iterate_once();
   }
}

/* As run_until(), for up to @ms */
static void run_until_ms(bool (*done)(void), unsigned ms)
{
   retro_time_t end = cpu_features_get_time_usec() + (retro_time_t)ms * 1000;
   while (!done() && cpu_features_get_time_usec() < end)
      iterate_once();
}

static bool file_holds(const char *path, const unsigned char *data,
      size_t len)
{
   bool same;
   void *buf = NULL;
   int64_t n = 0;
   if (!filestream_read_file(path, &buf, &n))
      return false;
   same = n == (int64_t)len && !memcmp(buf, data, len);
   free(buf);
   return same;
}


static char ra_log[PATH_MAX_LENGTH];
static char idle_bin[PATH_MAX_LENGTH];
/* The frontend's log and the core's when the lane's content started. */
static size_t ra_log_mark;
static size_t lane_mark;
#ifdef HAVE_CLOUDSYNC
/* held: the next load finds a sync in flight. */
static bool sync_running;

bool __real_task_cloud_sync_in_progress(void);
bool __wrap_task_cloud_sync_in_progress(void)
{
   return sync_running || __real_task_cloud_sync_in_progress();
}
#endif

/* -Wl,--wrap=runloop_msg_queue_push (build.sh): MSG_SAVE_OTHER_CONTENT
 * notices shown. Not in the log when a frame frees the writer that
 * raised one. */
static retro_atomic_int_t other_told = RETRO_ATOMIC_INT_INITIALIZER(0);

void __real_runloop_msg_queue_push(const char *msg, size_t len,
      unsigned prio, unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category);
void __wrap_runloop_msg_queue_push(const char *msg, size_t len,
      unsigned prio, unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   /* "%s was written ...", the name first */
   if (msg && string_ends_with(msg,
            msg_hash_to_str(MSG_SAVE_OTHER_CONTENT) + 2))
      retro_atomic_fetch_add_int(&other_told, 1);
   __real_runloop_msg_queue_push(msg, len, prio, duration, flush, title,
         icon, category);
}

/* typelost_clock: a save clock_arm() names, its recovery folders.
 * Each is written once, before clock_state names it: a worker's time()
 * may still read an older one. */
struct clock_lane
{
   char dirs[2][PATH_MAX_LENGTH];
   char base[64];
   unsigned step;
   time_t t0;
};
static struct clock_lane clock_lanes[8];
static unsigned clock_used;
/* 0: the real clock; 1 + 2 * lane: its t0; one more: a second later */
static retro_atomic_int_t clock_state;

/* @l's recovery files holding the @len bytes of @data (any, when
 * NULL); with @del, deleted. No time(): its wrap calls this. */
static unsigned clock_files(const struct clock_lane *l,
      const unsigned char *data, size_t len, bool del)
{
   unsigned i;
   unsigned n = 0;
   for (i = 0; i < 2; i++)
   {
      size_t k;
      struct dir_listing *list = *l->dirs[i]
         ? dir_paths_new(l->dirs[i], NULL, false, true, false, false)
         : NULL;
      for (k = 0; list && k < list->size; k++)
      {
         const char *p    = list->entries[k].name;
         const char *name = path_basename(p);
         if (     strncmp(name, l->base, strlen(l->base))
               || !strstr(name, " - unsaved.")
               || string_ends_with(name, ".tmp")
               || (data && !file_holds(p, data, len)))
            continue;
         n++;
         if (del)
            filestream_delete(p);
      }
      if (list)
         dir_listing_free(list);
   }
   return n;
}

/* With @step, time() stands 10 s into a 30 s bucket, then a second on
 * once @step recovery files of @path (content @name) exist; else the
 * real clock. The lane, or NULL. */
static const struct clock_lane *clock_arm(const char *path,
      const char *name, unsigned step)
{
   time_t now;
   struct clock_lane *l;
   retro_atomic_store_release_int(&clock_state, 0);
   if (     !step
         || clock_used >= sizeof(clock_lanes) / sizeof(clock_lanes[0]))
      return NULL;
   l   = &clock_lanes[clock_used];
   now = time(NULL);
   if (!save_backups_place_dir(l->dirs[0], PATH_MAX_LENGTH, path,
            SAVE_BACKUPS_PLACE_CONFIG, false))
      *l->dirs[0] = '\0';
   if (!save_backups_place_dir(l->dirs[1], PATH_MAX_LENGTH, path,
            SAVE_BACKUPS_PLACE_APP_DATA, false))
      *l->dirs[1] = '\0';
   snprintf(l->base, sizeof(l->base), "%s - ", name);
   l->step = step;
   l->t0   = now - now % 30 + 10;
   retro_atomic_store_release_int(&clock_state, 1 + 2 * (int)clock_used++);
   return l;
}

time_t __real_time(time_t *t);
time_t __wrap_time(time_t *t)
{
   time_t v;
   const struct clock_lane *l;
   int state = retro_atomic_load_acquire_int(&clock_state);
   if (!state)
      return __real_time(t);
   l = &clock_lanes[(state - 1) / 2];
   if (     (state - 1) % 2 == 0
         && clock_files(l, NULL, 0, false) >= l->step
         && retro_atomic_cas_int(&clock_state, state, state + 1))
      state++;
   v = l->t0 + (state - 1) % 2;
   if (t)
      *t = v;
   return v;
}

static bool mode_ran(void)
{
   return !runloop_state_get_ptr()->content_switching
      && content_running()
      && strstr(core_log() + log_mark, "run\n") != NULL;
}


static unsigned copies_holding(const char *folder, const char *path,
      enum save_backup_reason reason, const unsigned char *data,
      size_t len);

/* copies_holding() once @n are there, 10 s at most: an unsynced save's
 * item copies are made by copy jobs. */
static unsigned copies_holding_wait(const char *folder, const char *path,
      enum save_backup_reason reason, const unsigned char *data,
      size_t len, unsigned n)
{
   unsigned i;
   unsigned got = 0;
   for (i = 0; i < 10000; i++)
   {
      if ((got = copies_holding(folder, path, reason, data, len)) >= n)
         break;
      retro_sleep(1);
   }
   return got;
}

/* file_holds() once it does, 10 s at most: an unsynced save owing a
 * copy is written by its copy job. */
static void file_holds_wait(const char *path, const unsigned char *data,
      size_t len)
{
   unsigned i;
   for (i = 0; i < 10000 && !file_holds(path, data, len); i++)
      retro_sleep(1);
}

/* SAVE_FILES until @path holds @data, 10 s at most: a save refused
 * while the file's copy job still writes is handed again by the next. */
static void save_files_wait(const char *path, const unsigned char *data,
      size_t len)
{
   unsigned i;
   for (i = 0; i < 10000; i++)
   {
      command_event(CMD_EVENT_SAVE_FILES, NULL);
      if (file_holds(path, data, len))
         break;
      retro_sleep(1);
   }
}

/* Copies of @path in @folder for @reason, or with
 * SAVE_BACKUP_REASON_LAST for any reason but "unsaved", holding @data
 * when it is not NULL. */
static unsigned copies_holding(const char *folder, const char *path,
      enum save_backup_reason reason, const unsigned char *data,
      size_t len)
{
   size_t i;
   unsigned n               = 0;
   const char *base         = path_basename(path);
   const char *ext          = path_get_extension(path);
   size_t game_len          = strlen(base) - (*ext ? strlen(ext) + 1 : 0);
   struct dir_listing *list = dir_paths_new(folder, NULL, false, true,
         false, false);
   for (i = 0; list && i < list->size; i++)
   {
      struct save_backup_name name;
      const char *file = path_basename(list->entries[i].name);
      if (     save_backups_parse(file, &name)
            && name.game_len == game_len
            && !strncmp(file, base, game_len)
            && string_is_equal(path_get_extension(file), ext)
            && (reason == SAVE_BACKUP_REASON_LAST
               ? name.reason != SAVE_BACKUP_UNSAVED
               : name.reason == reason)
            && (!data || file_holds(list->entries[i].name, data, len)))
         n++;
   }
   dir_listing_free(list);
   return n;
}

static unsigned copies_in(const char *folder, const char *path,
      enum save_backup_reason reason)
{
   return copies_holding(folder, path, reason, NULL, 0);
}

/* A copy of @path for @reason in its copy folder holds @data. */
static bool copied(const char *path, enum save_backup_reason reason,
      const unsigned char *data, size_t len)
{
   char p[PATH_MAX_LENGTH];
   return save_backups_dir(p, sizeof(p), path)
      && copies_holding(p, path, reason, data, len) == 1;
}

/* Empties and removes @folder. */
static void folder_clear(const char *folder)
{
   size_t i;
   struct dir_listing *list = dir_paths_new(folder, NULL, false, true,
         false, false);
   for (i = 0; list && i < list->size; i++)
      filestream_delete(list->entries[i].name);
   dir_listing_free(list);
   path_rmdir(folder);
}

/* folder_clear() of @folder and of every folder under it: the records
 * folder too. */
static void tree_clear(const char *folder)
{
   size_t i;
   struct dir_listing *list = dir_paths_new(folder, NULL, true, true,
         false, false);
   for (i = 0; list && i < list->size; i++)
      if (path_is_directory(list->entries[i].name))
         tree_clear(list->entries[i].name);
   dir_listing_free(list);
   folder_clear(folder);
}

/* @path's copies for @reason in its copy folder (saves/backups/<rel>),
 * and its recovery files in the three places they go: beside the
 * copies, <config>/recovery and <app data>/recovery. */
static bool lane_files(const char *path, enum save_backup_reason reason,
      unsigned copies, unsigned recovered)
{
   char p[PATH_MAX_LENGTH];
   unsigned n = 0;
   if (     !save_backups_dir(p, sizeof(p), path)
         || copies_in(p, path, reason) != copies)
      return false;
   n += copies_in(p, path, SAVE_BACKUP_UNSAVED);
   if (save_backups_place_dir(p, sizeof(p), path,
            SAVE_BACKUPS_PLACE_CONFIG, false))
      n += copies_in(p, path, SAVE_BACKUP_UNSAVED);
   if (save_backups_place_dir(p, sizeof(p), path,
            SAVE_BACKUPS_PLACE_APP_DATA, false))
      n += copies_in(p, path, SAVE_BACKUP_UNSAVED);
   return n == recovered;
}

/* <dir>/<name>.<ext> */
static void lane_file(char *s, const char *name, const char *ext)
{
   char base[64];
   snprintf(base, sizeof(base), "%s.%s", name, ext);
   fill_pathname_join(s, dir, base, PATH_MAX_LENGTH);
}

/* Switches to content @bin, whose own save files are now read, and
 * runs it once. */
static void switch_to(const char *bin)
{
   content_ctx_info_t info;
   memset(&info, 0, sizeof(info));
   log_mark = strlen(core_log());
   /* A close leaves no core. */
   path_set(RARCH_PATH_CORE, core_path);
   CHECK(task_push_load_content_with_core(bin, &info, CORE_TYPE_PLAIN,
            NULL, NULL), "%s did not start", bin);
   run_until(mode_ran);
}

/* As switch_to(), from the companion UI with the entry's @crc */
static void switch_to_ui(const char *bin, const char *crc)
{
   content_ctx_info_t info;
   memset(&info, 0, sizeof(info));
   log_mark = strlen(core_log());
   CHECK(task_push_load_content_with_new_core_from_companion_ui(core_path,
            bin, NULL, NULL, crc, &info, NULL, NULL),
         "%s did not start", bin);
   run_until(mode_ran);
}

/* Notes where the frontend's log ends, for log_count(). */
static void ra_log_start(void)
{
   void *buf   = NULL;
   int64_t len = 0;
   ra_log_mark = 0;
   if (filestream_read_file(ra_log, &buf, &len))
      ra_log_mark = (size_t)len;
   free(buf);
}

/* Occurrences of @needle in the frontend's log since the lane began. */
static unsigned log_count(const char *needle)
{
   unsigned n = 0;
   void *buf  = NULL;
   int64_t len;
   const char *at;
   if (     !filestream_read_file(ra_log, &buf, &len)
         || (size_t)len < ra_log_mark)
   {
      free(buf);
      return 0;
   }
   for (at = (const char*)buf + ra_log_mark; (at = strstr(at, needle));
         at++)
      n++;
   free(buf);
   return n;
}

/* <name>.bin, written as @bin, in its mode and run. */
static void mode_start(const char *name, char *bin)
{
   char text[32];
   lane_file(bin, name, "bin");
   snprintf(text, sizeof(text), "mode:%s", name);
   filestream_write_file(bin, text, strlen(text));
   ra_log_start();
   switch_to(bin);
   lane_mark = log_mark;
   CHECK(mode_ran(), "%s did not run", name);
}

/* @srm's record as save_core at @version wrote it, in @rec */
static bool record_plant(const char *srm, const char *version, char *rec)
{
   struct save_record r;
   memset(&r, 0, sizeof(r));
   r.save          = (char*)srm;
   r.core_name     = (char*)"save_core";
   r.core_version  = (char*)version;
   r.content_size  = -1;
   r.type_size     = -1;
   r.type_cut_size = -1;
   return    save_backups_record_path(rec, PATH_MAX_LENGTH, srm)
          && save_backups_record_write(rec, &r, NULL, false);
}

/* A save this core version wrote: with its record, so its first write
 * owes no core-changed copy. */
static void save_plant(const char *path, const void *data, size_t len)
{
   char rec[PATH_MAX_LENGTH];
   filestream_write_file(path, data, len);
   CHECK(record_plant(path, "1", rec), "%s: no record", path);
}

/* <name>.bin in its mode, run, then closed by switching to idle. */
static void mode_lane(const char *name)
{
   static char bin[PATH_MAX_LENGTH];
   mode_start(name, bin);
   /* A game write the close must keep. */
   core_wram()[2] = 0x77;
   switch_to(idle_bin);
   filestream_delete(bin);
}

static void lane_load(void)
{
   char want[256];
   unsigned i, sum = 0;
   unsigned before = failures;
   for (i = 0; i < SRM_SIZE; i++)
      sum += pattern[i];
   snprintf(want, sizeof(want),
         "load a.bin\nloaded 0 %u\nloaded 1 0\nrun\n", sum);
   run_until(NULL);
   CHECK(content_running(), "the content did not load");
   CHECK(!strcmp(core_log(), want), "load order:\n%s\nwanted:\n%s",
         core_log(), want);
   printf("[%s] load\n", failures == before ? "ok" : "FAIL");
}

static void lane_switch(const char *b_bin)
{
   content_ctx_info_t info;
   unsigned char want[SRM_SIZE];
   unsigned before = failures;
   const char *at  = NULL;

   /* The game writes; with autosave off only the close persists it. */
   core_wram()[1] = 0x77;
   memcpy(want, pattern, sizeof(want));
   want[0] = 0x5a;
   want[1] = 0x77;

   memset(&info, 0, sizeof(info));
   CHECK(task_push_load_content_with_core(b_bin, &info, CORE_TYPE_PLAIN,
            NULL, NULL), "the switch did not start");
   run_until(switched);
   CHECK(switched(), "the second content did not load");

   at = strstr(core_log(), "run\n");
   CHECK(at && !strncmp(at, "run\nunload\ndeinit\nload b.bin\ncheck 5a\n"
            "loaded 0 0\nloaded 1 0\n", 58),
         "switch order:\n%s", core_log());
   CHECK(file_holds(a_srm, want, sizeof(want)),
         "the first content's save does not hold its last bytes");
   /* eep changed only inside retro_unload_game(), unflagged. */
   CHECK(!path_is_valid(a_eep), "the unload's change to eep was written");
   printf("[%s] switch\n", failures == before ? "ok" : "FAIL");
}

/* The core registers "card" at cards[c] mid-game. */
static void late_register(const char *name, unsigned c, int after_rollback)
{
   char want[96];
   unsigned i, sum = 0;
   unsigned before = failures;
   for (i = 0; i < CARD_SIZE; i++)
      sum += card_bytes[c][i];
   snprintf(want, sizeof(want),
         "register card\nloaded 2 %u\nrun after\n", sum);
   log_mark = strlen(core_log());
   core_late(3, cards[c], after_rollback);
   run_until(registered);
   CHECK(!strcmp(core_log() + log_mark, want), "%s order:\n%s\nwanted:\n%s",
         name, core_log() + log_mark, want);
   CHECK(!memcmp(core_card(), card_bytes[c], CARD_SIZE),
         "%s: the buffer does not hold the file", name);
   CHECK(!strstr(core_log(), "loaded in set"),
         "%s: loaded() came inside SET_SAVE_INTERFACE", name);
   CHECK(file_holds(cards[c], card_bytes[c], CARD_SIZE),
         "%s: the registration changed the file", name);
   printf("[%s] late: %s\n", failures == before ? "ok" : "FAIL", name);
}

/* An item the core registers mid-game, its file already on disk, is
 * filled from that file and told once, outside the registering call and
 * before the next shown retro_run(). With run-ahead on, its own frames
 * may make the registration. */
static void lane_late(void)
{
   settings_t *settings = config_get_ptr();
   unsigned before;

   /* The switch may have left the Quick Menu up; the second content's
    * first frames run before the lane starts. */
   log_mark = strlen(core_log());
   retroarch_menu_running_finished(false);
   run_until(b_ran);

   late_register("new item", 0, 0);
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   CHECK(file_holds(cards[0], card_bytes[0], CARD_SIZE),
         "SAVE_FILES changed a file the core never wrote");

   late_register("moved to another file", 1, 0);

   /* The game writes: the next SAVE_FILES carries it to the file. */
   before = failures;
   core_card()[0] ^= 0xff;
   memcpy(changed, core_card(), CARD_SIZE);
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   CHECK(file_holds(cards[1], changed, CARD_SIZE),
         "a change after the fill did not reach the file");
   printf("[%s] late: a change reaches the file\n",
         failures == before ? "ok" : "FAIL");

   before = core_unserializes();
   settings->bools.run_ahead_enabled            = true;
   settings->uints.run_ahead_frames             = 1;
   settings->bools.run_ahead_secondary_instance = false;
   late_register("run-ahead", 2, 1);
   CHECK(core_unserializes() > before, "run-ahead did not run");
   settings->bools.run_ahead_enabled            = false;
}

static void lane_close(void)
{
   unsigned char want[SRM_SIZE];
   unsigned before = failures;
   const char *log;
   size_t len;

   memset(want, 0, sizeof(want));
   want[0] = 0x5a;
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   run_until(closed);
   CHECK(closed(), "the content did not close");
   log = core_log();
   len = strlen(log);
   CHECK(len >= 14 && !strcmp(log + len - 14, "unload\ndeinit\n"),
         "close order:\n%s", log);
   /* 0x5a from the unload; 0xee would be retro_deinit's. */
   CHECK(file_holds(b_srm, want, sizeof(want)),
         "the close did not write what the unload left");
   CHECK(!path_is_valid(b_eep), "the unload's change to eep was written");
   /* The final write left the cards as their last SAVE_FILES did. */
   CHECK(file_holds(cards[0], card_bytes[0], CARD_SIZE)
         && file_holds(cards[2], card_bytes[2], CARD_SIZE),
         "the close changed a card the core never wrote");
   CHECK(file_holds(cards[1], changed, CARD_SIZE),
         "the close lost the change to the moved card");
   printf("[%s] close\n", failures == before ? "ok" : "FAIL");
}


/* The srm item's buffer is freed by retro_unload_game(): the close
 * writes the image just before it, not what the unload left there. */
static void lane_free(void)
{
   static char bin[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   char eep[PATH_MAX_LENGTH];
   unsigned char want[SRM_SIZE];
   unsigned before = failures;

   lane_file(srm, "free", "srm");
   lane_file(eep, "free", "eep");
   mode_start("free", bin);
   core_wram()[2] = 0x77;
   memset(want, 0, sizeof(want));
   want[2] = 0x77;
   switch_to(idle_bin);
   CHECK(strstr(core_log() + log_mark, "load idle.bin") != NULL,
         "free: idle did not load");
   CHECK(file_holds(srm, want, sizeof(want)),
         "free: not the image before the unload");
   CHECK(!path_is_valid(eep), "free: the unload's change to eep was written");
   CHECK(lane_files(srm, SAVE_BACKUP_REASON_LAST, 0, 0), "free: files");
   filestream_delete(bin);
   filestream_delete(srm);
   printf("[%s] free\n", failures == before ? "ok" : "FAIL");
}

/* SETs inside retro_unload_game() drop srm's UNLOAD_WRITES and flag
 * eep, then drop srm before a last write to it: srm is written after
 * the unload, eep from its image before it, unchanged, so no file. */
static void lane_frozen(void)
{
   static char bin[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   char eep[PATH_MAX_LENGTH];
   unsigned char want[SRM_SIZE];
   unsigned before = failures;

   lane_file(srm, "frozen", "srm");
   lane_file(eep, "frozen", "eep");
   mode_start("frozen", bin);
   core_wram()[2] = 0x77;
   memset(want, 0, sizeof(want));
   want[0] = 0x5a;
   want[1] = 0x6b;
   want[2] = 0x77;
   switch_to(idle_bin);
   CHECK(file_holds(srm, want, sizeof(want)),
         "frozen: srm not taken after the unload");
   CHECK(!path_is_valid(eep), "frozen: eep's unload change written");
   CHECK(!log_count("Unsaved progress"), "frozen: a recovery file");
   filestream_delete(bin);
   filestream_delete(srm);
   printf("[%s] frozen\n", failures == before ? "ok" : "FAIL");
}

/* The close's image: @from, with idle's unload 0x5a and the game's
 * 0x77. */
static void after_close(unsigned char *want, const unsigned char *from)
{
   memcpy(want, from, SRM_SIZE);
   want[0] = 0x5a;
   want[2] = 0x77;
}

static void lane_layout(void)
{
   static char a[PATH_MAX_LENGTH];
   static char b[PATH_MAX_LENGTH];
   static char c[PATH_MAX_LENGTH];
   unsigned char want[SRM_SIZE + 16];
   unsigned char conv[SRM_SIZE];
   unsigned char longer[SRM_SIZE + 16];
   unsigned before;
   int64_t t;

   memset(conv, 0, sizeof(conv));
   memset(conv, 0x33, 32);
   memcpy(longer, pattern, SRM_SIZE);
   memset(longer + SRM_SIZE, 0xab, 16);

   /* An old-layout file converts; the new file comes at the close and
    * the old one stays; the conversion is logged once. */
   before = failures;
   lane_file(a, "convert", "old");
   lane_file(b, "convert", "srm");
   filestream_write_file(a, pattern, SRM_SIZE);
   mode_lane("convert");
   CHECK(strstr(core_log() + lane_mark, "legacy 0 48 taken\nloaded 0 1632\n"),
         "convert:\n%s", core_log() + lane_mark);
   after_close(want, conv);
   CHECK(file_holds(b, want, SRM_SIZE), "convert: the new file");
   CHECK(file_holds(a, pattern, SRM_SIZE), "convert: the old file changed");
   CHECK(log_count("Converted \"") == 1, "convert: not logged once");
   CHECK(lane_files(b, SAVE_BACKUP_REASON_LAST, 0, 0), "convert: files");
   filestream_delete(a);
   filestream_delete(b);
   printf("[%s] convert\n", failures == before ? "ok" : "FAIL");

   /* The first name refused, the second taken; then every name
    * refused: the item as the core left it, still told, warned once. */
   before = failures;
   lane_file(a, "refuse", "old");
   lane_file(b, "refuse", "older");
   lane_file(c, "refuse", "srm");
   filestream_write_file(a, pattern, SRM_SIZE);
   filestream_write_file(b, pattern, SRM_SIZE);
   mode_lane("refuse");
   CHECK(strstr(core_log() + lane_mark, "legacy 0 48 refused\n"
            "legacy 1 48 taken\nloaded 0 1632\n"),
         "refuse:\n%s", core_log() + lane_mark);
   CHECK(lane_files(c, SAVE_BACKUP_REASON_LAST, 0, 0), "refuse: files");
   filestream_delete(a);
   filestream_delete(b);
   filestream_delete(c);
   lane_file(a, "refuseall", "old");
   lane_file(b, "refuseall", "older");
   lane_file(c, "refuseall", "srm");
   filestream_write_file(a, pattern, SRM_SIZE);
   filestream_write_file(b, pattern, SRM_SIZE);
   mode_lane("refuseall");
   CHECK(strstr(core_log() + lane_mark, "legacy 0 48 refused\n"
            "legacy 1 48 refused\nloaded 0 0\n"),
         "refuseall:\n%s", core_log() + lane_mark);
   CHECK(log_count("could not convert") == 1, "refuseall: not warned once");
   CHECK(lane_files(c, SAVE_BACKUP_REASON_LAST, 0, 0), "refuseall: files");
   CHECK(file_holds(a, pattern, SRM_SIZE) && file_holds(b, pattern,
            SRM_SIZE), "refuseall: an old file changed");
   filestream_delete(a);
   filestream_delete(b);
   filestream_delete(c);
   printf("[%s] refuse\n", failures == before ? "ok" : "FAIL");

   /* Registered again from inside legacy_load() and loaded(): filled
    * and told once. */
   before = failures;
   lane_file(a, "reregister", "old");
   lane_file(c, "reregister", "srm");
   filestream_write_file(a, pattern, SRM_SIZE);
   mode_lane("reregister");
   CHECK(strstr(core_log() + lane_mark, "legacy 0 48 taken\nloaded 0 1632\n"
            "loaded 1 0\nrun\n"), "reregister:\n%s", core_log() + lane_mark);
   CHECK(lane_files(c, SAVE_BACKUP_REASON_LAST, 0, 0), "reregister: files");
   filestream_delete(a);
   filestream_delete(c);
   printf("[%s] reregister\n", failures == before ? "ok" : "FAIL");

   /* An earlier name newer than the own file: warned once. */
   before = failures;
   lane_file(a, "fork", "old");
   lane_file(b, "fork", "srm");
   filestream_write_file(b, pattern, SRM_SIZE);
   filestream_write_file(a, conv, SRM_SIZE);
   if (path_get_mtime(b, &t))
      path_set_mtime(a, t + 100);
   mode_lane("fork");
   CHECK(!strstr(core_log() + lane_mark, "legacy "), "fork: an old name read");
   CHECK(log_count("has newer progress") == 1, "fork: not warned once");
   filestream_delete(a);
   filestream_delete(b);
   printf("[%s] fork\n", failures == before ? "ok" : "FAIL");

   /* The bytes past the item survive a game write and the close. */
   before = failures;
   lane_file(b, "tail", "srm");
   save_plant(b, longer, sizeof(longer));
   mode_lane("tail");
   after_close(want, pattern);
   memset(want + SRM_SIZE, 0xab, 16);
   CHECK(file_holds(b, want, sizeof(want)), "tail: the end was lost");
   CHECK(lane_files(b, SAVE_BACKUP_REASON_LAST, 0, 0), "tail: files");
   filestream_delete(b);
   printf("[%s] tail\n", failures == before ? "ok" : "FAIL");

   /* EXACT_SIZE: cut at the close, its copy kept first, logged once. */
   before = failures;
   lane_file(b, "exact", "srm");
   filestream_write_file(b, longer, sizeof(longer));
   mode_lane("exact");
   after_close(want, pattern);
   CHECK(file_holds(b, want, SRM_SIZE), "exact: not cut");
   CHECK(copied(b, SAVE_BACKUP_CUT, longer, sizeof(longer)), "exact: no copy");
   CHECK(log_count("(cut) before writing it") == 1,
         "exact: the copy not logged once");
   CHECK(lane_files(b, SAVE_BACKUP_CUT, 1, 0)
         && lane_files(b, SAVE_BACKUP_REASON_LAST, 1, 0), "exact: files");
   filestream_delete(b);
   printf("[%s] exact\n", failures == before ? "ok" : "FAIL");

   /* An old core: its 32 bytes written as today (before the unload),
    * the 48 kept, warned once. */
   before = failures;
   lane_file(b, "oldcore", "srm");
   filestream_write_file(b, pattern, SRM_SIZE);
   mode_lane("oldcore");
   memcpy(want, pattern, 32);
   want[2] = 0x77;
   CHECK(file_holds(b, want, 32), "oldcore: not today's .srm");
   CHECK(copied(b, SAVE_BACKUP_CUT, pattern, SRM_SIZE), "oldcore: no copy");
   CHECK(log_count("longer than this core's save memory") == 1,
         "oldcore: not warned once");
   CHECK(lane_files(b, SAVE_BACKUP_REASON_LAST, 1, 0), "oldcore: files");
   filestream_delete(b);
   printf("[%s] oldcore\n", failures == before ? "ok" : "FAIL");

   /* Two writers for one file, twice: the newcomer is left out both
    * times, logged and told once; the item that held the file keeps
    * saving it. */
   before = failures;
   lane_file(b, "conflict", "srm");
   mode_lane("conflict");
   CHECK(!strstr(core_log() + lane_mark, "registration refused"),
         "conflict:\n%s", core_log() + lane_mark);
   CHECK(log_count("Item left out; it is not saved.") == 1,
         "conflict: not logged once");
   CHECK(log_count("could not be set up and is not being saved. "
            "Details are in the log.") == 1, "conflict: not told once");
   CHECK(path_is_valid(b), "conflict: the kept item not saved");
   filestream_delete(b);
   printf("[%s] conflict\n", failures == before ? "ok" : "FAIL");

   /* An item with no file is left out: the core reads why through
    * get_issues, the log names it once, the notice shows once with the
    * log hint, and the other item still saves. */
   before = failures;
   lane_file(b, "issues", "srm");
   mode_lane("issues");
   CHECK(strstr(core_log() + lane_mark, "issue 1 22 1\n") != NULL,
         "issues: get_issues:\n%s", core_log() + lane_mark);
   CHECK(log_count("save item 1 \"eep\": path = NULL: under ROOT_FRONTEND "
            "it is the extension. See libretro.h, retro_save_item::path. "
            "Item left out; it is not saved.") == 1,
         "issues: not logged once");
   CHECK(log_count("The core's save \"eep\" could not be set up and is "
            "not being saved. Details are in the log.") == 1,
         "issues: not told once");
   CHECK(path_is_valid(b), "issues: the other item not saved");
   filestream_delete(b);
   printf("[%s] issues\n", failures == before ? "ok" : "FAIL");

   /* A SET with no GET before it: logged once, and registered. */
   before = failures;
   lane_file(b, "noget", "srm");
   mode_lane("noget");
   CHECK(log_count("SET_SAVE_INTERFACE came before "
            "GET_SAVE_FRONTEND_INTERFACE") == 1, "noget: not logged once");
   CHECK(path_is_valid(b), "noget: not saved");
   filestream_delete(b);
   printf("[%s] noget\n", failures == before ? "ok" : "FAIL");
}

/* A SET from inside retro_get_memory_size() or _data(), asked at the
 * load: refused, with the reason in get_issues and the log; the set
 * registered before stays and is saved. */
static void lane_set_in_memory(void)
{
   static const char *const modes[] = { "asksize", "askdata" };
   static const char *const calls[] = {
      "made from inside the core's retro_get_memory_size(), while the "
         "current set is in use",
      "made from inside the core's retro_get_memory_data(), while the "
         "current set is in use" };
   unsigned i;
   for (i = 0; i < 2; i++)
   {
      char b[PATH_MAX_LENGTH];
      char want[96];
      unsigned before = failures;
      lane_file(b, modes[i], "srm");
      mode_lane(modes[i]);
      snprintf(want, sizeof(want), "%s\nregistration refused\nissue %u %u %u\n",
            modes[i], RETRO_SAVE_ISSUE_NO_ITEM, RETRO_SAVE_FIELD_NONE,
            RETRO_SAVE_VERDICT_REFUSED);
      CHECK(strstr(core_log() + lane_mark, want) != NULL,
            "%s: not refused:\n%s", modes[i], core_log() + lane_mark);
      CHECK(log_count(calls[i]) == 1, "%s: not logged once", modes[i]);
      CHECK(path_is_valid(b), "%s: the set before it not saved", modes[i]);
      filestream_delete(b);
      printf("[%s] %s\n", failures == before ? "ok" : "FAIL", modes[i]);
   }
}

static retro_atomic_int_t ask_inside = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t ask_go     = RETRO_ATOMIC_INT_INITIALIZER(0);

static void ask_waits(void)
{
   retro_atomic_store_release_int(&ask_inside, 1);
   while (!retro_atomic_load_acquire_int(&ask_go))
      retro_sleep(1);
}

static void ask_memory(void *data)
{
   retro_ctx_memory_info_t mem;
   mem.id = RETRO_MEMORY_SAVE_RAM;
   core_get_memory(&mem);
}

/* As achievements ask while a game loads: a set registered inside a
 * worker's ask is refused, and the main thread's is taken meanwhile */
static void lane_set_in_worker_ask(void)
{
   static char bin[PATH_MAX_LENGTH];
   static const char call[] = "retro_get_memory_data(), on another thread";
   unsigned before          = failures;
   dylib_t lib              = dylib_load(core_path);
   core_again_t now         = (core_again_t)dylib_proc(lib,
         "save_core_register_now");
   void (*in_ask)(void (*fn)(void)) = (void (*)(void (*)(void)))
      dylib_proc(lib, "save_core_in_ask");
   const save_items_set_t *set;
   unsigned issues;
   sthread_t *th;

   CHECK(now && in_ask, "worker_ask: the core has no hook");
   if (!now || !in_ask)
      return;
   /* Tells the main thread from a worker */
   runloop_msg_queue_init();
   mode_start("workask", bin);
   set    = save_items_state_get_ptr()->current;
   issues = save_items_state_get_ptr()->num_issues;
   in_ask(now);
   th  = sthread_create(ask_memory, NULL);
   sthread_join(th);
   CHECK(save_items_state_get_ptr()->current == set && set
         && set->num_items == 2, "worker_ask: registered on the worker");
   CHECK(log_count(call) == 1, "worker_ask: not logged once");
   CHECK(save_items_state_get_ptr()->num_issues == issues,
         "worker_ask: the main thread's list of issues changed");

   in_ask(ask_waits);
   th  = sthread_create(ask_memory, NULL);
   while (!retro_atomic_load_acquire_int(&ask_inside))
      retro_sleep(1);
   now();
   retro_atomic_store_release_int(&ask_go, 1);
   sthread_join(th);
   set = save_items_state_get_ptr()->current;
   CHECK(set && set->num_items == 3,
         "worker_ask: the main thread's set refused");
   /* An ask inside another of the core's callbacks */
   save_items_state_get_ptr()->callback = "save()";
   ask_memory(NULL);
   CHECK(string_is_equal(save_items_state_get_ptr()->callback, "save()"),
         "worker_ask: the outer callback's name lost");
   save_items_state_get_ptr()->callback = NULL;
   switch_to(idle_bin);
   filestream_delete(bin);
   dylib_close(lib);
   printf("[%s] a set inside a worker's ask\n",
         failures == before ? "ok" : "FAIL");
}

/* Frames the queue shows each of @text for, in @shown; the index of the
 * first shown */
static unsigned notices_shown(const char *const *text, unsigned num,
      unsigned *shown)
{
   unsigned i;
   const char *msg;
   unsigned first      = num;
   runloop_state_t *rs = runloop_state_get_ptr();
   memset(shown, 0, num * sizeof(*shown));
   while ((msg = runloop_notice_frame(&rs->notices)))
      for (i = 0; i < num; i++)
         if (strstr(msg, text[i]))
         {
            if (first == num)
               first = i;
            shown[i]++;
         }
   return first;
}

/* What stood in a file's recovery folders, set aside by
 * recovery_block() */
static char recovery_place[3][PATH_MAX_LENGTH];
static char recovery_aside[3][PATH_MAX_LENGTH];

/* A file stands where each recovery folder of @path's would be made */
static void recovery_block(const char *lane, const char *path)
{
   unsigned i;
   for (i = 0; i < 3; i++)
   {
      char parent[PATH_MAX_LENGTH];
      char *place = recovery_place[i];
      save_backups_place_dir(place, PATH_MAX_LENGTH, path,
            (enum save_backups_place)i, false);
      strlcpy(recovery_aside[i], place, PATH_MAX_LENGTH);
      strlcat(recovery_aside[i], ".aside", PATH_MAX_LENGTH);
      filestream_rename(place, recovery_aside[i]);
      strlcpy(parent, place, sizeof(parent));
      path_parent_dir(parent, strlen(parent));
      path_mkdir(parent);
      CHECK(filestream_write_file(place, "x", 1),
            "%s: \"%s\" not blocked", lane, place);
   }
}

static void recovery_unblock(void)
{
   unsigned i;
   for (i = 0; i < 3; i++)
   {
      filestream_delete(recovery_place[i]);
      filestream_rename(recovery_aside[i], recovery_place[i]);
   }
}

/* One save of the files where the card is lost and the save RAM's old
 * file can't be backed up; @closing: the close's, with its auto state,
 * where both of those go to recovery. With widgets off each notice is
 * shown for its time, the lost card's first, also before a message
 * already up. */
static void lane_failed_notices_at(bool closing)
{
   static char bin[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   char sub[PATH_MAX_LENGTH];
   char crd[PATH_MAX_LENGTH];
   char state[PATH_MAX_LENGTH];
   char bak[PATH_MAX_LENGTH];
   unsigned first, shown[4];
   const char *name     = closing ? "failclose" : "failsave";
   const char *text[4];
   char want[3][64];
   unsigned before      = failures;
   settings_t *settings = config_get_ptr();
   bool font            = settings->bools.video_font_enable;

#ifdef HAVE_GFX_WIDGETS
   CHECK(!dispwidget_get_ptr()->active, "%s: widgets are on", name);
#endif
   lane_file(srm, name, "srm");
   lane_file(sub, name, "dir");
   fill_pathname_join(crd, sub, "lost.crd", sizeof(crd));
   snprintf(want[0], sizeof(want[0]), "Couldn't save lost.crd.");
   snprintf(want[1], sizeof(want[1]), closing
         ? "Couldn't save %s.srm; " : "Couldn't back up %s.srm; ", name);
   snprintf(want[2], sizeof(want[2]), "Couldn't save %s.state.auto; ", name);
   text[0] = want[0];
   text[1] = want[1];
   text[2] = "already up";
   text[3] = want[2];

   path_mkdir(sub);
   mode_start(name, bin);
   log_mark = strlen(core_log());
   core_late(3, crd, 0);
   run_until(registered);

   /* A folder stands where the save goes, and the card's is gone */
   path_mkdir(srm);
   path_rmdir(sub);
   /* Nor can a recovery folder of the card's be made */
   recovery_block(name, crd);

   /* rarch_main() sets the queue up; no frame takes notices off it. */
   runloop_msg_queue_init();
   settings->bools.video_font_enable = false;
   runloop_msg_queue_push(text[2], strlen(text[2]), 1, 60, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   core_wram()[5] ^= 0xff;
   core_card()[5] ^= 0xff;
   if (closing)
   {
      settings->bools.savestate_auto_save = true;
      runloop_get_savestate_path(state, sizeof(state), -1);
      path_mkdir(state);
      switch_to(idle_bin);
      settings->bools.savestate_auto_save = false;
      path_rmdir(state);
   }
   else
      command_event(CMD_EVENT_SAVE_FILES, NULL);
   first = notices_shown(text, 4, shown);
   CHECK(shown[0] >= 180, "%s: the lost card told for %u frames", name,
         shown[0]);
   CHECK(shown[1] >= 180, "%s: the save RAM told for %u frames", name,
         shown[1]);
   CHECK(shown[2] == 60, "%s: the message already up shown for %u frames",
         name, shown[2]);
   CHECK(!closing || shown[3] >= 180,
         "%s: the auto state told for %u frames", name, shown[3]);
   CHECK(first == 0, "%s: shown first: %u", name, first);

   recovery_unblock();
   path_rmdir(srm);
   path_mkdir(sub);
   if (!closing)
      switch_to(idle_bin);
   runloop_msg_queue_deinit();
   settings->bools.video_font_enable = font;
   save_backups_dir(bak, sizeof(bak), crd);
   folder_clear(bak);
   folder_clear(sub);
   filestream_delete(srm);
   filestream_delete(bin);
   printf("[%s] %s\n", failures == before ? "ok" : "FAIL", name);
}

/* A lost save is told though the queue is full; @closing: the close's
 * Auto save, else the card. With @second, one of those waiting is a
 * lost save's own. */
static void lane_full_queue_at(const char *name, bool closing, bool second)
{
   static char bin[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   char sub[PATH_MAX_LENGTH];
   char crd[PATH_MAX_LENGTH];
   char state[PATH_MAX_LENGTH];
   char want[64];
   const char *text[3];
   unsigned i, first, shown[3];
   unsigned before      = failures;
   runloop_state_t *rs  = runloop_state_get_ptr();
   settings_t *settings = config_get_ptr();
   bool font            = settings->bools.video_font_enable;

   lane_file(srm, name, "srm");
   lane_file(sub, name, "dir");
   fill_pathname_join(crd, sub, "lost.crd", sizeof(crd));
   if (closing)
      snprintf(want, sizeof(want), "Couldn't save %s.state.auto.", name);
   else
      strlcpy(want, "Couldn't save lost.crd.", sizeof(want));
   text[0] = want;
   text[1] = "Couldn't save first.srm.";
   text[2] = "lesser";

   path_mkdir(sub);
   mode_start(name, bin);
   log_mark = strlen(core_log());
   core_late(3, crd, 0);
   run_until(registered);

   runloop_get_savestate_path(state, sizeof(state), -1);
   if (closing)
      path_mkdir(state);
   else
      path_rmdir(sub);
   recovery_block(name, closing ? state : crd);

   /* rarch_main() sets the queue up; no frame takes notices off it. */
   runloop_msg_queue_init();
   settings->bools.video_font_enable = false;
   for (i = 0; i < RUNLOOP_NOTICE_CAPACITY; i++)
   {
      const char *msg = second && i == 3 ? text[1] : text[2];
      runloop_msg_queue_push(msg, strlen(msg), msg == text[1] ? 2 : 1, 180,
            false, NULL, MESSAGE_QUEUE_ICON_DEFAULT,
            MESSAGE_QUEUE_CATEGORY_WARNING);
   }
   CHECK(rs->notices.count == RUNLOOP_NOTICE_CAPACITY,
         "%s: %u notices wait", name, (unsigned)rs->notices.count);
   core_wram()[5] ^= 0xff;
   core_card()[5] ^= 0xff;
   if (closing)
   {
      settings->bools.savestate_auto_save = true;
      switch_to(idle_bin);
      settings->bools.savestate_auto_save = false;
      path_rmdir(state);
   }
   else
      command_event(CMD_EVENT_SAVE_FILES, NULL);
   first = notices_shown(text, 3, shown);
   CHECK(shown[0] == 180 && first == 0,
         "%s: the lost save told for %u frames, shown first: %u", name,
         shown[0], first);

   recovery_unblock();
   path_mkdir(sub);
   if (!closing)
      switch_to(idle_bin);
   runloop_msg_queue_deinit();
   settings->bools.video_font_enable = font;
   folder_clear(sub);
   filestream_delete(srm);
   filestream_delete(bin);
   printf("[%s] %s\n", failures == before ? "ok" : "FAIL", name);
}

/* With logging off, the left-out notice still shows, once, without
 * the log hint; nothing is logged, and the other item still saves. */
static void lane_quiet(void)
{
   char b[PATH_MAX_LENGTH];
   const struct runloop_notice *e;
   unsigned shown           = 0;
   unsigned hinted          = 0;
   unsigned before          = failures;
   runloop_state_t *rs      = runloop_state_get_ptr();
   settings_t *settings     = config_get_ptr();
   bool font                = settings->bools.video_font_enable;
   /* rarch_main() sets the queue up; no frame takes notices off it. */
   runloop_msg_queue_init();
   settings->bools.video_font_enable = false;
   lane_file(b, "issues", "srm");
   verbosity_disable();
   mode_lane("issues");
   verbosity_enable();
   settings->bools.video_font_enable = font;
   while ((e = runloop_notice_take(&rs->notices, true)))
   {
      if (!strcmp(e->msg, "The core's save \"eep\" could not be set up "
               "and is not being saved."))
         shown++;
      if (strstr(e->msg, "Details are in the log."))
         hinted++;
   }
   runloop_msg_queue_deinit();
   CHECK(shown == 1 && hinted == 0, "quiet: told %u, with the hint %u",
         shown, hinted);
   CHECK(log_count("eep") == 0, "quiet: logged");
   CHECK(strstr(core_log() + lane_mark, "issue 1 22 1\n") != NULL,
         "quiet: get_issues:\n%s", core_log() + lane_mark);
   CHECK(path_is_valid(b), "quiet: the other item not saved");
   filestream_delete(b);
   printf("[%s] quiet\n", failures == before ? "ok" : "FAIL");
}

static const char *settle_word;

static bool settled(void)
{
   return strstr(core_log() + log_mark, settle_word) != NULL;
}

/* mode_lane(), with the game write once @word is in the core's log. */
static void mode_lane_after(const char *name, const char *word)
{
   static char bin[PATH_MAX_LENGTH];
   mode_start(name, bin);
   settle_word = word;
   run_until(settled);
   CHECK(settled(), "%s: no \"%s\"", name, word);
   core_wram()[2] = 0x77;
   switch_to(idle_bin);
   filestream_delete(bin);
}

static bool loaded_again(void)
{
   return strstr(core_log() + log_mark, "register again\n")
      && strstr(core_log() + log_mark, "loaded 1 ");
}

static void lane_layout2(void)
{
   static char b[PATH_MAX_LENGTH];
   static char c[PATH_MAX_LENGTH];
   static char bin[PATH_MAX_LENGTH];
   unsigned char want[SRM_SIZE];
   unsigned char conv[SRM_SIZE];
   char line[80];
   unsigned i, sum;
   unsigned before;

   /* Another id at item 0's file with another tag: not refused, the
    * file copied before the first write, shown once. */
   before = failures;
   lane_file(b, "typechange", "srm");
   filestream_write_file(b, pattern, SRM_SIZE);
   mode_lane_after("typechange", "run\nloaded 0 ");
   CHECK(!strstr(core_log() + lane_mark, "registration refused"),
         "typechange: refused");
   after_close(want, pattern);
   CHECK(file_holds(b, want, SRM_SIZE), "typechange: the new item");
   CHECK(copied(b, SAVE_BACKUP_CORE_CHANGED, pattern, SRM_SIZE),
         "typechange: no copy");
   CHECK(log_count("The save type of") == 1, "typechange: not shown once");
   CHECK(lane_files(b, SAVE_BACKUP_REASON_LAST, 1, 0), "typechange: files");
   filestream_delete(b);
   printf("[%s] typechange\n", failures == before ? "ok" : "FAIL");

   /* The same after a game write: the new item took the image still
    * waiting for the file, and the copy holds it, not the older
    * file. */
   before = failures;
   lane_file(b, "typewait", "srm");
   save_plant(b, pattern, SRM_SIZE);
   memcpy(conv, pattern, SRM_SIZE);
   conv[1] = 0x44;
   mode_lane_after("typewait", "run\nloaded 0 ");
   after_close(want, conv);
   CHECK(file_holds(b, want, SRM_SIZE), "typewait: the new item");
   CHECK(copied(b, SAVE_BACKUP_CORE_CHANGED, conv, SRM_SIZE),
         "typewait: the copy is not the waiting image");
   CHECK(log_count("The save type of") == 1, "typewait: not shown once");
   CHECK(lane_files(b, SAVE_BACKUP_REASON_LAST, 1, 0), "typewait: files");
   filestream_delete(b);
   printf("[%s] typewait\n", failures == before ? "ok" : "FAIL");

   /* A cart moving port, the same tag and size under another id: the
    * record carries over, so nothing is filled or told and the change
    * made just before the move is kept; silent. */
   before = failures;
   lane_file(b, "tpakmove", "srm");
   save_plant(b, pattern, SRM_SIZE);
   mode_lane_after("tpakmove", "run again\n");
   CHECK(strstr(core_log() + lane_mark, "run\nrun again\n"),
         "tpakmove: filled again:\n%s", core_log() + lane_mark);
   after_close(want, pattern);
   want[1] = 0x44;
   CHECK(file_holds(b, want, SRM_SIZE), "tpakmove: the change lost");
   CHECK(lane_files(b, SAVE_BACKUP_REASON_LAST, 0, 0), "tpakmove: a copy");
   CHECK(     log_count("before writing it") == 0
         && log_count("The save type of") == 0, "tpakmove: not silent");
   filestream_delete(b);
   printf("[%s] tpakmove\n", failures == before ? "ok" : "FAIL");

   /* A refused set after a game write: the ended set's image is written
    * at the next save, then save RAM, given back, over it, the longer
    * image copied first (cut); a later set is filled from the file, told
    * and written again. */
   before = failures;
   lane_file(b, "dropset", "srm");
   save_plant(b, pattern, SRM_SIZE);
   mode_start("dropset", bin);
   CHECK(strstr(core_log() + lane_mark, "run\nregistration refused\n"),
         "dropset:\n%s", core_log() + lane_mark);
   CHECK(log_count("its saves may not be written.") == 1,
         "dropset: not warned once");
   memcpy(want, pattern, SRM_SIZE);
   want[1]        = 0x44;
   core_wram()[2] = 0x77;
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   CHECK(copied(b, SAVE_BACKUP_CUT, want, SRM_SIZE),
         "dropset: the ended image not kept");
   want[2] = 0x77;
   CHECK(file_holds(b, want, 32), "dropset: save RAM not written");
   CHECK(log_count("(cut) before writing it") == 1,
         "dropset: the copy not logged once");
   log_mark = strlen(core_log());
   core_again();
   run_until(loaded_again);
   for (i = 0, sum = 0; i < SRM_SIZE; i++)
      sum += want[i];
   snprintf(line, sizeof(line), "register again\nloaded 0 %u\n", sum);
   CHECK(strstr(core_log() + log_mark, line), "dropset again:\n%s",
         core_log() + log_mark);
   switch_to(idle_bin);
   want[0] = 0x5a;
   CHECK(file_holds(b, want, SRM_SIZE), "dropset: the later set");
   CHECK(lane_files(b, SAVE_BACKUP_CUT, 1, 0)
         && lane_files(b, SAVE_BACKUP_REASON_LAST, 1, 0), "dropset: files");
   filestream_delete(b);
   filestream_delete(bin);
   printf("[%s] dropset\n", failures == before ? "ok" : "FAIL");

   /* A refused set and the full set again in one retro_run(): the new
    * items fill from the ended set's waiting image, not the older
    * file, so the change made before the refusal is kept; warned
    * once. */
   before = failures;
   lane_file(b, "dropnow", "srm");
   save_plant(b, pattern, SRM_SIZE);
   memcpy(conv, pattern, SRM_SIZE);
   conv[1] = 0x44;
   for (i = 0, sum = 0; i < SRM_SIZE; i++)
      sum += conv[i];
   mode_lane_after("dropnow", "registration refused\nloaded 0 ");
   snprintf(line, sizeof(line),
         "run\nregistration refused\nloaded 0 %u\n", sum);
   CHECK(strstr(core_log() + lane_mark, line), "dropnow:\n%s",
         core_log() + lane_mark);
   CHECK(log_count("its saves may not be written.") == 1,
         "dropnow: not warned once");
   after_close(want, conv);
   CHECK(file_holds(b, want, SRM_SIZE), "dropnow: the change lost");
   CHECK(lane_files(b, SAVE_BACKUP_REASON_LAST, 0, 0), "dropnow: files");
   filestream_delete(b);
   /* The new eep took the ended set's waiting image, the load's: no
    * file for an untouched buffer. */
   lane_file(c, "dropnow", "eep");
   CHECK(!path_is_valid(c), "dropnow: a file for the untouched eep");
   filestream_delete(c);
   printf("[%s] dropnow\n", failures == before ? "ok" : "FAIL");

   /* Grown from inside loaded() during a frame-start fill: filled from
    * the kept tail and told before the core runs again. */
   before = failures;
   lane_file(b, "grow", "srm");
   filestream_write_file(b, pattern, SRM_SIZE);
   for (i = 0, sum = 0; i < SRM_SIZE; i++)
      sum += pattern[i];
   mode_lane_after("grow", "run again\n");
   snprintf(line, sizeof(line), "run\nloaded 1 0\nloaded 0 %u\nrun again\n",
         sum);
   CHECK(strstr(core_log() + lane_mark, line), "grow:\n%s",
         core_log() + lane_mark);
   after_close(want, pattern);
   CHECK(file_holds(b, want, SRM_SIZE), "grow: the tail lost");
   filestream_delete(b);
   lane_file(c, "grow", "eep2");
   filestream_delete(c);
   printf("[%s] grow\n", failures == before ? "ok" : "FAIL");
}

/* The next recovery file the frontend's log names after @at holds the
 * @data_len bytes of @data. Deleted once read, so a name given twice
 * fails the second time. */
static bool recovered(size_t *at, const unsigned char *data,
      size_t data_len)
{
   static const char key[] = "Unsaved progress: \"";
   static char p[PATH_MAX_LENGTH];
   bool ok     = false;
   void *buf   = NULL;
   int64_t len = 0;
   const char *s;
   const char *e;
   if (     filestream_read_file(ra_log, &buf, &len)
         && (size_t)len > *at
         && (s = strstr((const char*)buf + *at, key))
         && (e = strchr(s + sizeof(key) - 1, '"')))
   {
      s += sizeof(key) - 1;
      strlcpy(p, s, (size_t)(e - s) < sizeof(p)
            ? (size_t)(e - s) + 1 : sizeof(p));
      *at = (size_t)(e - (const char*)buf);
      ok  = file_holds(p, data, data_len);
      filestream_delete(p);
   }
   free(buf);
   return ok;
}

/* No copy can be made: the run dir's copy folder is a file. */
static void backups_block(bool on)
{
   char p[PATH_MAX_LENGTH];
   fill_pathname_join(p, dir, SAVE_BACKUPS_DIR, sizeof(p));
   if (on)
   {
      tree_clear(p);
      filestream_write_file(p, pattern, SRM_SIZE);
   }
   else
      filestream_delete(p);
}

static bool frozen_loaded(void)
{
   return !runloop_state_get_ptr()->content_switching
      && content_running()
      && strstr(core_log() + log_mark, "load frozen_off.bin");
}

/* frozen with no usable save folder, closed before its first frame:
 * srm's power-off write goes to a recovery file, nothing of eep. */
static void lane_frozen_off(void)
{
   content_ctx_info_t info;
   char bin[PATH_MAX_LENGTH];
   char off[PATH_MAX_LENGTH];
   char conf[DIR_MAX_LENGTH];
   unsigned char want[SRM_SIZE];
   unsigned before = failures;
   char *dir_conf  = dir_get_ptr(RARCH_DIR_SAVEFILE_CONFIGURED);
   size_t at;

   lane_file(bin, "frozen_off", "bin");
   /* A file: no folder can be made under it. */
   lane_file(off, "frozen_off", "dir");
   filestream_write_file(bin, "mode:frozen", 11);
   filestream_write_file(off, "x", 1);
   strlcpy(conf, dir_conf, sizeof(conf));
   fill_pathname_join(dir_conf, off, "saves", DIR_MAX_LENGTH);
   memset(&info, 0, sizeof(info));
   ra_log_start();
   at       = ra_log_mark;
   log_mark = strlen(core_log());
   path_set(RARCH_PATH_CORE, core_path);
   CHECK(task_push_load_content_with_core(bin, &info, CORE_TYPE_PLAIN,
            NULL, NULL), "frozen_off: did not start");
   run_until(frozen_loaded);
   CHECK(frozen_loaded(), "frozen_off: did not load");
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   run_until(closed);
   strlcpy(dir_conf, conf, DIR_MAX_LENGTH);
   CHECK(     strstr(core_log() + log_mark, "unload\ndeinit\n")
         && !strstr(core_log() + log_mark, "run\n"),
         "frozen_off: not closed before its first frame:\n%s",
         core_log() + log_mark);
   memset(want, 0, sizeof(want));
   want[0] = 0x5a;
   want[1] = 0x6b;
   CHECK(     log_count("Unsaved progress") == 1
         && recovered(&at, want, sizeof(want)),
         "frozen_off: the power-off write not recovered alone");
   filestream_delete(bin);
   filestream_delete(off);
   printf("[%s] frozen_off\n", failures == before ? "ok" : "FAIL");
}

/* srm unflagged at the unload start, can_snapshot() false at the
 * close's save and true at the unload start; a SET in
 * retro_unload_game() flags it: the file gets the image taken at the
 * unload start, nothing is asked after it, nothing goes aside. */
static void lane_snapflag(void)
{
   static char bin[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   unsigned char took[SRM_SIZE];
   unsigned before = failures;

   lane_file(srm, "snapflag", "srm");
   mode_start("snapflag", bin);
   core_wram()[2] = 0x77;
   core_snap_arm();
   switch_to(idle_bin);
   CHECK(strstr(core_log() + log_mark, "snap 0\nsnap 1\nunload\ndeinit\n")
         != NULL, "snapflag: can_snapshot() not asked as planned:\n%s",
         core_log() + log_mark);
   memset(took, 0, sizeof(took));
   took[2] = 0x77;
   CHECK(file_holds(srm, took, sizeof(took)),
         "snapflag: not the image taken at the unload start");
   CHECK(!log_count("Unsaved progress"), "snapflag: a recovery file");
   filestream_delete(bin);
   filestream_delete(srm);
   printf("[%s] snapflag\n", failures == before ? "ok" : "FAIL");
}

/* srm, flagged throughout, leaves the set in a SET inside
 * retro_unload_game(), after the power-off write; can_snapshot() true
 * at the close's save, false after the unload. The final write asks:
 * the file keeps the image taken while true, the power-off write goes
 * to a recovery file. */
static void lane_snapleave(void)
{
   static char bin[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   unsigned char took[SRM_SIZE];
   unsigned char off[SRM_SIZE];
   unsigned before = failures;
   size_t at;

   memset(took, 0, sizeof(took));
   took[2] = 0x77;
   memcpy(off, took, sizeof(off));
   off[0]  = 0x5a;
   lane_file(srm, "snapleave", "srm");
   mode_start("snapleave", bin);
   at             = ra_log_mark;
   core_wram()[2] = 0x77;
   switch_to(idle_bin);
   CHECK(strstr(core_log() + log_mark, "snap 1\nunload\nsnap 0\ndeinit\n")
         != NULL, "snapleave: can_snapshot() not asked as planned:\n%s",
         core_log() + log_mark);
   CHECK(file_holds(srm, took, sizeof(took)),
         "snapleave: not the image taken while can_snapshot said true");
   CHECK(     log_count("Unsaved progress: \"") == 1
         && recovered(&at, off, sizeof(off)),
         "snapleave: the power-off write not recovered alone");
   filestream_delete(bin);
   filestream_delete(srm);
   printf("[%s] snapleave\n", failures == before ? "ok" : "FAIL");
}

/* typewait whose copy can never be made: the file is never written
 * over, the failed copy sends the taken image to a recovery file of
 * its own, and each later write of the item's image goes to another;
 * each is named once. With @step, clock_arm()'s: the three in one
 * thinning bucket, a second apart after the @step-th. */
static void typelost_in(const char *name, unsigned step)
{
   static char b[PATH_MAX_LENGTH];
   unsigned char want[SRM_SIZE];
   unsigned char conv[SRM_SIZE];
   const struct clock_lane *l;
   unsigned before = failures;
   size_t at;

   lane_file(b, name, "srm");
   filestream_write_file(b, pattern, SRM_SIZE);
   backups_block(true);
   memcpy(conv, pattern, SRM_SIZE);
   conv[1] = 0x44;
   l = clock_arm(b, name, step);
   CHECK(!step || l, "%s: the clock not armed", name);
   mode_lane_after(name, "run\nloaded 0 ");
   clock_arm(b, name, 0);
   backups_block(false);
   CHECK(file_holds(b, pattern, SRM_SIZE), "%s: written over", name);
   CHECK(lane_files(b, SAVE_BACKUP_REASON_LAST, 0, 3), "%s: files", name);
   /* The taken image's file first; then the item's at the switch's save
    * of the files, and at the final write. */
   at = ra_log_mark;
   after_close(want, conv);
   want[0] = conv[0];
   CHECK(recovered(&at, conv, SRM_SIZE), "%s: the taken image", name);
   CHECK(recovered(&at, want, SRM_SIZE), "%s: the item's image", name);
   want[0] = 0x5a;
   CHECK(recovered(&at, want, SRM_SIZE), "%s: the final image", name);
   CHECK(log_count("Unsaved progress: \"") == 3,
         "%s: not named three times", name);
   CHECK(log_count("The save type of") == 0, "%s: not silent", name);
   filestream_delete(b);
   printf("[%s] %s\n", failures == before ? "ok" : "FAIL", name);
}

static void lane_typelost(void)
{
   typelost_in("typelost", 0);
   typelost_in("typelost_clock", 1);
   typelost_in("typelost_clock2", 2);
}

/* typelost_clock with the taken image's copy left to a copy job by a
 * SAVE_FILES before the close (without threads, made there): its
 * recovery file stands in for the copy too. The clock steps at the
 * second recovery file: the one lent for the item's image, beside the
 * job's (without threads, the close's). */
static void lane_typelost_job(void)
{
   static char b[PATH_MAX_LENGTH];
   static char bin[PATH_MAX_LENGTH];
   unsigned char conv[SRM_SIZE];
   const struct clock_lane *l;
   unsigned before = failures;
#ifdef HAVE_THREADS
   unsigned i;
#endif

   lane_file(b, "typelost_job", "srm");
   filestream_write_file(b, pattern, SRM_SIZE);
   backups_block(true);
   memcpy(conv, pattern, SRM_SIZE);
   conv[1] = 0x44;
   l = clock_arm(b, "typelost_job", 2);
   mode_start("typelost_job", bin);
   settle_word = "run\nloaded 0 ";
   run_until(settled);
   CHECK(settled(), "typelost_job: no \"%s\"", settle_word);
   command_event(CMD_EVENT_SAVE_FILES, NULL);
#ifdef HAVE_THREADS
   for (i = 0; i < 10000 && l
         && (retro_atomic_load_acquire_int(&clock_state) - 1) % 2 == 0;
         i++)
      retro_sleep(1);
   CHECK(l && (retro_atomic_load_acquire_int(&clock_state) - 1) % 2,
         "typelost_job: the copy job made no recovery file");
#endif
   core_wram()[2] = 0x77;
   switch_to(idle_bin);
   filestream_delete(bin);
   backups_block(false);
   CHECK(file_holds(b, pattern, SRM_SIZE), "typelost_job: written over");
   CHECK(l && clock_files(l, conv, SRM_SIZE, false) == 1,
         "typelost_job: the taken image is gone");
   CHECK(lane_files(b, SAVE_BACKUP_REASON_LAST, 0, 3),
         "typelost_job: files");
   clock_arm(b, "typelost_job", 0);
   if (l)
      clock_files(l, NULL, 0, true);
   filestream_delete(b);
   printf("[%s] typelost_job\n", failures == before ? "ok" : "FAIL");
}

/* typelost with saves off (no save folder): a SAVE_FILES sends the
 * taken image to a recovery file standing in for its copy, then the
 * item's later images to others, a second later. */
static void lane_typelost_off(void)
{
   static char bin[PATH_MAX_LENGTH];
   char off[PATH_MAX_LENGTH];
   char b[PATH_MAX_LENGTH];
   char conf[DIR_MAX_LENGTH];
   unsigned char conv[SRM_SIZE];
   const struct clock_lane *l;
   char *dir_conf  = dir_get_ptr(RARCH_DIR_SAVEFILE_CONFIGURED);
   unsigned before = failures;

   /* A file: no folder can be made under it. */
   lane_file(off, "typelost_off", "dir");
   filestream_write_file(off, "x", 1);
   strlcpy(conf, dir_conf, sizeof(conf));
   fill_pathname_join(dir_conf, off, "saves", DIR_MAX_LENGTH);
   fill_pathname_join(b, dir_conf, "typelost_off.srm", sizeof(b));
   l = clock_arm(b, "typelost_off", 1);
   mode_start("typelost_off", bin);
   settle_word = "run\nloaded 0 ";
   run_until(settled);
   CHECK(settled(), "typelost_off: no \"%s\"", settle_word);
   memcpy(conv, core_wram(), SRM_SIZE);
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   CHECK(l && clock_files(l, conv, SRM_SIZE, false) == 1,
         "typelost_off: the taken image not recovered");
   core_wram()[2] = 0x77;
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   core_wram()[3] = 0x66;
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   CHECK(l && clock_files(l, NULL, 0, false) == 3, "typelost_off: files");
   CHECK(l && clock_files(l, conv, SRM_SIZE, false) == 1,
         "typelost_off: the taken image is gone");
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   run_until(closed);
   strlcpy(dir_conf, conf, DIR_MAX_LENGTH);
   clock_arm(b, "typelost_off", 0);
   if (l)
      clock_files(l, NULL, 0, true);
   filestream_delete(bin);
   filestream_delete(off);
   printf("[%s] typelost_off\n", failures == before ? "ok" : "FAIL");
}

/* typelost_off with the type changed after a synced recovery of the
 * old item's image, the image unchanged: the copy-only image adopts
 * that file, which then stands in for its copy too. */
static void lane_typelate(void)
{
   static char bin[PATH_MAX_LENGTH];
   char off[PATH_MAX_LENGTH];
   char b[PATH_MAX_LENGTH];
   char conf[DIR_MAX_LENGTH];
   unsigned char conv[SRM_SIZE];
   const struct clock_lane *l;
   char *dir_conf  = dir_get_ptr(RARCH_DIR_SAVEFILE_CONFIGURED);
   bool sync       = true;
   unsigned before = failures;

   /* A file: no folder can be made under it. */
   lane_file(off, "typelate", "dir");
   filestream_write_file(off, "x", 1);
   strlcpy(conf, dir_conf, sizeof(conf));
   fill_pathname_join(dir_conf, off, "saves", DIR_MAX_LENGTH);
   fill_pathname_join(b, dir_conf, "typelate.srm", sizeof(b));
   l = clock_arm(b, "typelate", 1);
   mode_start("typelate", bin);
   core_wram()[1] = 0x44;
   memcpy(conv, core_wram(), SRM_SIZE);
   command_event(CMD_EVENT_SAVE_FILES, &sync);
   CHECK(l && clock_files(l, conv, SRM_SIZE, false) == 1,
         "typelate: the old item's image not recovered");
   core_again();
   settle_word = "moved\nloaded 0 ";
   run_until(settled);
   CHECK(settled(), "typelate: no \"%s\"", settle_word);
   core_wram()[2] = 0x77;
   command_event(CMD_EVENT_SAVE_FILES, &sync);
   core_wram()[3] = 0x66;
   command_event(CMD_EVENT_SAVE_FILES, &sync);
   CHECK(l && clock_files(l, NULL, 0, false) == 3, "typelate: files");
   CHECK(l && clock_files(l, conv, SRM_SIZE, false) == 1,
         "typelate: the taken image is gone");
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   run_until(closed);
   strlcpy(dir_conf, conf, DIR_MAX_LENGTH);
   clock_arm(b, "typelate", 0);
   if (l)
      clock_files(l, NULL, 0, true);
   filestream_delete(bin);
   filestream_delete(off);
   printf("[%s] typelate\n", failures == before ? "ok" : "FAIL");
}

/* typeretire waits for the old item's last image in its file, then for
 * a few frames. */
static const char *retire_path;
static const unsigned char *retire_image;
static unsigned retire_frames;

static bool retire_written(void)
{
   return file_holds(retire_path, retire_image, SRM_SIZE);
}

static bool retire_waited(void)
{
   return !retire_frames || !--retire_frames;
}

/* typelost with autosave on, whose marked item a refused set ends
 * after a change: no copy of the old type's file can be made, so that
 * item's last image, and save RAM's, given back by the refusal, go to
 * recovery files, each named. The file keeps the old type's last
 * image. */
static void lane_typeretire(void)
{
   static char b[PATH_MAX_LENGTH];
   static char bin[PATH_MAX_LENGTH];
   unsigned char conv[SRM_SIZE];
   unsigned char last[SRM_SIZE];
   settings_t *settings = config_get_ptr();
   unsigned before      = failures;
   unsigned interval    = settings->uints.autosave_interval;
   size_t at;

   lane_file(b, "typeretire", "srm");
   save_plant(b, pattern, SRM_SIZE);
   settings->uints.autosave_interval = 1;
   memcpy(conv, pattern, SRM_SIZE);
   conv[1] = 0x44;
   memcpy(last, conv, SRM_SIZE);
   last[2] = 0x66;
   mode_start("typeretire", bin);
   /* After the load read its record: no copy can be made */
   backups_block(true);
   /* The old item's retired worker writes its last image and exits; the
    * frame's end reaps it and the next frame start starts the new
    * item's worker. Then the core ends the set. */
   retire_path   = b;
   retire_image  = conv;
   retire_frames = 4;
   run_until(retire_written);
   run_until(retire_waited);
   core_again();
   settle_word = "dropped\n";
   run_until(settled);
   CHECK(settled(), "typeretire: no \"dropped\"");
   settings->uints.autosave_interval = interval;
   switch_to(idle_bin);
   filestream_delete(bin);
   backups_block(false);
   /* The old item's last image, written by its retired worker. */
   CHECK(file_holds(b, conv, SRM_SIZE), "typeretire: written over");
   CHECK(lane_files(b, SAVE_BACKUP_REASON_LAST, 0, 2), "typeretire: files");
   at = ra_log_mark;
   CHECK(recovered(&at, last, SRM_SIZE), "typeretire: the ended image");
   CHECK(recovered(&at, last, 32), "typeretire: save RAM's image");
   CHECK(log_count("Unsaved progress: \"") == 2,
         "typeretire: not named twice");
   CHECK(log_count("The save type of") == 0, "typeretire: not silent");
   filestream_delete(b);
   printf("[%s] typeretire\n", failures == before ? "ok" : "FAIL");
}

static char snapshot_srm[PATH_MAX_LENGTH];

/* Autosave has written the game's 0x77. */
static bool snapshot_written(void)
{
   void *buf = NULL;
   int64_t n = 0;
   bool done = filestream_read_file(snapshot_srm, &buf, &n)
      && n > 2 && ((unsigned char*)buf)[2] == 0x77;
   free(buf);
   return done;
}

static bool eep_copied(void)
{
   return core_eep_ready() != 0;
}

/* @path's recovery files holding @data, in the three places */
static unsigned unsaved_holding(const char *path, const unsigned char *data,
      size_t len)
{
   char p[PATH_MAX_LENGTH];
   unsigned n = 0;
   if (save_backups_dir(p, sizeof(p), path))
      n += copies_holding(p, path, SAVE_BACKUP_UNSAVED, data, len);
   if (save_backups_place_dir(p, sizeof(p), path,
            SAVE_BACKUPS_PLACE_CONFIG, false))
      n += copies_holding(p, path, SAVE_BACKUP_UNSAVED, data, len);
   if (save_backups_place_dir(p, sizeof(p), path,
            SAVE_BACKUPS_PLACE_APP_DATA, false))
      n += copies_holding(p, path, SAVE_BACKUP_UNSAVED, data, len);
   return n;
}

/* snapshot: closed while can_snapshot() says the game is still saving.
 * The file keeps the image autosave took while it said true and no
 * copy appears; the image then goes to a recovery file, SAVE_FILES's
 * before retro_unload_game() and the final write's after it. */
static void lane_snapshot(void)
{
   static char bin[PATH_MAX_LENGTH];
   static char kept[PATH_MAX_LENGTH + 40];
   unsigned char want[SRM_SIZE];
   settings_t *settings = config_get_ptr();
   unsigned before      = failures;
   unsigned interval    = settings->uints.autosave_interval;
   void *done           = NULL;
   int64_t done_len     = 0;
   retro_time_t end;
   unsigned i;

   lane_file(snapshot_srm, "snapshot", "srm");
   settings->uints.autosave_interval = 1;
   mode_start("snapshot", bin);
   core_wram()[2] = 0x77;
   end = cpu_features_get_time_usec() + 30000000;
   while (!snapshot_written() && cpu_features_get_time_usec() < end)
      run_until(snapshot_written);
   CHECK(filestream_read_file(snapshot_srm, &done, &done_len)
         && done_len > 2 && ((unsigned char*)done)[2] == 0x77,
         "snapshot: autosave wrote nothing");
   /* The other item's worker asks on a clock of its own: it holds a
    * finished save too before the game starts saving. */
   while (!eep_copied() && cpu_features_get_time_usec() < end)
      run_until(eep_copied);
   CHECK(eep_copied(), "snapshot: eep never copied");
   /* Partway through the next save, for far fewer frames than the cap. */
   core_busy(1);
   core_wram()[2] = 0x99;
   core_wram()[3] = 0x99;
   for (i = 0; i < 30; i++)
   {
      runloop_iterate();
      task_queue_check();
   }
   switch_to(idle_bin);
   CHECK(done && file_holds(snapshot_srm, (const unsigned char*)done,
            (size_t)done_len), "snapshot: the close wrote over the last "
         "finished save");
   /* srm's, once, for the close. eep's worker may have stopped on a
    * finished save the close writes instead. */
   snprintf(kept, sizeof(kept), "Kept the last finished save of \"%s\"",
         snapshot_srm);
   CHECK(log_count(kept) == 1, "snapshot: %u logs", log_count(kept));
   CHECK(lane_files(snapshot_srm, SAVE_BACKUP_REASON_LAST, 0, 2),
         "snapshot: files");
   memset(want, 0, sizeof(want));
   want[2] = 0x99;
   want[3] = 0x99;
   CHECK(unsaved_holding(snapshot_srm, want, sizeof(want)) == 1,
         "snapshot: the image before the unload not set aside");
   want[0] = 0x5a;
   CHECK(unsaved_holding(snapshot_srm, want, sizeof(want)) == 1,
         "snapshot: the image after the unload not set aside");
   CHECK(log_count("Unsaved progress: ") == 2,
         "snapshot: %u unsaved logs", log_count("Unsaved progress: "));
   free(done);
   settings->uints.autosave_interval = interval;
   filestream_delete(bin);
   filestream_delete(snapshot_srm);
   lane_file(snapshot_srm, "snapshot", "eep");
   filestream_delete(snapshot_srm);
   printf("[%s] snapshot\n", failures == before ? "ok" : "FAIL");
}

/* @n passes of the main loop. */
static void passes(unsigned n)
{
   unsigned i;
   for (i = 0; i < n; i++)
   {
      runloop_iterate();
      task_queue_check();
   }
}

static char cap_srm[PATH_MAX_LENGTH];

static bool cap_written(void)
{
   void *buf = NULL;
   int64_t n = 0;
   bool done = filestream_read_file(cap_srm, &buf, &n)
      && n > 2 && ((unsigned char*)buf)[2] == 0x55;
   free(buf);
   return done;
}

/* cap: can_snapshot() says the game is still saving for good, at 5 fps.
 * Autosave copies anyway once the core has run 50 frames, 10 s of its
 * own, and logs it once per item. Paused passes, and passes whose
 * core_run() returns before retro_run(), as a netplay pause does, do
 * not count. */
static void lane_cap(void)
{
   static char bin[PATH_MAX_LENGTH];
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   settings_t *settings        = config_get_ptr();
   unsigned before             = failures;
   unsigned interval           = settings->uints.autosave_interval;
   retro_time_t end;
   unsigned asks;

   lane_file(cap_srm, "cap", "srm");
   settings->uints.autosave_interval = 1;
   core_fps(5.0);
   mode_start("cap", bin);
   core_busy(1);
   core_wram()[2] = 0x55;
   asks = core_asks();
   end  = cpu_features_get_time_usec() + 30000000;
   while (core_asks() == asks && cpu_features_get_time_usec() < end)
      passes(1);
   CHECK(core_asks() != asks, "cap: autosave never asked");
   runloop_st->flags |= RUNLOOP_FLAG_PAUSED;
   passes(150);
   runloop_st->flags &= ~RUNLOOP_FLAG_PAUSED;
   asks = core_asks();
   runloop_st->content_closing = true;
   passes(150);
   runloop_st->content_closing = false;
   /* Asked on every pass: the copy is still waiting. */
   CHECK(core_asks() - asks >= 150 && !cap_written(), "cap: copied while "
         "the core did not run (%u asks)", core_asks() - asks);
   asks = core_asks();
   passes(40);
   CHECK(core_asks() - asks >= 40 && !cap_written(),
         "cap: copied before 50 frames (%u asks)", core_asks() - asks);
   /* Each item's worker asks on a clock of its own: an item not
    * copied yet at the close keeps its last finished save. */
   end = cpu_features_get_time_usec() + 30000000;
   while (   (!cap_written() || log_count("Autosave copied") < 2)
          && cpu_features_get_time_usec() < end)
      passes(1);
   CHECK(cap_written(), "cap: never copied");
   CHECK(log_count("Autosave copied") == 2, "cap: %u copies",
         log_count("Autosave copied"));
   core_fps(60.0);
   switch_to(idle_bin);
   CHECK(log_count("still saving") == 2, "cap: %u logs",
         log_count("still saving"));
   CHECK(!log_count("Kept the last finished save"), "cap: kept");
   CHECK(lane_files(cap_srm, SAVE_BACKUP_REASON_LAST, 0, 0), "cap: files");
   settings->uints.autosave_interval = interval;
   filestream_delete(bin);
   filestream_delete(cap_srm);
   lane_file(cap_srm, "cap", "eep");
   filestream_delete(cap_srm);
   printf("[%s] cap\n", failures == before ? "ok" : "FAIL");
}

/* sload at @interval: a state load the user asks for while
 * can_snapshot() says the game is still saving srm. The file keeps the
 * last finished save X, which the copy before the load holds; the image
 * then goes to one recovery file. X is written by the menu's save (0)
 * or autosave's worker (1). The state is saved and loaded by tasks:
 * waited for by the clock. */
static void lane_sload_at(unsigned interval)
{
   static char bin[PATH_MAX_LENGTH];
   static char bak[PATH_MAX_LENGTH];
   static char st[PATH_MAX_LENGTH];
   char core_dir[PATH_MAX_LENGTH];
   unsigned char xb[SRM_SIZE];
   unsigned char y[SRM_SIZE];
   settings_t *settings = config_get_ptr();
   void *x              = NULL;
   int64_t x_len        = 0;
   unsigned n, i, unsaved;
   retro_time_t end;

   lane_file(snapshot_srm, "snapshot", "srm");
   if (save_backups_dir(bak, sizeof(bak), snapshot_srm))
      folder_clear(bak);
   settings->uints.autosave_interval = interval;
   core_busy(0);
   mode_start("snapshot", bin);
   fill_pathname_join(core_dir, dir, "save_core", sizeof(core_dir));
   fill_pathname_join(st, core_dir, "snapshot.state", sizeof(st));
   command_event(CMD_EVENT_SAVE_STATE, NULL);
   end = cpu_features_get_time_usec() + 10000000;
   while (!path_is_valid(st) && cpu_features_get_time_usec() < end)
      passes(1);
   CHECK(path_is_valid(st), "sload %u: no state saved", interval);
   core_wram()[2] = 0x77;
   if (!interval)
      command_event(CMD_EVENT_SAVE_FILES, NULL);
   end = cpu_features_get_time_usec() + 30000000;
   while (!snapshot_written() && cpu_features_get_time_usec() < end)
      run_until(snapshot_written);
   memset(xb, 0, sizeof(xb));
   if (     filestream_read_file(snapshot_srm, &x, &x_len)
         && x_len == (int64_t)sizeof(xb))
      memcpy(xb, x, sizeof(xb));
   free(x);
   CHECK(xb[2] == 0x77, "sload %u: X not written", interval);
   /* The game starts its next save */
   core_busy(1);
   core_wram()[2] = 0x99;
   core_wram()[3] = (unsigned char)(0x9a + interval);
   memcpy(y, xb, sizeof(y));
   y[2] = 0x99;
   y[3] = (unsigned char)(0x9a + interval);
   unsaved = unsaved_holding(snapshot_srm, y, sizeof(y));
   passes(5);
   n = core_unserializes();
   command_event(CMD_EVENT_LOAD_STATE, NULL);
   end = cpu_features_get_time_usec() + 10000000;
   while (core_unserializes() == n && cpu_features_get_time_usec() < end)
      passes(1);
   CHECK(core_unserializes() != n, "sload %u: no state load", interval);
   passes(3);
   CHECK(file_holds(snapshot_srm, xb, sizeof(xb)),
         "sload %u: the finished save not kept through the load", interval);
   /* The loaded state's save, finished; the close */
   core_wram()[2] = 0x11;
   core_wram()[3] = 0x00;
   core_busy(0);
   passes(3);
   switch_to(idle_bin);
   CHECK(     copies_holding(bak, snapshot_srm,
                  SAVE_BACKUP_BEFORE_STATE_LOAD, xb, sizeof(xb)) == 1
         && !copies_holding(bak, snapshot_srm,
                  SAVE_BACKUP_BEFORE_STATE_LOAD, y, sizeof(y)),
         "sload %u: the copy before the load is not the finished save",
         interval);
   CHECK(unsaved_holding(snapshot_srm, y, sizeof(y)) == unsaved + 1,
         "sload %u: the image then not set aside once", interval);
   settings->uints.autosave_interval = 0;
   filestream_delete(bin);
   filestream_delete(st);
   filestream_delete(snapshot_srm);
   lane_file(snapshot_srm, "snapshot", "eep");
   filestream_delete(snapshot_srm);
}

/* Times the core was told eep was filled since the core log's @mark */
static unsigned eep_told(size_t mark)
{
   unsigned n     = 0;
   const char *at = core_log() + mark;
   while ((at = strstr(at, "loaded 1 ")))
   {
      n++;
      at++;
   }
   return n;
}

static void steep_wait(unsigned n)
{
   retro_time_t end = cpu_features_get_time_usec() + 10000000;
   while (core_unserializes() == n && cpu_features_get_time_usec() < end)
      passes(1);
}

/* A user's state load with eep in the state (steepg: per-game, steeps:
 * shared) and block_sram_overwrite @block: a shared eep, and with the
 * setting a per-game one, is put back after the load and after Undo
 * Load, the core told; the save before the load is copied before the
 * next write over it, whatever the setting. */
static void lane_steep_at(const char *name, bool block)
{
   static char bin[PATH_MAX_LENGTH];
   static char bak[PATH_MAX_LENGTH];
   static char st[PATH_MAX_LENGTH];
   static char eepf[PATH_MAX_LENGTH];
   static char srmf[PATH_MAX_LENGTH];
   char core_dir[PATH_MAX_LENGTH];
   char base[64];
   unsigned char e1[EEP_SIZE];
   settings_t *settings = config_get_ptr();
   bool was             = settings->bools.block_sram_overwrite;
   bool back            = block || name[5] == 's';
   unsigned n;
   size_t mark;
   retro_time_t end;

   lane_file(eepf, name, "eep");
   lane_file(srmf, name, "srm");
   filestream_delete(eepf);
   if (save_backups_dir(bak, sizeof(bak), eepf))
      folder_clear(bak);
   settings->uints.autosave_interval    = 0;
   settings->bools.block_sram_overwrite = block;
   mode_start(name, bin);
   fill_pathname_join(core_dir, dir, "save_core", sizeof(core_dir));
   snprintf(base, sizeof(base), "%s.state", name);
   fill_pathname_join(st, core_dir, base, sizeof(st));
   filestream_delete(st);
   core_eep()[0] = 0x31;
   command_event(CMD_EVENT_SAVE_STATE, NULL);
   end = cpu_features_get_time_usec() + 10000000;
   while (!path_is_valid(st) && cpu_features_get_time_usec() < end)
      passes(1);
   CHECK(path_is_valid(st), "steep %s: no state saved", name);
   passes(3);
   core_eep()[0] = 0x32;
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   memcpy(e1, core_eep(), sizeof(e1));
   CHECK(file_holds(eepf, e1, sizeof(e1)), "steep %s: E1 not written", name);
   n    = core_unserializes();
   mark = strlen(core_log());
   command_event(CMD_EVENT_LOAD_STATE, NULL);
   steep_wait(n);
   CHECK(core_unserializes() != n, "steep %s: no state load", name);
   passes(3);
   CHECK(core_eep()[0] == (back ? 0x32 : 0x31) && eep_told(mark) == back,
         "steep %s block %d: eep 0x%02x after the load, told %u", name,
         block, core_eep()[0], eep_told(mark));
   core_eep()[0] = 0x33;
   n    = core_unserializes();
   mark = strlen(core_log());
   command_event(CMD_EVENT_UNDO_LOAD_STATE, NULL);
   steep_wait(n);
   CHECK(core_eep()[0] == (back ? 0x33 : 0x32) && eep_told(mark) == back,
         "steep %s block %d: eep 0x%02x after Undo Load, told %u", name,
         block, core_eep()[0], eep_told(mark));
   core_eep()[1] ^= 0xff;
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   switch_to(idle_bin);
   CHECK(copies_holding(bak, eepf, SAVE_BACKUP_BEFORE_STATE_LOAD, e1,
            sizeof(e1)) == 1,
         "steep %s block %d: no copy of the save before the load", name,
         block);
   settings->bools.block_sram_overwrite = was;
   filestream_delete(bin);
   filestream_delete(st);
   filestream_delete(eepf);
   filestream_delete(srmf);
   folder_clear(bak);
}

static void lane_steep(void)
{
   unsigned before = failures;
   lane_steep_at("steepg", false);
   lane_steep_at("steepg", true);
   lane_steep_at("steeps", false);
   lane_steep_at("steeps", true);
   printf("[%s] steep\n", failures == before ? "ok" : "FAIL");
}

/* Run-ahead's loads put nothing back: a shared eep keeps what the game
 * wrote, and the core is not told. */
static void lane_steep_ahead(void)
{
   static char bin[PATH_MAX_LENGTH];
   static char p[PATH_MAX_LENGTH];
   settings_t *settings = config_get_ptr();
   unsigned before      = failures;
   unsigned n;
   size_t mark;

   mode_start("steeps", bin);
   settings->bools.run_ahead_enabled            = true;
   settings->uints.run_ahead_frames             = 1;
   settings->bools.run_ahead_secondary_instance = false;
   passes(3);
   core_eep()[0] = 0x44;
   n    = core_unserializes();
   mark = strlen(core_log());
   passes(5);
   settings->bools.run_ahead_enabled = false;
   CHECK(core_unserializes() > n, "steep_ahead: run-ahead did not run");
   CHECK(core_eep()[0] == 0x44 && !eep_told(mark),
         "steep_ahead: eep 0x%02x, told %u", core_eep()[0], eep_told(mark));
   switch_to(idle_bin);
   filestream_delete(bin);
   lane_file(p, "steeps", "eep");
   filestream_delete(p);
   lane_file(p, "steeps", "srm");
   filestream_delete(p);
   printf("[%s] steep_ahead\n", failures == before ? "ok" : "FAIL");
}

#if defined(HAVE_REWIND) && defined(HAVE_COMMAND)
static bool rewind_key;

static void rewind_poll(command_t *cmd)
{
   cmd->state[RARCH_REWIND] = rewind_key;
}

static void rewind_reply(command_t *cmd, const char *data, size_t len) { }

/* Card A gives way to B mid-game: none of A's bytes come back into B's
 * memory or file by a rewind past the change (@way 0), the hotkey (1) or
 * REWIND_SECONDS (2) before B's fill, or preemptive frames (3). B has no
 * file, or with @found its own. */
static void card_change(unsigned way, bool found)
{
   static char bin[PATH_MAX_LENGTH];
   static char a[PATH_MAX_LENGTH];
   static char b[PATH_MAX_LENGTH];
   static command_t cmd;
   unsigned char want[CARD_SIZE];
   unsigned char was[CARD_SIZE];
   unsigned loads;
   settings_t *settings           = config_get_ptr();
   runloop_state_t *rl            = runloop_state_get_ptr();
   input_driver_state_t *input_st = input_state_get_ptr();
   command_t *had                 = input_st->command[1];
   bool rewind_enable             = settings->bools.rewind_enable;
   bool preempt_enable            = settings->bools.preemptive_frames_enable;
   unsigned frames                = settings->uints.run_ahead_frames;

   memset(&cmd, 0, sizeof(cmd));
   cmd.poll    = rewind_poll;
   cmd.replier = rewind_reply;
   lane_file(a, "cardswap-a", "mcr");
   lane_file(b, "cardswap-b", "mcr");
   memset(want, 7, sizeof(want));
   memset(was, 0x5a, sizeof(was));
   filestream_write_file(a, want, sizeof(want));
   filestream_delete(b);
   mode_start("cardswap", bin);
   log_mark = strlen(core_log());
   core_late(1, a, 0);
   run_until(registered);
   CHECK(!memcmp(core_card(), want, sizeof(want)),
         "card change %u %d: A was not loaded", way, found);
   memset(want, found ? 9 : 0, sizeof(want));
   if (found)
      filestream_write_file(b, want, sizeof(want));
   memcpy(core_card(), was, sizeof(was));
   if (way < 3)
   {
      settings->bools.rewind_enable = true;
      command_event(CMD_EVENT_REWIND_INIT, NULL);
   }
#ifdef HAVE_RUNAHEAD
   else
   {
      settings->bools.preemptive_frames_enable = true;
      settings->uints.run_ahead_frames         = 4;
      command_event(CMD_EVENT_PREEMPT_UPDATE, NULL);
      CHECK(rl->preempt_data, "card change %u %d: no preemptive frames",
            way, found);
   }
#endif
   passes(10);
   CHECK(way == 3 || rl->rewind_st.state, "card change %u %d: no rewind",
         way, found);

   core_late(1, b, 0);
   passes(1);
   CHECK(event_save_items_fill_pending() && !core_card()[0],
         "card change %u %d: B is not waiting for its fill", way, found);
   loads = core_unserializes();
   if (way == 1)
   {
      rewind_key              = true;
      cmd.state[RARCH_REWIND] = true;
      input_st->command[1]    = &cmd;
   }
   else if (way == 2)
      CHECK(!command_rewind_seconds(&cmd, "1"),
            "card change %u %d: the command is taken before the fill", way,
            found);
   /* The frame that fills B */
   passes(1);
   rewind_key           = false;
   input_st->command[1] = had;
   CHECK(core_unserializes() == loads,
         "card change %u %d: a state loaded before the fill", way, found);
   passes(2);
   CHECK(!memcmp(core_card(), want, sizeof(want)),
         "card change %u %d: B does not hold its own save (%02x)", way,
         found, core_card()[0]);
   if (!way)
      state_manager_rewind_steps(&rl->rewind_st, 1000);
   else if (way == 3)
   {
      rl->flags |= RUNLOOP_FLAG_INPUT_IS_DIRTY;
      passes(1);
   }
   CHECK(!memcmp(core_card(), want, sizeof(want)),
         "card change %u %d: A's bytes are back (%02x)", way, found,
         core_card()[0]);

   /* B rewinds as A did */
   if (way == 1 || way == 2)
   {
      passes(10);
      loads = core_unserializes();
      if (way == 1)
      {
         rewind_key              = true;
         cmd.state[RARCH_REWIND] = true;
         input_st->command[1]    = &cmd;
      }
      else
         CHECK(command_rewind_seconds(&cmd, "1"),
               "card change %u %d: the command is refused after the fill",
               way, found);
      passes(3);
      rewind_key           = false;
      input_st->command[1] = had;
      CHECK(core_unserializes() > loads,
            "card change %u %d: no rewind after the fill", way, found);
   }
   command_event(CMD_EVENT_REWIND_DEINIT, NULL);
   settings->bools.rewind_enable            = rewind_enable;
   settings->bools.preemptive_frames_enable = preempt_enable;
   settings->uints.run_ahead_frames         = frames;
#ifdef HAVE_RUNAHEAD
   command_event(CMD_EVENT_PREEMPT_UPDATE, NULL);
#endif
   core_card()[1] = 0x42;
   memcpy(want, core_card(), sizeof(want));
   switch_to(idle_bin);
   CHECK(file_holds(a, was, sizeof(was)),
         "card change %u %d: A's file does not hold its last bytes", way,
         found);
   CHECK(!want[0] == !found && file_holds(b, want, sizeof(want)),
         "card change %u %d: B's file does not hold its own bytes", way,
         found);
   filestream_delete(a);
   filestream_delete(b);
   lane_file(a, "cardswap", "srm");
   filestream_delete(a);
   filestream_delete(bin);
}

static void lane_card_change(void)
{
   unsigned way;
   unsigned before = failures;
   for (way = 0; way < 4; way++)
   {
#ifndef HAVE_RUNAHEAD
      if (way == 3)
         break;
#endif
      card_change(way, false);
      card_change(way, true);
   }
   printf("[%s] card change\n", failures == before ? "ok" : "FAIL");
}
#endif

static bool replay_on(void)
{
   return input_state_get_ptr()->bsv_movie_state_handle != NULL;
}

static void replay_wait(bool on)
{
   retro_time_t end = cpu_features_get_time_usec() + 10000000;
   while (replay_on() != on && cpu_features_get_time_usec() < end)
      passes(1);
}

/* A replay starts from its state, which rolls back a shared eep kept in
 * states (steeps), or no save at all (oldcore's save RAM): the file
 * written since the recording is copied before the next write over
 * it, and nothing is put back, so the replay plays as recorded. */
static void lane_replay_at(const char *name)
{
   static char bin[PATH_MAX_LENGTH];
   static char bak[PATH_MAX_LENGTH];
   static char rp[PATH_MAX_LENGTH];
   static char eepf[PATH_MAX_LENGTH];
   static char srmf[PATH_MAX_LENGTH];
   char base[64];
   unsigned char saved[SRM_SIZE];
   bool old             = !strcmp(name, "oldcore");
   const char *file     = old ? srmf : eepf;
   unsigned char *mem;
   size_t len           = old ? 32 : EEP_SIZE;
   unsigned n;
   size_t mark;

   lane_file(eepf, name, "eep");
   lane_file(srmf, name, "srm");
   filestream_delete(eepf);
   filestream_delete(srmf);
   if (save_backups_dir(bak, sizeof(bak), file))
      folder_clear(bak);
   core_state_pad(1);
   mode_start(name, bin);
   snprintf(base, sizeof(base), "save_core/%s.replay0", name);
   fill_pathname_join(rp, dir, base, sizeof(rp));
   filestream_delete(rp);
   mem    = old ? core_wram() : core_eep();
   mem[0] = 0x31;
   passes(3);
   command_event(CMD_EVENT_RECORD_REPLAY, NULL);
   replay_wait(true);
   passes(200);
   command_event(CMD_EVENT_HALT_REPLAY, NULL);
   replay_wait(false);
   CHECK(path_is_valid(rp), "replay %s: nothing recorded", name);
   mem[0] = 0x32;
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   memcpy(saved, mem, len);
   CHECK(file_holds(file, saved, len), "replay %s: the save not written",
         name);
   n    = core_unserializes();
   mark = strlen(core_log());
   command_event(CMD_EVENT_PLAY_REPLAY, NULL);
   steep_wait(n);
   passes(3);
   CHECK(core_unserializes() != n && replay_on(), "replay %s: no replay",
         name);
   CHECK(mem[0] == (old ? 0x32 : 0x31) && !eep_told(mark),
         "replay %s: 0x%02x after its start, told %u", name, mem[0],
         eep_told(mark));
   command_event(CMD_EVENT_HALT_REPLAY, NULL);
   replay_wait(false);
   mem[1] ^= 0xff;
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   switch_to(idle_bin);
   CHECK(copies_holding(bak, file, SAVE_BACKUP_BEFORE_STATE_LOAD, saved,
            len) == 1,
         "replay %s: no copy of the save before the replay", name);
   core_state_pad(0);
   filestream_delete(bin);
   filestream_delete(rp);
   filestream_delete(eepf);
   filestream_delete(srmf);
   folder_clear(bak);
}

static void lane_replay(void)
{
   settings_t *settings = config_get_ptr();
   unsigned before      = failures;
   settings->uints.autosave_interval = 0;
   settings->ints.replay_slot        = 0;
   settings->bools.replay_auto_index = false;
   lane_replay_at("steeps");
   lane_replay_at("oldcore");
   printf("[%s] replay\n", failures == before ? "ok" : "FAIL");
}

/* Seeks a playing replay back and forth: the save from before it
 * stays in its file or a copy. */
static void replay_scrub(const char *bak, const char *eepf,
      const unsigned char *pre, const char *lane)
{
   input_driver_state_t *input_st = input_state_get_ptr();
   unsigned k;
   for (k = 0; k < 7; k++)
   {
      movie_seek_to_frame(input_st, 250);
      passes(4);
      movie_seek_to_frame(input_st, 70);
      passes(4);
      if (     !file_holds(eepf, pre, EEP_SIZE)
            && !copies_holding(bak, eepf, SAVE_BACKUP_BEFORE_STATE_LOAD,
               pre, EEP_SIZE))
      {
         CHECK(false, "%s: after %u seeks back the save from before the "
               "replay is in no file", lane, k + 1);
         return;
      }
   }
}

/* Plays the recorded replay, scrubs it and stops it: the saves are
 * backed up once, when it starts. */
static void replay_play_once(const char *bak, const char *eepf,
      const unsigned char *pre, const char *lane)
{
   const char *needle = "steeps.eep\" is backed up";
   unsigned backups   = log_count(needle);
   unsigned n         = core_unserializes();
   command_event(CMD_EVENT_PLAY_REPLAY, NULL);
   steep_wait(n);
   passes(3);
   CHECK(replay_on(), "%s: no replay", lane);
   replay_scrub(bak, eepf, pre, lane);
   command_event(CMD_EVENT_HALT_REPLAY, NULL);
   replay_wait(false);
   backups = log_count(needle) - backups;
   CHECK(backups == 1, "%s: %u backups in one playback", lane, backups);
}

/* A replay backs up the saves once per playback, when it starts. A
 * shared eep kept in states (steeps) is copied before the replay; seeking
 * back and forth makes no more copies, so that copy outlives the prune,
 * an earlier state load having taken the one copy it keeps. Playing the
 * replay again backs up once more. */
static void lane_replay_seek(void)
{
   static char bin[PATH_MAX_LENGTH];
   static char bak[PATH_MAX_LENGTH];
   static char rp[PATH_MAX_LENGTH];
   static char st[PATH_MAX_LENGTH];
   static char eepf[PATH_MAX_LENGTH];
   static char srmf[PATH_MAX_LENGTH];
   char core_dir[PATH_MAX_LENGTH];
   unsigned char pre[EEP_SIZE];
   unsigned char again[EEP_SIZE];
   settings_t *settings = config_get_ptr();
   bool was             = settings->bools.replay_checkpoint_deserialize;
   unsigned before      = failures;
   unsigned char *mem;
   unsigned n;
   retro_time_t end;

   settings->uints.autosave_interval             = 0;
   settings->ints.replay_slot                    = 3;
   settings->bools.replay_auto_index             = false;
   settings->bools.replay_checkpoint_deserialize = true;
   lane_file(eepf, "steeps", "eep");
   lane_file(srmf, "steeps", "srm");
   filestream_delete(eepf);
   filestream_delete(srmf);
   if (save_backups_dir(bak, sizeof(bak), eepf))
      folder_clear(bak);
   core_state_pad(1);
   mode_start("steeps", bin);
   mem = core_eep();
   fill_pathname_join(core_dir, dir, "save_core", sizeof(core_dir));
   fill_pathname_join(st, core_dir, "steeps.state", sizeof(st));
   filestream_delete(st);
   mem[0] = 0x10;
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   command_event(CMD_EVENT_SAVE_STATE, NULL);
   end = cpu_features_get_time_usec() + 10000000;
   while (!path_is_valid(st) && cpu_features_get_time_usec() < end)
      passes(1);
   passes(3);
   n = core_unserializes();
   command_event(CMD_EVENT_LOAD_STATE, NULL);
   steep_wait(n);
   passes(3);
   mem[0] = 0x11;
   command_event(CMD_EVENT_SAVE_FILES, NULL);

   /* eep 0x20 at the recording's start, 0x21-0x24 at its checkpoints */
   fill_pathname_join(rp, core_dir, "steeps.replay3", sizeof(rp));
   filestream_delete(rp);
   settings->uints.replay_checkpoint_interval = 1;
   mem[0] = 0x20;
   passes(3);
   command_event(CMD_EVENT_RECORD_REPLAY, NULL);
   replay_wait(true);
   passes(30);
   mem[0] = 0x21;
   passes(60);
   mem[0] = 0x22;
   passes(60);
   mem[0] = 0x23;
   passes(60);
   mem[0] = 0x24;
   passes(60);
   command_event(CMD_EVENT_HALT_REPLAY, NULL);
   replay_wait(false);
   settings->uints.replay_checkpoint_interval = 0;
   CHECK(path_is_valid(rp), "replay_seek: nothing recorded");

   mem[0] = 0x50;
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   memcpy(pre, mem, sizeof(pre));
   file_holds_wait(eepf, pre, EEP_SIZE);
   replay_play_once(bak, eepf, pre, "replay_seek");
   mem[0] = 0x60;
   memcpy(again, mem, sizeof(again));
   save_files_wait(eepf, again, EEP_SIZE);
   CHECK(copies_holding(bak, eepf, SAVE_BACKUP_BEFORE_STATE_LOAD, pre,
            EEP_SIZE) == 1,
         "replay_seek: no copy of the save from before the replay");
   printf("[%s] replay_seek\n", failures == before ? "ok" : "FAIL");

   before = failures;
   replay_play_once(bak, eepf, again, "replay_again");
   mem[1] ^= 0xff;
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   switch_to(idle_bin);
   CHECK(copies_holding(bak, eepf, SAVE_BACKUP_BEFORE_STATE_LOAD, again,
            EEP_SIZE) == 1,
         "replay_again: no copy of the save from before it played again");
   settings->bools.replay_checkpoint_deserialize = was;
   core_state_pad(0);
   filestream_delete(bin);
   filestream_delete(rp);
   filestream_delete(st);
   filestream_delete(eepf);
   filestream_delete(srmf);
   folder_clear(bak);
   printf("[%s] replay_again\n", failures == before ? "ok" : "FAIL");
}

/* steepsf: a shared eep with can_snapshot. E1 is saved; the game then
 * saves Y in two writes, and between them a user state load fails: no
 * image is put back, the core is not told, the file holds Y and the
 * copy before the load E1. */
static void lane_steep_failed_at(unsigned interval)
{
   static char bin[PATH_MAX_LENGTH];
   static char bak[PATH_MAX_LENGTH];
   static char st[PATH_MAX_LENGTH];
   static char eepf[PATH_MAX_LENGTH];
   static char srmf[PATH_MAX_LENGTH];
   char core_dir[PATH_MAX_LENGTH];
   char base[64];
   unsigned char e1[EEP_SIZE], y[EEP_SIZE], at_load[EEP_SIZE];
   unsigned char after;
   unsigned told;
   settings_t *settings = config_get_ptr();
   unsigned n;
   size_t mark;

   lane_file(eepf, "steepsf", "eep");
   lane_file(srmf, "steepsf", "srm");
   filestream_delete(eepf);
   if (save_backups_dir(bak, sizeof(bak), eepf))
      folder_clear(bak);
   settings->uints.autosave_interval = interval;
   mode_start("steepsf", bin);
   fill_pathname_join(core_dir, dir, "save_core", sizeof(core_dir));
   snprintf(base, sizeof(base), "%s.state", "steepsf");
   fill_pathname_join(st, core_dir, base, sizeof(st));
   core_eep()[0] = 0x32;
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   passes(5);
   memcpy(e1, core_eep(), sizeof(e1));
   CHECK(file_holds(eepf, e1, sizeof(e1)), "steep_failed: E1 not written");
   /* Shorter than any state: retro_unserialize() refuses it */
   filestream_write_file(st, "garbage!", 8);
   core_busy(1);
   core_eep()[0] = 0x40;
   memcpy(at_load, core_eep(), sizeof(at_load));
   passes(2);
   n    = core_unserializes();
   mark = strlen(core_log());
   command_event(CMD_EVENT_LOAD_STATE, NULL);
   steep_wait(n);
   CHECK(core_unserializes() != n, "steep_failed: no state load");
   passes(3);
   after = core_eep()[0];
   told  = eep_told(mark);
   CHECK(after == 0x40 && !told,
         "steep_failed iv %u: eep 0x%02x after the failed load, told %u",
         interval, after, told);
   core_eep()[1] = 0x41;
   memcpy(y, core_eep(), sizeof(y));
   y[0] = 0x40;
   passes(2);
   core_busy(0);
   passes(3);
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   passes(5);
   switch_to(idle_bin);
   CHECK(file_holds(eepf, y, sizeof(y)),
         "steep_failed iv %u: the game's save not in its file", interval);
   /* A timer image taken while the game saved makes the load save that
    * image, keeping E1 as its one mid-save copy first. */
   CHECK(   copies_holding(bak, eepf, SAVE_BACKUP_BEFORE_STATE_LOAD, e1,
               sizeof(e1)) == 1
         || (     interval
               && copies_holding(bak, eepf, SAVE_BACKUP_MID_SAVE, e1,
                     sizeof(e1)) == 1
               && copies_holding(bak, eepf, SAVE_BACKUP_BEFORE_STATE_LOAD,
                     at_load, sizeof(at_load)) == 1),
         "steep_failed iv %u: no copy of the save before the load",
         interval);
   settings->uints.autosave_interval = 0;
   filestream_delete(bin);
   filestream_delete(st);
   filestream_delete(eepf);
   filestream_delete(srmf);
   folder_clear(bak);
}

static void lane_steep_failed(void)
{
   unsigned before = failures;
   lane_steep_failed_at(0);
   lane_steep_failed_at(1);
   printf("[%s] steep_failed\n", failures == before ? "ok" : "FAIL");
}

/* steepgf: a per-game eep with can_snapshot and the timer on. The timer
 * writes E1; while the game saves again, a user state load rolls eep
 * back to O. A save of the files made at once, before a frame (the
 * network command, or with @suspend the platform's suspend, written
 * when it returns), writes O, and the copy before the load holds E1. */
static void lane_steep_rolled_at(bool suspend)
{
   static char bin[PATH_MAX_LENGTH];
   static char bak[PATH_MAX_LENGTH];
   static char st[PATH_MAX_LENGTH];
   static char eepf[PATH_MAX_LENGTH];
   static char srmf[PATH_MAX_LENGTH];
   char core_dir[PATH_MAX_LENGTH];
   char base[64];
   unsigned char o[EEP_SIZE], e1[EEP_SIZE];
   settings_t *settings = config_get_ptr();
   bool was             = settings->bools.block_sram_overwrite;
   unsigned n;
   retro_time_t end;

   lane_file(eepf, "steepgf", "eep");
   lane_file(srmf, "steepgf", "srm");
   filestream_delete(eepf);
   if (save_backups_dir(bak, sizeof(bak), eepf))
      folder_clear(bak);
   settings->uints.autosave_interval    = 1;
   settings->bools.block_sram_overwrite = false;
   mode_start("steepgf", bin);
   fill_pathname_join(core_dir, dir, "save_core", sizeof(core_dir));
   snprintf(base, sizeof(base), "%s.state", "steepgf");
   fill_pathname_join(st, core_dir, base, sizeof(st));
   filestream_delete(st);
   core_eep()[0] = 0x31;
   memcpy(o, core_eep(), sizeof(o));
   command_event(CMD_EVENT_SAVE_STATE, NULL);
   end = cpu_features_get_time_usec() + 10000000;
   while (!path_is_valid(st) && cpu_features_get_time_usec() < end)
      passes(1);
   CHECK(path_is_valid(st), "steep_rolled: no state saved");
   core_eep()[0] = 0x32;
   memcpy(e1, core_eep(), sizeof(e1));
   end = cpu_features_get_time_usec() + 30000000;
   while (     !file_holds(eepf, e1, sizeof(e1))
         && cpu_features_get_time_usec() < end)
      passes(1);
   CHECK(file_holds(eepf, e1, sizeof(e1)), "steep_rolled: E1 not written");
   core_busy(1);
   core_eep()[1] = 0x41;
   n = core_unserializes();
   command_event(CMD_EVENT_LOAD_STATE, NULL);
   /* Tasks only: no frame, so no check of the writer, until the save */
   end = cpu_features_get_time_usec() + 10000000;
   while (core_unserializes() == n && cpu_features_get_time_usec() < end)
      task_queue_check();
   CHECK(!memcmp(core_eep(), o, sizeof(o)),
         "steep_rolled: eep %02x %02x after the load", core_eep()[0],
         core_eep()[1]);
   core_busy(0);
   if (suspend)
   {
      retroarch_save_files_for_suspend();
      CHECK(file_holds(eepf, o, sizeof(o)),
            "steep_rolled: the suspend's save not written when it returned");
   }
   else
      command_event(CMD_EVENT_SAVE_FILES, NULL);
   passes(5);
   switch_to(idle_bin);
   CHECK(file_holds(eepf, o, sizeof(o)),
         "steep_rolled suspend %d: the rolled-back save not in its file",
         suspend);
   CHECK(copies_holding(bak, eepf, SAVE_BACKUP_BEFORE_STATE_LOAD, e1,
            sizeof(e1)) == 1,
         "steep_rolled suspend %d: no copy of the save before the load",
         suspend);
   settings->uints.autosave_interval    = 0;
   settings->bools.block_sram_overwrite = was;
   filestream_delete(bin);
   filestream_delete(st);
   filestream_delete(eepf);
   filestream_delete(srmf);
   folder_clear(bak);
}

static void lane_steep_rolled(void)
{
   unsigned before = failures;
   lane_steep_rolled_at(false);
   lane_steep_rolled_at(true);
   printf("[%s] steep_rolled\n", failures == before ? "ok" : "FAIL");
}

/* steepsr registers again inside retro_unserialize(): the restore of
 * that load is given up, the core is not told, and the save before the
 * load is copied. */
static void lane_steep_reregister(void)
{
   static char bin[PATH_MAX_LENGTH];
   static char bak[PATH_MAX_LENGTH];
   static char st[PATH_MAX_LENGTH];
   static char eepf[PATH_MAX_LENGTH];
   static char srmf[PATH_MAX_LENGTH];
   char core_dir[PATH_MAX_LENGTH];
   char base[64];
   unsigned char e1[EEP_SIZE];
   unsigned before = failures;
   unsigned n;
   size_t mark;
   retro_time_t end;

   lane_file(eepf, "steepsr", "eep");
   lane_file(srmf, "steepsr", "srm");
   filestream_delete(eepf);
   if (save_backups_dir(bak, sizeof(bak), eepf))
      folder_clear(bak);
   config_get_ptr()->uints.autosave_interval = 0;
   mode_start("steepsr", bin);
   fill_pathname_join(core_dir, dir, "save_core", sizeof(core_dir));
   snprintf(base, sizeof(base), "%s.state", "steepsr");
   fill_pathname_join(st, core_dir, base, sizeof(st));
   filestream_delete(st);
   core_eep()[0] = 0x31;
   command_event(CMD_EVENT_SAVE_STATE, NULL);
   end = cpu_features_get_time_usec() + 10000000;
   while (!path_is_valid(st) && cpu_features_get_time_usec() < end)
      passes(1);
   CHECK(path_is_valid(st), "steep_reregister: no state saved");
   passes(3);
   core_eep()[0] = 0x32;
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   passes(5);
   memcpy(e1, core_eep(), sizeof(e1));
   n    = core_unserializes();
   mark = strlen(core_log());
   command_event(CMD_EVENT_LOAD_STATE, NULL);
   steep_wait(n);
   CHECK(core_unserializes() != n, "steep_reregister: no state load");
   passes(3);
   CHECK(core_eep()[0] == 0x31 && !eep_told(mark),
         "steep_reregister: eep 0x%02x after the load, told %u",
         core_eep()[0], eep_told(mark));
   core_eep()[1] ^= 0xff;
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   passes(5);
   switch_to(idle_bin);
   CHECK(copies_holding(bak, eepf, SAVE_BACKUP_BEFORE_STATE_LOAD, e1,
            sizeof(e1)) == 1,
         "steep_reregister: no copy of the save before the load");
   filestream_delete(bin);
   filestream_delete(st);
   filestream_delete(eepf);
   filestream_delete(srmf);
   folder_clear(bak);
   printf("[%s] steep_reregister\n", failures == before ? "ok" : "FAIL");
}

static void lane_sload(void)
{
   unsigned before   = failures;
   unsigned interval = config_get_ptr()->uints.autosave_interval;
   lane_sload_at(0);
   lane_sload_at(1);
   config_get_ptr()->uints.autosave_interval = interval;
   printf("[%s] sload\n", failures == before ? "ok" : "FAIL");
}

/* A type change inside retro_load_game(), before this content's copy
 * folders are set: the copy is made at the item's first write, in this
 * content's folder, not in the last content's. */
static void lane_roots(void)
{
   static char bin[PATH_MAX_LENGTH];
   static char sub[PATH_MAX_LENGTH];
   static char sav[PATH_MAX_LENGTH];
   static char p[PATH_MAX_LENGTH];
   unsigned before = failures;

   fill_pathname_join(sub, dir, "roots", sizeof(sub));
   path_mkdir(sub);
   fill_pathname_join(bin, sub, "roots.bin", sizeof(bin));
   fill_pathname_join(sav, sub, "roots.sav", sizeof(sav));
   filestream_write_file(bin, "mode:roots", 10);
   filestream_write_file(sav, pattern, SRM_SIZE);
   ra_log_start();
   switch_to(bin);
   CHECK(mode_ran(), "roots did not run");
   core_wram()[2] = 0x77;
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   fill_pathname_join(p, sub, SAVE_BACKUPS_DIR, sizeof(p));
   CHECK(copies_holding_wait(p, sav, SAVE_BACKUP_CORE_CHANGED, pattern,
            SRM_SIZE, 1) == 1, "roots: no copy in the content's folder");
   folder_clear(p);
   fill_pathname_join(p, dir, SAVE_BACKUPS_DIR, sizeof(p));
   fill_pathname_join(p, p, "roots", sizeof(p));
   CHECK(copies_in(p, sav, SAVE_BACKUP_REASON_LAST) == 0,
         "roots: a copy in the last content's folder");
   folder_clear(p);
   switch_to(idle_bin);
   filestream_delete(bin);
   filestream_delete(sav);
   lane_file(p, "roots", "eep");
   filestream_delete(p);
   /* Save RAM, which no item replaces here. */
   lane_file(p, "roots", "srm");
   filestream_delete(p);
   tree_clear(sub);
   printf("[%s] roots\n", failures == before ? "ok" : "FAIL");
}

#ifndef _WIN32
/* A type named in retro_init(), another in retro_load_game(): the
 * file's bytes get their copy. */
static void lane_initname(void)
{
   static char bin[PATH_MAX_LENGTH];
   static char sub[PATH_MAX_LENGTH];
   static char sav[PATH_MAX_LENGTH];
   static char p[PATH_MAX_LENGTH];
   const char *named, *loaded;
   unsigned before = failures;

   fill_pathname_join(sub, dir, "initname", sizeof(sub));
   path_mkdir(sub);
   fill_pathname_join(bin, sub, "initname.bin", sizeof(bin));
   fill_pathname_join(sav, sub, "initname.sav", sizeof(sav));
   filestream_write_file(bin, "mode:initname", 13);
   filestream_write_file(sav, pattern, SRM_SIZE);
   setenv("SAVE_CORE_INIT_ITEM", sav, 1);
   switch_to(bin);
   unsetenv("SAVE_CORE_INIT_ITEM");
   CHECK(mode_ran(), "initname did not run");
   named  = strstr(core_log(), "init named");
   loaded = strstr(core_log(), "load initname.bin");
   CHECK(named && loaded && named < loaded,
         "initname: retro_init() did not name the item first");
   core_wram()[2] = 0x77;
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   fill_pathname_join(p, sub, SAVE_BACKUPS_DIR, sizeof(p));
   CHECK(copies_holding_wait(p, sav, SAVE_BACKUP_CORE_CHANGED, pattern,
            SRM_SIZE, 1) == 1, "initname: no copy of the file");
   folder_clear(p);
   switch_to(idle_bin);
   filestream_delete(bin);
   filestream_delete(sav);
   lane_file(p, "initname", "eep");
   filestream_delete(p);
   lane_file(p, "initname", "srm");
   filestream_delete(p);
   tree_clear(sub);
   printf("[%s] initname\n", failures == before ? "ok" : "FAIL");
}
#endif

#ifdef HAVE_CLOUDSYNC
static bool held_loaded(void)
{
   return !runloop_state_get_ptr()->content_switching
      && content_running()
      && strstr(core_log() + log_mark, "load held.bin");
}

/* Closing content whose saves a sync still holds: nothing is read,
 * written or copied, so the files stay as the sync leaves them. */
static void lane_held(void)
{
   content_ctx_info_t info;
   char bin[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   unsigned before = failures;

   lane_file(bin, "held", "bin");
   lane_file(srm, "held", "srm");
   filestream_write_file(bin, "held", 4);
   filestream_write_file(srm, pattern, sizeof(pattern));
   memset(&info, 0, sizeof(info));
   log_mark     = strlen(core_log());
   sync_running = true;
   path_set(RARCH_PATH_CORE, core_path);
   CHECK(task_push_load_content_with_core(bin, &info, CORE_TYPE_PLAIN,
            NULL, NULL), "held: did not start");
   run_until(held_loaded);
   sync_running = false;
   CHECK(held_loaded(), "held: did not load");
   CHECK(runloop_state_get_ptr()->save_load_hold != 0, "held: not held");
   CHECK(!strstr(core_log() + log_mark, "loaded")
         && !strstr(core_log() + log_mark, "run\n"),
         "held: filled or run:\n%s", core_log() + log_mark);
   /* What the core holds at the close is not the file's. */
   core_wram()[2] = 0x77;
   switch_to(idle_bin);
   CHECK(strstr(core_log() + log_mark, "unload\ndeinit\n") != NULL,
         "held: not closed:\n%s", core_log() + log_mark);
   CHECK(file_holds(srm, pattern, sizeof(pattern)), "held: written");
   CHECK(lane_files(srm, SAVE_BACKUP_REASON_LAST, 0, 0), "held: files");
   filestream_delete(bin);
   filestream_delete(srm);
   printf("[%s] held\n", failures == before ? "ok" : "FAIL");
}

#if defined(HAVE_THREADS) && defined(HAVE_CONFIGFILE)
static bool heldoff_held(void)
{
   return !runloop_state_get_ptr()->content_switching
      && content_running()
      && strstr(core_log() + log_mark, "load heldoff.bin");
}

/* Autosave is on, then off for content whose saves a sync holds: its
 * override says so, or with @netplay a client has none. The hold ends
 * inside a frame that began with autosave on; content loaded after it is
 * autosaved again. */
static void held_autosave(bool netplay)
{
   static char bin[PATH_MAX_LENGTH];
   static char off[PATH_MAX_LENGTH];
   static char cfg[PATH_MAX_LENGTH];
   content_ctx_info_t info;
   retro_time_t end;
   settings_t *settings = config_get_ptr();
   runloop_state_t *rl  = runloop_state_get_ptr();
   const char *why      = netplay ? "netplay" : "override";
#ifdef HAVE_NETWORKING
   unsigned port        = settings->uints.netplay_port;
   char server[sizeof(settings->paths.netplay_server)];
   strlcpy(server, settings->paths.netplay_server, sizeof(server));
#endif

   lane_file(snapshot_srm, "heldauto", "srm");
   lane_file(off, "heldoff", "bin");
   filestream_write_file(off, "mode:heldoff", 12);
   mode_start("heldauto", bin);
   settings->uints.autosave_interval = 1;
   command_event(CMD_EVENT_AUTOSAVE_INIT, NULL);
   CHECK(rl->flags & RUNLOOP_FLAG_AUTOSAVE,
         "held autosave, %s: not on at first", why);

   if (netplay)
   {
#ifdef HAVE_NETWORKING
      strlcpy(settings->paths.netplay_server, "127.0.0.1",
            sizeof(settings->paths.netplay_server));
      settings->uints.netplay_port = 1;
      netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_CLIENT, NULL);
#endif
   }
   else
   {
      fill_pathname_application_special(cfg, sizeof(cfg),
            APPLICATION_SPECIAL_DIRECTORY_CONFIG);
      fill_pathname_join(cfg, cfg, "save_core", sizeof(cfg));
      path_mkdir(cfg);
      fill_pathname_join(cfg, cfg, "heldoff.cfg", sizeof(cfg));
      filestream_write_file(cfg, "autosave_interval = \"0\"\n", 24);
   }

   memset(&info, 0, sizeof(info));
   log_mark     = strlen(core_log());
   sync_running = true;
   path_set(RARCH_PATH_CORE, core_path);
   CHECK(task_push_load_content_with_core(off, &info, CORE_TYPE_PLAIN,
            NULL, NULL), "held autosave, %s: did not start", why);
   run_until(heldoff_held);
   sync_running = false;
   CHECK(heldoff_held()
         && (rl->save_load_hold & SAVE_LOAD_HOLD_CLOUD_SYNC)
         && (rl->flags & RUNLOOP_FLAG_AUTOSAVE),
         "held autosave, %s: not held with autosave still on", why);
   runloop_save_load_release(SAVE_LOAD_HOLD_CLOUD_SYNC);
   run_until(mode_ran);
   CHECK(mode_ran() && !(rl->flags & RUNLOOP_FLAG_AUTOSAVE),
         "held autosave, %s: autosave is on", why);
#ifdef HAVE_NETWORKING
   if (netplay)
   {
      netplay_driver_ctl(RARCH_NETPLAY_CTL_DISABLE, NULL);
      command_event(CMD_EVENT_NETPLAY_DEINIT, NULL);
      strlcpy(settings->paths.netplay_server, server,
            sizeof(settings->paths.netplay_server));
      settings->uints.netplay_port = port;
   }
#endif

   mode_start("heldauto", bin);
   settings->uints.autosave_interval = 1;
   command_event(CMD_EVENT_AUTOSAVE_INIT, NULL);
   core_wram()[2] = 0x77;
   end            = cpu_features_get_time_usec() + 30000000;
   while (!snapshot_written() && cpu_features_get_time_usec() < end)
      run_until(snapshot_written);
   CHECK(snapshot_written(),
         "held autosave, %s: nothing is autosaved after it", why);

   settings->uints.autosave_interval = 0;
   switch_to(idle_bin);
   filestream_delete(bin);
   filestream_delete(off);
   filestream_delete(snapshot_srm);
   lane_file(snapshot_srm, "heldauto", "eep");
   filestream_delete(snapshot_srm);
   if (!netplay)
      filestream_delete(cfg);
}

static void lane_held_autosave(void)
{
   unsigned before = failures;
   held_autosave(false);
#ifdef HAVE_NETWORKING
   held_autosave(true);
#endif
   printf("[%s] held autosave\n", failures == before ? "ok" : "FAIL");
}
#endif
#endif

/* A core that stops registering the item in save RAM's place: the
 * next save writes the item's last image, then save RAM, given back,
 * over it, the longer image copied first (cut); the not-loaded copy
 * save RAM's first write owes after the leave is that same file. Later
 * saves and the close write save RAM, as without an item. */
static void lane_depart(void)
{
   static char b[PATH_MAX_LENGTH];
   static char bin[PATH_MAX_LENGTH];
   unsigned char last[SRM_SIZE];
   unsigned char ram[32];
   unsigned before = failures;

   lane_file(b, "depart", "srm");
   save_plant(b, pattern, SRM_SIZE);
   mode_start("depart", bin);
   memcpy(last, pattern, SRM_SIZE);
   last[1]        = 0x44;
   core_wram()[2] = 0x77;
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   CHECK(copied(b, SAVE_BACKUP_CUT, last, SRM_SIZE),
         "depart: no copy of the last image");
   CHECK(file_holds(b, core_wram(), 32), "depart: save RAM not saved");
   CHECK(log_count("(cut) before writing it") == 1,
         "depart: the copy not logged once");
   CHECK(log_count("(not-loaded) before writing it") == 1,
         "depart: save RAM's first write not owed a copy");
   core_wram()[3] = 0x33;
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   CHECK(file_holds(b, core_wram(), 32), "depart: a later save not saved");
   core_wram()[4] = 0x55;
   memcpy(ram, core_wram(), sizeof(ram));
   switch_to(idle_bin);
   CHECK(file_holds(b, ram, sizeof(ram)), "depart: the close not saved");
   CHECK(copied(b, SAVE_BACKUP_CUT, last, SRM_SIZE),
         "depart: the copy changed");
   CHECK(lane_files(b, SAVE_BACKUP_REASON_LAST, 1, 0), "depart: files");
   filestream_delete(b);
   filestream_delete(bin);
   printf("[%s] depart\n", failures == before ? "ok" : "FAIL");
}

/* Quitting with item workers running: the last images are written,
 * and (under SANITIZER) nothing reads a save file's record or an item
 * buffer after the close frees it. */
static void lane_quit(void)
{
   static char bin[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   unsigned char want[SRM_SIZE];
   unsigned before = failures;

   retro_time_t until;
   config_get_ptr()->uints.autosave_interval = 1;
   lane_file(srm, "quit", "srm");
   mode_start("quit", bin);
   /* The item's worker writes a change within its interval. */
   core_wram()[3] = 0x31;
   memset(want, 0, sizeof(want));
   want[3] = 0x31;
   until = cpu_features_get_time_usec() + 30000000;
   while (     !file_holds(srm, want, sizeof(want))
         && cpu_features_get_time_usec() < until)
      run_until(NULL);
   CHECK(file_holds(srm, want, sizeof(want)), "quit: no worker wrote");
   core_wram()[4] = 0x32;
   want[0] = 0x5a;
   want[4] = 0x32;
   retroarch_ctl(RARCH_CTL_MAIN_DEINIT, NULL);
   CHECK(!strcmp(core_log() + strlen(core_log()) - 14, "unload\ndeinit\n"),
         "quit: close order:\n%s", core_log());
   CHECK(file_holds(srm, want, sizeof(want)), "quit: not the last image");
   CHECK(lane_files(srm, SAVE_BACKUP_REASON_LAST, 0, 0), "quit: files");
   filestream_delete(bin);
   filestream_delete(srm);
   printf("[%s] quit\n", failures == before ? "ok" : "FAIL");
}

/* Thirty SAVE_FILES of a changed save, each on the main thread: its
 * record is written at the close. The next session's, at version "2",
 * once more, with the first write kept. */
static void lane_record_once(void)
{
   static char bin[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   struct save_record r;
   unsigned i;
   unsigned before = failures;

   lane_file(srm, "recordonce", "srm");
   mode_start("recordonce", bin);
   CHECK(save_backups_record_path(rec, sizeof(rec), srm),
         "record_once: no record path");
   for (i = 0; i < 30; i++)
   {
      core_wram()[5] = (unsigned char)(i + 1);
      command_event(CMD_EVENT_SAVE_FILES, NULL);
   }
   CHECK(path_is_valid(srm) && !path_is_valid(rec),
         "record_once: not saved, or the record written before the close");
   switch_to(idle_bin);
   if (save_backups_record_read(rec, &r))
   {
      CHECK(     string_is_equal(r.save, srm)
              && string_is_equal(r.core_name, "save_core")
              && string_is_equal(r.core_version, "1")
              && *r.first_written
              && string_is_equal(r.first_written, r.last_written),
            "record_once: save %s, core %s %s, written %s %s",
            r.save ? r.save : "-", r.core_name ? r.core_name : "-",
            r.core_version ? r.core_version : "-", r.first_written,
            r.last_written);
      /* Backdated: a first write carried over tells from a new one */
      strlcpy(r.first_written, "2000-01-02T03:04:05",
            sizeof(r.first_written));
      CHECK(save_backups_record_write(rec, &r, NULL, false),
            "record_once: not backdated");
      save_backups_record_free(&r);
   }
   else
      CHECK(0, "record_once: no record at the close");

   core_version("2");
   switch_to(bin);
   core_wram()[5] = 0x55;
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   switch_to(idle_bin);
   core_version("1");
   if (save_backups_record_read(rec, &r))
   {
      CHECK(     string_is_equal(r.core_version, "2")
              && string_is_equal(r.first_written, "2000-01-02T03:04:05"),
            "record_once: version %s, first written %s",
            r.core_version ? r.core_version : "-", r.first_written);
      save_backups_record_free(&r);
   }
   else
      CHECK(0, "record_once: no record after the second session");
   filestream_delete(bin);
   filestream_delete(srm);
   filestream_delete(rec);
   printf("[%s] record_once\n", failures == before ? "ok" : "FAIL");
}


/* One changed SAVE_FILES of the running content's save RAM */
static void save_changed(unsigned at)
{
   core_wram()[at] ^= 0xff;
   command_event(CMD_EVENT_SAVE_FILES, NULL);
}

/* A save an older core version wrote, or one with no record: one
 * core-changed copy at the first write, none at the second; a record
 * of this version: none. Never the type's notice. */
static void lane_core_changed_copy(void)
{
   static char bin[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   char bak[PATH_MAX_LENGTH];
   unsigned before = failures;

   lane_file(srm, "ccopy", "srm");
   filestream_write_file(srm, pattern, SRM_SIZE);
   CHECK(record_plant(srm, "0", rec), "core_changed_copy: no record");
   CHECK(save_backups_dir(bak, sizeof(bak), srm),
         "core_changed_copy: no copy folder");
   mode_start("ccopy", bin);
   save_changed(5);
   CHECK(copies_holding_wait(bak, srm, SAVE_BACKUP_CORE_CHANGED, pattern,
            SRM_SIZE, 1) == 1,
         "core_changed_copy: older version, first write");
   save_changed(6);
   switch_to(idle_bin);
   CHECK(lane_files(srm, SAVE_BACKUP_CORE_CHANGED, 1, 0),
         "core_changed_copy: older version, second write");

   /* No record, the save there */
   filestream_delete(rec);
   folder_clear(bak);
   switch_to(bin);
   save_changed(5);
   switch_to(idle_bin);
   CHECK(lane_files(srm, SAVE_BACKUP_CORE_CHANGED, 1, 0),
         "core_changed_copy: no record");

   /* The record the last session wrote: this version */
   CHECK(path_is_valid(rec), "core_changed_copy: no record written");
   folder_clear(bak);
   switch_to(bin);
   save_changed(5);
   switch_to(idle_bin);
   CHECK(lane_files(srm, SAVE_BACKUP_CORE_CHANGED, 0, 0),
         "core_changed_copy: this version");
   CHECK(log_count("The save type of") == 0,
         "core_changed_copy: a type notice");
   folder_clear(bak);
   filestream_delete(bin);
   filestream_delete(srm);
   filestream_delete(rec);
   printf("[%s] core_changed_copy\n", failures == before ? "ok" : "FAIL");
}

/* @srm's record as another device that shares the folder wrote it: core
 * @name, a build of its own, and the content at its own path, with
 * @crc32 ("" for none) */
static void record_plant_other(const char *srm, const char *name,
      const char *crc32, char *rec)
{
   char text[512];
   snprintf(text, sizeof(text), "{\"version\": 1, \"device\": \"zzzz\",\n"
         " \"content\": {\"crc32\": \"%s\", \"path\": \"/storage/roms/x.bin\"},\n"
         " \"core\": {\"name\": \"%s\", \"version\": \"1 (other)\"}}\n",
         crc32, name);
   CHECK(   save_backups_record_path(rec, PATH_MAX_LENGTH, srm)
         && filestream_write_file(rec, text, (int64_t)strlen(text)),
         "%s: no record", srm);
}

/* A save folder two devices share: the other's path and core build owe
 * nothing here; another core's name does, and another CRC */
static void lane_record_other_device(void)
{
   static char bin[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   char bak[PATH_MAX_LENGTH];
   unsigned char theirs[SRM_SIZE];
   unsigned i;
   unsigned before = failures;

   lane_file(srm, "shared", "srm");
   CHECK(save_backups_dir(bak, sizeof(bak), srm),
         "record_other_device: no copy folder");
   mode_start("shared", bin);
   save_changed(5);
   switch_to(idle_bin);
   folder_clear(bak);
   for (i = 0; i < 4; i++)
   {
      memset(theirs, 0x50 + i, sizeof(theirs));
      filestream_write_file(srm, theirs, SRM_SIZE);
      record_plant_other(srm, i == 2 ? "other_core" : "save_core",
            i == 3 ? "0badf00d" : "", rec);
      ra_log_start();
      if (i == 3)
         switch_to_ui(bin, "1a2b3c4d|crc");
      else
         switch_to(bin);
      save_changed(5);
      switch_to(idle_bin);
      CHECK(   lane_files(srm, SAVE_BACKUP_CORE_CHANGED, i >= 2, 0)
            && lane_files(srm, SAVE_BACKUP_OTHER_CONTENT, i == 3, 0)
            && log_count("was written by another game") == (i == 3),
            "record_other_device: switch %u: %u core-changed, "
            "%u other-content, %u notices", i,
            copies_in(bak, srm, SAVE_BACKUP_CORE_CHANGED),
            copies_in(bak, srm, SAVE_BACKUP_OTHER_CONTENT),
            log_count("was written by another game"));
   }
   folder_clear(bak);
   filestream_delete(bin);
   filestream_delete(srm);
   filestream_delete(rec);
   printf("[%s] record_other_device\n", failures == before ? "ok" : "FAIL");
}

/* Two games of one name in two folders, one save: the second's first
 * write copies the first's save, told once; the second again, no
 * more. */
static void lane_other_content_copy(void)
{
   static char md[PATH_MAX_LENGTH];
   static char gg[PATH_MAX_LENGTH];
   char p[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   char bak[PATH_MAX_LENGTH];
   unsigned before = failures;

   fill_pathname_join(p, dir, "oc", sizeof(p));
   fill_pathname_join(md, p, "md", sizeof(md));
   fill_pathname_join(gg, p, "gg", sizeof(gg));
   path_mkdir(md);
   path_mkdir(gg);
   fill_pathname_join(md, md, "Dynamite Headdy.bin", sizeof(md));
   fill_pathname_join(gg, gg, "Dynamite Headdy.bin", sizeof(gg));
   filestream_write_file(md, "mode:ocopy", 10);
   filestream_write_file(gg, "mode:ocopy", 10);
   fill_pathname_join(srm, dir, "Dynamite Headdy.srm", sizeof(srm));
   filestream_delete(srm);
   ra_log_start();
   switch_to(md);
   save_changed(5);
   switch_to(gg);
   CHECK(     save_backups_dir(bak, sizeof(bak), srm)
           && save_backups_record_path(rec, sizeof(rec), srm)
           && path_is_valid(rec),
         "other_content_copy: no record of the first game");
   save_changed(5);
   switch_to(idle_bin);
   CHECK(     lane_files(srm, SAVE_BACKUP_OTHER_CONTENT, 1, 0)
           && log_count("was written by another game") == 1,
         "other_content_copy: second game, %u notices",
         log_count("was written by another game"));
   switch_to(gg);
   save_changed(6);
   switch_to(idle_bin);
   CHECK(     lane_files(srm, SAVE_BACKUP_OTHER_CONTENT, 1, 0)
           && log_count("was written by another game") == 1,
         "other_content_copy: second game again, %u notices",
         log_count("was written by another game"));
   CHECK(lane_files(srm, SAVE_BACKUP_CORE_CHANGED, 0, 0),
         "other_content_copy: a core-changed copy");

   /* One path, two CRCs */
   folder_clear(bak);
   ra_log_start();
   switch_to_ui(gg, "1a2b3c4d|crc");
   save_changed(5);
   switch_to_ui(gg, "0badf00d|crc");
   save_changed(5);
   switch_to(idle_bin);
   CHECK(     lane_files(srm, SAVE_BACKUP_OTHER_CONTENT, 1, 0)
           && log_count("was written by another game") == 1,
         "other_content_copy: one path, two CRCs, %u notices",
         log_count("was written by another game"));
   folder_clear(bak);
   filestream_delete(md);
   filestream_delete(gg);
   filestream_delete(srm);
   filestream_delete(rec);
   path_basedir(md);
   path_rmdir(md);
   path_basedir(gg);
   path_rmdir(gg);
   path_rmdir(p);
   printf("[%s] other_content_copy\n", failures == before ? "ok" : "FAIL");
}

#if defined(HAVE_CLOUDSYNC) && defined(CORE_INSTANCE_HAVE_CONSOLES)
/* <name>1.bin and <name>2.bin, for a session of an old core */
static void session_files(const char *name, char *bin, char *bin2)
{
   char base[32];
   snprintf(base, sizeof(base), "%s1", name);
   lane_file(bin, base, "bin");
   snprintf(base, sizeof(base), "%s2", name);
   lane_file(bin2, base, "bin");
   filestream_write_file(bin, "mode:oldcore", 12);
   filestream_write_file(bin2, "mode:oldcore", 12);
}

static bool session_held(void)
{
   return    core_session_up()
          && !runloop_state_get_ptr()->content_switching
          && (runloop_state_get_ptr()->save_load_hold
             & SAVE_LOAD_HOLD_CLOUD_SYNC);
}

/* A session of @bin and @bin2 started as the menu starts one: both
 * consoles are up while a sync still holds the saves */
static void session_hold(const char *lane, const char *bin,
      const char *bin2)
{
   const char *roms[2];
   roms[0]      = bin;
   roms[1]      = bin2;
   log_mark     = strlen(core_log());
   sync_running = true;
   CHECK(task_push_load_session_with_core(core_path, roms, 2, NULL, NULL,
            NULL), "%s: the session did not start", lane);
   run_until_ms(session_held, 10000);
   sync_running = false;
   CHECK(session_held(), "%s: not up with its saves held", lane);
}

/* The sync over and the session running: console 2's save RAM */
static unsigned char *session_release(const char *lane)
{
   retro_ctx_memory_info_t mem;
   runloop_save_load_release(SAVE_LOAD_HOLD_CLOUD_SYNC);
   run_until_ms(mode_ran, 10000);
   CHECK(mode_ran(), "%s: did not run", lane);
   mem.id   = RUNLOOP_CONSOLE_MEMORY(1, RETRO_MEMORY_SAVE_RAM);
   mem.data = NULL;
   mem.size = 0;
   core_get_memory(&mem);
   CHECK(mem.data && mem.size == OLD_SRM_SIZE,
         "%s: console 2 has %u bytes of save RAM", lane,
         (unsigned)mem.size);
   return mem.size == OLD_SRM_SIZE ? (unsigned char*)mem.data : NULL;
}

/* The files of a closed session, and console 2's folder */
static void session_done(const char *bin, const char *bin2)
{
   char p[PATH_MAX_LENGTH];
   unsigned i;
   for (i = 0; i < 2; i++)
   {
      char rec[PATH_MAX_LENGTH];
      strlcpy(p, i ? bin2 : bin, sizeof(p));
      filestream_delete(p);
      path_remove_extension(p);
      strlcat(p, ".srm", sizeof(p));
      filestream_delete(p);
      if (save_backups_record_path(rec, sizeof(rec), p))
         filestream_delete(rec);
   }
   fill_pathname_join(p, dir, "player2", sizeof(p));
   path_rmdir(p);
}

/* Console 2's save has the record a run of its game alone left. In a
 * session whose saves were held, its first write makes no copy, tells
 * nothing and leaves that record; console 1's save gets one. */
static void lane_session_held_record(void)
{
   char bin[PATH_MAX_LENGTH];
   char bin2[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   unsigned char *ram;
   unsigned told;
   void *was       = NULL;
   int64_t len     = 0;
   unsigned before = failures;

   session_files("srec", bin, bin2);
   lane_file(srm, "srec2", "srm");
   switch_to(bin2);
   save_changed(5);
   switch_to(idle_bin);
   CHECK(     save_backups_record_path(rec, sizeof(rec), srm)
           && filestream_read_file(rec, &was, &len),
         "session_held_record: no record of the game alone");

   ra_log_start();
   session_hold("session_held_record", bin, bin2);
   if ((ram = session_release("session_held_record")))
   {
      unsigned char want[OLD_SRM_SIZE];
      ram[6] ^= 0xff;
      memcpy(want, ram, sizeof(want));
      save_changed(5);
      file_holds_wait(srm, want, sizeof(want));
      CHECK(file_holds(srm, want, sizeof(want)),
            "session_held_record: console 2's save not written");
   }
   switch_to(idle_bin);
   told = log_count("was written by another game");
   CHECK(lane_files(srm, SAVE_BACKUP_REASON_LAST, 0, 0) && !told,
         "session_held_record: a copy of console 2's save, or %u notices",
         told);
   CHECK(was && file_holds(rec, (const unsigned char*)was, (size_t)len),
         "session_held_record: console 2's record was written");
   free(was);
   lane_file(srm, "srec1", "srm");
   CHECK(     save_backups_record_path(rec, sizeof(rec), srm)
           && path_is_valid(rec),
         "session_held_record: no record of console 1's save");
   session_done(bin, bin2);
   printf("[%s] session_held_record\n", failures == before ? "ok" : "FAIL");
}

/* While console 2 is up and the saves are held, the sync puts a shorter
 * save in place of console 2's: it loads over what the core set up, not
 * over the older save. */
static void lane_session_held_reload(void)
{
   char bin[PATH_MAX_LENGTH];
   char bin2[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   unsigned char want[OLD_SRM_SIZE];
   unsigned char *ram;
   unsigned before = failures;

   session_files("sload", bin, bin2);
   lane_file(srm, "sload2", "srm");
   save_plant(srm, pattern, OLD_SRM_SIZE);
   session_hold("session_held_reload", bin, bin2);
   memset(want, 0, sizeof(want));
   memset(want, 0x77, OLD_SRM_SIZE / 2);
   filestream_write_file(srm, want, OLD_SRM_SIZE / 2);
   if ((ram = session_release("session_held_reload")))
      CHECK(!memcmp(ram, want, sizeof(want)),
            "session_held_reload: save RAM starts with %02x and ends with "
            "%02x", ram[0], ram[OLD_SRM_SIZE - 1]);
   switch_to(idle_bin);
   session_done(bin, bin2);
   printf("[%s] session_held_reload\n", failures == before ? "ok" : "FAIL");
}
#endif

/* A session recording a replay keeps no record: the one there is
 * neither read nor written, and no core-changed copy is made. */
static void lane_record_off_bsv(void)
{
   static char bin[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   char bsv[PATH_MAX_LENGTH];
   input_driver_state_t *input_st = input_state_get_ptr();
   void *was       = NULL;
   int64_t len     = 0;
   unsigned before = failures;

   lane_file(srm, "recoff", "srm");
   lane_file(bsv, "off", "bsv");
   filestream_write_file(srm, pattern, SRM_SIZE);
   CHECK(     record_plant(srm, "0", rec)
           && filestream_read_file(rec, &was, &len),
         "record_off_bsv: no record");
   strlcpy(input_st->bsv_movie_state.movie_start_path, bsv,
         sizeof(input_st->bsv_movie_state.movie_start_path));
   input_st->bsv_movie_state.flags |= BSV_FLAG_MOVIE_START_RECORDING;
   mode_start("recoff", bin);
   input_st->bsv_movie_state.flags &= ~BSV_FLAG_MOVIE_START_RECORDING;
   save_changed(5);
   command_event(CMD_EVENT_HALT_REPLAY, NULL);
   replay_wait(false);
   switch_to(idle_bin);
   CHECK(     lane_files(srm, SAVE_BACKUP_CORE_CHANGED, 0, 0)
           && was && file_holds(rec, (const unsigned char*)was,
              (size_t)len),
         "record_off_bsv: a copy, or the record read or written");
   free(was);
   filestream_delete(bin);
   filestream_delete(srm);
   filestream_delete(rec);
   filestream_delete(bsv);
   printf("[%s] record_off_bsv\n", failures == before ? "ok" : "FAIL");
}

/* A save another core version wrote, a game write, then a type change
 * that takes the waiting image: the image is copied for the type, the
 * file for the record at the next write, and nothing at later ones. */
static void lane_record_type_image(void)
{
   static char bin[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   char bak[PATH_MAX_LENGTH];
   unsigned char conv[SRM_SIZE];
   unsigned before = failures;

   lane_file(srm, "rectype", "srm");
   lane_file(bin, "rectype", "bin");
   filestream_write_file(srm, pattern, SRM_SIZE);
   CHECK(     record_plant(srm, "0", rec)
           && save_backups_dir(bak, sizeof(bak), srm),
         "record_type_image: no record");
   memcpy(conv, pattern, SRM_SIZE);
   conv[1] = 0x44;
   filestream_write_file(bin, "mode:typewait", 13);
   ra_log_start();
   switch_to(bin);
   settle_word = "run\nloaded 0 ";
   run_until(settled);
   CHECK(settled(), "record_type_image: no type change");
   save_changed(2);
   save_changed(3);
   switch_to(idle_bin);
   CHECK(     copies_in(bak, srm, SAVE_BACKUP_CORE_CHANGED) == 2
           && copies_holding(bak, srm, SAVE_BACKUP_CORE_CHANGED, conv,
              SRM_SIZE) == 1
           && copies_holding(bak, srm, SAVE_BACKUP_CORE_CHANGED, pattern,
              SRM_SIZE) == 1,
         "record_type_image: %u copies, %u of the image, %u of the file",
         copies_in(bak, srm, SAVE_BACKUP_CORE_CHANGED),
         copies_holding(bak, srm, SAVE_BACKUP_CORE_CHANGED, conv, SRM_SIZE),
         copies_holding(bak, srm, SAVE_BACKUP_CORE_CHANGED, pattern,
            SRM_SIZE));
   CHECK(log_count("The save type of") == 1,
         "record_type_image: not shown once");
   CHECK(lane_files(srm, SAVE_BACKUP_REASON_LAST, 2, 0),
         "record_type_image: files");
   folder_clear(bak);
   filestream_delete(bin);
   filestream_delete(srm);
   filestream_delete(rec);
   printf("[%s] record_type_image\n", failures == before ? "ok" : "FAIL");
}

/* A save item written and closed as one type, then the content again
 * with another type at its file: copied once before the first write and
 * shown once; nothing more when that type comes again. */
static void lane_type_relaunch_copy(void)
{
   static char bin[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   char bak[PATH_MAX_LENGTH];
   unsigned char first[SRM_SIZE];
   void *buf       = NULL;
   int64_t len     = 0;
   unsigned before = failures;

   lane_file(srm, "typeboot", "srm");
   CHECK(     save_backups_record_path(rec, sizeof(rec), srm)
           && save_backups_dir(bak, sizeof(bak), srm),
         "type_relaunch_copy: no record path");
   mode_start("typeboot", bin);
   save_changed(5);
   switch_to(idle_bin);
   memset(first, 0, sizeof(first));
   if (filestream_read_file(srm, &buf, &len) && len == SRM_SIZE)
      memcpy(first, buf, SRM_SIZE);
   free(buf);
   CHECK(     len == SRM_SIZE
           && lane_files(srm, SAVE_BACKUP_CORE_CHANGED, 0, 0),
         "type_relaunch_copy: the first session");

   core_boot_type(1);
   switch_to(bin);
   save_changed(6);
   switch_to(idle_bin);
   CHECK(     lane_files(srm, SAVE_BACKUP_CORE_CHANGED, 1, 0)
           && copies_holding(bak, srm, SAVE_BACKUP_CORE_CHANGED, first,
              SRM_SIZE) == 1,
         "type_relaunch_copy: %u copies, %u of the first type's save",
         copies_in(bak, srm, SAVE_BACKUP_CORE_CHANGED),
         copies_holding(bak, srm, SAVE_BACKUP_CORE_CHANGED, first,
            SRM_SIZE));
   CHECK(log_count("The save type of") == 1,
         "type_relaunch_copy: shown %u times",
         log_count("The save type of"));

   switch_to(bin);
   save_changed(7);
   switch_to(idle_bin);
   core_boot_type(0);
   CHECK(     lane_files(srm, SAVE_BACKUP_CORE_CHANGED, 1, 0)
           && log_count("The save type of") == 1,
         "type_relaunch_copy: the new type again, %u copies, shown %u "
         "times", copies_in(bak, srm, SAVE_BACKUP_CORE_CHANGED),
         log_count("The save type of"));
   folder_clear(bak);
   filestream_delete(bin);
   filestream_delete(srm);
   filestream_delete(rec);
   printf("[%s] type_relaunch_copy\n", failures == before ? "ok" : "FAIL");
}

/* Any task, finished or not */
static bool task_any(retro_task_t *task, void *data)
{
   (void)task;
   (void)data;
   return true;
}

static bool queue_empty(void)
{
   task_finder_data_t find;
   find.func     = task_any;
   find.userdata = NULL;
   return !task_queue_find(&find);
}

/* The task queue empty, 10 s at most: its worker runs when it is
 * scheduled, not within a count of passes */
static void queue_wait(void)
{
   unsigned i;
   run_until(queue_empty);
   for (i = 0; i < 10000 && !queue_empty(); i++)
   {
      retro_sleep(1);
      task_queue_check();
   }
}

/* The task queue threaded or not from here, through the setting each
 * load applies; what the setting was */
static bool tasks_threaded(bool on)
{
   settings_t *settings = config_get_ptr();
   bool was             = settings->bools.threaded_data_runloop_enable;
   queue_wait();
   settings->bools.threaded_data_runloop_enable = on;
   retroarch_task_queue_configure();
   task_queue_check();
   return was;
}

/* @bin loaded (from the companion UI with @ui_crc when not NULL), its
 * save changed and written, the task queue empty, closed: its save's
 * record in @r */
static bool crc_session(const char *bin, const char *ui_crc,
      struct save_record *r)
{
   char srm[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   bool got;
   memset(r, 0, sizeof(*r));
   if (ui_crc)
      switch_to_ui(bin, ui_crc);
   else
      switch_to(bin);
   strlcpy(srm, runloop_state_get_ptr()->name.savefile, sizeof(srm));
   save_changed(5);
   queue_wait();
   switch_to(idle_bin);
   got =    save_backups_record_path(rec, sizeof(rec), srm)
         && save_backups_record_read(rec, r);
   filestream_delete(srm);
   filestream_delete(rec);
   return got;
}

static void put_le(unsigned char *p, uint32_t v, unsigned n)
{
   unsigned i;
   for (i = 0; i < n; i++)
      p[i] = (unsigned char)(v >> (8 * i));
}

/* @path: a zip holding @member, stored */
static bool zip_stored(const char *path, const char *member,
      const void *data, size_t len)
{
   unsigned char *z;
   size_t name_len = strlen(member);
   size_t at       = 30 + name_len + len;
   size_t size     = at + 46 + name_len + 22;
   uint32_t crc    = encoding_crc32(0, (const uint8_t*)data, len);
   bool ok;
   if (!(z = (unsigned char*)calloc(1, size)))
      return false;
   put_le(z, 0x04034b50, 4);
   put_le(z + 4, 10, 2);
   put_le(z + 14, crc, 4);
   put_le(z + 18, (uint32_t)len, 4);
   put_le(z + 22, (uint32_t)len, 4);
   put_le(z + 26, (uint32_t)name_len, 2);
   memcpy(z + 30, member, name_len);
   memcpy(z + 30 + name_len, data, len);
   put_le(z + at, 0x02014b50, 4);
   put_le(z + at + 4, 20, 2);
   put_le(z + at + 6, 10, 2);
   put_le(z + at + 16, crc, 4);
   put_le(z + at + 20, (uint32_t)len, 4);
   put_le(z + at + 24, (uint32_t)len, 4);
   put_le(z + at + 28, (uint32_t)name_len, 2);
   memcpy(z + at + 46, member, name_len);
   put_le(z + at + 46 + name_len, 0x06054b50, 4);
   put_le(z + at + 46 + name_len + 8, 1, 2);
   put_le(z + at + 46 + name_len + 10, 1, 2);
   put_le(z + at + 46 + name_len + 12, (uint32_t)(46 + name_len), 4);
   put_le(z + at + 46 + name_len + 16, (uint32_t)at, 4);
   ok = filestream_write_file(path, z, (int64_t)size);
   free(z);
   return ok;
}

static struct retro_vfs_interface opens_iface;
static char opens_path[PATH_MAX_LENGTH];
static unsigned opens_seen;
#ifndef _WIN32
static char legacy_probe_path[PATH_MAX_LENGTH];
/* Written once a run, before legacy_staged_on says that its close is
 * awaited: files close on any thread */
static char legacy_staged_path[PATH_MAX_LENGTH];
static retro_atomic_int_t legacy_staged_on = RETRO_ATOMIC_INT_INITIALIZER(0);
static int64_t legacy_stat_size;
static bool legacy_read_fails;
static const unsigned char legacy_blank[SRM_SIZE];

static int RETRO_CALLCONV counting_close(struct retro_vfs_file_handle *file)
{
   bool arrives = retro_atomic_load_acquire_int(&legacy_staged_on)
      && string_is_equal(retro_vfs_file_get_path_impl(file), legacy_staged_path)
      && retro_atomic_cas_int(&legacy_staged_on, 1, 0);
   int result = retro_vfs_file_close_impl(file);
   if (arrives)
      filestream_write_file(legacy_probe_path, legacy_blank, sizeof(legacy_blank));
   return result;
}

static int64_t RETRO_CALLCONV counting_read(
      struct retro_vfs_file_handle *file, void *data, uint64_t len)
{
   if (legacy_read_fails
         && string_is_equal(retro_vfs_file_get_path_impl(file), legacy_probe_path))
      return -1;
   return retro_vfs_file_read_impl(file, data, len);
}
#endif

static struct retro_vfs_file_handle *RETRO_CALLCONV counting_open(
      const char *path, unsigned mode, unsigned hints)
{
   if (*opens_path && string_is_equal(path, opens_path))
      opens_seen++;
   return retro_vfs_file_open_impl(path, mode, hints);
}

/* Counts filestream opens of @path from now; NULL: stops */
static void opens_watch(const char *path)
{
   struct retro_vfs_interface_info info;
   memset(&opens_iface, 0, sizeof(opens_iface));
   opens_iface.get_path     = retro_vfs_file_get_path_impl;
   opens_iface.open         = counting_open;
   opens_iface.close        = retro_vfs_file_close_impl;
   opens_iface.size         = retro_vfs_file_size_impl;
   opens_iface.tell         = retro_vfs_file_tell_impl;
   opens_iface.seek         = retro_vfs_file_seek_impl;
   opens_iface.read         = retro_vfs_file_read_impl;
#ifndef _WIN32
   opens_iface.close        = counting_close;
   opens_iface.read         = counting_read;
#endif
   opens_iface.write        = retro_vfs_file_write_impl;
   opens_iface.flush        = retro_vfs_file_flush_impl;
   opens_iface.remove       = retro_vfs_file_remove_impl;
   opens_iface.rename       = retro_vfs_file_rename_impl;
   opens_iface.truncate     = retro_vfs_file_truncate_impl;
   opens_iface.stat         = retro_vfs_stat_impl;
   opens_iface.mkdir        = retro_vfs_mkdir_impl;
   opens_iface.stat_64      = retro_vfs_stat_64_impl;
   opens_iface.set_readonly = retro_vfs_set_readonly_impl;
   opens_iface.get_mtime    = retro_vfs_get_mtime_impl;
   opens_iface.set_mtime    = retro_vfs_set_mtime_impl;
   opens_seen    = 0;
   opens_path[0] = '\0';
   if (path)
      strlcpy(opens_path, path, sizeof(opens_path));
   info.required_interface_version = METADATA_REQUIRED_VFS_VERSION;
   info.iface = path ? &opens_iface : NULL;
   filestream_vfs_init(&info);
}

/* @len bytes of a pattern at @path; the bytes' CRC */
static uint32_t rom_write(const char *path, size_t len)
{
   size_t i;
   uint32_t crc;
   unsigned char *rom = (unsigned char*)malloc(len);
   if (!rom)
      return 0;
   for (i = 0; i < len; i++)
      rom[i] = (unsigned char)(i * 31 + (i >> 11));
   crc = encoding_crc32(0, rom, len);
   CHECK(filestream_write_file(path, rom, (int64_t)len), "%s: not written",
         path);
   free(rom);
   return crc;
}

#ifndef _WIN32
/* The content CRC each source gives the record, and none where there
 * is none */
static void lane_record_crc_sources(void)
{
   static char bin[PATH_MAX_LENGTH];
   char zip[PATH_MAX_LENGTH];
   struct save_record r;
   static const char member[] = "zip member bytes";
   static const unsigned char crc_none[] = { 0x9d, 0x0a, 0xd9, 0x6d };
   uint32_t crc;
   bool got;
   unsigned before = failures;

   lane_file(bin, "crcui", "bin");
   filestream_write_file(bin, "mode:crcui", 10);
   got = crc_session(bin, "1a2b3c4d|crc", &r);
   CHECK(got && r.has_crc && r.crc == 0x1a2b3c4d,
         "record_crc_sources: companion UI, %s %08x", got ? "record" : "none",
         (unsigned)r.crc);
   if (got)
      save_backups_record_free(&r);

   got = crc_session(bin, "00000000|crc", &r);
   CHECK(got && !r.has_crc,
         "record_crc_sources: companion UI placeholder, %s %08x",
         got ? "record" : "none", (unsigned)r.crc);
   if (got)
      save_backups_record_free(&r);
   filestream_delete(bin);

   lane_file(bin, "disc", "bin");
   filestream_write_file(bin, "mode:disc", 9);
   got = crc_session(bin, NULL, &r);
   CHECK(got && !r.has_crc, "record_crc_sources: fullpath, %s %08x",
         got ? "record" : "none", (unsigned)r.crc);
   if (got)
      save_backups_record_free(&r);
   filestream_delete(bin);

   setenv("SAVE_CORE_IN_MEMORY", "1", 1);
   lane_file(zip, "crczip", "zip");
   CHECK(zip_stored(zip, "m.bin", member, sizeof(member)),
         "record_crc_sources: no zip");
   crc = encoding_crc32(0, (const uint8_t*)member, sizeof(member));
   strlcpy(bin, zip, sizeof(bin));
   strlcat(bin, "#m.bin", sizeof(bin));
   got = crc_session(bin, NULL, &r);
   CHECK(got && r.has_crc && r.crc == crc,
         "record_crc_sources: zip member, %s %08x, wanted %08x",
         got ? "record" : "none", (unsigned)r.crc, (unsigned)crc);
   if (got)
      save_backups_record_free(&r);
   filestream_delete(zip);

   /* The archive's directory has no CRC to give (0): the bytes in
    * hand are hashed, and theirs is 0 too */
   lane_file(zip, "crczip0", "zip");
   CHECK(zip_stored(zip, "m.bin", crc_none, sizeof(crc_none)),
         "record_crc_sources: no zip");
   strlcpy(bin, zip, sizeof(bin));
   strlcat(bin, "#m.bin", sizeof(bin));
   got = crc_session(bin, NULL, &r);
   CHECK(got && r.has_crc && !r.crc && r.content_size == 4,
         "record_crc_sources: zip member with CRC 0, %s %08x",
         got ? (r.has_crc ? "record" : "no CRC") : "none", (unsigned)r.crc);
   if (got)
      save_backups_record_free(&r);
   filestream_delete(zip);

   lane_file(bin, "crcui", "bin");
   rom_write(bin, 1 << 20);
   got = crc_session(bin, "1a2b3c4d|crc", &r);
   CHECK(got && r.has_crc && r.crc == 0x1a2b3c4d,
         "record_crc_sources: companion UI in memory, %s %08x",
         got ? "record" : "none", (unsigned)r.crc);
   if (got)
      save_backups_record_free(&r);
   filestream_delete(bin);

   lane_file(bin, "crc1m", "bin");
   crc = rom_write(bin, 1 << 20);
   opens_watch(bin);
   got = crc_session(bin, NULL, &r);
   CHECK(     got && r.has_crc && r.crc == crc && opens_seen == 1,
         "record_crc_sources: 1 MiB in memory, %s %08x, wanted %08x, "
         "%u opens", got ? "record" : "none", (unsigned)r.crc,
         (unsigned)crc, opens_seen);
   if (got)
      save_backups_record_free(&r);
   opens_watch(NULL);
   filestream_delete(bin);

   lane_file(bin, "crc65m", "bin");
   rom_write(bin, (size_t)65 << 20);
   opens_watch(bin);
   got = crc_session(bin, NULL, &r);
   CHECK(got && !r.has_crc && opens_seen == 1,
         "record_crc_sources: 65 MiB in memory, %s %08x, %u opens",
         got ? "record" : "none", (unsigned)r.crc, opens_seen);
   if (got)
      save_backups_record_free(&r);
   opens_watch(NULL);
   filestream_delete(bin);
   unsetenv("SAVE_CORE_IN_MEMORY");
   printf("[%s] record_crc_sources\n", failures == before ? "ok" : "FAIL");
}

/* Soft-patched content gives no CRC: the bytes are not the file's */
static void lane_crc_patched_none(void)
{
   static const unsigned char ips[] = { 'P', 'A', 'T', 'C', 'H',
      0, 0, 1, 0, 1, 0x42, 'E', 'O', 'F' };
   static char bin[PATH_MAX_LENGTH];
   char patch[PATH_MAX_LENGTH];
   struct save_record r;
   bool got;
   unsigned before = failures;

   lane_file(bin, "crcpatch", "bin");
   lane_file(patch, "crcpatch", "ips");
   filestream_write_file(bin, "mode:crcpatch", 13);
   filestream_write_file(patch, ips, sizeof(ips));
   setenv("SAVE_CORE_IN_MEMORY", "1", 1);
   ra_log_start();
   got = crc_session(bin, NULL, &r);
   unsetenv("SAVE_CORE_IN_MEMORY");
   CHECK(log_count("[Patch] Found") == 1, "crc_patched_none: not patched");
   CHECK(got && !r.has_crc, "crc_patched_none: %s %08x",
         got ? "record" : "none", (unsigned)r.crc);
   if (got)
      save_backups_record_free(&r);
   filestream_delete(bin);
   filestream_delete(patch);
   printf("[%s] crc_patched_none\n", failures == before ? "ok" : "FAIL");
}
#endif

#ifndef _WIN32
/* The save search's lanes: saves in <dir>/find/saves, content in
 * <dir>/find/roms */
static char find_root[PATH_MAX_LENGTH];
static char find_saves[PATH_MAX_LENGTH];
static char find_roms[PATH_MAX_LENGTH];
static char find_conf[DIR_MAX_LENGTH];
/* save_folders.json, and where find_setup() keeps the run's */
static char find_folders[PATH_MAX_LENGTH];
static char find_folders_kept[PATH_MAX_LENGTH];
/* Where the content's saves go: find_saves, or its core's folder there */
static char find_dir[PATH_MAX_LENGTH];
/* Saves sorted by core while a lane's content runs */
static bool find_sorted;

/* Stats of one path, from any thread; stats under a prefix wait: on
 * the task thread with threads, each one without. */
static struct retro_vfs_interface stats_iface;
static char stats_path[PATH_MAX_LENGTH];
static retro_atomic_int_t stats_seen;
static retro_atomic_int_t stats_watching;
/* Every listing, of any folder */
static retro_atomic_int_t stats_dirs;
static char stall_prefix[PATH_MAX_LENGTH];
static retro_atomic_int_t stall_ms;
/* The held passes each stat waits for instead, from stall_passes() */
static retro_atomic_int_t stall_until;
/* Passes of the main loop with the content up and its saves held */
static retro_atomic_int_t held_passes;
/* Stats that began to wait, and those the main loop outran */
static retro_atomic_int_t stalls_begun;
static retro_atomic_int_t stalls_outrun;
/* Storage that ignores case: a stat of "x.SRM" answers for "x.srm" */
static retro_atomic_int_t stats_fold;
#ifdef HAVE_THREADS
static uintptr_t main_thread;
#endif

/* A stat of appear_on writes appear_data to appear_path, once */
static char appear_on[PATH_MAX_LENGTH];
static char appear_path[PATH_MAX_LENGTH];
static const unsigned char *appear_data;
static size_t appear_len;

/* @path, its extension lower-cased in @s while stats_fold is on */
static const char *stats_folded(char *s, const char *path)
{
   char *ext;
   if (!retro_atomic_load_acquire_int(&stats_fold))
      return path;
   strlcpy(s, path, PATH_MAX_LENGTH);
   for (ext = (char*)path_get_extension(s); *ext; ext++)
      if (*ext >= 'A' && *ext <= 'Z')
         *ext += 'a' - 'A';
   return s;
}

/* Without threads the stat is the main loop's own: only counted. The
 * bound ends a run whose main loop waits for this stat: 30 s with no
 * pass. */
static void stall_wait(void)
{
#ifdef HAVE_THREADS
   unsigned idle = 0;
   int seen      = retro_atomic_load_acquire_int(&held_passes);
   int end       = seen + retro_atomic_load_acquire_int(&stall_until);
   if (sthread_get_current_thread_id() == main_thread)
      return;
#endif
   retro_atomic_fetch_add_int(&stalls_begun, 1);
#ifdef HAVE_THREADS
   while (retro_atomic_load_acquire_int(&stall_until))
   {
      int now = retro_atomic_load_acquire_int(&held_passes);
      if (now >= end)
      {
         retro_atomic_fetch_add_int(&stalls_outrun, 1);
         return;
      }
      if (now != seen)
         idle = 0;
      else if (++idle >= 30000)
         return;
      seen = now;
      retro_sleep(1);
   }
#endif
}

static int RETRO_CALLCONV stats_stat(const char *path, int64_t *size)
{
   int ret;
   unsigned ms = (unsigned)retro_atomic_load_acquire_int(&stall_ms);
   if (     retro_atomic_load_acquire_int(&stats_watching)
         && string_is_equal(path, stats_path))
      retro_atomic_fetch_add_int(&stats_seen, 1);
   if (*appear_on && string_is_equal(path, appear_on))
   {
      appear_on[0] = '\0';
      filestream_write_file(appear_path, appear_data, (int64_t)appear_len);
   }
   if (ms && *stall_prefix && string_starts_with(path, stall_prefix))
   {
#ifdef HAVE_THREADS
      if (sthread_get_current_thread_id() != main_thread)
         retro_sleep(ms);
#else
      retro_sleep(10);
#endif
   }
   if (     retro_atomic_load_acquire_int(&stall_until)
         && string_starts_with(path, stall_prefix))
      stall_wait();
   if (retro_atomic_load_acquire_int(&stats_fold))
   {
      char folded[PATH_MAX_LENGTH];
      return retro_vfs_stat_64_impl(stats_folded(folded, path), size);
   }
   ret = retro_vfs_stat_64_impl(path, size);
   if (     (ret & RETRO_VFS_STAT_IS_VALID) && size
         && string_is_equal(path, legacy_probe_path))
      *size = legacy_stat_size;
   return ret;
}

static struct retro_vfs_dir_handle *RETRO_CALLCONV stats_opendir(
      const char *dir, bool include_hidden)
{
   retro_atomic_fetch_add_int(&stats_dirs, 1);
   if (     retro_atomic_load_acquire_int(&stats_watching)
         && string_is_equal(dir, stats_path))
      retro_atomic_fetch_add_int(&stats_seen, 1);
   return retro_vfs_opendir_impl(dir, include_hidden);
}

static int RETRO_CALLCONV stats_mtime(const char *path, int64_t *mtime)
{
   char folded[PATH_MAX_LENGTH];
   return retro_vfs_get_mtime_impl(stats_folded(folded, path), mtime);
}

/* As save_find.c: where case counts, a second stat with the extension
 * upper-cased */
#if defined(_WIN32) || (defined(__APPLE__) && !TARGET_OS_IPHONE)
#define FIND_CASE_STAT 0
#else
#define FIND_CASE_STAT 1
#endif

static void stats_hook(bool on)
{
   struct retro_vfs_interface_info info;
   memset(&stats_iface, 0, sizeof(stats_iface));
   stats_iface.stat         = retro_vfs_stat_impl;
   stats_iface.mkdir        = retro_vfs_mkdir_impl;
   stats_iface.stat_64      = stats_stat;
   stats_iface.set_readonly = retro_vfs_set_readonly_impl;
   stats_iface.get_mtime    = stats_mtime;
   stats_iface.set_mtime    = retro_vfs_set_mtime_impl;
   stats_iface.opendir         = stats_opendir;
   stats_iface.readdir         = retro_vfs_readdir_impl;
   stats_iface.dirent_get_name = retro_vfs_dirent_get_name_impl;
   stats_iface.dirent_is_dir   = retro_vfs_dirent_is_dir_impl;
   stats_iface.closedir        = retro_vfs_closedir_impl;
   stats_iface.dirent_stat     = retro_vfs_dirent_stat_impl;
#ifdef HAVE_THREADS
   main_thread = sthread_get_current_thread_id();
#endif
   info.required_interface_version = METADATA_REQUIRED_VFS_VERSION;
   info.iface = on ? &stats_iface : NULL;
   path_vfs_init(&info);
   dirent_vfs_init(&info);
}

/* Counts the stats and listings of @path from now; "": none */
static void stats_watch(const char *path)
{
   retro_atomic_store_release_int(&stats_watching, 0);
   /* A stat that loaded the old flag may still read the path */
   if (!*path)
      return;
   strlcpy(stats_path, path, sizeof(stats_path));
   retro_atomic_store_release_int(&stats_seen, 0);
   retro_atomic_store_release_int(&stats_watching, 1);
}

static unsigned stats_of(const char *path)
{
   if (     !retro_atomic_load_acquire_int(&stats_watching)
         || !string_is_equal(path, stats_path))
      return 0;
   return (unsigned)retro_atomic_load_acquire_int(&stats_seen);
}

/* Stats of paths starting with @prefix wait @ms (threads); 0: none */
static void stall(const char *prefix, unsigned ms)
{
   retro_atomic_store_release_int(&stall_ms, 0);
   retro_atomic_store_release_int(&stall_until, 0);
   /* A stat that loaded the old delay may still read the prefix */
   if (!ms)
      return;
   strlcpy(stall_prefix, prefix, sizeof(stall_prefix));
   retro_atomic_store_release_int(&stall_ms, (int)ms);
}

/* Stats of paths starting with @prefix each wait until the main loop
 * has made @n more held passes */
static void stall_passes(const char *prefix, unsigned n)
{
   stall("", 0);
   retro_atomic_store_release_int(&held_passes, 0);
   retro_atomic_store_release_int(&stalls_begun, 0);
   retro_atomic_store_release_int(&stalls_outrun, 0);
   strlcpy(stall_prefix, prefix, sizeof(stall_prefix));
   retro_atomic_store_release_int(&stall_until, (int)n);
}

/* <folder>/<name>.<ext> */
static void find_file(char *s, const char *folder, const char *name,
      const char *ext)
{
   char base[64];
   snprintf(base, sizeof(base), "%s.%s", name, ext);
   fill_pathname_join(s, folder, base, PATH_MAX_LENGTH);
}

/* Where an old cloud sync kept its backups, in @s */
static void find_cloud_dir(char *s, size_t len)
{
   fill_pathname_join_special(s,
         config_get_ptr()->paths.directory_core_assets, "cloud_backups",
         len);
}

/* An injected platform for the search: Linux with its home @home */
static void find_platform_linux(struct save_find_platform *plat,
      const char *home)
{
   memset(plat, 0, sizeof(*plat));
   plat->os   = SAVE_FIND_OS_LINUX;
   plat->home = home;
   save_find_set_platform(plat);
}

/* The search gets a home of its own (<find>/home), not $HOME */
static void find_setup(void)
{
   static struct save_find_platform plat;
   static char home[PATH_MAX_LENGTH];
   char *conf = dir_get_ptr(RARCH_DIR_SAVEFILE_CONFIGURED);
   fill_pathname_join(find_root, dir, "find", sizeof(find_root));
   fill_pathname_join(home, find_root, "home", sizeof(home));
   find_platform_linux(&plat, home);
   fill_pathname_join(find_saves, find_root, "saves", sizeof(find_saves));
   fill_pathname_join(find_roms, find_root, "roms", sizeof(find_roms));
   path_mkdir(find_saves);
   path_mkdir(find_roms);
   /* The other lanes' save roots are not to be searched */
   fill_pathname_join(find_folders, dir, SAVE_BACKUPS_FOLDERS_FILE,
         sizeof(find_folders));
   fill_pathname_join(find_folders_kept, find_root, "save_folders.kept",
         sizeof(find_folders_kept));
   filestream_rename(find_folders, find_folders_kept);
   strlcpy(find_conf, conf, sizeof(find_conf));
   strlcpy(conf, find_saves, DIR_MAX_LENGTH);
   strlcpy(find_dir, find_saves, sizeof(find_dir));
   stats_hook(true);
   stats_watch("");
   stall("", 0);
}

/* The content closed by switching to idle, which keeps its saves in
 * the run dir */
static void find_close(void)
{
   char *conf     = dir_get_ptr(RARCH_DIR_SAVEFILE_CONFIGURED);
   bool *by_core  = &config_get_ptr()->bools.sort_savefiles_enable;
   stall("", 0);
   strlcpy(conf, find_conf, DIR_MAX_LENGTH);
   *by_core       = false;
   switch_to(idle_bin);
   queue_wait();
   /* Idle's root is not an older one of this lane's */
   filestream_delete(find_folders);
   *by_core       = find_sorted;
   strlcpy(conf, find_saves, DIR_MAX_LENGTH);
}

static void find_done(void)
{
   find_close();
   if (path_is_valid(find_folders_kept))
      filestream_rename(find_folders_kept, find_folders);
   strlcpy(dir_get_ptr(RARCH_DIR_SAVEFILE_CONFIGURED), find_conf,
         DIR_MAX_LENGTH);
   save_find_set_platform(NULL);
   stats_hook(false);
   tree_clear(find_root);
}

/* <find>/roms/<name>.bin holding @text pushed, as @bin; its eep made
 * present when missing */
static void find_push(const char *name, const char *text, char *bin)
{
   content_ctx_info_t info;
   char eep[PATH_MAX_LENGTH];
   unsigned char e[EEP_SIZE];
   find_file(bin, find_roms, name, "bin");
   find_file(eep, find_dir, name, "eep");
   filestream_write_file(bin, text, strlen(text));
   memset(e, 0x11, sizeof(e));
   if (!path_is_valid(eep))
      save_plant(eep, e, sizeof(e));
   memset(&info, 0, sizeof(info));
   ra_log_start();
   log_mark = strlen(core_log());
   path_set(RARCH_PATH_CORE, core_path);
   CHECK(task_push_load_content_with_core(bin, &info, CORE_TYPE_PLAIN,
            NULL, NULL), "%s did not start", bin);
}

/* find_push(), run */
static void find_start(const char *name, const char *text, char *bin)
{
   find_push(name, text, bin);
   run_until_ms(mode_ran, 10000);
   CHECK(mode_ran(), "%s did not run", name);
}

static unsigned found_num(void)
{
   const struct save_found_list *l = save_find_found();
   return l ? (unsigned)l->num : 0;
}

static bool discovery_held(void)
{
   return    content_running() && !runloop_state_get_ptr()->content_switching
          && (runloop_state_get_ptr()->save_load_hold
             & SAVE_LOAD_HOLD_DISCOVERY);
}

/* The quickest held pass in usec, which can be 0 (-1: none timed), and
 * the most stats stalled in one */
static retro_time_t held_last;
static retro_time_t held_least;
static int held_begun;
static int held_most;

/* mode_ran(), called once a pass: counts those with the saves held */
static bool ran_past_hold(void)
{
   int begun = retro_atomic_load_acquire_int(&stalls_begun);
   if (begun - held_begun > held_most)
      held_most = begun - held_begun;
   held_begun = begun;
   if (discovery_held())
   {
      retro_time_t now = cpu_features_get_time_usec();
      if (held_last && (held_least < 0 || now - held_last < held_least))
         held_least = now - held_last;
      held_last = now;
      retro_atomic_fetch_add_int(&held_passes, 1);
   }
   else
      held_last = 0;
   return mode_ran();
}

/* A candidate's stat held until the frame loop has run on past it: the
 * save loads after it, and the candidate is offered, never copied. A
 * loop that waits for the stat makes no pass. One that waits a while in
 * each pass is told by the clock, from the quickest pass, as a busy
 * machine can stretch any of them but not all. */
static void lane_find_hold_main_loop(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char bait[PATH_MAX_LENGTH];
   const struct save_found_list *l;
   const char *loaded;
   const char *run;
   int begun;
   int outrun;
   unsigned before = failures;

   find_setup();
   find_file(exp, find_saves, "hold", "srm");
   find_file(bait, find_roms, "hold", "srm");
   filestream_write_file(bait, pattern, SRM_SIZE);
   stall_passes(bait, 60);
   held_last  = 0;
   held_least = -1;
   held_begun = 0;
   held_most  = 0;
   find_push("hold", "game hold", bin);
   run_until_ms(ran_past_hold, 60000);
   begun  = retro_atomic_load_acquire_int(&stalls_begun);
   outrun = retro_atomic_load_acquire_int(&stalls_outrun);
   CHECK(mode_ran(), "find_hold_main_loop: did not run");
#ifdef HAVE_THREADS
   CHECK(begun && outrun == begun,
         "find_hold_main_loop: %d stats held, %d outrun by the main loop",
         begun, outrun);
#else
   (void)outrun;
   CHECK(begun && held_most == 1,
         "find_hold_main_loop: %d stats, %d in one pass", begun, held_most);
#endif
   CHECK(log_count("were found elsewhere") == 1,
         "find_hold_main_loop: told %u times", log_count("were found elsewhere"));
   loaded = strstr(core_log() + log_mark, "loaded");
   run    = strstr(core_log() + log_mark, "\nrun");
   CHECK(held_least >= 0 && held_least < 50000,
         "find_hold_main_loop: %d us in the quickest held pass",
         (int)held_least);
   CHECK(loaded && run && loaded < run, "find_hold_main_loop: order:\n%s",
         core_log() + log_mark);
   l = save_find_found();
   CHECK(l && l->num == 1 && l->found[0].row == 3,
         "find_hold_main_loop: %u found", found_num());
   CHECK(lane_files(exp, SAVE_BACKUP_REASON_LAST, 0, 0) && !path_is_valid(exp),
         "find_hold_main_loop: copied, or written");
   find_done();
   printf("[%s] find_hold_main_loop\n", failures == before ? "ok" : "FAIL");
}

#ifdef HAVE_THREADS
/* No discovery for a netplay client, a BSV recording or run-ahead's
 * second instance */
static void lane_find_off_netplay_bsv_secondary(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char bait[PATH_MAX_LENGTH];
   char tmp[PATH_MAX_LENGTH];
#ifdef HAVE_NETWORKING
   char server[sizeof(config_get_ptr()->paths.netplay_server)];
   unsigned port                  = config_get_ptr()->uints.netplay_port;
#endif
   settings_t *settings           = config_get_ptr();
   input_driver_state_t *input_st = input_state_get_ptr();
   unsigned before                = failures;

   find_setup();
   find_file(exp, find_saves, "off", "srm");
   find_file(bait, find_roms, "off", "srm");
   filestream_write_file(bait, pattern, SRM_SIZE);

#ifdef HAVE_NETWORKING
   /* A client of a port nothing listens on */
   strlcpy(server, settings->paths.netplay_server, sizeof(server));
   strlcpy(settings->paths.netplay_server, "127.0.0.1",
         sizeof(settings->paths.netplay_server));
   settings->uints.netplay_port = 1;
   netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_CLIENT, NULL);
   stats_watch(bait);
   find_push("off", "game off", bin);
   queue_wait();
   CHECK(stats_of(bait) == 0, "find_off: netplay: %u stats", stats_of(bait));
   netplay_driver_ctl(RARCH_NETPLAY_CTL_DISABLE, NULL);
   command_event(CMD_EVENT_NETPLAY_DEINIT, NULL);
   strlcpy(settings->paths.netplay_server, server,
         sizeof(settings->paths.netplay_server));
   settings->uints.netplay_port = port;
   find_close();
#endif

   filestream_delete(exp);
   find_file(tmp, find_root, "off", "bsv");
   strlcpy(input_st->bsv_movie_state.movie_start_path, tmp,
         sizeof(input_st->bsv_movie_state.movie_start_path));
   input_st->bsv_movie_state.flags |= BSV_FLAG_MOVIE_START_RECORDING;
   stats_watch(bait);
   find_start("off", "game off", bin);
   input_st->bsv_movie_state.flags &= ~BSV_FLAG_MOVIE_START_RECORDING;
   queue_wait();
   CHECK(stats_of(bait) == 0, "find_off: bsv: %u stats", stats_of(bait));
   command_event(CMD_EVENT_HALT_REPLAY, NULL);
   replay_wait(false);
   find_close();

   filestream_delete(exp);
   fill_pathname_join(tmp, find_root, "tmp", sizeof(tmp));
   path_mkdir(tmp);
   setenv("TMPDIR", tmp, 1);
   settings->bools.run_ahead_enabled            = true;
   settings->uints.run_ahead_frames             = 1;
   settings->bools.run_ahead_secondary_instance = true;
   stats_watch(bait);
   find_start("off", "game off", bin);
   passes(5);
   queue_wait();
   CHECK(stats_of(bait) == 1, "find_off: run-ahead: %u stats",
         stats_of(bait));
   settings->bools.run_ahead_enabled            = false;
   settings->bools.run_ahead_secondary_instance = false;
   find_close();
   unsetenv("TMPDIR");

   find_done();
   printf("[%s] find_off_netplay_bsv_secondary\n",
         failures == before ? "ok" : "FAIL");
}
#endif

/* The expected file as the core's fresh card: missing */
static void lane_find_fresh_card(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char bait[PATH_MAX_LENGTH];
   unsigned char card[SRM_SIZE];
   unsigned before = failures;

   find_setup();
   find_file(exp, find_saves, "fresh", "srm");
   find_file(bait, find_roms, "fresh", "srm");
   filestream_write_file(bait, pattern, SRM_SIZE);

   memset(card, 0x5a, sizeof(card));
   save_plant(exp, card, sizeof(card));
   find_start("fresh", "mode:fresh", bin);
   CHECK(found_num() == 1, "find_fresh_card: the core's bytes: %u found",
         found_num());
   find_close();

   memset(card, 0xff, sizeof(card));
   save_plant(exp, card, sizeof(card));
   find_start("fresh", "mode:fresh", bin);
   CHECK(found_num() == 1, "find_fresh_card: 0xff: %u found", found_num());
   find_close();

   save_plant(exp, pattern, SRM_SIZE);
   stats_watch(bait);
   find_start("fresh", "mode:fresh", bin);
   queue_wait();
   CHECK(!save_find_found() && stats_of(bait) == 0,
         "find_fresh_card: a save: %u found, %u stats", found_num(),
         stats_of(bait));
#if defined(HAVE_COMPRESSION)
   find_close();
   /* A compressed blank card of a tiny memory is larger than it */
   {
      char eep[PATH_MAX_LENGTH];
      char rec[PATH_MAX_LENGTH];
      const struct save_found_list *l;
      unsigned char blank[EEP_SIZE];
      memset(blank, 0, sizeof(blank));
      save_plant(exp, pattern, SRM_SIZE);
      find_file(eep, find_saves, "fresh", "eep");
      rzipstream_write_file(eep, blank, sizeof(blank));
      record_plant(eep, "1", rec);
      find_file(bait, find_roms, "fresh", "eep");
      filestream_write_file(bait, pattern, EEP_SIZE);
      find_start("fresh", "mode:fresh", bin);
      l = save_find_found();
      CHECK(     path_get_size(eep) > EEP_SIZE
              && l && l->num == 1 && string_is_equal(l->found[0].path, bait),
            "find_fresh_card: compressed blank: %u found", found_num());
   }
#endif
   find_done();
   printf("[%s] find_fresh_card\n", failures == before ? "ok" : "FAIL");
}

static void lane_find_empty_file(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char bait[PATH_MAX_LENGTH];
   unsigned before = failures;

   find_setup();
   find_file(exp, find_saves, "empty", "srm");
   find_file(bait, find_roms, "empty", "srm");
   filestream_write_file(bait, pattern, SRM_SIZE);
   save_plant(exp, "", 0);
   find_start("empty", "game empty", bin);
   CHECK(found_num() == 1, "find_empty_file: %u found", found_num());
   find_done();
   printf("[%s] find_empty_file\n", failures == before ? "ok" : "FAIL");
}

/* No save RAM reported at the load: its file is looked for anyway, and
 * listed, not told */
static void lane_find_no_memory(void)
{
   char bin[PATH_MAX_LENGTH];
   char bait[PATH_MAX_LENGTH];
   const struct save_found_list *l;
   unsigned before = failures;

   find_setup();
   find_file(bait, find_roms, "nosram", "srm");
   filestream_write_file(bait, pattern, SRM_SIZE);
   find_start("nosram", "mode:nosram", bin);
   l = save_find_found();
   CHECK(   l && l->num == 1 && string_is_equal(l->found[0].path, bait)
         && !log_count("were found elsewhere"),
         "find_no_memory: %u found, %u told", found_num(),
         log_count("were found elsewhere"));
   find_done();
   printf("[%s] find_no_memory\n", failures == before ? "ok" : "FAIL");
}

static bool hold_done(void)
{
   return    content_running() && !runloop_state_get_ptr()->content_switching
          && !runloop_state_get_ptr()->save_load_hold;
}

/* 64 MiB in memory, hashed by discovery before the save load, a step a
 * pass on an unthreaded task queue. Left to finish, it gives the
 * record its CRC. Closed while discovery hashes, its CRC reaches
 * neither it nor the next content */
static void lane_crc_close_while_hashing(void)
{
   static char bin[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   char last[PATH_MAX_LENGTH];
   content_ctx_info_t info;
   struct save_record r;
   uint32_t crc;
   bool got;
   unsigned i;
   bool threaded   = tasks_threaded(false);
   unsigned before = failures;

   lane_file(bin, "crcclose", "bin");
   crc = rom_write(bin, (size_t)64 << 20);
   setenv("SAVE_CORE_IN_MEMORY", "1", 1);
   got = crc_session(bin, NULL, &r);
   CHECK(got && r.has_crc && r.crc == crc,
         "crc_close_while_hashing: 64 MiB, %s %08x, wanted %08x",
         got ? "record" : "none", (unsigned)r.crc, (unsigned)crc);
   if (got)
      save_backups_record_free(&r);

   /* Past the search's last step, the old cloud sync's listing, each
    * pass hashes a step */
   find_cloud_dir(last, sizeof(last));
   fill_pathname_join(last, last, "saves", sizeof(last));
   stats_hook(true);
   memset(&info, 0, sizeof(info));
   path_set(RARCH_PATH_CORE, core_path);
   CHECK(task_push_load_content_with_core(bin, &info, CORE_TYPE_PLAIN,
            NULL, NULL), "%s did not start", bin);
   run_until_ms(discovery_held, 10000);
   stats_watch(last);
   for (i = 0; i < 1000 && discovery_held() && !stats_of(last); i++)
      task_queue_check();
   task_queue_check();
   task_queue_check();
   CHECK(discovery_held() && stats_of(last),
         "crc_close_while_hashing: held %d at the close, %u stats",
         discovery_held(), stats_of(last));
   strlcpy(srm, runloop_state_get_ptr()->name.savefile, sizeof(srm));
   unsetenv("SAVE_CORE_IN_MEMORY");
   stats_watch("");
   stats_hook(false);
   switch_to(idle_bin);
   memset(&r, 0, sizeof(r));
   got =    save_backups_record_path(rec, sizeof(rec), srm)
         && save_backups_record_read(rec, &r);
   CHECK(!got || !r.has_crc, "crc_close_while_hashing: closed, %08x",
         (unsigned)r.crc);
   if (got)
      save_backups_record_free(&r);
   filestream_delete(rec);

   memset(&r, 0, sizeof(r));
   strlcpy(srm, runloop_state_get_ptr()->name.savefile, sizeof(srm));
   save_changed(5);
   queue_wait();
   switch_to(idle_bin);
   got =    save_backups_record_path(rec, sizeof(rec), srm)
         && save_backups_record_read(rec, &r);
   CHECK(got && !r.has_crc, "crc_close_while_hashing: idle, %s %08x",
         got ? "record" : "none", (unsigned)r.crc);
   if (got)
      save_backups_record_free(&r);
   filestream_delete(rec);
   filestream_delete(bin);
   tasks_threaded(threaded);
   printf("[%s] crc_close_while_hashing\n",
         failures == before ? "ok" : "FAIL");
}

/* A loose cartridge's save is compared by the CRC discovery hashes at
 * the load: another game's bytes at the same path keep the first
 * game's save as an other-content copy, with its notices */
static void lane_replaced_loose_rom(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char bak[PATH_MAX_LENGTH];
   unsigned char first[SRM_SIZE];
   void *buf       = NULL;
   int64_t len     = 0;
   int told        = 0;
   unsigned before = failures;

   find_setup();
   setenv("SAVE_CORE_IN_MEMORY", "1", 1);
   find_file(exp, find_dir, "rp", "srm");
   find_start("rp", "game rp", bin);
   save_changed(7);
   queue_wait();
   find_close();
   memset(first, 0, sizeof(first));
   CHECK(   filestream_read_file(exp, &buf, &len) && len == SRM_SIZE,
         "replaced_loose_rom: first save %d bytes", (int)len);
   if (buf && len == SRM_SIZE)
      memcpy(first, buf, SRM_SIZE);
   free(buf);
   retro_atomic_store_release_int(&other_told, 0);
   find_start("rp", "other game, same name", bin);
   save_changed(9);
   queue_wait();
   find_close();
   told = retro_atomic_load_acquire_int(&other_told);
   fill_pathname_join(bak, find_saves, "backups", sizeof(bak));
   CHECK(   copies_holding(bak, exp, SAVE_BACKUP_OTHER_CONTENT, first,
               SRM_SIZE) == 1
         && told == 2,
         "replaced_loose_rom: %u copies of the first game's save, %d notices",
         copies_holding(bak, exp, SAVE_BACKUP_OTHER_CONTENT, first, SRM_SIZE),
         told);
   unsetenv("SAVE_CORE_IN_MEMORY");
   find_done();
   printf("[%s] replaced_loose_rom\n", failures == before ? "ok" : "FAIL");
}

/* The same bytes moved to another folder: the same game, so no copy
 * and no notice */
static void lane_moved_loose_rom(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char eep[PATH_MAX_LENGTH];
   char bak[PATH_MAX_LENGTH];
   char moved[PATH_MAX_LENGTH];
   unsigned n;
   unsigned before = failures;

   find_setup();
   setenv("SAVE_CORE_IN_MEMORY", "1", 1);
   find_file(exp, find_dir, "mv", "srm");
   find_start("mv", "game mv", bin);
   save_changed(5);
   queue_wait();
   find_close();
   fill_pathname_join(moved, find_root, "moved", sizeof(moved));
   path_mkdir(moved);
   find_file(moved, moved, "mv", "bin");
   filestream_rename(bin, moved);
   ra_log_start();
   switch_to(moved);
   save_changed(5);
   queue_wait();
   find_close();
   find_file(eep, find_dir, "mv", "eep");
   fill_pathname_join(bak, find_saves, "backups", sizeof(bak));
   n =   copies_in(bak, exp, SAVE_BACKUP_OTHER_CONTENT)
       + copies_in(bak, eep, SAVE_BACKUP_OTHER_CONTENT);
   CHECK(n == 0 && log_count("was written by another game") == 0,
         "moved_loose_rom: %u other-content copies, %u notices", n,
         log_count("was written by another game"));
   unsetenv("SAVE_CORE_IN_MEMORY");
   find_done();
   printf("[%s] moved_loose_rom\n", failures == before ? "ok" : "FAIL");
}

#ifdef HAVE_CLOUDSYNC
static bool sync_held(void)
{
   return    content_running() && !runloop_state_get_ptr()->content_switching
          && (runloop_state_get_ptr()->save_load_hold
             & SAVE_LOAD_HOLD_CLOUD_SYNC);
}

/* Discovery waits for a sync at the load, then looks for what the
 * sync left missing; the expected files are live meanwhile */
static void lane_find_after_cloud_sync(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char bait[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   unsigned before = failures;

   find_setup();
   find_file(exp, find_saves, "cs", "srm");
   find_file(bait, find_roms, "cs", "srm");
   filestream_write_file(bait, pattern, SRM_SIZE);
   stats_watch(bait);
   sync_running = true;
   find_push("cs", "game cs", bin);
   run_until_ms(sync_held, 10000);
   sync_running = false;
   queue_wait();
   CHECK(sync_held() && stats_of(bait) == 0,
         "find_after_cloud_sync: %u stats while the sync holds",
         stats_of(bait));
   save_plant(exp, pattern, SRM_SIZE);
   runloop_save_load_release(SAVE_LOAD_HOLD_CLOUD_SYNC);
   run_until_ms(mode_ran, 10000);
   queue_wait();
   CHECK(!save_find_found() && stats_of(bait) == 0,
         "find_after_cloud_sync: synced: %u found, %u stats", found_num(),
         stats_of(bait));
   find_close();

   filestream_delete(exp);
   if (save_backups_record_path(rec, sizeof(rec), exp))
      filestream_delete(rec);
#ifdef HAVE_THREADS
   stall(bait, 2000);
#else
   stall(bait, 1);
#endif
   sync_running = true;
   find_push("cs", "game cs", bin);
   run_until_ms(sync_held, 10000);
   sync_running = false;
   runloop_save_load_release(SAVE_LOAD_HOLD_CLOUD_SYNC);
   run_until_ms(discovery_held, 10000);
   CHECK(discovery_held() && content_savefile_is_live(exp),
         "find_after_cloud_sync: the expected file not live while held");
   run_until_ms(mode_ran, 10000);
   CHECK(found_num() == 1, "find_after_cloud_sync: %u found", found_num());
   find_done();
   printf("[%s] find_after_cloud_sync\n", failures == before ? "ok" : "FAIL");
}

/* A recorder that keeps what it was opened with */
static unsigned rec_opens;
static unsigned rec_channels;

static void *rec_init(const struct record_params *params)
{
   rec_opens++;
   rec_channels = params->channels;
   return &rec_opens;
}

static void rec_free(void *data) { (void)data; }

static bool rec_push_video(void *data, const struct record_video_data *video)
{
   (void)data;
   (void)video;
   return true;
}

static bool rec_push_audio(void *data, const struct record_audio_data *audio)
{
   (void)data;
   (void)audio;
   return true;
}

static bool rec_finalize(void *data)
{
   (void)data;
   return true;
}

static const record_driver_t rec_driver = {
   rec_init, rec_free, rec_push_video, rec_push_audio, rec_finalize,
   "rec-test", NULL
};

/* What SET_OPTION and the menu read back */
static bool rec_shown(bool stream)
{
   const recording_state_t *rec_st = recording_state_get_ptr();
   return rec_st->enable && rec_st->streaming_enable == stream;
}

/* A quad core with no save, some frames into a sync's hold; discovery
 * holds it next */
static void rec_hold(const char *name)
{
   char bin[PATH_MAX_LENGTH];
   unsigned i;
   rec_opens    = 0;
   rec_channels = 0;
   sync_running = true;
   find_push(name, "mode:quad", bin);
   run_until_ms(sync_held, 10000);
   sync_running = false;
   CHECK(sync_held(), "record_held %s: not held", name);
   for (i = 0; i < 3; i++)
      iterate_once();
}

/* A recording or stream asked for while the saves are held, or between
 * the hold and the core's first run, opens after that run, in the
 * core's layout; one stopped or closed over before then never opens */
static void lane_record_held(void)
{
   static const char *const names[] = { "rec_hold", "rec_gap", "rec_stop",
      "rec_close" };
   settings_t *settings         = config_get_ptr();
   recording_state_t *rec_st    = recording_state_get_ptr();
   const record_driver_t *first = record_drivers[0];
   bool gpu                     = settings->bools.video_gpu_record;
   bool history                 = settings->bools.history_list_enable;
   unsigned before              = failures;
   char ident[sizeof(settings->arrays.record_driver)];
   unsigned i;

   strlcpy(ident, settings->arrays.record_driver, sizeof(ident));
   strlcpy(settings->arrays.record_driver, rec_driver.ident,
         sizeof(settings->arrays.record_driver));
   record_drivers[0]                   = &rec_driver;
   settings->bools.video_gpu_record    = false;
   settings->bools.history_list_enable = false;
   find_setup();

   for (i = 0; i < ARRAY_SIZE(names); i++)
   {
      const char *name = names[i];
      bool gap         = i == 1;
      bool stream      = i != 2;

      rec_hold(name);
      if (gap)
      {
         runloop_save_load_release(SAVE_LOAD_HOLD_CLOUD_SYNC);
         run_until_ms(hold_done, 10000);
         CHECK(hold_done(), "record_held %s: still held", name);
      }
      CHECK(!mode_ran(), "record_held %s: the core ran", name);
      command_event(stream ? CMD_EVENT_STREAMING_TOGGLE
            : CMD_EVENT_RECORD_INIT, NULL);
      CHECK(rec_shown(stream), "record_held %s: not shown as on", name);
      if (!gap)
         iterate_once();
      CHECK(!rec_opens && rec_shown(stream),
            "record_held %s: %u opened before the core ran", name, rec_opens);

      if (i == 2)
         command_event(CMD_EVENT_RECORD_DEINIT, NULL);
      else if (i == 3)
      {
         command_event(CMD_EVENT_UNLOAD_CORE, NULL);
         run_until(closed);
         CHECK(closed(), "record_held %s: did not close", name);
      }
      if (i != 3)
      {
         if (!gap)
            runloop_save_load_release(SAVE_LOAD_HOLD_CLOUD_SYNC);
         run_until_ms(mode_ran, 10000);
         CHECK(mode_ran(), "record_held %s: did not run", name);
      }

      if (i < 2)
         CHECK(rec_opens == 1 && rec_channels == 4 && rec_st->data
               && rec_shown(stream),
               "record_held %s: %u opened, %u channels", name, rec_opens,
               rec_channels);
      else
         CHECK(!rec_opens && !rec_st->enable && !rec_st->streaming_enable
               && !rec_st->start_pending,
               "record_held %s: %u opened, or still shown as on", name,
               rec_opens);
      command_event(CMD_EVENT_RECORD_DEINIT, NULL);
   }

   find_done();
   record_drivers[0]                   = first;
   settings->bools.video_gpu_record    = gpu;
   settings->bools.history_list_enable = history;
   strlcpy(settings->arrays.record_driver, ident,
         sizeof(settings->arrays.record_driver));
   printf("[%s] record_held\n", failures == before ? "ok" : "FAIL");
}
#endif

/* An item whose legacy file is there is present: nothing looked for */
static void lane_find_item_legacy_present(void)
{
   char bin[PATH_MAX_LENGTH];
   char old[PATH_MAX_LENGTH];
   char bait[PATH_MAX_LENGTH];
   unsigned before = failures;

   find_setup();
   find_file(old, find_saves, "lg", "old");
   find_file(bait, find_roms, "lg", "srm");
   filestream_write_file(old, pattern, SRM_SIZE);
   filestream_write_file(bait, pattern, SRM_SIZE);
   stats_watch(bait);
   find_start("lg", "mode:convert", bin);
   queue_wait();
   CHECK(!save_find_found() && stats_of(bait) == 0,
         "find_item_legacy_present: %u found, %u stats", found_num(),
         stats_of(bait));
   find_done();
   printf("[%s] find_item_legacy_present\n",
         failures == before ? "ok" : "FAIL");
}

/* Another core's folder to search: the core runs from <find>/cores
 * beside "Other Core", both "Save Test" by their info files; saves
 * sorted by core; the content in memory, so discovery hashes it */
static char find_other[PATH_MAX_LENGTH];
static char find_core_kept[PATH_MAX_LENGTH];
static char find_libretro_kept[DIR_MAX_LENGTH];
static char find_info_kept[PATH_MAX_LENGTH];

static void find_siblings(void)
{
   static const char *const infos[2][2] = {
      { "save_core_libretro", "save_core" },
      { "other_core_libretro", "Other Core" } };
   settings_t *settings = config_get_ptr();
   const char *ext      = strrchr(CORE_NAME, '.');
   char cores[PATH_MAX_LENGTH];
   char info[PATH_MAX_LENGTH];
   char p[PATH_MAX_LENGTH];
   char text[128];
   bool force           = true;
   unsigned i;

   find_setup();
   fill_pathname_join(cores, find_root, "cores", sizeof(cores));
   fill_pathname_join(info, find_root, "info", sizeof(info));
   path_mkdir(cores);
   path_mkdir(info);
   strlcpy(find_core_kept, core_path, sizeof(find_core_kept));
   for (i = 0; i < 2; i++)
   {
      snprintf(text, sizeof(text), "%s%s", infos[i][0], ext);
      fill_pathname_join(p, cores, text, sizeof(p));
      /* A link, not a copy: a copy loads as a second instance of the
       * core, whose log the harness does not read */
      if (!i)
      {
         strlcpy(core_path, p, sizeof(core_path));
         CHECK(!symlink(find_core_kept, core_path), "find_siblings: no link");
      }
      else
         filestream_write_file(p, "", 0);
      snprintf(text, sizeof(text), "%s.info", infos[i][0]);
      fill_pathname_join(p, info, text, sizeof(p));
      snprintf(text, sizeof(text),
            "corename = \"%s\"\nsystemname = \"Save Test\"\n", infos[i][1]);
      filestream_write_file(p, text, (int64_t)strlen(text));
   }
   strlcpy(find_libretro_kept, settings->paths.directory_libretro,
         sizeof(find_libretro_kept));
   strlcpy(find_info_kept, settings->paths.path_libretro_info,
         sizeof(find_info_kept));
   strlcpy(settings->paths.directory_libretro, cores,
         sizeof(settings->paths.directory_libretro));
   strlcpy(settings->paths.path_libretro_info, info,
         sizeof(settings->paths.path_libretro_info));
   command_event(CMD_EVENT_CORE_INFO_INIT, &force);
   find_sorted                             = true;
   settings->bools.sort_savefiles_enable   = true;
   setenv("SAVE_CORE_IN_MEMORY", "1", 1);
   fill_pathname_join(find_dir, find_saves, "save_core", sizeof(find_dir));
   fill_pathname_join(find_other, find_saves, "Other Core", sizeof(find_other));
   path_mkdir(find_dir);
   path_mkdir(find_other);
}

static void find_siblings_done(void)
{
   settings_t *settings = config_get_ptr();
   bool force           = true;
   unsetenv("SAVE_CORE_IN_MEMORY");
   find_sorted = false;
   strlcpy(core_path, find_core_kept, sizeof(core_path));
   strlcpy(settings->paths.directory_libretro, find_libretro_kept,
         sizeof(settings->paths.directory_libretro));
   strlcpy(settings->paths.path_libretro_info, find_info_kept,
         sizeof(settings->paths.path_libretro_info));
   command_event(CMD_EVENT_CORE_INFO_INIT, &force);
   find_done();
}

/* @path's record under @root: written by Other Core, as "other_core",
 * for @system's content @text (no CRC when NULL), declining @declined
 * when not NULL */
static void find_record_as(const char *path, const char *root,
      const char *system, const char *text,
      const struct save_record_declined *declined)
{
   char rec[PATH_MAX_LENGTH];
   struct save_record r;
   memset(&r, 0, sizeof(r));
   r.save          = (char*)path;
   r.core_name     = (char*)"other_core";
   r.core_version  = (char*)"1";
   r.system        = (char*)system;
   r.content_size  = -1;
   r.type_size     = -1;
   r.type_cut_size = -1;
   if (text)
   {
      r.crc        = encoding_crc32(0, (const uint8_t*)text, strlen(text));
      r.has_crc    = true;
   }
   if (declined)
   {
      r.declined     = (struct save_record_declined*)declined;
      r.num_declined = 1;
   }
   CHECK(   save_backups_record_path_in(rec, sizeof(rec), root, path)
         && save_backups_record_write(rec, &r, NULL, false),
         "%s: no record", path);
}

static void find_record(const char *path, const char *root, const char *text,
      const struct save_record_declined *declined)
{
   find_record_as(path, root, "Save Test", text, declined);
}

static void find_legacy_stat(const char *stem, int64_t size,
      bool empty, bool late, bool unreadable)
{
   static char bin[PATH_MAX_LENGTH], expected[PATH_MAX_LENGTH];
   static char source[PATH_MAX_LENGTH], first[PATH_MAX_LENGTH];
   find_siblings();
   find_file(expected, find_dir, stem, "srm");
   find_file(source, find_other, stem, "srm");
   filestream_write_file(source, pattern, SRM_SIZE);
   find_record(source, find_saves, "mode:convert", NULL);
   find_file(legacy_probe_path, find_dir, stem, late ? "older" : "old");
   legacy_stat_size = size;
   if (late)
   {
      find_file(first, find_dir, stem, "old");
      filestream_write_file(first, "", 0);
      CHECK(filestream_atomic_temp_name(legacy_staged_path,
               sizeof(legacy_staged_path), expected), "%s: no temp", stem);
      retro_atomic_store_release_int(&legacy_staged_on, 1);
   }
   else
      filestream_write_file(legacy_probe_path, legacy_blank, empty ? 0 : SRM_SIZE);
   legacy_read_fails = unreadable;
   opens_watch(expected);
   ra_log_start();
   find_start(stem, "mode:convert", bin);
   queue_wait();
   CHECK((log_count("(copied)") == 1) == empty, "%s: candidate %s", stem,
         empty ? "not copied" : "copied over the legacy save");
   CHECK(!late || (   !retro_atomic_load_acquire_int(&legacy_staged_on)
                   && found_num() == 1),
         "%s: the late candidate was not staged and offered", stem);
   CHECK(file_holds(source, pattern, SRM_SIZE), "%s: source changed", stem);
   opens_watch(NULL);
   legacy_read_fails = false;
   if (!empty)
      CHECK(file_holds(legacy_probe_path, legacy_blank, SRM_SIZE),
            "%s: legacy bytes changed", stem);
   retro_atomic_store_release_int(&legacy_staged_on, 0);
   legacy_probe_path[0] = '\0';
   find_siblings_done();
}

static void lane_find_legacy_zero_stat(void)
{
   unsigned before = failures;
   find_legacy_stat("legacy_zero", 0, false, false, false);
   find_legacy_stat("legacy_late", 0, false, true, false);
   find_legacy_stat("legacy_empty", 0, true, false, false);
   find_legacy_stat("legacy_unreadable", 0, false, false, true);
   find_legacy_stat("legacy_unknown", -1, false, false, false);
   find_legacy_stat("legacy_fresh", SRM_SIZE, false, false, false);
   printf("[%s] find_legacy_zero_stat\n", failures == before ? "ok" : "FAIL");
}

static void find_record_delete(const char *path, const char *root)
{
   char rec[PATH_MAX_LENGTH];
   if (save_backups_record_path_in(rec, sizeof(rec), root, path))
      filestream_delete(rec);
}

static int64_t mtime_of(const char *path)
{
   int64_t mtime = 0;
   path_get_mtime(path, &mtime);
   return mtime;
}

/* save_core's line for save RAM loaded with @data */
static void loaded_line(char *s, size_t len, const unsigned char *data)
{
   unsigned i, sum = 0;
   for (i = 0; i < SRM_SIZE; i++)
      sum += data[i];
   snprintf(s, len, "loaded 0 %u\n", sum);
}

/* Content switched while discovery holds it: the old task's result
 * reaches neither the next content's list nor its hold, and its sure
 * candidate is not copied after the close; the next load copies it
 * and tells */
static void lane_find_unload_while_held(void)
{
   char bin[PATH_MAX_LENGTH];
   char p[PATH_MAX_LENGTH];
   char bait[PATH_MAX_LENGTH];
   char last[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   bool threaded;
   unsigned i;
   unsigned before = failures;

   find_siblings();
   /* The search's last step: the old cloud sync's listing */
   find_cloud_dir(last, sizeof(last));
   fill_pathname_join(last, last, "saves/save_core", sizeof(last));
   /* The one sure candidate: Other Core's, with this content's record */
   find_file(exp, find_dir, "ua", "srm");
   find_file(src, find_other, "ua", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   find_record(src, find_saves, "game ua", NULL);
   /* Its stats wait; nothing there */
   find_file(bait, find_roms, "ua", "srm");
   find_file(p, find_dir, "ub", "srm");
   save_plant(p, pattern, SRM_SIZE);
   find_file(p, find_dir, "ub", "eep");
   save_plant(p, pattern, EEP_SIZE);
   find_file(p, find_roms, "ub", "bin");
   filestream_write_file(p, "game ub", 7);
#ifdef HAVE_THREADS
   stall(bait, 2000);
#else
   stall(bait, 1);
#endif
   find_push("ua", "game ua", bin);
   run_until_ms(discovery_held, 10000);
   CHECK(discovery_held(), "find_unload_while_held: not held");
   ra_log_start();
   switch_to(p);
   queue_wait();
   run_until_ms(hold_done, 10000);
   CHECK(!save_find_found() && log_count("were found elsewhere") == 0,
         "find_unload_while_held: %u found, %u told", found_num(),
         log_count("were found elsewhere"));
   CHECK(content_running() && !runloop_state_get_ptr()->save_load_hold,
         "find_unload_while_held: the next content held");
   CHECK(!path_is_valid(exp), "find_unload_while_held: copied after the close");
   filestream_delete(exp);

   /* Closed after the search's last step, on the unthreaded queue, with
    * the CRC left and nothing to copy: the task ends in the check that
    * closes the content, before the next load (the dummy core's)
    * starts. The list and notice stay out. */
   find_record_delete(src, find_saves);
   threaded = tasks_threaded(false);
   find_push("ua", "game ua", bin);
   run_until_ms(discovery_held, 10000);
   stats_watch(last);
   for (i = 0; i < 200 && discovery_held() && !stats_of(last); i++)
      task_queue_check();
   CHECK(discovery_held() && stats_of(last),
         "find_unload_while_held: held %d before the close, %u stats",
         discovery_held(), stats_of(last));
   ra_log_start();
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   run_until(closed);
   queue_wait();
   CHECK(!save_find_found() && log_count("were found elsewhere") == 0,
         "find_unload_while_held: closed: %u found, %u told", found_num(),
         log_count("were found elsewhere"));

   /* Closed in the search with the sure candidate back: the old task
    * stops beside the next load's */
   find_record(src, find_saves, "game ua", NULL);
   find_push("ua", "game ua", bin);
   run_until_ms(discovery_held, 10000);
   CHECK(discovery_held(), "find_unload_while_held: unthreaded, not held");
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   run_until(closed);
   queue_wait();
   tasks_threaded(threaded);
   CHECK(!path_is_valid(exp),
         "find_unload_while_held: unthreaded: copied after the close");
   filestream_delete(exp);

   find_start("ua", "game ua", bin);
   CHECK(   file_holds(exp, pattern, SRM_SIZE)
         && log_count("(copied)") == 1,
         "find_unload_while_held: the next load copied %d, told %u",
         file_holds(exp, pattern, SRM_SIZE), log_count("(copied)"));
   find_siblings_done();
   printf("[%s] find_unload_while_held\n", failures == before ? "ok" : "FAIL");
}

/* The only save, in Other Core's folder with a record of this content:
 * copied before the first frame, the source untouched; the CRC
 * discovery hashed reaches the copy's record */
static void lane_find_sibling_core(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   char line[64];
   struct save_record r;
   const struct save_found_list *l;
   const char *loaded;
   const char *run;
   int64_t src_mtime;
   bool got;
   unsigned before = failures;

   find_siblings();
   find_file(exp, find_dir, "sib", "srm");
   find_file(src, find_other, "sib", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   find_record(src, find_saves, "game sib", NULL);
   src_mtime = mtime_of(src);
   find_start("sib", "game sib", bin);
   l = save_find_found();
   loaded_line(line, sizeof(line), pattern);
   loaded = strstr(core_log() + log_mark, line);
   run    = strstr(core_log() + log_mark, "\nrun");
   CHECK(   file_holds(exp, pattern, SRM_SIZE)
         && file_holds(src, pattern, SRM_SIZE) && mtime_of(src) == src_mtime,
         "find_sibling_core: expected %s, source %s",
         path_is_valid(exp) ? "differs" : "missing",
         file_holds(src, pattern, SRM_SIZE) ? "kept" : "changed");
   CHECK(loaded && run && loaded < run, "find_sibling_core: order:\n%s",
         core_log() + log_mark);
   CHECK(   log_count("(copied)") == 1 && l
         && (l->found[0].flags & SAVE_FOUND_COPIED)
         && string_is_equal(l->found[0].core, "other_core"),
         "find_sibling_core: %u told, %u found, core %s",
         log_count("(copied)"), found_num(),
         l && l->found[0].core ? l->found[0].core : "");
   save_changed(5);
   queue_wait();
   find_close();
   memset(&r, 0, sizeof(r));
   got =    save_backups_record_path_in(rec, sizeof(rec), find_saves, exp)
         && save_backups_record_read(rec, &r);
   CHECK(   got && r.has_crc
         && r.crc == encoding_crc32(0, (const uint8_t*)"game sib", 8),
         "find_sibling_core: the copy's record %s %08x",
         got ? "has" : "missing", (unsigned)r.crc);
   if (got)
      save_backups_record_free(&r);
   find_siblings_done();
   printf("[%s] find_sibling_core\n", failures == before ? "ok" : "FAIL");
}

/* Another core's save that is blank, or as this core's fresh card: no
 * find, though its record names this content. The clock beside a blank
 * one is listed, not told. */
static void lane_find_blank_candidate(void)
{
   static const unsigned char fills[3] = { 0x00, 0xff, 0x5a };
   static const unsigned char t[8]     = { 1, 2, 3, 4, 5, 6, 7, 8 };
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   unsigned char card[SRM_SIZE];
   unsigned i;
   unsigned before = failures;

   find_siblings();
   find_file(exp, find_dir, "blank", "srm");
   find_file(src, find_other, "blank", "srm");
   for (i = 0; i < 3; i++)
   {
      memset(card, fills[i], sizeof(card));
      filestream_write_file(src, card, SRM_SIZE);
      find_record(src, find_saves, "mode:fresh", NULL);
      stats_watch(src);
      find_start("blank", "mode:fresh", bin);
      queue_wait();
      CHECK(   !found_num() && stats_of(src) == 1
            && !log_count("(copied)") && !log_count("were found elsewhere"),
            "find_blank_candidate: 0x%02x: %u found, %u stats, %u copied, "
            "%u told", fills[i], found_num(), stats_of(src),
            log_count("(copied)"), log_count("were found elsewhere"));
      find_close();
      filestream_delete(exp);
      find_record_delete(exp, find_saves);
   }

   memset(card, 0, sizeof(card));
   find_file(src, find_other, "blankrtc", "srm");
   filestream_write_file(src, card, SRM_SIZE);
   find_file(src, find_other, "blankrtc", "rtc");
   filestream_write_file(src, t, sizeof(t));
   find_start("blankrtc", "mode:rtc", bin);
   CHECK(found_num() == 1 && !log_count("were found elsewhere"),
         "find_blank_candidate: its clock: %u found, %u told", found_num(),
         log_count("were found elsewhere"));
   find_siblings_done();
   printf("[%s] find_blank_candidate\n", failures == before ? "ok" : "FAIL");
}

/* Two saves with this content's record: both offered, neither copied */
static void lane_find_two_candidates(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   char newer[PATH_MAX_LENGTH];
   unsigned before = failures;

   find_siblings();
   find_file(exp, find_dir, "two", "srm");
   find_file(src, find_other, "two", "srm");
   find_file(newer, find_roms, "two", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   path_set_mtime(src, mtime_of(src) - 100);
   find_record(src, find_saves, "game two", NULL);
   filestream_write_file(newer, pattern, SRM_SIZE);
   find_record(newer, find_roms, "game two", NULL);
   find_start("two", "game two", bin);
   CHECK(   found_num() == 2 && !path_is_valid(exp)
         && log_count("were found elsewhere") == 1,
         "find_two_candidates: %u found, expected %s, %u told", found_num(),
         path_is_valid(exp) ? "written" : "missing",
         log_count("were found elsewhere"));
   find_siblings_done();
   printf("[%s] find_two_candidates\n", failures == before ? "ok" : "FAIL");
}

/* The core's size and no record: likely, offered, not copied */
static void lane_find_size_only(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   const struct save_found_list *l;
   unsigned before = failures;

   find_siblings();
   find_file(exp, find_dir, "size", "srm");
   find_file(src, find_other, "size", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   find_start("size", "game size", bin);
   l = save_find_found();
   CHECK(   l && l->num == 1 && (l->found[0].flags & SAVE_FOUND_LIKELY)
         && string_is_equal(l->found[0].core, "Other Core")
         && !path_is_valid(exp),
         "find_size_only: %u found, likely %d", found_num(),
         l && (l->found[0].flags & SAVE_FOUND_LIKELY));
   if (l && l->num)
   {
      struct tm tm_;
      char want[20];
      time_t t = (time_t)l->found[0].mtime;
      memset(&tm_, 0, sizeof(tm_));
      rtime_localtime(&t, &tm_);
      strftime(want, sizeof(want), "%Y-%m-%d %H:%M:%S", &tm_);
      CHECK(string_is_equal(l->found[0].time, want),
            "find_size_only: time %s, not %s", l->found[0].time, want);
   }
   find_close();

   /* A record naming another system: not likely */
   filestream_delete(exp);
   find_record_as(src, find_saves, "Other System", NULL, NULL);
   find_start("size", "game size", bin);
   l = save_find_found();
   CHECK(   l && l->num == 1 && !(l->found[0].flags & SAVE_FOUND_LIKELY)
         && !path_is_valid(exp),
         "find_size_only: other system: %u found, likely %d", found_num(),
         l && (l->found[0].flags & SAVE_FOUND_LIKELY));
   find_siblings_done();
   printf("[%s] find_size_only\n", failures == before ? "ok" : "FAIL");
}

/* No save RAM reported: a save whose record names this content is
 * listed, not copied to where nothing reads it */
static void lane_find_no_memory_match(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   unsigned before = failures;

   find_siblings();
   find_file(exp, find_dir, "nomem", "srm");
   find_file(src, find_other, "nomem", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   find_record(src, find_saves, "mode:nosram", NULL);
   find_start("nomem", "mode:nosram", bin);
   CHECK(   found_num() == 1 && !path_is_valid(exp)
         && !log_count("(copied)") && !log_count("were found elsewhere"),
         "find_no_memory_match: %u found, expected %s, %u copied, %u told",
         found_num(), path_is_valid(exp) ? "written" : "missing",
         log_count("(copied)"), log_count("were found elsewhere"));
   find_siblings_done();
   printf("[%s] find_no_memory_match\n", failures == before ? "ok" : "FAIL");
}

/* A candidate the expected file's record declines is dropped, even
 * with this content's record; changed, it is offered again */
static void lane_find_declined(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   struct save_record_declined d;
   unsigned before = failures;

   find_siblings();
   find_file(exp, find_dir, "dec", "srm");
   find_file(src, find_other, "dec", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   find_record(src, find_saves, "game dec", NULL);
   d.path  = src;
   d.size  = SRM_SIZE;
   d.mtime = mtime_of(src);
   find_record(exp, find_saves, NULL, &d);
   find_start("dec", "game dec", bin);
   CHECK(!save_find_found() && !path_is_valid(exp),
         "find_declined: %u found, expected %s", found_num(),
         path_is_valid(exp) ? "written" : "missing");
   find_close();

   /* No record now: only an offer can show it is not declined */
   filestream_delete(exp);
   find_record(exp, find_saves, NULL, &d);
   find_record_delete(src, find_saves);
   filestream_write_file(src, pattern, SRM_SIZE - 1);
   find_start("dec", "game dec", bin);
   CHECK(found_num() == 1 && !path_is_valid(exp),
         "find_declined: changed: %u found, expected %s", found_num(),
         path_is_valid(exp) ? "written" : "missing");
   find_siblings_done();
   printf("[%s] find_declined\n", failures == before ? "ok" : "FAIL");
}

/* The expected file appears between its stat and the copy: kept, the
 * candidate offered */
static void lane_find_expected_appeared(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   unsigned char q[SRM_SIZE];
   unsigned i;
   unsigned before = failures;

   for (i = 0; i < SRM_SIZE; i++)
      q[i] = (unsigned char)(0xa0 + i);
   find_siblings();
   find_file(exp, find_dir, "app", "srm");
   find_file(src, find_other, "app", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   find_record(src, find_saves, "game app", NULL);
   strlcpy(appear_path, exp, sizeof(appear_path));
   appear_data = q;
   appear_len  = sizeof(q);
   strlcpy(appear_on, src, sizeof(appear_on));
   find_start("app", "game app", bin);
   /* The listing's stats read appear_on too */
   queue_wait();
   CHECK(   !*appear_on && file_holds(exp, q, SRM_SIZE) && found_num() == 1
         && log_count("(copied)") == 0,
         "find_expected_appeared: stat seen %d, expected %s, %u found, "
         "%u copied", !*appear_on,
         file_holds(exp, q, SRM_SIZE) ? "kept" : "replaced", found_num(),
         log_count("(copied)"));
   appear_on[0] = '\0';
   find_siblings_done();
   printf("[%s] find_expected_appeared\n",
         failures == before ? "ok" : "FAIL");
}

/* A copied .srm brings the .rtc beside it when the expected .rtc is
 * missing; an .rtc alone is offered */
static void lane_find_rtc_with_srm(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp_srm[PATH_MAX_LENGTH];
   char exp_rtc[PATH_MAX_LENGTH];
   char src_srm[PATH_MAX_LENGTH];
   char src_rtc[PATH_MAX_LENGTH];
   char d[PATH_MAX_LENGTH];
   static const unsigned char t[8]  = { 1, 2, 3, 4, 5, 6, 7, 8 };
   static const unsigned char t2[8] = { 9, 10, 11, 12, 13, 14, 15, 16 };
   unsigned before = failures;

   find_siblings();
   find_file(exp_srm, find_dir, "rtc", "srm");
   find_file(exp_rtc, find_dir, "rtc", "rtc");
   find_file(src_srm, find_other, "rtc", "srm");
   find_file(src_rtc, find_other, "rtc", "rtc");
   filestream_write_file(src_srm, pattern, SRM_SIZE);
   find_record(src_srm, find_saves, "mode:rtc", NULL);
   filestream_write_file(src_rtc, t, sizeof(t));
   find_start("rtc", "mode:rtc", bin);
   CHECK(   file_holds(exp_srm, pattern, SRM_SIZE)
         && file_holds(exp_rtc, t, sizeof(t)),
         "find_rtc_with_srm: srm %s, rtc %s",
         path_is_valid(exp_srm) ? "there" : "missing",
         path_is_valid(exp_rtc) ? "there" : "missing");
   CHECK(log_count("(copied)") == 1 && log_count("rtc.srm (copied)") == 1,
         "find_rtc_with_srm: %u told, the srm %u times",
         log_count("(copied)"), log_count("rtc.srm (copied)"));
   find_close();

   filestream_delete(exp_srm);
   filestream_write_file(exp_rtc, t2, sizeof(t2));
   find_start("rtc", "mode:rtc", bin);
   CHECK(   file_holds(exp_srm, pattern, SRM_SIZE)
         && file_holds(exp_rtc, t2, sizeof(t2)),
         "find_rtc_with_srm: rtc present: srm %s, rtc %s",
         path_is_valid(exp_srm) ? "there" : "missing",
         file_holds(exp_rtc, t2, sizeof(t2)) ? "kept" : "replaced");
   find_close();

   filestream_delete(exp_srm);
   filestream_delete(exp_rtc);
   filestream_delete(src_srm);
   find_record_delete(src_srm, find_saves);
   find_record(src_rtc, find_saves, "mode:rtc", NULL);
   /* Without the earlier sessions' copies, which the search would list */
   fill_pathname_join(d, find_saves, "backups/save_core", sizeof(d));
   folder_clear(d);
   find_start("rtc", "mode:rtc", bin);
   CHECK(!path_is_valid(exp_rtc) && found_num() == 1,
         "find_rtc_with_srm: rtc alone: rtc %s, %u found",
         path_is_valid(exp_rtc) ? "copied" : "missing", found_num());
   find_siblings_done();
   printf("[%s] find_rtc_with_srm\n", failures == before ? "ok" : "FAIL");
}
/* A player's tag stays on every name: one console's save never stands
 * for another's */
static void lane_find_player_tag(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char p1[PATH_MAX_LENGTH];
   char p2[PATH_MAX_LENGTH];
   char rest[64];
   const struct save_found_list *l;
   size_t at       = 0;
   size_t end      = 0;
   unsigned n      = 0;
   unsigned m      = 0;
   unsigned before = failures;

   CHECK(   save_find_player_tag("Game (Disc 1) (P2)", rest, sizeof(rest))
            == 2
         && string_is_equal(rest, "Game (Disc 1)"),
         "find_player_tag: (P2): \"%s\"", rest);
   CHECK(   save_find_player_tag("Game (P10)", rest, sizeof(rest)) == 10
         && string_is_equal(rest, "Game"),
         "find_player_tag: (P10): \"%s\"", rest);
   CHECK(   save_find_player_tag("Game (P2) x", rest, sizeof(rest)) == 0
         && string_is_equal(rest, "Game (P2) x"),
         "find_player_tag: not at the end: \"%s\"", rest);
   CHECK(   save_find_disc_tag("Game (Disk 2 of 3) (USA)", &at, &end, &n,
               &m)
         && n == 2 && m == 3 && at == 4 && end == 18,
         "find_player_tag: disc %u of %u at %u-%u", n, m, (unsigned)at,
         (unsigned)end);

   find_siblings();
   /* P1's game: only P2's save elsewhere, with this content's record */
   find_file(exp, find_dir, "a", "srm");
   find_file(p2, find_other, "a (P2)", "srm");
   filestream_write_file(p2, pattern, SRM_SIZE);
   find_record(p2, find_saves, "game a", NULL);
   find_start("a", "game a", bin);
   CHECK(!save_find_found() && !path_is_valid(exp),
         "find_player_tag: P1: %u found, expected %s", found_num(),
         path_is_valid(exp) ? "written" : "missing");
   find_close();
   filestream_delete(p2);
   find_record_delete(p2, find_saves);

   /* P2's game: only P1's save elsewhere, with this content's record */
   find_file(exp, find_dir, "a (P2)", "srm");
   find_file(p1, find_other, "a", "srm");
   filestream_write_file(p1, pattern, SRM_SIZE);
   find_record(p1, find_saves, "game a (P2)", NULL);
   find_start("a (P2)", "game a (P2)", bin);
   CHECK(!save_find_found() && !path_is_valid(exp),
         "find_player_tag: P2: %u found, expected %s", found_num(),
         path_is_valid(exp) ? "written" : "missing");
   find_close();
   filestream_delete(exp);
   find_record_delete(exp, find_saves);

   /* ... and then its own too: only that one is copied */
   filestream_write_file(p2, pattern, SRM_SIZE);
   find_record(p2, find_saves, "game a (P2)", NULL);
   find_start("a (P2)", "game a (P2)", bin);
   CHECK(   log_count("(copied)") == 1 && found_num() == 1
         && file_holds(exp, pattern, SRM_SIZE),
         "find_player_tag: P2's own: %u told, %u found, expected %s",
         log_count("(copied)"), found_num(),
         path_is_valid(exp) ? "differs" : "missing");
   find_close();

   /* Another disc's name keeps the tag too */
   find_file(p1, find_other, "g (Disc 2)", "srm");
   find_file(p2, find_other, "g (Disc 2) (P2)", "srm");
   filestream_write_file(p1, pattern, SRM_SIZE);
   filestream_write_file(p2, pattern, SRM_SIZE);
   find_start("g (Disc 1) (P2)", "game g", bin);
   l = save_find_found();
   CHECK(   l && l->num == 1 && strstr(l->found[0].path, "(Disc 2) (P2)"),
         "find_player_tag: disc: %u found: %s", found_num(),
         l ? l->found[0].path : "");
   find_siblings_done();
   printf("[%s] find_player_tag\n", failures == before ? "ok" : "FAIL");
}

/* A save in another layout under the save root, with no record:
 * offered */
static void lane_find_layouts(void)
{
   static const char *const dirs[] = { "", "roms", "roms/save_core",
      "save_core" };
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char d[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   const struct save_found_list *l;
   settings_t *settings = config_get_ptr();
   unsigned i;
   unsigned before      = failures;

   find_setup();
   for (i = 0; i < 4; i++)
   {
      /* Sorted by core, but for the last: per-core is another layout */
      find_sorted                           = i < 3;
      settings->bools.sort_savefiles_enable = find_sorted;
      if (find_sorted)
         fill_pathname_join(find_dir, find_saves, "save_core",
               sizeof(find_dir));
      else
         strlcpy(find_dir, find_saves, sizeof(find_dir));
      fill_pathname_join(d, find_saves, dirs[i], sizeof(d));
      path_mkdir(d);
      path_mkdir(find_dir);
      find_file(exp, find_dir, "lay", "srm");
      find_file(src, d, "lay", "srm");
      filestream_write_file(src, pattern, SRM_SIZE);
      find_start("lay", "game lay", bin);
      l = save_find_found();
      CHECK(   l && l->num == 1 && l->found[0].row == 2
            && string_is_equal(l->found[0].path, src)
            && !path_is_valid(exp) && log_count("(copied)") == 0,
            "find_layouts: %s: %u found (%s, row %u), expected %s", src,
            found_num(), l ? l->found[0].path : "",
            l ? l->found[0].row : 0,
            path_is_valid(exp) ? "written" : "missing");
      find_close();
      filestream_delete(src);
      filestream_delete(exp);
      find_record_delete(exp, find_saves);
   }
   find_sorted = false;
   find_done();
   printf("[%s] find_layouts\n", failures == before ? "ok" : "FAIL");
}

/* A relative save folder, once under the working directory: what is
 * there is found */
static void lane_cwd_relative_candidate(void)
{
   char bin[PATH_MAX_LENGTH];
   char cwd[PATH_MAX_LENGTH];
   char kept[PATH_MAX_LENGTH];
   char old[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   char live[PATH_MAX_LENGTH];
   char d[PATH_MAX_LENGTH];
   const struct save_found_list *l;
   unsigned n;
   unsigned before = failures;

   find_setup();
   fill_pathname_join(cwd, find_root, "cwd", sizeof(cwd));
   fill_pathname_join(old, cwd, "saves", sizeof(old));
   path_mkdir(old);
   find_file(src, old, "rel", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   /* "saves" lives under the config's folder */
   fill_pathname_join(live, dir, "saves", sizeof(live));
   path_mkdir(live);
   strlcpy(find_dir, live, sizeof(find_dir));
   strlcpy(dir_get_ptr(RARCH_DIR_SAVEFILE_CONFIGURED), "saves",
         DIR_MAX_LENGTH);
   CHECK(getcwd(kept, sizeof(kept)) && !chdir(cwd),
         "cwd_relative_candidate: no chdir");
   find_start("rel", "game rel", bin);
   CHECK(!chdir(kept), "cwd_relative_candidate: no chdir back");
   l = save_find_found();
   CHECK(   l && l->num == 1 && l->found[0].row == 2
         && string_is_equal(l->found[0].path, src),
         "cwd_relative_candidate: %u found: %s", found_num(),
         l ? l->found[0].path : "");
   find_close();
   filestream_delete(src);

   /* No config folder: "saves" stays the working directory's, one
    * folder however it is spelled. The session's saves land there. */
   fill_pathname_join(d, old, "save_core", sizeof(d));
   path_mkdir(d);
   find_file(src, d, "rel", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   strlcpy(find_dir, old, sizeof(find_dir));
   runloop_save_root_set_config(NULL);
   CHECK(!chdir(cwd), "cwd_relative_candidate: no chdir");
   strlcpy(dir_get_ptr(RARCH_DIR_SAVEFILE_CONFIGURED), "saves",
         DIR_MAX_LENGTH);
   find_start("rel", "game rel", bin);
   n = found_num();
   find_close();
   CHECK(!chdir(kept), "cwd_relative_candidate: no chdir back");
   fill_pathname_join(d, dir, "harness.cfg", sizeof(d));
   runloop_save_root_set_config(d);
   CHECK(n == 1, "cwd_relative_candidate: relative root: %u found", n);
   find_done();
   tree_clear(live);
   printf("[%s] cwd_relative_candidate\n",
         failures == before ? "ok" : "FAIL");
}

/* Content in a folder named "backups", sorted by content: the save
 * that folder's name once put under the root is found */
static void lane_find_reserved_content_dir(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char old[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   const struct save_found_list *l;
   bool *by_content =
      &config_get_ptr()->bools.sort_savefiles_by_content_enable;
   unsigned before  = failures;

   find_setup();
   fill_pathname_join(find_roms, find_root, SAVE_BACKUPS_DIR,
         sizeof(find_roms));
   fill_pathname_join(old, find_saves, SAVE_BACKUPS_DIR, sizeof(old));
   path_mkdir(find_roms);
   path_mkdir(old);
   find_file(exp, find_saves, "res", "srm");
   find_file(src, old, "res", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   *by_content = true;
   find_start("res", "game res", bin);
   *by_content = false;
   l = save_find_found();
   CHECK(   l && l->num == 1 && l->found[0].row == 2
         && string_is_equal(l->found[0].path, src) && !path_is_valid(exp),
         "find_reserved_content_dir: %u found: %s, expected %s",
         found_num(), l ? l->found[0].path : "",
         path_is_valid(exp) ? "written" : "missing");
   find_done();
   printf("[%s] find_reserved_content_dir\n",
         failures == before ? "ok" : "FAIL");
}
/* An item's name after N is kept whole (N.pak1.mpk is looked for as
 * X.pak1.mpk); a name the core gives an item is not looked for */
static void lane_find_item_names(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   const struct save_found_list *l;
   unsigned before = failures;

   find_setup();
   find_file(exp, find_dir, "dot", "pak1.mpk");
   find_file(src, find_roms, "dot", "pak1.mpk");
   filestream_write_file(src, pattern, EEP_SIZE);
   find_start("dot", "mode:dotitem", bin);
   l = save_find_found();
   CHECK(   l && l->num == 1 && string_is_equal(l->found[0].path, src)
         && string_is_equal(l->found[0].expected, exp),
         "find_item_names: dotted: %u found: %s for %s", found_num(),
         l ? l->found[0].path : "", l ? l->found[0].expected : "");
   find_done();

   /* The only N.mcd, with this content's record, is not the shared card */
   find_siblings();
   fill_pathname_join(exp, find_dir, "memcards/shared.mcd", sizeof(exp));
   find_file(src, find_other, "fix", "mcd");
   filestream_write_file(src, pattern, EEP_SIZE);
   find_record(src, find_saves, "mode:fixeditem", NULL);
   find_start("fix", "mode:fixeditem", bin);
   CHECK(   !save_find_found() && !path_is_valid(exp)
         && log_count("(copied)") == 0,
         "find_item_names: fixed: %u found, the card %s, %u copied",
         found_num(), path_is_valid(exp) ? "written" : "missing",
         log_count("(copied)"));
   find_siblings_done();
   printf("[%s] find_item_names\n", failures == before ? "ok" : "FAIL");
}

/* Saves kept beside the content: other layouts and other cores'
 * folders are under its folder */
static void lane_find_beside_content(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char d[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   const struct save_found_list *l;
   bool *beside    = &config_get_ptr()->bools.savefiles_in_content_dir;
   unsigned i;
   unsigned before = failures;

   find_siblings();
   fill_pathname_join(find_dir, find_roms, "save_core", sizeof(find_dir));
   path_mkdir(find_dir);
   find_file(exp, find_dir, "bes", "srm");
   for (i = 0; i < 2; i++)
   {
      /* Another layout, per content folder; then Other Core's folder */
      fill_pathname_join(d, find_roms, i ? "Other Core" : "roms", sizeof(d));
      path_mkdir(d);
      find_file(src, d, "bes", "srm");
      filestream_write_file(src, pattern, SRM_SIZE);
      *beside = true;
      find_start("bes", "game bes", bin);
      *beside = false;
      l = save_find_found();
      CHECK(   l && l->num == 1 && l->found[0].row == 2 - i
            && string_is_equal(l->found[0].path, src) && !path_is_valid(exp),
            "find_beside_content: %s: %u found (%s, row %u), expected %s",
            src, found_num(), l ? l->found[0].path : "",
            l ? l->found[0].row : 0,
            path_is_valid(exp) ? "written" : "missing");
      find_close();
      filestream_delete(src);
      filestream_delete(exp);
      find_record_delete(exp, find_roms);
   }
   find_siblings_done();
   printf("[%s] find_beside_content\n", failures == before ? "ok" : "FAIL");
}

/* @content pushed and run; its eep @eep made present when missing */
static void find_load(const char *content, const char *eep)
{
   content_ctx_info_t info;
   unsigned char e[EEP_SIZE];
   memset(e, 0x11, sizeof(e));
   if (!path_is_valid(eep))
      save_plant(eep, e, sizeof(e));
   memset(&info, 0, sizeof(info));
   ra_log_start();
   log_mark = strlen(core_log());
   path_set(RARCH_PATH_CORE, core_path);
   CHECK(task_push_load_content_with_core(content, &info, CORE_TYPE_PLAIN,
            NULL, NULL), "%s did not start", content);
   run_until_ms(mode_ran, 10000);
   CHECK(mode_ran(), "%s did not run", content);
}

/* The other archive form, both ways, and the folder inside the archive
 * that once named an archive member's saves, also one that climbs out */
static void lane_find_archive_form(void)
{
   static const char member[] = "game m";
   static const char *const envs[] = { "SAVE_CORE_IN_MEMORY",
      "SAVE_CORE_ARCHIVE", "SAVE_CORE_IN_MEMORY" };
   char zip[PATH_MAX_LENGTH];
   char content[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char eep[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   char d[PATH_MAX_LENGTH];
   char dir[32];
   const struct save_found_list *l;
   settings_t *settings = config_get_ptr();
   unsigned i;
   unsigned before      = failures;

   find_setup();
   find_file(zip, find_roms, "x", "zip");
   CHECK(zip_stored(zip, "m.bin", member, sizeof(member) - 1),
         "find_archive_form: no zip");
   strlcpy(content, zip, sizeof(content));
   strlcat(content, "#m.bin", sizeof(content));
   /* A member; the archive, which the core takes; a member, its saves
    * kept beside it */
   for (i = 0; i < 3; i++)
   {
      const char *folder = i == 2 ? find_roms : find_saves;
      find_file(exp, folder, i == 1 ? "x" : "m", "srm");
      find_file(eep, folder, i == 1 ? "x" : "m", "eep");
      find_file(src, folder, i == 1 ? "m" : "x", "srm");
      filestream_write_file(src, pattern, SRM_SIZE);
      setenv(envs[i], "1", 1);
      settings->bools.savefiles_in_content_dir = i == 2;
      find_load(content, eep);
      settings->bools.savefiles_in_content_dir = false;
      unsetenv(envs[i]);
      l = save_find_found();
      CHECK(   l && l->num == 1 && string_is_equal(l->found[0].path, src)
            && !path_is_valid(exp) && log_count("(copied)") == 0,
            "find_archive_form: %s: %u found: %s, expected %s", src,
            found_num(), l ? l->found[0].path : "",
            path_is_valid(exp) ? "written" : "missing");
      find_close();
      filestream_delete(src);
      filestream_delete(exp);
      find_record_delete(exp, folder);
   }

   /* Sorted by content, y.zip#sub/n.bin's saves were once under "sub";
    * an eep in both keeps the redirect in "roms" */
   find_file(zip, find_roms, "y", "zip");
   CHECK(zip_stored(zip, "sub/n.bin", member, sizeof(member) - 1),
         "find_archive_form: no zip");
   strlcpy(content, zip, sizeof(content));
   strlcat(content, "#sub/n.bin", sizeof(content));
   fill_pathname_join(d, find_saves, "sub", sizeof(d));
   path_mkdir(d);
   find_file(src, d, "n", "eep");
   filestream_write_file(src, pattern, EEP_SIZE);
   find_file(src, d, "n", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   fill_pathname_join(d, find_saves, "roms", sizeof(d));
   path_mkdir(d);
   find_file(exp, d, "n", "srm");
   find_file(eep, d, "n", "eep");
   setenv("SAVE_CORE_IN_MEMORY", "1", 1);
   settings->bools.sort_savefiles_by_content_enable = true;
   find_load(content, eep);
   settings->bools.sort_savefiles_by_content_enable = false;
   unsetenv("SAVE_CORE_IN_MEMORY");
   l = save_find_found();
   CHECK(   l && l->num == 1 && string_is_equal(l->found[0].path, src)
         && l->found[0].row == 2 && !path_is_valid(exp),
         "find_archive_form: old folder: %u found: %s, expected %s",
         found_num(), l ? l->found[0].path : "",
         path_is_valid(exp) ? "written" : "missing");
   find_close();

   /* ... and beside the content, under "roms/sub" */
   fill_pathname_join(d, find_roms, "sub", sizeof(d));
   path_mkdir(d);
   find_file(src, d, "n", "eep");
   filestream_write_file(src, pattern, EEP_SIZE);
   find_file(src, d, "n", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   find_file(exp, find_roms, "n", "srm");
   find_file(eep, find_roms, "n", "eep");
   setenv("SAVE_CORE_IN_MEMORY", "1", 1);
   settings->bools.savefiles_in_content_dir = true;
   find_load(content, eep);
   settings->bools.savefiles_in_content_dir = false;
   unsetenv("SAVE_CORE_IN_MEMORY");
   l = save_find_found();
   CHECK(   l && l->num == 1 && string_is_equal(l->found[0].path, src)
         && l->found[0].row == 3 && !path_is_valid(exp),
         "find_archive_form: old folder beside: %u found: %s, expected %s",
         found_num(), l ? l->found[0].path : "",
         path_is_valid(exp) ? "written" : "missing");
   find_close();

   /* z.zip#../o.bin, with a loose o.bin: its saves are under "z_zip___"
    * and a checksum now, and were once outside the save folder, and the
    * archive's, which is one folder here: the first search finds it from
    * both */
   find_file(zip, find_roms, "z", "zip");
   CHECK(zip_stored(zip, "../o.bin", member, sizeof(member) - 1),
         "find_archive_form: no zip");
   strlcpy(content, zip, sizeof(content));
   strlcat(content, "#../o.bin", sizeof(content));
   find_file(src, find_roms, "o", "bin");
   filestream_write_file(src, "loose o", STRLEN_CONST("loose o"));
   for (i = 0; i < 2; i++)
   {
      const char *folder = i ? find_roms : find_saves;
      find_file(src, folder, "../o", "eep");
      filestream_write_file(src, pattern, EEP_SIZE);
      find_file(src, folder, "../o", "srm");
      filestream_write_file(src, pattern, SRM_SIZE);
      snprintf(dir, sizeof(dir), "z_zip____%08lx",
            (unsigned long)encoding_crc32(0, (const uint8_t*)"z.zip#..", 8));
      fill_pathname_join(d, folder, dir, sizeof(d));
      path_mkdir(d);
      find_file(exp, d, "o", "srm");
      find_file(eep, d, "o", "eep");
      setenv("SAVE_CORE_IN_MEMORY", "1", 1);
      settings->bools.sort_savefiles_by_content_enable = !i;
      settings->bools.savefiles_in_content_dir         = i != 0;
      find_load(content, eep);
      settings->bools.sort_savefiles_by_content_enable = false;
      settings->bools.savefiles_in_content_dir         = false;
      unsetenv("SAVE_CORE_IN_MEMORY");
      l = save_find_found();
      CHECK(   l && l->num == 2 - i
            && string_is_equal(l->found[0].path, src)
            && l->found[0].row == 2 + i && !path_is_valid(exp),
            "find_archive_form: outside: %s: %u found: %s, expected %s",
            src, found_num(), l ? l->found[0].path : "",
            path_is_valid(exp) ? "written" : "missing");
      find_close();
   }
   find_done();
   printf("[%s] find_archive_form\n", failures == before ? "ok" : "FAIL");
}

/* An .m3u's first disc and a disc's other names: offered, never copied */
static void lane_find_m3u_disc(void)
{
   static const char m3u[] = "Game (Disc 1).bin\n";
   char bin[PATH_MAX_LENGTH];
   char content[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char eep[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   const struct save_found_list *l;
   unsigned before = failures;

   find_setup();
   find_file(content, find_roms, "Game", "m3u");
   filestream_write_file(content, m3u, sizeof(m3u) - 1);
   find_file(exp, find_saves, "Game", "srm");
   find_file(eep, find_saves, "Game", "eep");
   find_file(src, find_saves, "Game (Disc 1)", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   /* In memory: the .m3u's CRC, which the record holds */
   setenv("SAVE_CORE_IN_MEMORY", "1", 1);
   find_record(src, find_saves, m3u, NULL);
   find_load(content, eep);
   unsetenv("SAVE_CORE_IN_MEMORY");
   l = save_find_found();
   CHECK(   l && l->num == 1 && string_is_equal(l->found[0].path, src)
         && (l->found[0].flags & SAVE_FOUND_LISTED) && !path_is_valid(exp)
         && log_count("(copied)") == 0,
         "find_m3u_disc: .m3u: %u found: %s (flags %u), expected %s",
         found_num(), l ? l->found[0].path : "", l ? l->found[0].flags : 0,
         path_is_valid(exp) ? "written" : "missing");
   find_close();
   filestream_delete(src);
   find_record_delete(src, find_saves);

   find_file(src, find_saves, "Game (Disc 2)", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   filestream_write_file(exp, pattern, SRM_SIZE);
   find_start("Game (Disc 1)", "game disc", bin);
   l = save_find_found();
   CHECK(   l && l->num == 2 && (l->found[0].flags & SAVE_FOUND_LISTED)
         && (l->found[1].flags & SAVE_FOUND_LISTED)
         && log_count("(copied)") == 0,
         "find_m3u_disc: disc: %u found, %u copied", found_num(),
         log_count("(copied)"));
   find_done();
   printf("[%s] find_m3u_disc\n", failures == before ? "ok" : "FAIL");
}

/* N.SRM, copied from a system that ignores case: found where case
 * counts (elsewhere the plain stat finds it). On storage that ignores
 * case, N.SRM is the N.srm already found, and a fresh card is not its
 * own candidate. */
static void lane_find_case_variant(void)
{
   char bin[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   unsigned char card[SRM_SIZE];
   const struct save_found_list *l;
   unsigned before = failures;

   find_setup();
   find_file(src, find_roms, "a", "SRM");
   filestream_write_file(src, pattern, SRM_SIZE);
   find_start("a", "game a", bin);
   l = save_find_found();
   CHECK(   l && l->num == 1 && l->found[0].row == 3
         && (!FIND_CASE_STAT || string_is_equal(l->found[0].path, src)),
         "find_case_variant: %u found: %s", found_num(),
         l ? l->found[0].path : "");
   find_close();
   filestream_delete(src);

#if FIND_CASE_STAT
   /* Where case counts, N.SRM beside an empty N.srm, or beside another
    * N.srm found, is a file of its own */
   find_file(exp, find_saves, "e", "srm");
   filestream_write_file(exp, "", 0);
   find_file(src, find_saves, "e", "SRM");
   filestream_write_file(src, pattern, SRM_SIZE);
   find_start("e", "game e", bin);
   l = save_find_found();
   CHECK(   l && l->num == 1 && string_is_equal(l->found[0].path, src),
         "find_case_variant: beside an empty N.srm: %u found: %s",
         found_num(), l ? l->found[0].path : "");
   find_close();
   filestream_delete(src);
   find_file(src, find_roms, "c", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   find_file(exp, find_roms, "c", "SRM");
   filestream_write_file(exp, pattern, EEP_SIZE);
   find_start("c", "game c", bin);
   CHECK(found_num() == 2, "find_case_variant: N.srm and N.SRM: %u found",
         found_num());
   find_close();
   filestream_delete(src);
   filestream_delete(exp);
#endif

   retro_atomic_store_release_int(&stats_fold, 1);
   find_file(src, find_roms, "b", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   find_start("b", "game b", bin);
   l = save_find_found();
   CHECK(   l && l->num == 1 && string_is_equal(l->found[0].path, src),
         "find_case_variant: ignoring case: %u found: %s", found_num(),
         l ? l->found[0].path : "");
   find_close();

   find_file(exp, find_saves, "fresh", "srm");
   memset(card, 0x5a, sizeof(card));
   save_plant(exp, card, sizeof(card));
   find_start("fresh", "mode:fresh", bin);
   CHECK(!save_find_found(),
         "find_case_variant: ignoring case, a fresh card: %u found: %s",
         found_num(), save_find_found() ? save_find_found()->found[0].path
         : "");
   retro_atomic_store_release_int(&stats_fold, 0);
   find_done();
   printf("[%s] find_case_variant\n", failures == before ? "ok" : "FAIL");
}

/* @src holding the pattern found alone, as row @row; then the content
 * closed and its expected save and record removed */
static void find_found_once(const char *lane, const char *src, unsigned row)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   const struct save_found_list *l;
   find_file(exp, find_dir, "a", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   find_start("a", "game a", bin);
   l = save_find_found();
   CHECK(   l && l->num == 1 && l->found[0].row == row
         && string_is_equal(l->found[0].path, src)
         && log_count("(copied)") == 0,
         "%s: %s: %u found (%s, row %u)", lane, src, found_num(),
         l ? l->found[0].path : "", l ? l->found[0].row : 0);
   find_close();
   filestream_delete(src);
   filestream_delete(exp);
   find_record_delete(exp, find_saves);
}

/* Android's three default roots, injected as this install's, and
 * another package's. There only the save's own name is tried, and a
 * root under another name is not searched again. */
static void lane_find_android_defaults(void)
{
   static const char *const pkgs[] = { "com.retroarch",
      "com.retroarch.aarch64", "com.retroarch.ra32" };
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char a[PATH_MAX_LENGTH];
   char storage[PATH_MAX_LENGTH];
   char data[PATH_MAX_LENGTH];
   char link[PATH_MAX_LENGTH];
   char roots[4][PATH_MAX_LENGTH];
   char d[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   char other[PATH_MAX_LENGTH];
   struct save_find_platform plat;
   const struct save_found_list *l;
   unsigned i;
   unsigned before = failures;

   find_setup();
   fill_pathname_join(a, find_root, "a", sizeof(a));
   fill_pathname_join(storage, a, "emulated0", sizeof(storage));
   fill_pathname_join(data, a, "user0", sizeof(data));
   fill_pathname_join(roots[0], storage, "RetroArch", sizeof(roots[0]));
   fill_pathname_join(roots[1], storage,
         "Android/data/com.retroarch/files", sizeof(roots[1]));
   fill_pathname_join(roots[2], data, "com.retroarch", sizeof(roots[2]));
   fill_pathname_join(roots[3], storage,
         "Android/data/com.retroarch.aarch64/files", sizeof(roots[3]));
   memset(&plat, 0, sizeof(plat));
   plat.os              = SAVE_FIND_OS_ANDROID;
   plat.android_storage = storage;
   plat.android_data    = data;
   for (i = 0; i < 3; i++)
   {
      plat.android[i]  = roots[i];
      plat.packages[i] = pkgs[i];
   }
   save_find_set_platform(&plat);
   for (i = 0; i < 4; i++)
   {
      fill_pathname_join(d, roots[i], "saves", sizeof(d));
      path_mkdir(d);
      find_file(src, d, "a", "srm");
      find_found_once("find_android_defaults", src, i < 3 ? 4 : 6);
   }

   /* Another disc's name, or the save's upper-cased, is not tried */
   fill_pathname_join(d, roots[0], "saves", sizeof(d));
   find_file(src, d, "g (Disc 2)", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   find_file(other, d, "g (Disc 1)", "SRM");
#if FIND_CASE_STAT
   filestream_write_file(other, pattern, SRM_SIZE);
#endif
   find_file(exp, find_dir, "g (Disc 1)", "srm");
   find_start("g (Disc 1)", "game g", bin);
   CHECK(!save_find_found(),
         "find_android_defaults: another name tried: %u found: %s",
         found_num(), save_find_found()
         ? save_find_found()->found[0].path : "");
   find_close();
   filestream_delete(src);
   filestream_delete(other);
   filestream_delete(exp);
   find_record_delete(exp, find_saves);

   /* This install's data folder, as the common location names it
    * through a link (/data/data for /data/user/0): one row */
   fill_pathname_join(link, a, "data", sizeof(link));
   CHECK(symlink(data, link) == 0, "find_android_defaults: no link");
   plat.android_data = link;
   fill_pathname_join(d, roots[2], "saves", sizeof(d));
   find_file(src, d, "a", "srm");
   find_found_once("find_android_defaults: linked", src, 4);
   filestream_delete(link);

   find_done();
   printf("[%s] find_android_defaults\n",
         failures == before ? "ok" : "FAIL");
}

/* The common locations: an injected platform's under its home or
 * %APPDATA%, the running one's under $HOME; each found as another
 * install's. This install's save folder through a link is not searched
 * again. */
static void lane_find_common_location(void)
{
   static const char *const flatpak[] = {
      ".var/app/org.libretro.RetroArch/config/retroarch/saves",
      ".var/app/org.libretro.RetroArch/config/retroarch/saves/save_core" };
   char home[PATH_MAX_LENGTH];
   char appdata[PATH_MAX_LENGTH];
   char d[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   char link[PATH_MAX_LENGTH];
   struct save_find_platform plat;
   unsigned i;
   unsigned before = failures;

   find_setup();
   fill_pathname_join(home, find_root, "home", sizeof(home));
   find_platform_linux(&plat, home);
   for (i = 0; i < 2; i++)
   {
      fill_pathname_join(d, home, flatpak[i], sizeof(d));
      path_mkdir(d);
      find_file(src, d, "a", "srm");
      find_found_once("find_common_location", src, 6);
   }

   plat.os = SAVE_FIND_OS_MACOS;
   fill_pathname_join(d, home, "Library/Application Support/RetroArch/saves",
         sizeof(d));
   path_mkdir(d);
   find_file(src, d, "a", "srm");
   find_found_once("find_common_location: macOS", src, 6);

   plat.os      = SAVE_FIND_OS_WINDOWS;
   plat.appdata = appdata;
   fill_pathname_join(appdata, find_root, "appdata", sizeof(appdata));
   fill_pathname_join(d, appdata, "RetroArch/saves", sizeof(d));
   path_mkdir(d);
   find_file(src, d, "a", "srm");
   find_found_once("find_common_location: Windows", src, 6);

#ifdef __linux__
   {
      char kept[PATH_MAX_LENGTH];
      const char *h = getenv("HOME");
      strlcpy(kept, h ? h : "", sizeof(kept));
      fill_pathname_join(d, find_root, "rhome", sizeof(d));
      setenv("HOME", d, 1);
      save_find_set_platform(NULL);
      fill_pathname_join(d, d, "snap/retroarch/current/.config/retroarch/saves",
            sizeof(d));
      path_mkdir(d);
      find_file(src, d, "a", "srm");
      find_found_once("find_common_location: running", src, 6);
      if (h)
         setenv("HOME", kept, 1);
      else
         unsetenv("HOME");
   }
#endif

   /* ~/.config/retroarch linked to this install's: its saves are found
    * once, as the save root's */
   find_platform_linux(&plat, home);
   fill_pathname_join(d, home, ".config", sizeof(d));
   path_mkdir(d);
   fill_pathname_join(link, d, "retroarch", sizeof(link));
   CHECK(symlink(find_root, link) == 0, "find_common_location: no link");
   fill_pathname_join(d, find_saves, "save_core", sizeof(d));
   path_mkdir(d);
   find_file(src, d, "a", "srm");
   find_found_once("find_common_location: linked", src, 2);
   filestream_delete(link);

   find_done();
   printf("[%s] find_common_location\n",
         failures == before ? "ok" : "FAIL");
}

/* <dir>/save_folders.json: @old's entry, then the current one */
static void find_folders_write(const char *old)
{
   char text[4 * PATH_MAX_LENGTH + 80];
   snprintf(text, sizeof(text),
         "[\n  {\"saves\": \"%s\", \"states\": \"%s\"},"
         "\n  {\"saves\": \"%s\", \"states\": \"%s\"}\n]\n",
         old, old, find_saves, dir_get_ptr(RARCH_DIR_SAVESTATE));
   filestream_write_file(find_folders, text, (int64_t)strlen(text));
}

/* Saves with no record, now sorted by core: one in the running core's
 * folder names it, one in the plain folder or one by content no core */
static void lane_find_plain_folder_core(void)
{
   unsigned i, n;
   char bin[PATH_MAX_LENGTH];
   char src[3][PATH_MAX_LENGTH];
   char sub[2][PATH_MAX_LENGTH];
   const struct save_found_list *l;
   unsigned before = failures;

   find_siblings();
   fill_pathname_join(sub[0], find_saves, path_basename(find_roms),
         sizeof(sub[0]));
   fill_pathname_join(sub[1], sub[0], "save_core", sizeof(sub[1]));
   path_mkdir(sub[1]);
   find_file(src[0], find_saves, "plain", "srm");
   find_file(src[1], sub[0], "plain", "srm");
   find_file(src[2], sub[1], "plain", "srm");
   for (i = 0; i < 3; i++)
      filestream_write_file(src[i], pattern, SRM_SIZE);
   find_start("plain", "game plain", bin);
   l = save_find_found();
   for (i = 0; i < 3; i++)
   {
      const char *core = "not found";
      for (n = 0; l && n < l->num; n++)
         if (string_is_equal(l->found[n].path, src[i]))
            core = l->found[n].core;
      CHECK(i == 2 ? core && string_is_equal(core, "save_core") : !core,
            "find_plain_folder_core: %s: its core is \"%s\"", src[i],
            core ? core : "");
   }
   find_siblings_done();
   printf("[%s] find_plain_folder_core\n",
         failures == before ? "ok" : "FAIL");
}

/* An older save root save_folders.json names, its layouts too */
static void lane_find_old_root(void)
{
   char bin[PATH_MAX_LENGTH];
   char old[PATH_MAX_LENGTH];
   char d[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   char link[PATH_MAX_LENGTH];
   unsigned i;
   unsigned before = failures;

   find_setup();
   /* One that is gone, as a share may be: asked for once, nothing in
    * it */
   fill_pathname_join(old, find_root, "gone", sizeof(old));
   find_file(src, old, "a", "srm");
   for (i = 0; i < 2; i++)
   {
      find_folders_write(old);
      stats_watch(i ? src : old);
      find_start("a", "game a", bin);
      queue_wait();
      CHECK(!found_num() && stats_of(i ? src : old) == !i,
            "find_old_root: gone: %u found, %u stats of %s", found_num(),
            stats_of(i ? src : old), i ? src : old);
      find_close();
      find_file(d, find_dir, "a", "srm");
      filestream_delete(d);
      find_record_delete(d, find_saves);
   }

   fill_pathname_join(old, find_root, "old", sizeof(old));
   path_mkdir(old);
   find_folders_write(old);
   find_file(src, old, "a", "srm");
   find_found_once("find_old_root", src, 5);

   fill_pathname_join(d, old, "save_core", sizeof(d));
   path_mkdir(d);
   find_folders_write(old);
   find_file(src, d, "a", "srm");
   find_found_once("find_old_root: by core", src, 5);

   /* ~/.config/retroarch linked to an older root's base: its saves are
    * found once, as the older root's */
   fill_pathname_join(d, find_root, "oldbase", sizeof(d));
   fill_pathname_join(old, d, "saves", sizeof(old));
   path_mkdir(old);
   fill_pathname_join(link, find_root, "home/.config", sizeof(link));
   path_mkdir(link);
   fill_pathname_join(link, link, "retroarch", sizeof(link));
   CHECK(symlink(d, link) == 0, "find_old_root: no link");
   find_folders_write(old);
   find_file(src, old, "a", "srm");
   find_found_once("find_old_root: linked", src, 5);
   filestream_delete(link);

   find_done();
   printf("[%s] find_old_root\n", failures == before ? "ok" : "FAIL");
}

/* A history holding @bin run by @core, as the next load reads it;
 * that load's history init frees it */
static void find_history(const char *bin, const char *core)
{
   playlist_config_t cfg;
   struct playlist_entry e;
   char p[PATH_MAX_LENGTH];
   memset(&cfg, 0, sizeof(cfg));
   fill_pathname_join(p, find_root, "history.lpl", sizeof(p));
   playlist_config_set_path(&cfg, p);
   cfg.capacity = 16;
   CHECK(   !g_defaults.content_history
         && (g_defaults.content_history = playlist_init(&cfg)) != NULL,
         "find_history: no history");
   memset(&e, 0, sizeof(e));
   e.path      = (char*)bin;
   e.core_path = (char*)core;
   e.core_name = (char*)"Gone";
   if (g_defaults.content_history)
      playlist_push(g_defaults.content_history, &e);
}

/* History's cores for this content: one gone, its info file kept, by
 * its corename; one installed, of another system, by its folder; both
 * as another core's */
static void lane_find_uninstalled_sibling(void)
{
   const char *ext      = strrchr(CORE_NAME, '.');
   bool force           = true;
   char cores[PATH_MAX_LENGTH];
   char info[PATH_MAX_LENGTH];
   char bin[PATH_MAX_LENGTH];
   char core[PATH_MAX_LENGTH];
   char p[PATH_MAX_LENGTH];
   char d[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   char text[128];
   unsigned before = failures;

   find_siblings();
   fill_pathname_join(cores, find_root, "cores", sizeof(cores));
   fill_pathname_join(info, find_root, "info", sizeof(info));
   fill_pathname_join(p, info, "gone_libretro.info", sizeof(p));
   snprintf(text, sizeof(text), "corename = \"Gone Core\"\n");
   filestream_write_file(p, text, (int64_t)strlen(text));
   find_file(bin, find_roms, "a", "bin");
   snprintf(text, sizeof(text), "gone_libretro%s", ext);
   fill_pathname_join(core, cores, text, sizeof(core));
   find_history(bin, core);
   fill_pathname_join(d, find_saves, "Gone Core", sizeof(d));
   path_mkdir(d);
   find_file(src, d, "a", "srm");
   find_found_once("find_uninstalled_sibling", src, 1);

   fill_pathname_join(p, info, "other_core_libretro.info", sizeof(p));
   snprintf(text, sizeof(text),
         "corename = \"Other Core\"\nsystemname = \"Elsewhere\"\n");
   filestream_write_file(p, text, (int64_t)strlen(text));
   command_event(CMD_EVENT_CORE_INFO_INIT, &force);
   snprintf(text, sizeof(text), "other_core_libretro%s", ext);
   fill_pathname_join(core, cores, text, sizeof(core));
   find_history(bin, core);
   find_file(src, find_other, "a", "srm");
   find_found_once("find_uninstalled_sibling: installed", src, 1);

   if (g_defaults.content_history)
      command_event(CMD_EVENT_HISTORY_DEINIT, NULL);
   find_siblings_done();
   printf("[%s] find_uninstalled_sibling\n",
         failures == before ? "ok" : "FAIL");
}

/* <find>/info/<id>_libretro.info holding @text */
static void find_info_write(const char *id, const char *text)
{
   char p[PATH_MAX_LENGTH];
   char name[64];
   snprintf(name, sizeof(name), "%s_libretro.info", id);
   fill_pathname_join(p, find_root, "info", sizeof(p));
   fill_pathname_join(p, p, name, sizeof(p));
   filestream_write_file(p, text, (int64_t)strlen(text));
}

/* @hist's entry: @bin run by <find>/cores/<id>_libretro<ext> */
static void find_history_push(playlist_t *hist, const char *bin,
      const char *id)
{
   struct playlist_entry e;
   char core[PATH_MAX_LENGTH];
   char name[64];
   snprintf(name, sizeof(name), "%s_libretro%s", id,
         strrchr(CORE_NAME, '.'));
   fill_pathname_join(core, find_root, "cores", sizeof(core));
   fill_pathname_join(core, core, name, sizeof(core));
   memset(&e, 0, sizeof(e));
   e.path      = (char*)bin;
   e.core_path = core;
   e.core_name = (char*)id;
   playlist_push(hist, &e);
}

/* No history loaded, as at a launch with content: the task reads its
 * file. This content's gone core is found by its info's corename;
 * another content's core is not used; an info without corename adds
 * nothing; with nothing missing no info file is read. */
static void lane_find_history_file(void)
{
   settings_t *settings = config_get_ptr();
   bool enable_kept     = settings->bools.history_list_enable;
   unsigned size_kept   = settings->uints.content_history_size;
   static char hist_kept[PATH_MAX_LENGTH];
   static char playlists_kept[PATH_MAX_LENGTH];
   static char favorites_kept[PATH_MAX_LENGTH];
   static playlist_config_t cfg;
   playlist_t *hist;
   char bin[PATH_MAX_LENGTH];
   char other[PATH_MAX_LENGTH];
   char d[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   char wrong[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char gone_info[PATH_MAX_LENGTH];
   unsigned opens;
   unsigned before = failures;

   find_siblings();
   find_info_write("gone", "corename = \"Gone Core\"\n");
   find_info_write("wrong", "corename = \"Wrong Core\"\n");
   find_info_write("nameless", "systemname = \"Nowhere\"\n");
   fill_pathname_join(gone_info, find_root, "info/gone_libretro.info",
         sizeof(gone_info));
   find_file(bin, find_roms, "a", "bin");
   find_file(other, find_roms, "b", "bin");
   memset(&cfg, 0, sizeof(cfg));
   fill_pathname_join(d, find_root, "history.lpl", sizeof(d));
   playlist_config_set_path(&cfg, d);
   cfg.capacity = 16;
   if ((hist = playlist_init(&cfg)))
   {
      find_history_push(hist, bin, "gone");
      find_history_push(hist, other, "wrong");
      find_history_push(hist, bin, "nameless");
      playlist_write_file(hist);
      playlist_free(hist);
   }
   CHECK(path_is_valid(d), "find_history_file: no history file");

   /* History on, its folder released, none loaded */
   strlcpy(hist_kept, settings->paths.path_content_history,
         sizeof(hist_kept));
   strlcpy(playlists_kept, settings->paths.directory_playlist,
         sizeof(playlists_kept));
   strlcpy(favorites_kept, settings->paths.path_content_favorites,
         sizeof(favorites_kept));
   settings->bools.history_list_enable   = true;
   settings->uints.content_history_size  = 16;
   strlcpy(settings->paths.path_content_history, d,
         sizeof(settings->paths.path_content_history));
   fill_pathname_join(settings->paths.directory_playlist, find_root,
         "playlists", sizeof(settings->paths.directory_playlist));
   settings->paths.path_content_favorites[0] = '\0';
   retroarch_user_dirs_release();
   command_event(CMD_EVENT_HISTORY_DEINIT, NULL);

   fill_pathname_join(d, find_saves, "Wrong Core", sizeof(d));
   path_mkdir(d);
   find_file(wrong, d, "a", "srm");
   filestream_write_file(wrong, pattern, SRM_SIZE);
   fill_pathname_join(d, find_saves, "Gone Core", sizeof(d));
   path_mkdir(d);
   find_file(src, d, "a", "srm");
   find_found_once("find_history_file", src, 1);
   filestream_delete(wrong);

   command_event(CMD_EVENT_HISTORY_DEINIT, NULL);
   find_file(src, find_saves, "a", "srm");
   find_found_once("find_history_file: no corename", src, 2);

   command_event(CMD_EVENT_HISTORY_DEINIT, NULL);
   find_file(exp, find_dir, "a", "srm");
   filestream_write_file(exp, pattern, SRM_SIZE);
   opens_watch(gone_info);
   find_start("a", "game a", bin);
   opens = opens_seen;
   opens_watch(NULL);
   CHECK(opens == 0 && found_num() == 0,
         "find_history_file: nothing missing: %u info reads, %u found",
         opens, found_num());
   find_close();
   filestream_delete(exp);
   find_record_delete(exp, find_saves);

   command_event(CMD_EVENT_HISTORY_DEINIT, NULL);
   retroarch_user_dirs_hold();
   settings->bools.history_list_enable  = enable_kept;
   settings->uints.content_history_size = size_kept;
   strlcpy(settings->paths.path_content_history, hist_kept,
         sizeof(settings->paths.path_content_history));
   strlcpy(settings->paths.directory_playlist, playlists_kept,
         sizeof(settings->paths.directory_playlist));
   strlcpy(settings->paths.path_content_favorites, favorites_kept,
         sizeof(settings->paths.path_content_favorites));
   find_siblings_done();
   printf("[%s] find_history_file\n", failures == before ? "ok" : "FAIL");
}

/* The next load of a's: @src, a backup, alone found, never copied */
static void find_backup_found(const char *lane, const char *src)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char d[PATH_MAX_LENGTH];
   const struct save_found_list *l;
   find_file(exp, find_dir, "a", "srm");
   filestream_delete(exp);
   find_record_delete(exp, find_saves);
   /* Not the earlier sessions' copies */
   fill_pathname_join(d, find_saves, "backups/save_core", sizeof(d));
   folder_clear(d);
   find_start("a", "game a", bin);
   l = save_find_found();
   CHECK(   l && l->num == 1 && l->found[0].row == 7
         && string_is_equal(l->found[0].path, src) && !path_is_valid(exp)
         && log_count("(copied)") == 0,
         "%s: %u found (%s), expected %s, %u copied", lane, found_num(),
         l ? l->found[0].path : "", path_is_valid(exp) ? "written" : "missing",
         log_count("(copied)"));
   find_close();
}

/* A copy in a.srm's copy folder and an old cloud sync's backup of it,
 * each with a record of this content: offered, never copied */
static void lane_find_backups_never_auto(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char cloud[PATH_MAX_LENGTH];
   char d[PATH_MAX_LENGTH];
   char src[2][PATH_MAX_LENGTH];
   const struct save_found_list *l;
   const char *base = dir_get_ptr(RARCH_DIR_SAVEFILE_BASE);
   unsigned i;
   bool keyed;
   unsigned listed = 0;
   unsigned before = failures;

   find_siblings();
   find_file(exp, find_dir, "a", "srm");
   fill_pathname_join(d, find_saves, "backups/save_core", sizeof(d));
   path_mkdir(d);
   fill_pathname_join(src[0], d,
         "a - 2026-11-03 12-00-00 - 1-kqmz - Other Core - core-changed.srm",
         sizeof(src[0]));
   find_cloud_dir(cloud, sizeof(cloud));
   fill_pathname_join(d, cloud, "saves/save_core", sizeof(d));
   path_mkdir(d);
   fill_pathname_join(src[1], d, "a.srm-261103-120000", sizeof(src[1]));
   for (i = 0; i < 2; i++)
   {
      filestream_write_file(src[i], pattern, SRM_SIZE);
      find_record(src[i], i ? cloud : find_saves, "game a", NULL);
   }
   find_start("a", "game a", bin);
   l = save_find_found();
   for (i = 0; l && i < l->num; i++)
      if (     l->found[i].row == 7
            && (l->found[i].flags & SAVE_FOUND_LISTED)
            && (   string_is_equal(l->found[i].path, src[0])
                || string_is_equal(l->found[i].path, src[1])))
         listed++;
   CHECK(   found_num() == 2 && listed == 2 && !path_is_valid(exp)
         && log_count("(copied)") == 0
         && log_count("were found elsewhere") == 1,
         "find_backups_never_auto: %u found, %u listed, expected %s, "
         "%u copied", found_num(), listed,
         path_is_valid(exp) ? "written" : "missing", log_count("(copied)"));
   find_close();

   /* The one candidate, its record where a row's own is read (under
    * its folder): still not copied */
   filestream_delete(src[0]);
   fill_pathname_basedir(d, src[1], sizeof(d));
   find_record(src[1], d, "game a", NULL);
   find_backup_found("find_backups_never_auto: alone", src[1]);
   filestream_delete(src[1]);

   /* Keyed under the main config's save root, not this session's */
   keyed = string_starts_with(exp, base)
      && PATH_CHAR_IS_SLASH(exp[strlen(base)]);
   CHECK(keyed, "find_backups_never_auto: %s not under %s", exp, base);
   if (keyed)
   {
      fill_pathname_join(d, cloud, "saves", sizeof(d));
      fill_pathname_join(src[1], d, exp + strlen(base) + 1, sizeof(src[1]));
      strlcat(src[1], "-261103-120000", sizeof(src[1]));
      fill_pathname_basedir(d, src[1], sizeof(d));
      path_mkdir(d);
      filestream_write_file(src[1], pattern, SRM_SIZE);
      find_backup_found("find_backups_never_auto: base key", src[1]);
   }

   tree_clear(cloud);
   find_siblings_done();
   printf("[%s] find_backups_never_auto\n",
         failures == before ? "ok" : "FAIL");
}

/* A copy of another long stem, cut to a's name and the cut mark, and
 * player 2's netplay save: not a's */
static void lane_find_cut_name_not_offered(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char d[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   const struct save_found_list *l;
   unsigned before = failures;

   find_siblings();
   find_file(exp, find_dir, "a", "srm");
   fill_pathname_join(d, find_saves, "backups/save_core", sizeof(d));
   path_mkdir(d);
   fill_pathname_join(src, d,
         "a~ - 2026-11-03 12-00-00 - 1-kqmz - Other Core - core-changed.srm",
         sizeof(src));
   filestream_write_file(src, pattern, SRM_SIZE);
   fill_pathname_join(d, find_dir, ".netplay", sizeof(d));
   path_mkdir(d);
   find_file(src, d, "a (P2)", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   find_start("a", "game a", bin);
   l = save_find_found();
   CHECK(!l && !path_is_valid(exp),
         "find_cut_name_not_offered: %u found (%s), expected %s",
         found_num(), l ? l->found[0].path : "",
         path_is_valid(exp) ? "written" : "missing");
   find_siblings_done();
   printf("[%s] find_cut_name_not_offered\n",
         failures == before ? "ok" : "FAIL");
}

/* @src the one row, row @row offered as @flag (SAVE_FOUND_LISTED,
 * SAVE_FOUND_STATE or 0), for @exp, still missing; nothing copied */
static void find_offered_once(const char *lane, const char *src,
      const char *exp, unsigned row, unsigned flag)
{
   const struct save_found_list *l = save_find_found();
   CHECK(   l && l->num == 1 && l->found[0].row == row
         && (l->found[0].flags & (SAVE_FOUND_LISTED | SAVE_FOUND_STATE))
            == flag
         && string_is_equal(l->found[0].path, src)
         && string_is_equal(l->found[0].expected, exp)
         && !path_is_valid(exp) && log_count("(copied)") == 0,
         "%s: %u found (%s, row %u, flags %u), expected %s, %u copied",
         lane, found_num(), l ? l->found[0].path : "",
         l ? l->found[0].row : 0, l ? l->found[0].flags : 0,
         path_is_valid(exp) ? "written" : "missing", log_count("(copied)"));
}

/* @bin through "pair" as the menu loads it: Close Content, Load Core,
 * then the subsystem load; run */
static void find_pair_load(const char *bin)
{
   content_ctx_info_t info;
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   run_until(closed);
   queue_wait();
   memset(&info, 0, sizeof(info));
   CHECK(task_push_load_new_core(core_path, NULL, &info, CORE_TYPE_PLAIN,
            NULL, NULL), "find_pair_load: no core");
   ra_log_start();
   log_mark = strlen(core_log());
   CHECK(content_set_subsystem_by_name("pair"), "find_pair_load: no subsystem");
   content_add_subsystem(bin);
   memset(&info, 0, sizeof(info));
   CHECK(task_push_load_subsystem_with_core(NULL, NULL, &info,
            CORE_TYPE_PLAIN, NULL, NULL), "find_pair_load: %s did not start",
         bin);
   run_until_ms(mode_ran, 10000);
   CHECK(mode_ran(), "find_pair_load: %s did not run", bin);
}

/* A save netplay left in a layout's .netplay folder or the content
 * folder's, and a subsystem rom's memory in the running core's folder:
 * offered only. The memory named N is looked for as any save. */
static void lane_find_netplay_subsystem_listed(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   char p[PATH_MAX_LENGTH];
   unsigned char e[EEP_SIZE];
   bool *beside    = &config_get_ptr()->bools.savefiles_in_content_dir;
   unsigned before = failures;

   find_siblings();
   find_file(exp, find_dir, "a", "srm");
   fill_pathname_join(p, find_dir, ".netplay", sizeof(p));
   path_mkdir(p);
   find_file(src, p, "a", "srm");
   save_plant(src, pattern, SRM_SIZE);
   find_start("a", "game a", bin);
   find_offered_once("find_netplay_subsystem_listed: netplay", src, exp, 8,
         SAVE_FOUND_LISTED);
   find_close();
   filestream_delete(src);
   filestream_delete(exp);
   find_record_delete(exp, find_saves);

   /* Saves kept beside the content: its folder's .netplay */
   fill_pathname_join(find_dir, find_roms, "save_core", sizeof(find_dir));
   path_mkdir(find_dir);
   find_file(exp, find_dir, "a", "srm");
   fill_pathname_join(p, find_roms, ".netplay", sizeof(p));
   path_mkdir(p);
   find_file(src, p, "a", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   *beside = true;
   find_start("a", "game a", bin);
   *beside = false;
   find_offered_once("find_netplay_subsystem_listed: beside", src, exp, 8,
         SAVE_FOUND_LISTED);
   find_close();
   filestream_delete(src);
   fill_pathname_join(find_dir, find_saves, "save_core", sizeof(find_dir));

   /* A subsystem session sorted by core: its memory, in another core's
    * folder */
   find_file(exp, find_dir, "b", "sav");
   find_file(src, find_other, "b", "sav");
   filestream_write_file(src, pattern, SRM_SIZE);
   find_file(p, find_dir, "b", "eep");
   memset(e, 0x11, sizeof(e));
   save_plant(p, e, sizeof(e));
   find_file(bin, find_roms, "b", "bin");
   filestream_write_file(bin, "game b", 6);
   find_pair_load(bin);
   find_offered_once("find_netplay_subsystem_listed: subsystem sorted", src,
         exp, 1, 0);
   find_close();
   filestream_delete(src);
   find_file(p, find_dir, "b", "srm");
   filestream_delete(p);
   find_record_delete(p, find_saves);

   /* Not sorted by core, the memory in the core's folder is only listed */
   find_sorted                                   = false;
   config_get_ptr()->bools.sort_savefiles_enable = false;
   find_file(exp, find_saves, "b", "sav");
   find_file(src, find_dir, "b", "sav");
   save_plant(src, pattern, SRM_SIZE);
   find_file(p, find_saves, "b", "eep");
   save_plant(p, e, sizeof(e));
   find_pair_load(bin);
   find_offered_once("find_netplay_subsystem_listed: subsystem", src, exp, 8,
         SAVE_FOUND_LISTED);
   find_siblings_done();
   printf("[%s] find_netplay_subsystem_listed\n",
         failures == before ? "ok" : "FAIL");
}

/* A state in another core's state folder: listed, never adopted or
 * told; this session's own, not offered, also kept beside the content */
static void lane_find_states_listed(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   char states[PATH_MAX_LENGTH];
   char own[PATH_MAX_LENGTH];
   char p[PATH_MAX_LENGTH];
   char zip[PATH_MAX_LENGTH];
   char content[PATH_MAX_LENGTH];
   char eep[PATH_MAX_LENGTH];
   unsigned i;
   char *conf           = dir_get_ptr(RARCH_DIR_SAVESTATE_CONFIGURED);
   settings_t *settings = config_get_ptr();
   bool in_content      = settings->bools.savestates_in_content_dir;
   bool by_core         = settings->bools.sort_savestates_enable;
   unsigned before      = failures;

   find_siblings();
   strlcpy(states, conf, sizeof(states));
   fill_pathname_join(p, find_root, "states", sizeof(p));
   strlcpy(conf, p, DIR_MAX_LENGTH);
   fill_pathname_join(p, p, "Other Core", sizeof(p));
   path_mkdir(p);
   find_file(src, p, "a", "state");
   filestream_write_file(src, pattern, SRM_SIZE);
   /* This session's own, not elsewhere */
   fill_pathname_join(own, find_root, "states/save_core", sizeof(own));
   path_mkdir(own);
   find_file(own, own, "a", "state");
   filestream_write_file(own, pattern, SRM_SIZE);
   find_file(exp, find_dir, "a", "srm");
   find_start("a", "game a", bin);
   find_offered_once("find_states_listed", src, exp, 1, SAVE_FOUND_STATE);
   CHECK(log_count("were found elsewhere") == 0, "find_states_listed: told");
   find_close();

   /* An auto state alone */
   filestream_delete(src);
   strlcat(src, ".auto", sizeof(src));
   filestream_write_file(src, pattern, SRM_SIZE);
   filestream_delete(exp);
   find_record_delete(exp, find_saves);
   find_start("a", "game a", bin);
   find_offered_once("find_states_listed: auto", src, exp, 1,
         SAVE_FOUND_STATE);
   CHECK(log_count("were found elsewhere") == 0,
         "find_states_listed: auto, told");
   find_close();
   strlcpy(conf, states, DIR_MAX_LENGTH);

   /* Kept beside the content, not sorted: the content's folder is this
    * session's own, for plain content and an archive member */
   settings->bools.savestates_in_content_dir = true;
   settings->bools.sort_savestates_enable    = false;
   find_file(zip, find_roms, "x", "zip");
   CHECK(zip_stored(zip, "m.bin", "game m", 6), "find_states_listed: no zip");
   fill_pathname_join(p, find_roms, "Other Core", sizeof(p));
   path_mkdir(p);
   for (i = 0; i < 2; i++)
   {
      const char *n = i ? "m" : "a";
      find_file(own, find_roms, n, "state");
      filestream_write_file(own, pattern, SRM_SIZE);
      find_file(src, p, n, "state");
      filestream_write_file(src, pattern, SRM_SIZE);
      find_file(exp, find_dir, n, "srm");
      filestream_delete(exp);
      find_record_delete(exp, find_saves);
      if (i)
      {
         strlcpy(content, zip, sizeof(content));
         strlcat(content, "#m.bin", sizeof(content));
         find_file(eep, find_dir, "m", "eep");
         find_load(content, eep);
      }
      else
         find_start("a", "game a", bin);
      find_offered_once(i ? "find_states_listed: beside, member"
            : "find_states_listed: beside", src, exp, 1, SAVE_FOUND_STATE);
      CHECK(log_count("were found elsewhere") == 0,
            "find_states_listed: beside %u, told", i);
      find_close();
   }
   settings->bools.savestates_in_content_dir = in_content;
   settings->bools.sort_savestates_enable    = by_core;
   find_siblings_done();
   printf("[%s] find_states_listed\n", failures == before ? "ok" : "FAIL");
}

/* A core with no save RAM never writes its .srm, so it is missing at
 * every load: a state found for it is listed each time, never told */
static void lane_nosram_repeat(void)
{
   char bin[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   char p[PATH_MAX_LENGTH];
   char states[PATH_MAX_LENGTH];
   const struct save_found_list *l;
   unsigned i, n[3], listed[3];
   char *conf      = dir_get_ptr(RARCH_DIR_SAVESTATE_CONFIGURED);
   unsigned before = failures;

   find_setup();
   strlcpy(states, conf, sizeof(states));
   fill_pathname_join(p, find_root, "states", sizeof(p));
   strlcpy(conf, p, DIR_MAX_LENGTH);
   path_mkdir(p);
   /* The plain state root, as before 1.16 */
   find_file(src, p, "ns", "state");
   filestream_write_file(src, pattern, SRM_SIZE);
   for (i = 0; i < 3; i++)
   {
      find_start("ns", "mode:nosram", bin);
      l         = save_find_found();
      listed[i] =    l && l->num == 1
                  && (l->found[0].flags & SAVE_FOUND_STATE)
                  && string_is_equal(l->found[0].path, src);
      n[i]      = log_count("were found elsewhere");
      find_close();
   }
   strlcpy(conf, states, DIR_MAX_LENGTH);
   find_done();
   CHECK(   !n[0] && !n[1] && !n[2] && listed[0] && listed[1] && listed[2],
         "nosram_repeat: notices %u %u %u, state listed %u %u %u",
         n[0], n[1], n[2], listed[0], listed[1], listed[2]);
   printf("[%s] nosram_repeat\n", failures == before ? "ok" : "FAIL");
}

/* Its control: a core with save RAM, never saved, its .srm offered
 * from the content's folder beside a state; told at the first load
 * only, as the close writes the .srm */
static void lane_unsaved_repeat(void)
{
   char bin[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   char p[PATH_MAX_LENGTH];
   char states[PATH_MAX_LENGTH];
   unsigned i, n[3];
   char *conf      = dir_get_ptr(RARCH_DIR_SAVESTATE_CONFIGURED);
   unsigned before = failures;

   find_setup();
   strlcpy(states, conf, sizeof(states));
   fill_pathname_join(p, find_root, "states", sizeof(p));
   strlcpy(conf, p, DIR_MAX_LENGTH);
   path_mkdir(p);
   find_file(src, p, "us", "state");
   filestream_write_file(src, pattern, SRM_SIZE);
   find_file(src, find_roms, "us", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   for (i = 0; i < 3; i++)
   {
      find_start("us", "game us", bin);
      n[i] = log_count("were found elsewhere");
      find_close();
   }
   strlcpy(conf, states, DIR_MAX_LENGTH);
   find_done();
   CHECK(n[0] == 1 && !n[1] && !n[2], "unsaved_repeat: notices %u %u %u",
         n[0], n[1], n[2]);
   printf("[%s] unsaved_repeat\n", failures == before ? "ok" : "FAIL");
}

/* The fallback lanes: the configured save folder is
 * <dir>/fallback/card/saves, its card missing until a lane puts it back, and
 * the default save folder, <dir>/fallback/default, stands in for it */
static char fallback_root[PATH_MAX_LENGTH];
static char fallback_card[PATH_MAX_LENGTH];
static char fallback_saves[PATH_MAX_LENGTH];
static char fallback_default[PATH_MAX_LENGTH];
static char fallback_default_kept[DIR_MAX_LENGTH];
/* Saves sorted by core, with find_siblings()'s cores */
static bool fallback_by_core;

static void fallback_setup(bool by_core)
{
   fallback_by_core = by_core;
   if (by_core)
      find_siblings();
   else
      find_setup();
   fill_pathname_join(fallback_root, dir, "fallback", sizeof(fallback_root));
   fill_pathname_join(fallback_card, fallback_root, "card",
         sizeof(fallback_card));
   fill_pathname_join(fallback_saves, fallback_card, "saves",
         sizeof(fallback_saves));
   fill_pathname_join(fallback_default, fallback_root, "default",
         sizeof(fallback_default));
   path_mkdir(fallback_default);
   strlcpy(fallback_default_kept, g_defaults.dirs[DEFAULT_DIR_SRAM],
         sizeof(fallback_default_kept));
   strlcpy(g_defaults.dirs[DEFAULT_DIR_SRAM], fallback_default,
         sizeof(g_defaults.dirs[DEFAULT_DIR_SRAM]));
   strlcpy(dir_get_ptr(RARCH_DIR_SAVEFILE_CONFIGURED), fallback_saves,
         DIR_MAX_LENGTH);
}

/* With no load after it: save_folders.json keeps what this one left */
static void fallback_close(void)
{
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   run_until(closed);
   queue_wait();
}

static void fallback_done(void)
{
   strlcpy(g_defaults.dirs[DEFAULT_DIR_SRAM], fallback_default_kept,
         sizeof(g_defaults.dirs[DEFAULT_DIR_SRAM]));
   if (fallback_by_core)
      find_siblings_done();
   else
      find_done();
   fallback_by_core = false;
   tree_clear(fallback_root);
}

/* Where this core's saves go under @folder, in @s */
static void fallback_dir(char *s, const char *folder)
{
   if (fallback_by_core)
      fill_pathname_join(s, folder, "save_core", PATH_MAX_LENGTH);
   else
      strlcpy(s, folder, PATH_MAX_LENGTH);
}

/* save_folders.json holds a fallback note */
static bool fallback_noted(void)
{
   bool noted;
   void *buf   = NULL;
   int64_t len = 0;
   if (!filestream_read_file(find_folders, &buf, &len))
      return false;
   noted = strstr((const char*)buf, "\"used\"") != NULL;
   free(buf);
   return noted;
}

/* A session of <name>.bin on the stand-in, its save there changed from
 * pattern; @p1 gets what it left */
static void fallback_session(const char *lane, const char *name,
      unsigned char *p1)
{
   char bin[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   char d[PATH_MAX_LENGTH];
   char text[32];
   void *buf   = NULL;
   int64_t len = 0;
   fallback_dir(d, fallback_default);
   path_mkdir(d);
   find_file(srm, d, name, "srm");
   save_plant(srm, pattern, SRM_SIZE);
   strlcpy(find_dir, d, sizeof(find_dir));
   snprintf(text, sizeof(text), "game %s", name);
   find_start(name, text, bin);
   CHECK(string_is_equal(dir_get_ptr(RARCH_DIR_SAVEFILE), fallback_default),
         "%s: saves in %s", lane, dir_get_ptr(RARCH_DIR_SAVEFILE));
   save_changed(5);
   fallback_close();
   memset(p1, 0, SRM_SIZE);
   if (filestream_read_file(srm, &buf, &len))
   {
      if (len == SRM_SIZE)
         memcpy(p1, buf, SRM_SIZE);
      free(buf);
   }
   CHECK(   len == SRM_SIZE && memcmp(p1, pattern, SRM_SIZE)
         && fallback_noted(),
         "%s: stand-in save %s, note %s", lane,
         len == SRM_SIZE ? "unchanged" : "not written",
         fallback_noted() ? "kept" : "missing");
}

/* The card back, holding <name>.srm as @data; a session */
static void fallback_card_session(const char *name, const unsigned char *data,
      char *bin)
{
   char srm[PATH_MAX_LENGTH];
   char d[PATH_MAX_LENGTH];
   char text[32];
   path_mkdir(fallback_card);
   path_mkdir(fallback_saves);
   fallback_dir(d, fallback_saves);
   path_mkdir(d);
   find_file(srm, d, name, "srm");
   if (data)
      save_plant(srm, data, SRM_SIZE);
   strlcpy(find_dir, d, sizeof(find_dir));
   snprintf(text, sizeof(text), "game %s", name);
   find_start(name, text, bin);
}

/* Saves made on the stand-in, then the card back with an older save:
 * the stand-in's offered though a save is in place, nothing copied,
 * the card's loaded */
static void lane_fallback_return_offer(void)
{
   char bin[PATH_MAX_LENGTH];
   char card_srm[PATH_MAX_LENGTH];
   char default_srm[PATH_MAX_LENGTH];
   char other[PATH_MAX_LENGTH];
   char line[64];
   unsigned char p1[SRM_SIZE];
   const struct save_found_list *l;
   unsigned before = failures;

   fallback_setup(false);
   fallback_session("fallback_return_offer", "a", p1);
   fallback_card_session("a", pattern, bin);
   l = save_find_found();
   find_file(card_srm, fallback_saves, "a", "srm");
   find_file(default_srm, fallback_default, "a", "srm");
   loaded_line(line, sizeof(line), pattern);
   CHECK(   l && l->num == 1 && (l->found[0].flags & SAVE_FOUND_FALLBACK)
         && string_is_equal(l->found[0].path, default_srm)
         && string_is_equal(l->found[0].expected, card_srm),
         "fallback_return_offer: %u found (%s, flags %u)", found_num(),
         l ? l->found[0].path : "", l ? l->found[0].flags : 0);
   CHECK(   file_holds(card_srm, pattern, SRM_SIZE)
         && file_holds(default_srm, p1, SRM_SIZE),
         "fallback_return_offer: card's %s, stand-in's %s",
         file_holds(card_srm, pattern, SRM_SIZE) ? "kept" : "changed",
         file_holds(default_srm, p1, SRM_SIZE) ? "kept" : "changed");
   CHECK(log_count("Saves made while") == 1 && log_count("(copied)") == 0,
         "fallback_return_offer: %u told, %u copied",
         log_count("Saves made while"), log_count("(copied)"));
   CHECK(strstr(core_log() + log_mark, line) != NULL,
         "fallback_return_offer: not the card's save:\n%s",
         core_log() + log_mark);
   fallback_close();

   /* Missing in place, the stand-in's save under another layout with a
    * record of this content: offered, never copied */
   find_file(card_srm, fallback_saves, "o", "srm");
   fill_pathname_join(other, fallback_default, "save_core", sizeof(other));
   path_mkdir(other);
   find_file(other, other, "o", "srm");
   filestream_write_file(other, pattern, SRM_SIZE);
   find_record(other, fallback_default, "game o", NULL);
   setenv("SAVE_CORE_IN_MEMORY", "1", 1);
   fallback_card_session("o", NULL, bin);
   l = save_find_found();
   CHECK(   l && l->num == 1 && string_is_equal(l->found[0].path, other)
         && (l->found[0].flags & SAVE_FOUND_STAND_IN)
         && log_count("(copied)") == 0 && !path_is_valid(card_srm),
         "fallback_return_offer: other layout: %u found (%s, flags %u), "
         "%u copied, expected %s", found_num(), l ? l->found[0].path : "",
         l ? l->found[0].flags : 0, log_count("(copied)"),
         path_is_valid(card_srm) ? "written" : "missing");
   fallback_close();
   unsetenv("SAVE_CORE_IN_MEMORY");
   fallback_done();
   printf("[%s] fallback_return_offer\n",
         failures == before ? "ok" : "FAIL");
}

/* The save folder's notice at a load leaves the last close's waiting */
static void lane_fallback_notice_beside(void)
{
   unsigned char p1[SRM_SIZE];
   unsigned shown[2];
   static const char *const text[2] = { "Couldn't save last.srm.",
      "fallback/card" };
   unsigned before      = failures;
   settings_t *settings = config_get_ptr();
   bool font            = settings->bools.video_font_enable;

   fallback_setup(false);
   /* rarch_main() sets the queue up; no frame takes notices off it. */
   runloop_msg_queue_init();
   settings->bools.video_font_enable = false;
   runloop_msg_queue_push(text[0], strlen(text[0]), 1, 180, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
   fallback_session("fallback_notice_beside", "n", p1);
   settings->bools.video_font_enable = font;
   notices_shown(text, 2, shown);
   runloop_msg_queue_deinit();
   CHECK(shown[0] == 180 && shown[1] >= 180,
         "fallback_notice_beside: told %u and %u frames", shown[0],
         shown[1]);
   fallback_done();
   printf("[%s] fallback_notice_beside\n",
         failures == before ? "ok" : "FAIL");
}

/* The offer names the configured save folder whole, as the fallback
 * notice did */
static void lane_fallback_offer_names_folder(void)
{
   char bin[PATH_MAX_LENGTH];
   char want[PATH_MAX_LENGTH + 64];
   unsigned char p1[SRM_SIZE];
   const struct runloop_notice *e;
   unsigned shown       = 0;
   unsigned before      = failures;
   runloop_state_t *rs  = runloop_state_get_ptr();
   settings_t *settings = config_get_ptr();
   bool font            = settings->bools.video_font_enable;

   fallback_setup(false);
   fallback_session("fallback_offer_names_folder", "n", p1);
   snprintf(want, sizeof(want),
         "Saves made while %s was missing are in Save Backups.",
         fallback_saves);
   /* rarch_main() sets the queue up; no frame takes notices off it. */
   runloop_msg_queue_init();
   settings->bools.video_font_enable = false;
   fallback_card_session("n", pattern, bin);
   settings->bools.video_font_enable = font;
   while ((e = runloop_notice_take(&rs->notices, true)))
   {
      if (!strstr(e->msg, "Saves made while"))
         continue;
      shown++;
      CHECK(string_is_equal(e->msg, want),
            "fallback_offer_names_folder: told \"%s\"", e->msg);
   }
   runloop_msg_queue_deinit();
   CHECK(shown == 1, "fallback_offer_names_folder: told %u times", shown);
   fallback_close();
   fallback_done();
   printf("[%s] fallback_offer_names_folder\n",
         failures == before ? "ok" : "FAIL");
}

/* The stand-in's save the same as the card's, then the card's
 * compressed with the same bytes: nothing offered */
static void lane_fallback_offer_same_file(void)
{
   char bin[PATH_MAX_LENGTH];
   unsigned char p1[SRM_SIZE];
   unsigned before = failures;

   fallback_setup(false);
   fallback_session("fallback_offer_same_file", "s", p1);
   fallback_card_session("s", p1, bin);
   CHECK(!save_find_found(), "fallback_offer_same_file: %u found",
         found_num());
   fallback_close();
#if defined(HAVE_COMPRESSION)
   {
      char srm[PATH_MAX_LENGTH];
      find_file(srm, fallback_saves, "s", "srm");
      CHECK(   rzipstream_write_file(srm, p1, SRM_SIZE)
            && !file_holds(srm, p1, SRM_SIZE),
            "fallback_offer_same_file: not compressed");
      fallback_card_session("s", NULL, bin);
      CHECK(!save_find_found(),
            "fallback_offer_same_file: compressed: %u found", found_num());
      fallback_close();
   }
#endif
   /* A fresh card in place, the stand-in's the same bytes */
   {
      char srm[PATH_MAX_LENGTH];
      unsigned char blank[SRM_SIZE];
      memset(blank, 0xFF, sizeof(blank));
      find_file(srm, fallback_default, "f", "srm");
      filestream_write_file(srm, blank, SRM_SIZE);
      fallback_card_session("f", blank, bin);
      CHECK(!save_find_found(),
            "fallback_offer_same_file: fresh card: %u found", found_num());
      fallback_close();
   }
   fallback_done();
   printf("[%s] fallback_offer_same_file\n",
         failures == before ? "ok" : "FAIL");
}

/* Start Fresh with a save in place too: the stand-in folder's is not
 * offered at the next load */
static void lane_start_fresh_in_place(void)
{
   char bin[PATH_MAX_LENGTH];
   unsigned char p1[SRM_SIZE];
   unsigned before = failures;

   fallback_setup(false);
   fallback_session("start_fresh_in_place", "a", p1);
   fallback_card_session("a", pattern, bin);
   CHECK(found_num() == 1, "start_fresh_in_place: %u found", found_num());
   CHECK(save_find_start_fresh() && !found_num(),
         "start_fresh_in_place: not declined, %u left", found_num());
   fallback_close();
   fallback_card_session("a", NULL, bin);
   CHECK(!found_num() && log_count("Saves made while") == 0,
         "start_fresh_in_place: the next load: %u found, %u told",
         found_num(), log_count("Saves made while"));
   fallback_close();
   fallback_done();
   printf("[%s] start_fresh_in_place\n",
         failures == before ? "ok" : "FAIL");
}

/* The stand-in gone: nothing offered, and its note dropped at the
 * next load */
static void lane_fallback_note_dropped(void)
{
   char bin[PATH_MAX_LENGTH];
   unsigned char p1[SRM_SIZE];
   unsigned before = failures;

   fallback_setup(false);
   fallback_session("fallback_note_dropped", "d", p1);
   tree_clear(fallback_default);
   CHECK(!path_is_directory(fallback_default),
         "fallback_note_dropped: stand-in still there");
   fallback_card_session("d", pattern, bin);
   CHECK(!save_find_found(), "fallback_note_dropped: %u found",
         found_num());
   fallback_close();
   fallback_card_session("d", NULL, bin);
   CHECK(!save_find_found() && !fallback_noted(),
         "fallback_note_dropped: then %u found, note %s", found_num(),
         fallback_noted() ? "kept" : "dropped");
   fallback_close();
   fallback_done();
   printf("[%s] fallback_note_dropped\n",
         failures == before ? "ok" : "FAIL");
}

/* The stand-in on a drive that is out, so that the folder it was in is
 * gone too: not looked in, its note kept, its save offered once it is
 * back */
static void lane_fallback_note_unseen(void)
{
   char bin[PATH_MAX_LENGTH];
   char drive[PATH_MAX_LENGTH];
   char away[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   unsigned char p1[SRM_SIZE];
   unsigned i;
   unsigned before = failures;

   fallback_setup(false);
   fill_pathname_join(drive, fallback_root, "drive", sizeof(drive));
   fill_pathname_join(away, fallback_root, "away", sizeof(away));
   fill_pathname_join(fallback_default, drive, "default",
         sizeof(fallback_default));
   path_mkdir(fallback_default);
   strlcpy(g_defaults.dirs[DEFAULT_DIR_SRAM], fallback_default,
         sizeof(g_defaults.dirs[DEFAULT_DIR_SRAM]));
   fallback_session("fallback_note_unseen", "u", p1);
   CHECK(!filestream_rename(drive, away), "fallback_note_unseen: not moved");
   find_file(srm, fallback_default, "u", "srm");
   for (i = 0; i < 2; i++)
   {
      stats_watch(srm);
      fallback_card_session("u", i ? NULL : pattern, bin);
      CHECK(!found_num() && !stats_of(srm) && fallback_noted(),
            "fallback_note_unseen: load %u: %u found, %u stats, note %s", i,
            found_num(), stats_of(srm), fallback_noted() ? "kept" : "dropped");
      fallback_close();
   }
   CHECK(!filestream_rename(away, drive), "fallback_note_unseen: not back");
   fallback_card_session("u", NULL, bin);
   CHECK(   found_num() == 1
         && (save_find_found()->found[0].flags & SAVE_FOUND_FALLBACK),
         "fallback_note_unseen: back: %u found", found_num());
   fallback_close();
   fallback_done();
   printf("[%s] fallback_note_unseen\n",
         failures == before ? "ok" : "FAIL");
}

/* Sorted by core, the save missing in place: Other Core's with a
 * record of this content, and the stand-in's from this core. Neither
 * is copied; both are offered. */
static void lane_fallback_blocks_match(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   char p[PATH_MAX_LENGTH];
   unsigned char p1[SRM_SIZE];
   const struct save_found_list *l;
   size_t i;
   unsigned fallback = 0;
   unsigned sibling  = 0;
   unsigned before   = failures;

   fallback_setup(true);
   fallback_session("fallback_blocks_match", "g", p1);
   path_mkdir(fallback_card);
   fill_pathname_join(p, fallback_saves, "Other Core", sizeof(p));
   path_mkdir(p);
   find_file(src, p, "g", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   find_record(src, fallback_saves, "game g", NULL);
   fallback_card_session("g", NULL, bin);
   l = save_find_found();
   for (i = 0; l && i < l->num; i++)
      if (l->found[i].flags & SAVE_FOUND_COPIED)
         continue;
      else if (l->found[i].flags & SAVE_FOUND_FALLBACK)
         fallback++;
      else if (string_is_equal(l->found[i].path, src))
         sibling++;
   fallback_dir(p, fallback_saves);
   find_file(exp, p, "g", "srm");
   CHECK(   found_num() == 2 && fallback == 1 && sibling == 1
         && log_count("(copied)") == 0 && !path_is_valid(exp),
         "fallback_blocks_match: %u found, %u offered, %u copied, "
         "expected %s", found_num(), fallback + sibling,
         log_count("(copied)"), path_is_valid(exp) ? "written" : "missing");
   fallback_close();
   fallback_done();
   printf("[%s] fallback_blocks_match\n",
         failures == before ? "ok" : "FAIL");
}

/* Saves kept beside the content, the configured folder not checked:
 * no note applies */
static void lane_fallback_beside_content(void)
{
   char bin[PATH_MAX_LENGTH];
   char srm[PATH_MAX_LENGTH];
   unsigned char p1[SRM_SIZE];
   bool *beside    = &config_get_ptr()->bools.savefiles_in_content_dir;
   unsigned before = failures;

   fallback_setup(false);
   fallback_session("fallback_beside_content", "c", p1);
   find_file(srm, find_roms, "c", "srm");
   save_plant(srm, pattern, SRM_SIZE);
   strlcpy(find_dir, find_roms, sizeof(find_dir));
   *beside = true;
   find_start("c", "game c", bin);
   CHECK(!save_find_found() && log_count("Saves made while") == 0,
         "fallback_beside_content: %u found, %u told", found_num(),
         log_count("Saves made while"));
   fallback_close();
   *beside = false;
   fallback_done();
   printf("[%s] fallback_beside_content\n",
         failures == before ? "ok" : "FAIL");
}

static unsigned listed_num(void)
{
   const struct save_listed_list *l = save_find_listed();
   return l ? (unsigned)l->num : 0;
}

/* @row's time is its name's, with ':' in the clock */
static bool listed_time_named(const struct save_listed *row)
{
   struct save_backup_name n;
   char want[sizeof(n.time)];
   if (!save_backups_parse(path_basename(row->path), &n))
      return false;
   memcpy(want, n.time, sizeof(want));
   want[13] = ':';
   want[16] = ':';
   return string_is_equal(row->time, want);
}

/* <find_saves>/backups/<name> holding the pattern, into @s */
static void listing_put(char *s, const char *name)
{
   char bak[PATH_MAX_LENGTH];
   fill_pathname_join(bak, find_saves, SAVE_BACKUPS_DIR, sizeof(bak));
   path_mkdir(bak);
   fill_pathname_join(s, bak, name, PATH_MAX_LENGTH);
   filestream_write_file(s, pattern, SRM_SIZE);
}

/* A copy and a recovery file there before the load: listed once the
 * saves load, each for the session's .srm, at its name's time */
static void lane_listing_after_load(void)
{
   size_t i;
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char copy[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   const struct save_listed_list *l;
   unsigned before = failures;

   find_setup();
   find_file(exp, find_saves, "lst", "srm");
   save_plant(exp, pattern, SRM_SIZE);
   listing_put(copy,
         "lst - 2026-11-03 14-00-00 - 0001-kqmz - save_core - core-changed.srm");
   CHECK(save_backups_place_dir(rec, sizeof(rec), exp,
         SAVE_BACKUPS_PLACE_CONFIG, false), "listing_after_load: no root");
   path_mkdir(rec);
   fill_pathname_join(rec, rec,
         "lst - 2026-11-03 15-00-00 - 0001-kqmz - save_core - unsaved.srm",
         sizeof(rec));
   filestream_write_file(rec, pattern, SRM_SIZE);
   find_start("lst", "game lst", bin);
   queue_wait();
   l = save_find_listed();
   CHECK(l && l->num == 2 && l->num_backups == 1,
         "listing_after_load: %u listed", listed_num());
   for (i = 0; l && i < l->num; i++)
      CHECK(   save_files_path_equal(l->rows[i].expected, exp)
            && listed_time_named(&l->rows[i])
            && l->rows[i].kind == (i ? SAVE_LISTED_UNSAVED
               : SAVE_LISTED_BACKUP)
            && l->rows[i].size == SRM_SIZE,
            "listing_after_load: %s for %s at %s",
            l->rows[i].path, l->rows[i].expected, l->rows[i].time);
   CHECK(save_find_count() == 2, "listing_after_load: count %u",
         (unsigned)save_find_count());
   filestream_delete(rec);
   find_done();
   printf("[%s] listing_after_load\n", failures == before ? "ok" : "FAIL");
}

/* A copy made while the content runs is listed within frames; with no
 * copy, nothing is listed again */
static void lane_listing_refreshed(void)
{
   unsigned i, seen;
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char bak[PATH_MAX_LENGTH];
   unsigned before = failures;

   find_setup();
   find_file(exp, find_saves, "ref", "srm");
   save_plant(exp, pattern, SRM_SIZE);
   fill_pathname_join(bak, find_saves, SAVE_BACKUPS_DIR, sizeof(bak));
   find_start("ref", "game ref", bin);
   queue_wait();
   CHECK(save_find_count() == 0 && !save_find_listed(),
         "listing_refreshed: %u listed", listed_num());
   stats_watch(bak);
   CHECK(save_backups_copy_file_at(exp, SAVE_BACKUP_CORE_CHANGED, true,
         NULL, NULL) == SAVE_BACKUP_MADE, "listing_refreshed: no copy");
   for (i = 0; i < 60 && save_find_count() != 1; i++)
   {
      passes(1);
      queue_wait();
   }
   CHECK(save_find_count() == 1 && listed_num() == 1,
         "listing_refreshed: %u listed after %u frames", listed_num(), i);
   seen = stats_of(bak);
   CHECK(seen > 0, "listing_refreshed: the folder not listed");
   passes(60);
   queue_wait();
   CHECK(stats_of(bak) == seen, "listing_refreshed: listed again (%u)",
         stats_of(bak) - seen);
   stats_watch("");
   find_done();
   printf("[%s] listing_refreshed\n", failures == before ? "ok" : "FAIL");
}

#if defined(HAVE_THREADS) && defined(HAVE_NETWORKING)
/* No listing for a netplay client, at the load or once enabled */
static void lane_listing_off_netplay(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char bak[PATH_MAX_LENGTH];
   char server[sizeof(config_get_ptr()->paths.netplay_server)];
   settings_t *settings = config_get_ptr();
   unsigned port        = settings->uints.netplay_port;
   unsigned before      = failures;

   find_setup();
   find_file(exp, find_saves, "noff", "srm");
   save_plant(exp, pattern, SRM_SIZE);
   fill_pathname_join(bak, find_saves, SAVE_BACKUPS_DIR, sizeof(bak));
   strlcpy(server, settings->paths.netplay_server, sizeof(server));
   strlcpy(settings->paths.netplay_server, "127.0.0.1",
         sizeof(settings->paths.netplay_server));
   settings->uints.netplay_port = 1;
   netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_CLIENT, NULL);
   stats_watch(bak);
   find_push("noff", "game noff", bin);
   queue_wait();
   CHECK(stats_of(bak) == 0 && save_find_count() == 0 && !save_find_listed(),
         "listing_off_netplay: %u stats, %u listed", stats_of(bak),
         listed_num());
   stats_watch("");
   netplay_driver_ctl(RARCH_NETPLAY_CTL_DISABLE, NULL);
   command_event(CMD_EVENT_NETPLAY_DEINIT, NULL);
   find_close();

   find_start("noff", "game noff", bin);
   queue_wait();
   netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_CLIENT, NULL);
   CHECK(save_backups_copy_file_at(exp, SAVE_BACKUP_CORE_CHANGED, true,
         NULL, NULL) == SAVE_BACKUP_MADE, "listing_off_netplay: no copy");
   stats_watch(bak);
   passes(60);
   queue_wait();
   CHECK(stats_of(bak) == 0 && save_find_count() == 0,
         "listing_off_netplay: enabled: %u stats, %u listed", stats_of(bak),
         listed_num());
   stats_watch("");
   netplay_driver_ctl(RARCH_NETPLAY_CTL_DISABLE, NULL);
   strlcpy(settings->paths.netplay_server, server,
         sizeof(settings->paths.netplay_server));
   settings->uints.netplay_port = port;
   find_done();
   printf("[%s] listing_off_netplay\n", failures == before ? "ok" : "FAIL");
}
#endif

/* With no task thread a relist lists one folder a pass, never more */
static void lane_listing_sliced(void)
{
   unsigned frames;
   unsigned most  = 0;
   unsigned total = 0;
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   bool threaded;
   unsigned before = failures;

   find_setup();
   threaded = tasks_threaded(false);
   find_file(exp, find_saves, "sli", "srm");
   save_plant(exp, pattern, SRM_SIZE);
   find_start("sli", "game sli", bin);
   queue_wait();
   CHECK(save_backups_copy_file_at(exp, SAVE_BACKUP_CORE_CHANGED, true,
         NULL, NULL) == SAVE_BACKUP_MADE, "listing_sliced: no copy");
   for (frames = 0; frames < 300 && save_find_count() != 1; frames++)
   {
      unsigned n;
      int was = retro_atomic_load_acquire_int(&stats_dirs);
      passes(1);
      n      = (unsigned)(retro_atomic_load_acquire_int(&stats_dirs) - was);
      total += n;
      if (n > most)
         most = n;
   }
   CHECK(save_find_count() == 1 && most == 1 && total >= 2
         && frames > total,
         "listing_sliced: %u listed in %u passes, %u listings, %u in one",
         (unsigned)save_find_count(), frames, total, most);
   tasks_threaded(threaded);
   find_done();
   printf("[%s] listing_sliced\n", failures == before ? "ok" : "FAIL");
}

/* Search Another Folder finds a save item's file of the item's size:
 * likely, as at the load */
static void lane_search_item_likely(void)
{
   char bin[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   char picked[PATH_MAX_LENGTH];
   const struct save_found_list *l;
   unsigned before = failures;

   find_setup();
   setenv("SAVE_CORE_IN_MEMORY", "1", 1);
   fill_pathname_join(picked, find_root, "picked", sizeof(picked));
   path_mkdir(picked);
   find_file(src, picked, "lk", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   find_start("lk", "game lk", bin);
   CHECK(!found_num(), "search_item_likely: %u at the load", found_num());
   CHECK(runloop_save_find_extra(picked), "search_item_likely: no search");
   queue_wait();
   l = save_find_found();
   CHECK(   l && l->num == 1 && l->found[0].size == SRM_SIZE
         && string_is_equal(l->found[0].path, src),
         "search_item_likely: %u found", found_num());
   CHECK(l && l->num && (l->found[0].flags & SAVE_FOUND_LIKELY),
         "search_item_likely: not marked likely (flags %u)",
         l && l->num ? l->found[0].flags : 0);
   unsetenv("SAVE_CORE_IN_MEMORY");
   find_done();
   printf("[%s] search_item_likely\n", failures == before ? "ok" : "FAIL");
}

/* Search Another Folder that finds no other save of this game says so:
 * in a folder with none, or with only one already listed; a save it
 * lists is not told */
static void lane_search_nothing(void)
{
   char bin[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   char picked[PATH_MAX_LENGTH];
   unsigned before = failures;

   find_setup();
   fill_pathname_join(picked, find_root, "picked", sizeof(picked));
   path_mkdir(picked);
   find_start("sn", "game sn", bin);
   CHECK(runloop_save_find_extra(picked), "search_nothing: no search");
   queue_wait();
   CHECK(!found_num() && log_count("No other save for this game") == 1,
         "search_nothing: %u found, %u told", found_num(),
         log_count("No other save for this game"));
   find_file(src, picked, "sn", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   CHECK(runloop_save_find_extra(picked), "search_nothing: no search");
   queue_wait();
   CHECK(found_num() == 1 && log_count("No other save for this game") == 1,
         "search_nothing: a save there: %u found, %u told", found_num(),
         log_count("No other save for this game"));
   CHECK(runloop_save_find_extra(picked), "search_nothing: no search");
   queue_wait();
   CHECK(found_num() == 1 && log_count("No other save for this game") == 2,
         "search_nothing: only a listed save there: %u found, %u told",
         found_num(), log_count("No other save for this game"));
   find_done();
   printf("[%s] search_nothing\n", failures == before ? "ok" : "FAIL");
}

/* A save declined in an earlier session is listed when the player
 * picks its folder: it is not told there is none */
static void lane_search_declined(void)
{
   char bin[PATH_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char picked[PATH_MAX_LENGTH];
   const struct save_found_list *l;
   unsigned before = failures;

   find_setup();
   fill_pathname_join(picked, find_root, "picked", sizeof(picked));
   path_mkdir(picked);
   find_file(src, picked, "sd", "srm");
   filestream_write_file(src, pattern, SRM_SIZE);
   find_start("sd", "game sd", bin);
   CHECK(runloop_save_find_extra(picked), "search_declined: no search");
   queue_wait();
   l      = save_find_found();
   *exp   = '\0';
   if (l && l->num)
      strlcpy(exp, l->found[0].expected, sizeof(exp));
   CHECK(found_num() == 1 && save_find_start_fresh() && !found_num(),
         "search_declined: not declined, %u left", found_num());
   find_close();

   filestream_delete(exp);
   ra_log_start();
   find_start("sd", "game sd", bin);
   CHECK(!found_num(), "search_declined: %u at the load", found_num());
   CHECK(runloop_save_find_extra(picked), "search_declined: no search");
   queue_wait();
   CHECK(found_num() == 1 && !log_count("No other save for this game"),
         "search_declined: %u found, %u told there is none", found_num(),
         log_count("No other save for this game"));
   find_done();
   printf("[%s] search_declined\n", failures == before ? "ok" : "FAIL");
}
#endif

#if defined(HAVE_THREADS) && defined(HAVE_NETWORKING)
/* The net modes' items: the player's files, those of a session, and an
 * earlier name of the first beside the player's */
static const char *const net_files[] = { "sys/cart.sav", "roms/cart.sav",
   "roms/abs/cart.sav" };
static char net_root[PATH_MAX_LENGTH];
static char net_folder[PATH_MAX_LENGTH];
static char net_own[3][PATH_MAX_LENGTH];
static char net_item[3][PATH_MAX_LENGTH];
static char net_old[PATH_MAX_LENGTH];
static char net_real[PATH_MAX_LENGTH];
static char net_system[DIR_MAX_LENGTH];
static char net_server[PATH_MAX_LENGTH];
static unsigned net_port;
static int net_want;

/* A client of a port nothing listens on */
static void net_client(bool on)
{
   settings_t *settings = config_get_ptr();
   if (!on)
   {
      netplay_driver_ctl(RARCH_NETPLAY_CTL_DISABLE, NULL);
      command_event(CMD_EVENT_NETPLAY_DEINIT, NULL);
      return;
   }
   strlcpy(settings->paths.netplay_server, "127.0.0.1",
         sizeof(settings->paths.netplay_server));
   settings->uints.netplay_port = 1;
   netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_CLIENT, NULL);
}

/* The second byte of @path, -1 when it is not there or shorter */
static int net_byte(const char *path)
{
   int ret     = -1;
   int64_t len = 0;
   void *buf   = NULL;
   if (path_is_valid(path) && filestream_read_file(path, &buf, &len)
         && len > 1)
      ret = ((const unsigned char*)buf)[1];
   free(buf);
   return ret;
}

static size_t net_size(unsigned i)
{
   return i == 0 ? OLD_SRM_SIZE : i == 1 ? EEP_SIZE : CARD_SIZE;
}

static void net_plant(const char *path, size_t len, int byte)
{
   unsigned char data[SRM_SIZE];
   memset(data, byte, sizeof(data));
   save_plant(path, data, len);
}

/* The game writes @byte in every item */
static void net_play(int byte)
{
   core_wram()[1] = core_eep()[1] = core_card()[1] = (unsigned char)byte;
   net_want       = byte;
}

static bool net_plays(int byte)
{
   return core_wram()[1] == byte && core_eep()[1] == byte
      && core_card()[1] == byte;
}

static bool net_written(void)
{
   return net_byte(net_item[0]) == net_want
      && net_byte(net_item[1]) == net_want
      && net_byte(net_item[2]) == net_want;
}

/* The items' files are as in @net_item, noted here with @note */
static bool net_named(bool note)
{
   unsigned i;
   const save_items_set_t *set = save_items_state_get_ptr()->current;
   if (!set || set->num_items != 3)
      return false;
   for (i = 0; i < 3; i++)
   {
      if (!set->items[i].path)
         return false;
      if (note)
         strlcpy(net_item[i], set->items[i].path, sizeof(net_item[i]));
      else if (!string_is_equal(net_item[i], set->items[i].path))
         return false;
   }
   return true;
}

static unsigned net_count(const char *folder)
{
   struct dir_listing *list = dir_paths_new(folder, NULL, true, true,
         false, true);
   unsigned n               = list ? (unsigned)list->size : 0;
   dir_listing_free(list);
   return n;
}

/* The player's files hold @byte, or with -1 are not there, and nothing
 * else came beside them */
static bool net_kept(int byte, unsigned count)
{
   return net_byte(net_own[0]) == byte && net_byte(net_own[1]) == byte
      && net_byte(net_own[2]) == byte && net_byte(net_old) == 0x22
      && net_count(net_root) == count;
}

static void net_begin(const char *name, bool own, char *bin)
{
   char text[32];
   unsigned i;
   settings_t *settings = config_get_ptr();
   strlcpy(net_system, settings->paths.directory_system,
         sizeof(net_system));
   strlcpy(net_server, settings->paths.netplay_server, sizeof(net_server));
   net_port = settings->uints.netplay_port;
   fill_pathname_join(net_folder, dir, ".netplay", sizeof(net_folder));
   fill_pathname_join(net_real, dir, "net-real", sizeof(net_real));
   fill_pathname_join(net_root, dir, "net", sizeof(net_root));
   for (i = 0; i < 3; i++)
   {
      fill_pathname_join(net_own[i], net_root, net_files[i],
            sizeof(net_own[i]));
      fill_pathname_basedir(bin, net_own[i], PATH_MAX_LENGTH);
      path_mkdir(bin);
      if (own)
         net_plant(net_own[i], net_size(i), 0x11);
   }
   fill_pathname_join(net_old, net_root, "sys/old.sav", sizeof(net_old));
   net_plant(net_old, OLD_SRM_SIZE, 0x22);
   fill_pathname_join(settings->paths.directory_system, net_root, "sys",
         sizeof(settings->paths.directory_system));
   fill_pathname_join(bin, net_root, "roms/net.bin", PATH_MAX_LENGTH);
   snprintf(text, sizeof(text), "mode:%s", name);
   filestream_write_file(bin, text, strlen(text));
   ra_log_start();
}

static void net_end(void)
{
   char p[PATH_MAX_LENGTH];
   settings_t *settings = config_get_ptr();
   net_client(false);
   settings->uints.autosave_interval = 0;
   settings->uints.netplay_port      = net_port;
   strlcpy(settings->paths.netplay_server, net_server,
         sizeof(settings->paths.netplay_server));
   strlcpy(settings->paths.directory_system, net_system,
         sizeof(settings->paths.directory_system));
   tree_clear(net_root);
   tree_clear(net_folder);
   filestream_delete(net_folder);
   tree_clear(net_real);
   fill_pathname_join(p, dir, SAVE_BACKUPS_DIR, sizeof(p));
   tree_clear(p);
   fill_pathname_join(p, dir, "net.srm", sizeof(p));
   filestream_delete(p);
}

/* A netplay client's session: what the frontend writes for the items
 * outside the save folder goes to the session's folder, as the .srm
 * does, also once the link is lost. The player's files stay as they
 * were, or absent. With @linked .netplay is a link to another folder. */
static void net_session(const char *name, bool own, bool linked)
{
   char bin[PATH_MAX_LENGTH];
   char p[PATH_MAX_LENGTH];
   unsigned files;
   settings_t *settings = config_get_ptr();
   int was              = own ? 0x11 : -1;

   net_begin(name, own, bin);
   files = net_count(net_root);
#ifndef _WIN32
   if (linked)
   {
      path_mkdir(net_real);
      CHECK(!symlink(net_real, net_folder), "%s: no link", name);
   }
#endif
   net_client(true);
   switch_to(bin);
   net_client(true);
   CHECK(net_named(true), "%s: not three files", name);
   CHECK(string_starts_with(net_item[0], net_folder)
         && string_starts_with(net_item[1], net_folder)
         && string_starts_with(net_item[2], net_folder)
         && !string_is_equal(net_item[0], net_item[1])
         && !string_is_equal(net_item[1], net_item[2])
         && !string_is_equal(net_item[0], net_item[2]),
         "%s: named %s, %s, %s", name, net_item[0], net_item[1],
         net_item[2]);
   CHECK(net_plays(0), "%s: filled from the player's files: %02x", name,
         core_wram()[1]);
   CHECK(net_count(net_folder) == 0, "%s: a folder before any write",
         name);

   /* The first write is this one, or below a worker's */
   net_play(0x55);
   if (own)
   {
      command_event(CMD_EVENT_SAVE_FILES, NULL);
      run_until_ms(net_written, 10000);
   }
   CHECK(!own || net_written(), "%s: no save in the session's files",
         name);
   CHECK(net_kept(was, files), "%s: the save wrote the player's: %d %d "
         "%d", name, net_byte(net_own[0]), net_byte(net_own[1]),
         net_byte(net_own[2]));

   /* The game goes on without the link, and autosave starts */
   net_client(false);
   settings->uints.autosave_interval = 1;
   command_event(CMD_EVENT_AUTOSAVE_INIT, NULL);
   core_again();
   passes(3);
   CHECK(net_named(false) && net_plays(0x55),
         "%s: moved when registered again after the disconnect", name);
   net_play(0x66);
   run_until_ms(net_written, 10000);
   CHECK(net_written(), "%s: no autosave in the session's files", name);
   CHECK(net_kept(was, files), "%s: the autosave wrote the player's: %d "
         "%d %d", name, net_byte(net_own[0]), net_byte(net_own[1]),
         net_byte(net_own[2]));
   net_play(0x77);
   switch_to(idle_bin);
   settings->uints.autosave_interval = 0;
   CHECK(net_written(), "%s: the close lost the session's progress", name);
   CHECK(net_kept(was, files), "%s: the close wrote the player's: %d %d "
         "%d, %u files of %u", name, net_byte(net_own[0]),
         net_byte(net_own[1]), net_byte(net_own[2]), net_count(net_root),
         files);
   save_backups_dir(p, sizeof(p), net_item[0]);
   CHECK(copies_in(p, net_item[0], SAVE_BACKUP_UNSAVED) == 0,
         "%s: a recovery file", name);
   if (linked)
   {
      strlcpy(p, net_real, sizeof(p));
      strlcat(p, net_item[0] + strlen(net_folder), sizeof(p));
      CHECK(net_byte(p) == 0x77, "%s: not in the linked folder", name);
   }

   /* The next session finds it, the next game without one does not */
   net_client(true);
   switch_to(bin);
   CHECK(net_named(false) && net_plays(0x77),
         "%s: the next session starts with %02x", name, core_wram()[1]);
   net_client(false);
   switch_to(idle_bin);
   switch_to(bin);
   CHECK(core_wram()[1] == (own ? 0x11 : 0x22)
         && core_card()[1] == (own ? 0x11 : 0),
         "%s: without a session: %02x %02x", name, core_wram()[1],
         core_card()[1]);
   switch_to(idle_bin);
   net_end();
}

/* A recovery file of @path holds @byte: its copy folder is its alone */
static bool net_recovered(const char *path, int byte)
{
   size_t i;
   struct dir_listing *list;
   bool ret = false;
   char p[PATH_MAX_LENGTH];
   save_backups_dir(p, sizeof(p), path);
   list = dir_paths_new(p, NULL, false, true, false, false);
   for (i = 0; list && i < list->size; i++)
      if (net_byte(list->entries[i].name) == byte)
         ret = true;
   dir_listing_free(list);
   return ret && copies_in(p, path, SAVE_BACKUP_UNSAVED) > 0;
}

/* The folder in .netplay can't be made: a write that failed, with its
 * notice and a recovery file, away from the player's */
static void net_no_subfolder(const char *name, bool own)
{
   char bin[PATH_MAX_LENGTH];
   char p[PATH_MAX_LENGTH];
   unsigned files, i;
   settings_t *settings = config_get_ptr();

   net_begin(name, own, bin);
   files = net_count(net_root);
   path_mkdir(net_folder);
   fill_pathname_join(p, net_folder, "outside", sizeof(p));
   filestream_write_file(p, "x", 1);
   net_client(true);
   switch_to(bin);
   CHECK(net_named(true), "%s: not three files", name);
   net_play(0x55);
   if (own)
   {
      command_event(CMD_EVENT_SAVE_FILES, NULL);
      passes(3);
      CHECK(log_count("Unsaved progress") > 0, "%s: no folder: a failed "
            "write went unsaid", name);
   }
   net_client(false);
   settings->uints.autosave_interval = 1;
   command_event(CMD_EVENT_AUTOSAVE_INIT, NULL);
   core_again();
   net_play(0x66);
   run_until_ms(net_written, 2500);
   net_play(0x77);
   switch_to(idle_bin);
   CHECK(net_kept(own ? 0x11 : -1, files), "%s: no folder: the player's "
         "files: %d %d %d, %u files of %u", name, net_byte(net_own[0]),
         net_byte(net_own[1]), net_byte(net_own[2]), net_count(net_root),
         files);
   CHECK(log_count("Unsaved progress") > 0, "%s: no folder: no notice",
         name);
   for (i = 0; i < 3; i++)
      CHECK(net_recovered(net_item[i], 0x77),
            "%s: no folder: the last progress in no recovery file of %s",
            name, net_item[i]);
   net_end();
}

/* Without a session no folder is made for a write */
static void net_outside(const char *name)
{
   char bin[PATH_MAX_LENGTH];
   char p[PATH_MAX_LENGTH];
   net_begin(name, false, bin);
   switch_to(bin);
   CHECK(net_named(true) && string_is_equal(net_item[2], net_own[2]),
         "%s: no session: named %s", name, net_item[2]);
   fill_pathname_basedir(p, net_own[2], sizeof(p));
   path_rmdir(p);
   CHECK(!path_is_directory(p), "%s: no session: %s is there", name, p);
   net_play(0x55);
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   passes(3);
   CHECK(net_byte(net_own[0]) == 0x55 && !path_is_valid(net_own[2])
         && !path_is_valid(net_folder), "%s: no session: %d, a folder "
         "was made", name, net_byte(net_own[0]));
   switch_to(idle_bin);
   net_end();
}

/* .netplay can't be made: the frontend writes nothing at all */
static void net_no_folder(const char *name, bool own)
{
   char bin[PATH_MAX_LENGTH];
   unsigned files;
   settings_t *settings = config_get_ptr();

   net_begin(name, own, bin);
   files = net_count(net_root);
   filestream_write_file(net_folder, "x", 1);
   net_client(true);
   switch_to(bin);
   net_play(0x55);
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   passes(3);
   net_client(false);
   settings->uints.autosave_interval = 1;
   command_event(CMD_EVENT_AUTOSAVE_INIT, NULL);
   core_again();
   passes(3);
   net_play(0x66);
   net_named(true);
   run_until_ms(net_written, 2500);
   switch_to(idle_bin);
   CHECK(net_kept(own ? 0x11 : -1, files), "%s: no .netplay: the player's "
         "files: %d %d %d, %u files of %u", name, net_byte(net_own[0]),
         net_byte(net_own[1]), net_byte(net_own[2]), net_count(net_root),
         files);
   CHECK(log_count("Unsaved progress") == 0,
         "%s: no .netplay: a recovery file", name);
   net_end();
}

/* A packet interface: the core's own progress, in the player's files.
 * Items registered before it stay in the session's folder, as the .srm
 * does. */
static void net_packets(const char *name, bool first)
{
   char bin[PATH_MAX_LENGTH];
   unsigned i;
   net_begin(name, true, bin);
   net_client(true);
   switch_to(bin);
   CHECK(net_named(true), "%s: not three files", name);
   for (i = 0; i < 3; i++)
      CHECK(string_is_equal(net_item[i], net_own[i]) == first,
            "%s: named %s", name, net_item[i]);
   CHECK(net_plays(first ? 0x11 : 0), "%s: starts with %02x", name,
         core_wram()[1]);
   net_play(0x55);
   switch_to(idle_bin);
   CHECK(net_written(), "%s: the close wrote %d %d %d", name,
         net_byte(net_item[0]), net_byte(net_item[1]),
         net_byte(net_item[2]));
   CHECK(net_byte(net_own[0]) == (first ? 0x55 : 0x11),
         "%s: the player's file: %d", name, net_byte(net_own[0]));
   net_end();
}

static void lane_netplay_items(void)
{
   unsigned before = failures;
   net_session("netbuf", true, false);
   net_session("netbuf", false, false);
   net_session("netblob", true, false);
   net_session("netblob", false, false);
#ifndef _WIN32
   net_session("netbuf", true, true);
   net_session("netblob", false, true);
#endif
   net_no_subfolder("netbuf", true);
   net_no_subfolder("netblob", false);
   net_outside("netbuf");
   net_no_folder("netbuf", true);
   net_no_folder("netblob", false);
   net_packets("netpackb", true);
   net_packets("netpack", false);
   printf("[%s] netplay_items\n", failures == before ? "ok" : "FAIL");
}
#endif

/* What the lanes leave in the run dir besides their own files. */
static void lanes_cleanup(void)
{
   static const char *const files[] = { "idle.srm", "save_folders.json",
      NULL };
   static char p[PATH_MAX_LENGTH];
   unsigned i;
   filestream_delete(idle_bin);
   for (i = 0; files[i]; i++)
   {
      fill_pathname_join(p, dir, files[i], sizeof(p));
      filestream_delete(p);
   }
   fill_pathname_join(p, dir, SAVE_BACKUPS_DIR, sizeof(p));
   tree_clear(p);
   fill_pathname_join(p, dir, SAVE_BACKUPS_RECOVERY_DIR, sizeof(p));
   path_rmdir(p);
}

int main(int argc, char *argv[])
{
   static char cfg_path[PATH_MAX_LENGTH];
   static char a_bin[PATH_MAX_LENGTH];
   static char b_bin[PATH_MAX_LENGTH];
   static char text[PATH_MAX_LENGTH + 16];
   static char log_arg[PATH_MAX_LENGTH + 16];
   static char app_cfg[PATH_MAX_LENGTH];
   char *rarch_argv[8];
   int rarch_argc = 0;
   unsigned i;
   dylib_t lib;
   FILE *f;

#ifndef HAVE_TEST_DRIVERS
   /* The "null" joypad driver has no init: the first that opens,
    * udev's included, would be used. */
   printf("[skip] save_ordering_test: needs the test drivers\n");
   return 0;
#endif
   if (argc < 2)
   {
      fprintf(stderr, "usage: save_ordering_test <run dir>\n");
      return 2;
   }
   strlcpy(dir, argv[1], sizeof(dir));
   if (!path_mkdir(dir))
      return 1;
   path_resolve_realpath(dir, sizeof(dir), true);

   /* save_core sits next to the harness. Held open here too, so its
    * log outlives each retro_deinit(). */
   fill_pathname_basedir(core_path, argv[0], sizeof(core_path));
   fill_pathname_join(core_path, core_path, CORE_NAME, sizeof(core_path));
   path_resolve_realpath(core_path, sizeof(core_path), true);
   if (     !(lib = dylib_load(core_path))
         || !(core_log  = (core_log_t)dylib_proc(lib, "save_core_log"))
         || !(core_wram = (core_wram_t)dylib_proc(lib, "save_core_wram"))
         || !(core_card = (core_wram_t)dylib_proc(lib, "save_core_card"))
         || !(core_eep = (core_wram_t)dylib_proc(lib, "save_core_eep"))
         || !(core_late = (core_late_t)dylib_proc(lib,
               "save_core_late_register"))
         || !(core_unserializes = (core_count_t)dylib_proc(lib,
               "save_core_unserializes"))
         || !(core_again = (core_again_t)dylib_proc(lib,
               "save_core_register_again"))
         || !(core_busy = (core_busy_t)dylib_proc(lib, "save_core_set_busy"))
         || !(core_asks = (core_count_t)dylib_proc(lib, "save_core_asks"))
         || !(core_eep_ready = (core_count_t)dylib_proc(lib,
               "save_core_eep_ready"))
         || !(core_snap_arm = (core_again_t)dylib_proc(lib,
               "save_core_snap_arm"))
         || !(core_fps = (core_fps_t)dylib_proc(lib, "save_core_set_fps"))
         || !(core_state_pad = (core_busy_t)dylib_proc(lib,
               "save_core_set_state_pad"))
         || !(core_boot_type = (core_busy_t)dylib_proc(lib,
               "save_core_set_boot_type"))
         || !(core_version = (core_version_t)dylib_proc(lib,
               "save_core_set_version")))
   {
      fprintf(stderr, "FAIL: cannot load %s\n", core_path);
      return 1;
   }

   fill_pathname_join(a_bin, dir, "a.bin", sizeof(a_bin));
   fill_pathname_join(b_bin, dir, "b.bin", sizeof(b_bin));
   fill_pathname_join(a_srm, dir, "a.srm", sizeof(a_srm));
   fill_pathname_join(a_eep, dir, "a.eep", sizeof(a_eep));
   fill_pathname_join(b_srm, dir, "b.srm", sizeof(b_srm));
   fill_pathname_join(b_eep, dir, "b.eep", sizeof(b_eep));
   fill_pathname_join(cfg_path, dir, "harness.cfg", sizeof(cfg_path));
   for (i = 0; i < SRM_SIZE; i++)
      pattern[i] = (unsigned char)(i ^ 0x3c);
   filestream_write_file(a_bin, "game a", 6);
   fill_pathname_join(idle_bin, dir, "idle.bin", sizeof(idle_bin));
   filestream_write_file(idle_bin, "mode:idle", 9);
   snprintf(text, sizeof(text), "check:%s", a_srm);
   filestream_write_file(b_bin, text, strlen(text));
   filestream_write_file(a_srm, pattern, sizeof(pattern));
   for (i = 0; i < CARDS; i++)
   {
      unsigned k;
      snprintf(text, sizeof(text), "card%u.mcr", i);
      fill_pathname_join(cards[i], dir, text, sizeof(cards[i]));
      for (k = 0; k < CARD_SIZE; k++)
         card_bytes[i][k] = (unsigned char)(0x40 + i * 16 + k);
      save_plant(cards[i], card_bytes[i], CARD_SIZE);
   }

   if (!(f = fopen(cfg_path, "wb")))
      return 1;
   fprintf(f, "video_driver = \"null\"\n");
   fprintf(f, "audio_driver = \"null\"\n");
   fprintf(f, "input_driver = \"null\"\n");
   fprintf(f, "input_joypad_driver = \"test\"\n");
   fprintf(f, "midi_driver = \"null\"\n");
   fprintf(f, "microphone_driver = \"null\"\n");
   fprintf(f, "menu_driver = \"rgui\"\n");
   fprintf(f, "video_threaded = \"false\"\n");
   fprintf(f, "pause_nonactive = \"false\"\n");
   fprintf(f, "config_save_on_exit = \"false\"\n");
   fprintf(f, "savefile_directory = \"%s\"\n", dir);
   fprintf(f, "savestate_directory = \"%s\"\n", dir);
   fprintf(f, "sort_savefiles_enable = \"false\"\n");
   fprintf(f, "sort_savefiles_by_content_enable = \"false\"\n");
   fprintf(f, "savestate_auto_save = \"false\"\n");
   fprintf(f, "savestate_auto_load = \"false\"\n");
   fprintf(f, "save_file_compression = \"0\"\n");
   fprintf(f, "autosave_interval = \"0\"\n");
   fprintf(f, "core_assets_directory = \"%s/assets\"\n", dir);
   fclose(f);
   fill_pathname_join(ra_log, dir, "ra.log", sizeof(ra_log));
   snprintf(log_arg, sizeof(log_arg), "--log-file=%s", ra_log);
#ifndef _WIN32
   fill_pathname_join(app_cfg, dir, "config", sizeof(app_cfg));
   setenv("XDG_CONFIG_HOME", app_cfg, 1);
#endif

   config_file_set_io_default(config_file_io_filestream());
   rtime_init();
   retroarch_config_init();
   retroarch_ctl(RARCH_CTL_STATE_FREE, NULL);
   frontend_driver_init_first(NULL);

   rarch_argv[rarch_argc++] = (char*)"retroarch";
   rarch_argv[rarch_argc++] = (char*)"--config";
   rarch_argv[rarch_argc++] = cfg_path;
   rarch_argv[rarch_argc++] = (char*)"-L";
   rarch_argv[rarch_argc++] = core_path;
   rarch_argv[rarch_argc++] = a_bin;
   rarch_argv[rarch_argc++] = (char*)"-v";
   rarch_argv[rarch_argc++] = log_arg;

   /* No playlist folder in the current directory, and no history. */
   retroarch_user_dirs_hold();
   if (!retroarch_main_init(rarch_argc, rarch_argv))
   {
      fprintf(stderr, "FAIL: retroarch_main_init failed\n");
      return 1;
   }

   lane_load();
   lane_switch(b_bin);
   lane_late();
   lane_close();
   lane_free();
   lane_frozen();
   lane_frozen_off();
   lane_snapflag();
   lane_snapleave();
   lane_layout();
   lane_set_in_memory();
   lane_set_in_worker_ask();
   lane_quiet();
   lane_failed_notices_at(false);
   lane_failed_notices_at(true);
   lane_full_queue_at("fullsave", false, false);
   lane_full_queue_at("fullauto", true, false);
   lane_full_queue_at("fulltwo", false, true);
   lane_layout2();
   lane_typelost();
   lane_typelost_job();
   lane_typelost_off();
   lane_typelate();
   lane_typeretire();
   lane_snapshot();
   lane_cap();
   lane_sload();
   lane_steep();
   lane_steep_failed();
   lane_steep_rolled();
   lane_steep_reregister();
   lane_steep_ahead();
#if defined(HAVE_REWIND) && defined(HAVE_COMMAND)
   lane_card_change();
#endif
   lane_replay();
   lane_replay_seek();
   lane_roots();
#if defined(HAVE_THREADS) && defined(HAVE_NETWORKING)
   lane_netplay_items();
#endif
#ifndef _WIN32
   lane_initname();
#endif
   lane_depart();
#ifdef HAVE_CLOUDSYNC
   lane_held();
#if defined(HAVE_THREADS) && defined(HAVE_CONFIGFILE)
   lane_held_autosave();
#endif
#endif
   lane_record_once();
   lane_core_changed_copy();
   lane_record_other_device();
   lane_other_content_copy();
#if defined(HAVE_CLOUDSYNC) && defined(CORE_INSTANCE_HAVE_CONSOLES)
   lane_session_held_record();
   lane_session_held_reload();
#endif
   lane_record_off_bsv();
   lane_record_type_image();
   lane_type_relaunch_copy();
#ifndef _WIN32
   lane_record_crc_sources();
   lane_crc_patched_none();
   lane_crc_close_while_hashing();
#endif
#ifndef _WIN32
   lane_find_hold_main_loop();
#ifdef HAVE_THREADS
   lane_find_off_netplay_bsv_secondary();
#endif
   lane_find_fresh_card();
   lane_find_empty_file();
   lane_find_no_memory();
   lane_find_unload_while_held();
   lane_replaced_loose_rom();
   lane_moved_loose_rom();
#ifdef HAVE_CLOUDSYNC
   lane_find_after_cloud_sync();
   lane_record_held();
#endif
   lane_find_item_legacy_present();
   lane_find_legacy_zero_stat();
   lane_find_sibling_core();
   lane_find_blank_candidate();
   lane_find_two_candidates();
   lane_find_size_only();
   lane_find_no_memory_match();
   lane_find_declined();
   lane_find_expected_appeared();
   lane_find_rtc_with_srm();
   lane_find_player_tag();
   lane_find_layouts();
   lane_cwd_relative_candidate();
   lane_find_reserved_content_dir();
   lane_find_item_names();
   lane_find_beside_content();
   lane_find_archive_form();
   lane_find_m3u_disc();
   lane_find_case_variant();
   lane_find_android_defaults();
   lane_find_common_location();
   lane_find_plain_folder_core();
   lane_find_old_root();
   lane_find_uninstalled_sibling();
   lane_find_history_file();
   lane_find_backups_never_auto();
   lane_find_cut_name_not_offered();
   lane_find_netplay_subsystem_listed();
   lane_find_states_listed();
   lane_nosram_repeat();
   lane_unsaved_repeat();
   lane_fallback_return_offer();
   lane_fallback_notice_beside();
   lane_fallback_offer_names_folder();
   lane_fallback_offer_same_file();
   lane_start_fresh_in_place();
   lane_fallback_note_dropped();
   lane_fallback_note_unseen();
   lane_fallback_blocks_match();
   lane_fallback_beside_content();
   lane_listing_after_load();
   lane_listing_refreshed();
#if defined(HAVE_THREADS) && defined(HAVE_NETWORKING)
   lane_listing_off_netplay();
#endif
   lane_listing_sliced();
   lane_search_item_likely();
   lane_search_nothing();
   lane_search_declined();
#endif
   /* Last: it quits. */
   lane_quit();
   lanes_cleanup();
   filestream_delete(ra_log);

   filestream_delete(a_bin);
   filestream_delete(b_bin);
   filestream_delete(a_srm);
   filestream_delete(b_srm);
   filestream_delete(cfg_path);
   for (i = 0; i < CARDS; i++)
      filestream_delete(cards[i]);
   /* The frontend's per-core folder, empty. */
   fill_pathname_join(text, dir, "save_core", sizeof(text));
   path_rmdir(text);
#ifndef _WIN32
   fill_pathname_join(text, app_cfg, "retroarch", sizeof(text));
   path_rmdir(text);
   path_rmdir(app_cfg);
#endif
   path_rmdir(dir);
   dylib_close(lib);

   if (failures)
   {
      fprintf(stderr, "FAIL save_ordering_test: %u failures\n", failures);
      return 1;
   }
   printf("save_ordering_test: all lanes pass\n");
   return 0;
}
