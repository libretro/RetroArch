/* Oracle for the playlist manager tasks' load phase
 * (tasks/task_playlist_manager.c), compiled from the shipping
 * translation unit against the real task queue and the real shared
 * per-frame I/O window.
 *
 * Both handlers were already per-entry state machines - one playlist
 * entry per invocation - with one exception: PL_MANAGER_BEGIN read
 * the whole playlist in a single blocking playlist_init().  For a
 * large collection that is tens of milliseconds of JSON in one
 * handler call, and with Threaded Tasks off that call runs on the
 * thread driving the frame loop, while the progress bar the user is
 * watching cannot repaint.  The load now runs through the resumable
 * parse under the shared window.
 *
 * What these lanes pin:
 *
 *   completeness - the task still sees the whole playlist: the
 *                  entry count it iterates over matches the file,
 *                  whatever the pacing does.
 *   pacing       - with a clock that exhausts the window quickly,
 *                  the load spreads over several invocations instead
 *                  of landing in one.
 *   progress     - a window that is already exhausted still makes
 *                  progress, so the load cannot stall.
 *   cancel       - cancelling while the playlist is still being read
 *                  releases the in-flight parse (LSan is the
 *                  assertion here).
 *
 * Time is a virtual clock advancing a fixed step per observation, so
 * the pacing assertions are exact rather than dependent on the speed
 * of the machine running them.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <boolean.h>
#include <features/features_cpu.h>
#include <queues/task_queue.h>
#include <streams/file_stream.h>
#include <file/file_path.h>
#include <string/stdstring.h>

#include "../../../playlist.h"
#include "../../../msg_hash.h"
#include "../../../retroarch.h"
#include "../../../menu/menu_driver.h"
#include "../../../tasks/tasks_internal.h"
#include "../../sample_fixture.h"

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

/* ------------------------------------------------------------------ */
/* Virtual clock                                                       */
/* ------------------------------------------------------------------ */

static retro_time_t clock_now;
static retro_time_t clock_step;

retro_time_t cpu_features_get_time_usec(void)
{
   clock_now += clock_step;
   return clock_now;
}

uint64_t cpu_features_get(void) { return 0; }
unsigned cpu_features_get_core_amount(void) { return 1; }

/* NBIO_XFER_TICK_USEC is 4000; a third of it per observation
 * exhausts the window after a couple of budget checks. */
#define VIRTUAL_CLOCK_STEP 1500

/* ------------------------------------------------------------------ */
/* Stubs                                                               */
/* ------------------------------------------------------------------ */

/* One core with its info file, one without */
bool core_info_find(const char *core_path, core_info_t **core_info)
{
   static core_info_t with, without;
   const char *name     = path_basename(core_path);
   with.display_name    = (char*)"With Info";
   with.flags           = CORE_INFO_FLAG_HAS_INFO;
   without.display_name = (char*)"without_libretro";
   *core_info = string_is_equal(name, "with_libretro.so") ? &with
      : string_is_equal(name, "without_libretro.so") ? &without : NULL;
   return *core_info != NULL;
}

bool core_info_core_file_id_is_equal(const char *a, const char *b)
{
   return false;
}

bool play_feature_delivery_enabled(void)
{
   return false;
}

void frontend_driver_attach_console(void) { }
void frontend_driver_detach_console(void) { }

const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   return "";
}

void runloop_msg_queue_push(const char *msg, size_t len,
      unsigned prio, unsigned duration, bool flush,
      char *title, enum message_queue_icon icon,
      enum message_queue_category category)
{
}

void ui_companion_driver_notify_refresh(void) { }

bool menu_driver_ctl(enum rarch_menu_ctl_state state, void *data)
{
   return false;
}

/* ------------------------------------------------------------------ */
/* Fixture                                                             */
/* ------------------------------------------------------------------ */

static char fixture_dir[256];

static bool write_playlist(const char *path, unsigned entries)
{
   unsigned i;
   FILE *f = fopen(path, "wb");
   if (!f)
      return false;

   fprintf(f, "{\n  \"version\": \"1.5\",\n  \"items\": [\n");
   /* Missing files first, so stale validation marks would delete
    * surviving rows when duplicate checking reuses the buffer. */
   for (i = 0; i < entries; i++)
      fprintf(f,
            "    { \"path\": \"%s/game%05u.bin\", \"label\": \"Game %05u\","
            " \"core_path\": \"DETECT\", \"core_name\": \"DETECT\","
            " \"crc32\": \"00000000|crc\", \"db_name\": \"Test.lpl\" }%s\n",
            fixture_dir, entries - 1 - i, entries - 1 - i,
            (i + 1 < entries) ? "," : "");
   fprintf(f, "  ]\n}\n");
   fclose(f);
   return true;
}

/* The content files the validate pass checks for; without them the
 * task deletes entries, which is a different behaviour to measure. */
static bool write_content_files(unsigned entries)
{
   unsigned i;
   for (i = 0; i < entries; i++)
   {
      char path[512];
      FILE *f;
      snprintf(path, sizeof(path), "%s/game%05u.bin", fixture_dir, i);
      if (!(f = fopen(path, "wb")))
         return false;
      fputc(0, f);
      fclose(f);
   }
   return true;
}

/* ------------------------------------------------------------------ */
/* Driving the task                                                    */
/* ------------------------------------------------------------------ */

static bool any_finder(retro_task_t *task, void *userdata)
{
   return true;
}

static bool queue_busy(void)
{
   task_finder_data_t find_data;
   find_data.func     = any_finder;
   find_data.userdata = NULL;
   return task_queue_find(&find_data);
}

static void config_for(playlist_config_t *config, const char *path)
{
   memset(config, 0, sizeof(*config));
   config->capacity            = 8192;
   config->old_format          = false;
   config->compress            = false;
   config->fuzzy_archive_match = false;
   config->autofix_paths       = false;
   playlist_config_set_path(config, path);
}

/* Runs a clean-playlist task to completion, returning the number of
 * handler invocations it took. */
static unsigned run_clean(unsigned entries, retro_time_t step,
      bool cancel_early)
{
   char path[512];
   playlist_config_t config;
   unsigned ticks = 0;

   snprintf(path, sizeof(path), "%s/test.lpl", fixture_dir);
   if (!write_playlist(path, entries))
   {
      CHECK(false, "fixture write failed");
      return 0;
    }

   task_queue_init(false, NULL);

   clock_now  = 0;
   clock_step = step;

   config_for(&config, path);

   if (!task_push_pl_manager_clean_playlist(&config))
   {
      CHECK(false, "task push failed");
      task_queue_deinit();
      return 0;
   }

   while (queue_busy() && ticks < 100000)
   {
      task_queue_check();
      ticks++;

      /* Abandon the task while the playlist is still being read.
       *
       * task_queue_reset() only FLAGS the task cancelled; the queue
       * still has to retire it for its cleanup to run, and the
       * unthreaded deinit does not drain.  Simply stopping here
       * would leave the task - and everything it owns - reachable
       * from the queue's own list, where LeakSanitizer cannot see a
       * leak at all.  So keep pumping until the queue is empty and
       * the cleanup has actually run. */
      if (cancel_early && ticks == 2)
      {
         task_queue_reset();
         cancel_early = false;
      }
   }

   task_queue_deinit();
   return ticks;
}

/* ------------------------------------------------------------------ */
/* Lanes                                                               */
/* ------------------------------------------------------------------ */

/* The playlist the task rewrites is the observable: after a clean
 * run over content that all exists, every entry must survive. */
static unsigned surviving_entries(void)
{
   char path[512];
   playlist_config_t config;
   playlist_t *pl;
   unsigned n;

   snprintf(path, sizeof(path), "%s/test.lpl", fixture_dir);
   config_for(&config, path);
   if (!(pl = playlist_init(&config)))
      return 0;
   n = (unsigned)playlist_size(pl);
   playlist_free(pl);
   return n;
}

static void lane_completeness(void)
{
   unsigned had = failures;

   /* Step 0: the window never expires, so the load runs unpaced. */
   run_clean(64, 0, false);
   CHECK(surviving_entries() == 64,
         "unpaced run left %u entries, wanted 64",
         surviving_entries());

   if (failures == had)
      fprintf(stderr, "[pass] completeness lane\n");
}

static void lane_pacing(void)
{
   unsigned had = failures;
   unsigned unpaced, paced;

   /* A playlist large enough that reading it is a measurable share
    * of the task.  Unpaced, the window never closes, so the load and
    * every per-entry pass each finish in one invocation; paced, all
    * of them are spread over many, which is the thing under test.
    *
    * The entries deliberately point at content that does not exist,
    * so both runs delete them identically; this lane measures how
    * the load is spread, not what the clean pass decides. */
   unpaced = run_clean(3000, 0, false);
   paced   = run_clean(3000, VIRTUAL_CLOCK_STEP, false);

   CHECK(paced > unpaced,
         "pacing did not spread the load: %u ticks paced vs %u "
         "unpaced", paced, unpaced);

   if (failures == had)
      fprintf(stderr, "[pass] pacing lane (%u paced vs %u unpaced)\n",
            paced, unpaced);
}

static void lane_exhausted_window_progresses(void)
{
   unsigned had = failures;
   unsigned ticks;

   /* A step larger than the whole window: every budget check fails
    * immediately, so only the guaranteed work per invocation is
    * done.  The task must still finish. */
   ticks = run_clean(32, 100000, false);

   CHECK(ticks > 0 && ticks < 100000, "task did not terminate");
   CHECK(surviving_entries() == 32,
         "exhausted-window run left %u entries, wanted 32",
         surviving_entries());

   if (failures == had)
      fprintf(stderr, "[pass] exhausted-window lane (%u ticks)\n",
            ticks);
}

static void lane_cancel_during_parse(void)
{
   unsigned had = failures;

   /* Cancelled two invocations in, with the playlist still being
    * read: the in-flight parse and everything it has built must be
    * released.  LSan is the assertion. */
   run_clean(4096, VIRTUAL_CLOCK_STEP, true);

   if (failures == had)
      fprintf(stderr, "[pass] cancel-during-parse lane\n");
}

/* A clean that changed the cached playlist hands its own playlist over
 * as the cache instead of the file being read back; one that changed
 * nothing leaves the cache alone. */
static void lane_adopt(void)
{
   char path[512];
   playlist_config_t config;
   playlist_t *cached;
   struct playlist_entry update;
   const struct playlist_entry *entry = NULL;
   unsigned ticks                     = 0;
   unsigned had                       = failures;

   snprintf(path, sizeof(path), "%s/test.lpl", fixture_dir);
   /* Only the last 64 rows have content. Delete the first 16 and write. */
   if (!write_playlist(path, 80))
   {
      CHECK(false, "fixture write failed");
      return;
   }
   task_queue_init(false, NULL);
   clock_now  = 0;
   clock_step = 0;
   config_for(&config, path);
   CHECK(playlist_init_cached(&config), "adopt: the playlist is cached");
   CHECK(task_push_pl_manager_clean_playlist(&config), "adopt: push");
   while (queue_busy() && ticks++ < 100000)
      task_queue_check();
   cached = playlist_get_cached();
   CHECK(cached && playlist_size(cached) == 64,
         "adopt: the cache holds the cleaned playlist (%u entries)",
         cached ? (unsigned)playlist_size(cached) : 0);
   CHECK(cached && !playlist_is_modified(cached),
         "adopt: the cache holds what the file does");
   CHECK(surviving_entries() == 64, "adopt: the file was cleaned");
   /* Its size stamp is the file it wrote, so asking again keeps it */
   CHECK(playlist_init_cached(&config) && playlist_get_cached() == cached,
         "adopt: the adopted cache is reused");

   /* Nothing to clean: the cache is not replaced by a read of the file,
    * so a change made to it in memory is still there */
   memset(&update, 0, sizeof(update));
   update.label = (char*)"in memory only";
   playlist_update(cached, 0, &update);
   CHECK(task_push_pl_manager_clean_playlist(&config), "adopt: push again");
   ticks = 0;
   while (queue_busy() && ticks++ < 100000)
      task_queue_check();
   CHECK(playlist_get_cached() == cached,
         "adopt: a clean that changed nothing leaves the cache");
   playlist_get_index(playlist_get_cached(), 0, &entry);
   CHECK(entry && string_is_equal(entry->label, "in memory only"),
         "adopt: nothing was read back");
   playlist_free_cached();
   task_queue_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] adopt lane\n");
}

/* The duplicates pass finds through a hash what comparing every pair
 * found: the same entries, the same order left. Content paths repeat,
 * differ only in case (same hash, not equal here), sit bare or inside
 * archives (the fuzzy match) and pair with different cores. */
static bool dup_budget_flip;
static bool dup_budget(void *ud)
{
   (void)ud;
   dup_budget_flip = !dup_budget_flip;
   return dup_budget_flip;
}

static void write_dup_playlist(const char *path, unsigned seed,
      unsigned entries)
{
   static const char *cores[] = { "DETECT", "/c/a_libretro.so",
      "/c/b_libretro.so", "" };
   unsigned i;
   uint32_t x = seed * 2654435761u + 1;
   FILE *f    = fopen(path, "wb");
   if (!f)
      return;
   fprintf(f, "{\n  \"version\": \"1.5\",\n  \"items\": [\n");
   for (i = 0; i < entries; i++)
   {
      char content[128];
      unsigned kind, n;
      x    = x * 1664525u + 1013904223u;
      kind = (x >> 24) % 5;
      n    = (x >> 8) % 12;
      switch (kind)
      {
         case 0:  snprintf(content, sizeof(content), "/r/g%u.nes", n); break;
         case 1:  snprintf(content, sizeof(content), "/r/G%u.NES", n); break;
         case 2:  snprintf(content, sizeof(content), "/r/a%u.zip", n % 4); break;
         case 3:  snprintf(content, sizeof(content), "/r/a%u.zip#x%u.nes",
                        n % 4, n % 3); break;
         default: snprintf(content, sizeof(content), "/r/h%u.nes", i); break;
      }
      fprintf(f,
            "    { \"path\": \"%s\", \"label\": \"e%u\", \"core_path\": \"%s\","
            " \"core_name\": \"c\", \"crc32\": \"\", \"db_name\": \"\" }%s\n",
            content, i, cores[(x >> 4) % 4],
            (i + 1 < entries) ? "," : "");
   }
   fprintf(f, "  ]\n}\n");
   fclose(f);
}

static void lane_duplicates(void)
{
   char path[512];
   playlist_config_t config;
   unsigned seed, fuzzy;
   unsigned had = failures;

   snprintf(path, sizeof(path), "%s/dup.lpl", fixture_dir);
   for (fuzzy = 0; fuzzy < 2; fuzzy++)
   for (seed = 1; seed <= 10; seed++)
   {
      size_t i, removed = 0;
      playlist_t *ref, *got;
      uint8_t *marks;
      playlist_dup_scan_t *scan;
      unsigned calls = 0;

      /* Include a half-full table and the first row that forces growth. */
      write_dup_playlist(path, seed, seed <= 8 ? 400 : 256 + seed - 9);
      config_for(&config, path);
      config.fuzzy_archive_match = fuzzy != 0;
      ref = playlist_init(&config);
      got = playlist_init(&config);
      if (!ref || !got)
      {
         CHECK(false, "duplicates: load");
         playlist_free(ref);
         playlist_free(got);
         return;
      }

      /* What the pass did before: front to back, one at a time */
      i = 0;
      while (i + 1 < playlist_size(ref))
      {
         size_t j;
         bool deleted = false;
         for (j = i + 1; j < playlist_size(ref); j++)
            if (playlist_index_entries_are_equal(ref, i, j))
            {
               playlist_delete_index(ref, i);
               deleted = true;
               removed++;
               break;
            }
         if (!deleted)
            i++;
      }

      marks = (uint8_t*)calloc(playlist_size(got), 1);
      scan  = playlist_dup_scan_new(got);
      while (!playlist_dup_scan_step(scan, got, marks, dup_budget, NULL))
         calls++;
      playlist_dup_scan_free(scan);
      playlist_delete_marked(got, marks);
      free(marks);

      CHECK(removed > 0 && calls > 1,
            "duplicates: seed %u found %u, in %u calls", seed,
            (unsigned)removed, calls);
      CHECK(playlist_size(got) == playlist_size(ref),
            "duplicates: seed %u fuzzy %u: %u left, wanted %u", seed, fuzzy,
            (unsigned)playlist_size(got), (unsigned)playlist_size(ref));
      for (i = 0; i < playlist_size(ref) && i < playlist_size(got); i++)
      {
         const struct playlist_entry *a = NULL;
         const struct playlist_entry *b = NULL;
         playlist_get_index(ref, i, &a);
         playlist_get_index(got, i, &b);
         if (!a || !b || !string_is_equal(a->label, b->label))
         {
            CHECK(false, "duplicates: seed %u fuzzy %u: entry %u is %s, "
                  "wanted %s", seed, fuzzy, (unsigned)i,
                  b ? b->label : "-", a ? a->label : "-");
            break;
         }
      }
      playlist_free(ref);
      playlist_free(got);
   }
   if (failures == had)
      fprintf(stderr, "[pass] duplicates lane\n");
}

/* Reset Cores goes through the entries in batches: every entry ends up
 * DETECT, the window paced or not. */
static void lane_reset_cores(void)
{
   char path[512];
   playlist_config_t config;
   unsigned pass;
   unsigned had = failures;

   snprintf(path, sizeof(path), "%s/reset.lpl", fixture_dir);
   for (pass = 0; pass < 2; pass++)
   {
      unsigned i, ticks = 0, detect = 0;
      playlist_t *pl;
      FILE *f = fopen(path, "wb");
      if (!f)
      {
         CHECK(false, "reset cores: fixture");
         return;
      }
      fprintf(f, "{\n  \"version\": \"1.5\",\n  \"items\": [\n");
      for (i = 0; i < 500; i++)
         fprintf(f, "    { \"path\": \"/r/g%u.nes\", \"label\": \"G%u\","
               " \"core_path\": \"/c/x_libretro.so\", \"core_name\": \"X\","
               " \"crc32\": \"\", \"db_name\": \"\" }%s\n",
               i, i, (i + 1 < 500) ? "," : "");
      fprintf(f, "  ]\n}\n");
      fclose(f);
      task_queue_init(false, NULL);
      /* A fresh window: the shared one started at whatever time the
       * earlier lanes' clocks had reached, so jump past all of them
       * (this lane runs last) */
      clock_now += (retro_time_t)1 << 40;
      clock_step = pass ? VIRTUAL_CLOCK_STEP : 0;
      config_for(&config, path);
      CHECK(task_push_pl_manager_reset_cores(&config), "reset cores: push");
      while (queue_busy() && ticks++ < 100000)
         task_queue_check();
      task_queue_deinit();
      if ((pl = playlist_init(&config)))
      {
         for (i = 0; i < playlist_size(pl); i++)
         {
            const struct playlist_entry *e = NULL;
            playlist_get_index(pl, i, &e);
            if (e && string_is_equal(e->core_path, "DETECT"))
               detect++;
         }
         playlist_free(pl);
      }
      CHECK(detect == 500, "reset cores: %u of 500 reset (%s)", detect,
            pass ? "paced" : "unpaced");
      CHECK(pass ? ticks > 3 : ticks < 10,
            "reset cores: %u steps (%s)", ticks, pass ? "paced" : "unpaced");
   }
   if (failures == had)
      fprintf(stderr, "[pass] reset cores lane\n");
}

static unsigned told_unsaved;
static void unsaved_msg(retro_task_t *task, const char *msg,
      unsigned prio, unsigned duration, bool flush)
{
   (void)task; (void)prio; (void)duration; (void)flush;
   if (msg && strstr(msg, "unsaved"))
      told_unsaved++;
}

/* A playlist that cannot be written, as on a full disk: the task ends in
 * an error, and the file is as it was. Here its temporary file cannot be
 * made. */
static void lane_unsaved(void)
{
   char path[512], temp[520];
   playlist_config_t config;
   playlist_t *pl;
   const struct playlist_entry *e = NULL;
   unsigned ticks = 0;
   FILE *f;
   snprintf(path, sizeof(path), "%s/unsaved.lpl", fixture_dir);
   snprintf(temp, sizeof(temp), "%s.tmp", path);
   if (!path_mkdir(temp) || !(f = fopen(path, "wb")))
   {
      CHECK(false, "unsaved: fixture");
      return;
   }
   fputs("{\"version\":\"1.5\",\"items\":[{\"path\":\"/r/g.nes\","
         "\"label\":\"G\",\"core_path\":\"/c/x_libretro.so\","
         "\"core_name\":\"X\",\"crc32\":\"\",\"db_name\":\"\"}]}", f);
   fclose(f);
   config_for(&config, path);
   task_queue_init(false, unsaved_msg);
   CHECK(task_push_pl_manager_reset_cores(&config), "unsaved: push");
   while (queue_busy() && ticks++ < 100000)
      task_queue_check();
   task_queue_deinit();
   CHECK(told_unsaved, "unsaved: nothing said that it was not saved");
   if ((pl = playlist_init(&config)))
      playlist_get_index(pl, 0, &e);
   CHECK(e && string_is_equal(e->core_name, "X"), "unsaved: file changed");
   playlist_free(pl);
   filestream_delete(temp);
}

/* Processing the first M3U deletes the playlist entry for the second
 * one. Its pending path must still be usable on the next task tick. */
static void lane_nested_m3u(void)
{
   const char *names[] = { "outer.m3u", "inner.m3u", "game00000.bin" };
   char path[512];
   playlist_config_t config;
   playlist_t *pl;
   FILE *f;
   unsigned i, ticks = 0;
   for (i = 0; i < 2; i++)
   {
      snprintf(path, sizeof(path), "%s/%s", fixture_dir, names[i]);
      if (!(f = fopen(path, "wb")))
      {
         CHECK(false, "nested M3U fixture");
         return;
      }
      fprintf(f, "%s\n", names[i + 1]);
      fclose(f);
   }
   snprintf(path, sizeof(path), "%s/nested.lpl", fixture_dir);
   if (!(f = fopen(path, "wb")))
   {
      CHECK(false, "nested playlist fixture");
      return;
   }
   fprintf(f, "{\"version\":\"1.5\",\"items\":[");
   for (i = 0; i < 3; i++)
      fprintf(f, "%s{\"path\":\"%s/%s\",\"core_path\":\"DETECT\","
            "\"core_name\":\"DETECT\"}", i ? "," : "", fixture_dir, names[i]);
   fputs("]}", f);
   fclose(f);
   config_for(&config, path);
   task_queue_init(false, NULL);
   CHECK(task_push_pl_manager_clean_playlist(&config), "nested M3U push");
   while (queue_busy() && ticks++ < 100000)
      task_queue_check();
   task_queue_deinit();
   pl = playlist_init(&config);
   CHECK(pl && playlist_size(pl) == 1, "both pending M3Us processed");
   if (pl && playlist_size(pl) == 1)
   {
      const struct playlist_entry *entry = NULL;
      playlist_get_index(pl, 0, &entry);
      snprintf(path, sizeof(path), "%s/outer.m3u", fixture_dir);
      CHECK(entry && string_is_equal(entry->path, path), "outer M3U retained");
   }
   playlist_free(pl);
}

/* A share that has what is under there/, has not what is under gone/,
 * and does not answer for silent/ */
bool __real_path_is_valid(const char *path);
int __real_path_presence(const char *path);

bool __wrap_path_is_valid(const char *path)
{
   if (string_starts_with(path, "smb://"))
      return string_starts_with(path, "smb://there/");
   return __real_path_is_valid(path);
}

int __wrap_path_presence(const char *path)
{
   if (string_starts_with(path, "smb://"))
      return string_starts_with(path, "smb://silent/") ? -1
         : string_starts_with(path, "smb://there/");
   return __real_path_presence(path);
}

static void lane_what_is_gone(void)
{
   /* What is on a line with + stays */
   static const char *const paths[] = {
      "+smb://there/a.bin",
      "+smb://silent/b.bin",
      "+smb://silent/d.zip#d.bin",
      /* A share that is not there, or has nothing in it */
      "+smb://gone/c.bin",
      /* A folder a drive is mounted on, without it */
      "+$/empty/a.bin",
      "+$/empty/roms/sub/b.bin",
      "+$/empty/roms/e.zip#e.bin",
      /* A link to a drive that is not there */
      "+$/filled/link/a.bin",
      "+$/filled/link/sub/b.bin",
      /* A drive that has gone with its folder */
      "+/nowhere/f.bin",
      "+/media/nobody/drive/roms/g.bin",
      "+$/media/drive/h.bin",
      "+$/media/me/drive/roms/i.bin",
      "+Q:/roms/j.bin",
      "+Q:\\roms\\q.bin",
      /* Deleted, alone or with its folder */
      "-$/filled/k.bin",
      "-$/filled/l.zip#l.bin",
      "-$/filled/deleted/m.bin",
      "-$/filled/deleted/sub/n.bin",
      "-$/filled/deleted/sub/o.bin",
      "-$/media/me/other/roms/p.bin"
   };
   char path[PATH_MAX_LENGTH];
   playlist_config_t config;
   playlist_t *list;
   size_t i, next = 0;

   static const char *const dirs[] = {
      "empty", "filled", "media", "media/me", "media/me/other"
   };
   for (i = 0; i < ARRAY_SIZE(dirs); i++)
   {
      snprintf(path, sizeof(path), "%s/%s", fixture_dir, dirs[i]);
      CHECK(path_mkdir(path), "gone: %s", path);
   }
   snprintf(path, sizeof(path), "%s/filled/there.txt", fixture_dir);
   CHECK(filestream_write_file(path, "x", 1), "gone: %s", path);
   snprintf(path, sizeof(path), "%s/media/me/other/there.txt", fixture_dir);
   CHECK(filestream_write_file(path, "x", 1), "gone: %s", path);
#ifndef _WIN32
   snprintf(path, sizeof(path), "%s/filled/link", fixture_dir);
   CHECK(!symlink("/nowhere/drive", path), "gone: %s", path);
#endif

   snprintf(path, sizeof(path), "%s/share.lpl", fixture_dir);
   memset(&config, 0, sizeof(config));
   config.capacity = 100;
   playlist_config_set_path(&config, path);
   list = playlist_init(&config);
   for (i = ARRAY_SIZE(paths); i-- > 0; )
   {
      struct playlist_entry entry;
      memset(&entry, 0, sizeof(entry));
      snprintf(path, sizeof(path), "%s%s",
            paths[i][1] == '$' ? fixture_dir : "",
            paths[i] + (paths[i][1] == '$' ? 2 : 1));
      entry.path      = path;
      entry.label     = (char*)paths[i];
      entry.core_path = (char*)"DETECT";
      entry.core_name = (char*)"DETECT";
      CHECK(playlist_push(list, &entry), "gone: push %s", paths[i]);
   }
   playlist_write_file(list);
   playlist_free(list);

   clock_step = 0;
   task_queue_init(false, NULL);
   CHECK(task_push_pl_manager_clean_playlist(&config), "gone: task");
   for (i = 0; i < 100000 && queue_busy(); i++)
      task_queue_check();
   task_queue_deinit();

   list = playlist_init(&config);
   for (i = 0; i < ARRAY_SIZE(paths); i++)
   {
      const struct playlist_entry *entry = NULL;
      bool kept;
      if (next < playlist_size(list))
         playlist_get_index(list, next, &entry);
      if ((kept = entry && string_is_equal(entry->label, paths[i])))
         next++;
      CHECK(kept == (paths[i][0] == '+'), "gone: %s was %s", paths[i],
            kept ? "kept" : "removed");
   }
   CHECK(next == playlist_size(list), "gone: %u entries, not %u",
         (unsigned)playlist_size(list), (unsigned)next);
   playlist_free(list);
}

static void lane_cores(void)
{
   /* The core of an entry, its name, and the name it has after that */
   static const char *const cores[][3] = {
      { "$/cores/with_libretro.so",     "Old Name", "With Info" },
      { "$/cores/without_libretro.so",  "Its Name", "Its Name" },
      /* Not in the list of cores */
      { "$/cores/other_libretro.so",    "Other",    "Other" },
      /* Deleted, alone or with its folder */
      { "$/cores/deleted_libretro.so",  "Deleted",  "DETECT" },
      { "$/cores/sub/old_libretro.so",  "Old",      "DETECT" },
      /* On what is not there */
      { "$/nocores/with_libretro.so",   "Empty",    "Empty" },
      { "/media/nobody/drive/a.so",     "Stick",    "Stick" },
      { "Q:\\cores\\a_libretro.dll",    "Letter",   "Letter" },
      { "smb://silent/a_libretro.so",   "Silent",   "Silent" },
      { "smb://gone/a_libretro.so",     "No Share", "No Share" },
      { "builtin",                      "Built In", "Built In" },
      { "DETECT",                       "DETECT",   "DETECT" },
      { "DETECT",                       "Half",     "DETECT" }
   };
   char path[PATH_MAX_LENGTH];
   char core[PATH_MAX_LENGTH];
   playlist_config_t config;
   playlist_t *list;
   size_t i;

   snprintf(path, sizeof(path), "%s/cores", fixture_dir);
   CHECK(path_mkdir(path), "cores: %s", path);
   snprintf(path, sizeof(path), "%s/nocores", fixture_dir);
   CHECK(path_mkdir(path), "cores: %s", path);
   for (i = 0; i < 3; i++)
   {
      snprintf(path, sizeof(path), "%s%s", fixture_dir, cores[i][0] + 1);
      CHECK(filestream_write_file(path, "x", 1), "cores: %s", path);
   }

   snprintf(path, sizeof(path), "%s/cores.lpl", fixture_dir);
   memset(&config, 0, sizeof(config));
   config.capacity = 100;
   playlist_config_set_path(&config, path);
   list = playlist_init(&config);
   for (i = ARRAY_SIZE(cores); i-- > 0; )
   {
      struct playlist_entry entry;
      memset(&entry, 0, sizeof(entry));
      snprintf(path, sizeof(path), "%s/game%05u.bin", fixture_dir, (unsigned)i);
      snprintf(core, sizeof(core), "%s%s",
            *cores[i][0] == '$' ? fixture_dir : "",
            cores[i][0] + (*cores[i][0] == '$'));
      entry.path      = path;
      entry.label     = (char*)"Game";
      entry.core_path = core;
      entry.core_name = (char*)cores[i][1];
      CHECK(playlist_push(list, &entry), "cores: push %s", core);
   }
   playlist_write_file(list);
   playlist_free(list);

   clock_step = 0;
   task_queue_init(false, NULL);
   CHECK(task_push_pl_manager_clean_playlist(&config), "cores: task");
   for (i = 0; i < 100000 && queue_busy(); i++)
      task_queue_check();
   task_queue_deinit();

   list = playlist_init(&config);
   CHECK(playlist_size(list) == ARRAY_SIZE(cores), "cores: %u entries",
         (unsigned)playlist_size(list));
   for (i = 0; i < playlist_size(list) && i < ARRAY_SIZE(cores); i++)
   {
      const struct playlist_entry *entry = NULL;
      bool reset;
      playlist_get_index(list, i, &entry);
      reset = string_is_equal(cores[i][2], "DETECT");
      CHECK(string_is_equal(entry->core_name, cores[i][2]),
            "cores: %s is named %s", cores[i][0], entry->core_name);
      CHECK(reset == string_is_equal(entry->core_path, "DETECT"),
            "cores: %s is now %s", cores[i][0], entry->core_path);
   }
   playlist_free(list);
}

int main(void)
{

   if (!sample_fixture_make(fixture_dir, sizeof(fixture_dir), "plmanager_fixture"))
   {
      fprintf(stderr, "fixture mkdir failed\n");
      return 1;
   }
   if (!write_content_files(64))
   {
      fprintf(stderr, "content fixture write failed\n");
      return 1;
   }

   lane_completeness();
   lane_pacing();
   lane_exhausted_window_progresses();
   lane_cancel_during_parse();
   lane_adopt();
   lane_duplicates();
   lane_reset_cores();
   lane_nested_m3u();
   lane_unsaved();
   lane_what_is_gone();
   lane_cores();

   sample_fixture_remove(fixture_dir);

   if (failures)
   {
      fprintf(stderr, "FAIL pl_manager_budget_test: %u failures\n",
            failures);
      return 1;
   }
   fprintf(stderr, "PASS pl_manager_budget_test\n");
   return 0;
}
