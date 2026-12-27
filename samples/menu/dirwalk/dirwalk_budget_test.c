/* Oracle for menu/menu_dirwalk.c: the budgeted, cancellable
 * directory enumeration behind interactive menu list building.
 *
 * Lanes:
 *   parity     - a consumed result equals dir_paths_new() + the same
 *                sort, byte for byte, across the flag and sort-mode
 *                combinations the displaylist callers use.
 *   fast path  - a small directory completes DONE on the first
 *                request: no task, no refresh, single tick.
 *   deferred   - a large directory goes PENDING, the walk finishes
 *                on the task queue, the refresh callback fires on
 *                the main thread, and the re-issued request consumes
 *                a result with full parity.
 *   cancel     - superseding a pending walk by a different request,
 *                and cancelling outright, leak nothing (LSan is the
 *                judge) and never deliver a stale result.
 *   pacing     - on the plain build, no single request or
 *                task_queue_check() attributable to the walk exceeds
 *                the shared window plus slack on the large fixture.
 *   bench      - the HARD PRECONDITION: wall-clock from first
 *                request to consumed result on the large fixture
 *                stays within BENCH_FACTOR of blocking
 *                dir_paths_new() + sort.  A non-blocking walk that is
 *                slower overall is a regression, not a feature.
 *                Measured with the window held open (see the clock
 *                below): the number is the mechanism's cost, not
 *                the pacing, which the pacing lane owns.
 *   threaded   - the deferred lane again under the threaded task
 *                queue (the TSan target: the handler runs on a
 *                worker, hand-off happens in the main-thread
 *                callback).
 *
 * 'sanitize' argv runs every lane but skips the wall-clock
 * assertions, which instrumented builds cannot honestly meet. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <unistd.h>

#include <lists/dir_list.h>
#include "../../../menu/menu_rows.h"
#include <queues/task_queue.h>
#include <features/features_cpu.h>
#include <file/file_path.h>

#include "../../../menu/menu_dirwalk.h"
#include "../../../menu/menu_entries.h"
#include "preview_fixture.h"

#define SMALL_FILES        200
#define SMALL_DIRS         8
#define BIG_FILES          40000
#define BIG_DIRS           25

/* Same rationale as the scanner oracle: the shared window is ~4ms;
 * a single entry straddling the deadline plus bookkeeping sits on
 * top.  4x keeps the discriminator sharp (an unbudgeted 40k-entry
 * walk is an order of magnitude past it) while absorbing runner
 * jitter. */
#define PACING_SLACK_MULTIPLIER 4

/* Wall-clock to a consumed result vs blocking walk + sort, both
 * sides warmed.  Each bench round times a blocking walk immediately
 * followed by a deferred one, and the gate takes the best per-pair
 * ratio: a regression is slow in every pair, while runner noise (a
 * preempted vCPU, a neighbour flushing the page cache) only has to
 * miss one pair.  Timing the blocking side once up front and the
 * deferred side much later let drift between the two moments vote -
 * a CI run measured 24.0ms vs 17.1ms (1.40) on unchanged code.  The incremental path's honest cost at
 * 40k entries - per-entry budget checks, slice bookkeeping, task
 * scheduling, and a mergesort in place of qsort - measures 1.2x to
 * 1.5x; the factor rejects a mechanism that regresses to a second
 * enumeration or a quadratic anywhere (those measure 2x and up),
 * while the pacing lane, not this one, owns the interactivity
 * claim. */
#define BENCH_FACTOR 1.75
#define BENCH_ROUNDS 5
#define PACED_ROUNDS 3

static char fixture_root[256];

/* ------------------------------------------------------------------ */
/* The clock is the test's instrument (save_state_io_test precedent):
 * cpu_features_get_time_usec() is provided here rather than linked.
 * With clock_step 0 it reads the real monotonic clock, for the
 * pacing and bench lanes.  With clock_step set, every observation
 * advances virtual time by a fixed amount, so "the shared window is
 * exhausted" becomes a deterministic event after a known number of
 * budget checks - which is what makes the deferred and cancel
 * mechanics assertable on any machine at any cache temperature.
 *
 * With clock_frozen set, the instrument stands still: no budget
 * check ever sees the window exhaust, so the deferred machinery
 * (iterator, task hand-off, resumable mergesort, callback) runs in
 * as few invocations as the queue allows.  That is the instrument
 * of the bench lane and of the fast-path and sort-only deferral
 * lanes, whose inline-versus-deferred outcome must not depend on
 * how fast the machine walks the small tree.  Under the real clock
 * the window admits 4ms of work per 16.67ms period and then one
 * item per task_queue_check() until the period rolls over, so
 * wall-clock to a result is quantised to whole periods: on the CI
 * runner a 22ms blocking walk landed the deferred path across
 * three periods (34ms, ratio 1.57) while a slower box measured
 * 27ms blocking against the same 34ms (ratio 1.27) - the ratio was
 * grading the runner's speed against the period length, not the
 * mechanism.  Holding the window open removes the period from the
 * measurement; the pacing assertion keeps the real clock.
 *
 * The test's own stopwatch is real_clock_usec(), independent of
 * whatever the instrument is doing. */
/* ------------------------------------------------------------------ */

#include <time.h>
#include <retro_atomic.h>

/* Atomic: in the threaded lane the main thread and the task worker
 * both observe the virtual clock */
static retro_atomic_size_t clock_virtual_now;
static retro_time_t clock_step        = 0;
static bool clock_frozen              = false;

static retro_time_t real_clock_usec(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (retro_time_t)ts.tv_sec * 1000000
        + (retro_time_t)(ts.tv_nsec / 1000);
}

retro_time_t cpu_features_get_time_usec(void)
{
   if (clock_step)
      return (retro_time_t)retro_atomic_fetch_add_size(&clock_virtual_now,
            (size_t)clock_step);
   if (clock_frozen)
      return (retro_time_t)retro_atomic_load_acquire_size(&clock_virtual_now);
   return real_clock_usec();
}

/* Unused half of features_cpu on this path. */
uint64_t cpu_features_get(void) { return 0; }

/* NBIO_XFER_TICK_USEC is 4000; one third of it per observation
 * exhausts the window after a couple of budget checks, forcing the
 * deferred path on even the small fixture. */
#define VIRTUAL_CLOCK_STEP 1500

/* ------------------------------------------------------------------ */
/* Stubs the task queue wants                                          */
/* ------------------------------------------------------------------ */

static void msgq_push(retro_task_t *task, const char *msg,
      unsigned prio, unsigned duration, bool flush)
{
   (void)task; (void)msg; (void)prio; (void)duration; (void)flush;
}

void ui_companion_driver_notify_refresh(void)
{
}

/* ------------------------------------------------------------------ */
/* Fixture                                                             */
/* ------------------------------------------------------------------ */

static bool write_stub_file(const char *path)
{
   FILE *f = fopen(path, "w");
   if (!f)
      return false;
   fputs("x", f);
   fclose(f);
   return true;
}

/* The walk under test is non-recursive - the menu browses one
 * directory level - so the files must sit FLAT in the walked
 * directory; that is also the real-world stress case (a ROM
 * directory with tens of thousands of files).  A handful of
 * subdirectories cover include_dirs and the dirs-first sort, a
 * hidden file and a hidden directory cover include_hidden, and
 * alternating extensions give the ext filter something to reject. */
static bool build_tree(const char *root, size_t files, size_t dirs)
{
   size_t i;
   char path[512];

   if (!path_mkdir(root))
      return false;

   for (i = 0; i < dirs; i++)
   {
      snprintf(path, sizeof(path), "%s/d%02u", root, (unsigned)i);
      if (!path_mkdir(path))
         return false;
   }

   snprintf(path, sizeof(path), "%s/.hidden_dir", root);
   if (!path_mkdir(path))
      return false;
   snprintf(path, sizeof(path), "%s/.hidden_file", root);
   if (!write_stub_file(path))
      return false;

   for (i = 0; i < files; i++)
   {
      snprintf(path, sizeof(path), "%s/f%05u.%s",
            root, (unsigned)i, (i & 1) ? "bin" : "txt");
      if (!write_stub_file(path))
         return false;
   }
   return true;
}

static void rm_rf(const char *path)
{
   DIR *d = opendir(path);
   struct dirent *e;
   char sub[768];

   if (!d)
   {
      remove(path);
      return;
   }
   while ((e = readdir(d)))
   {
      if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
         continue;
      snprintf(sub, sizeof(sub), "%s/%s", path, e->d_name);
      rm_rf(sub);
   }
   closedir(d);
   remove(path);
}

/* ------------------------------------------------------------------ */
/* Blocking reference                                                  */
/* ------------------------------------------------------------------ */

static struct dir_listing *reference_list(const char *dir,
      const char *ext, bool include_dirs, bool include_hidden,
      bool include_compressed, enum menu_dirwalk_sort sort_mode)
{
   struct dir_listing *list = dir_paths_new(dir, ext, include_dirs,
         include_hidden, include_compressed, false);
   if (!list)
      return NULL;
   switch (sort_mode)
   {
      case MENU_DIRWALK_SORT_DIR_FIRST:
         dir_paths_sort(list, true);
         break;
      case MENU_DIRWALK_SORT_IGNORE_EXT:
         dir_paths_sort_ignore_ext(list, true);
         break;
      default:
         break;
   }
   return list;
}

static bool lists_equal(const struct dir_listing *a,
      const struct menu_dirwalk_list *b, const char *lane)
{
   size_t i;
   if (a->size != b->size)
   {
      fprintf(stderr, "%s: size %u vs %u\n", lane,
            (unsigned)a->size, (unsigned)b->size);
      return false;
   }
   for (i = 0; i < a->size; i++)
   {
      if (   strcmp(a->entries[i].name, b->rows[i].name)
          || a->entries[i].type != b->rows[i].type)
      {
         fprintf(stderr, "%s: entry %u differs: \"%s\"/%d vs \"%s\"/%d\n",
               lane, (unsigned)i,
               a->entries[i].name, a->entries[i].type,
               b->rows[i].name, b->rows[i].type);
         return false;
      }
   }
   return true;
}

/* ------------------------------------------------------------------ */
/* Refresh callback probe                                              */
/* ------------------------------------------------------------------ */

static unsigned refresh_fired;
static unsigned refresh_last_tag;

static void on_refresh(unsigned tag)
{
   refresh_fired++;
   refresh_last_tag = tag;
}

/* Pump the queue until the refresh callback fires (or give up). */
static bool pump_until_refresh(unsigned had_fired,
      retro_time_t *max_check_usec)
{
   unsigned spins = 0;
   while (refresh_fired == had_fired)
   {
      retro_time_t t0 = real_clock_usec();
      retro_time_t dt;
      task_queue_check();
      dt = real_clock_usec() - t0;
      if (max_check_usec && dt > *max_check_usec)
         *max_check_usec = dt;
      if (++spins > 60000000)
      {
         fprintf(stderr, "refresh never fired\n");
         return false;
      }
   }
   return true;
}

/* Drive one request through to a consumed result, whichever path it
 * takes, recording the worst single main-thread stall. */
static struct menu_dirwalk_list *drive_to_done(const char *dir,
      const char *ext, bool include_dirs, bool include_hidden,
      bool include_compressed, enum menu_dirwalk_sort sort_mode,
      unsigned tag, retro_time_t *max_stall_usec, bool *was_deferred)
{
   struct menu_dirwalk_list *out = NULL;
   retro_time_t t0         = real_clock_usec();
   enum menu_dirwalk_status st = menu_dirwalk_request(dir, ext,
         include_dirs, include_hidden, include_compressed,
         sort_mode, tag, &out);
   retro_time_t dt         = real_clock_usec() - t0;
   unsigned had_fired      = refresh_fired;

   if (max_stall_usec && dt > *max_stall_usec)
      *max_stall_usec = dt;
   if (was_deferred)
      *was_deferred = (st == MENU_DIRWALK_PENDING);

   if (st == MENU_DIRWALK_DONE)
      return out;
   if (st == MENU_DIRWALK_FAILED)
   {
      fprintf(stderr, "request failed for \"%s\"\n", dir);
      return NULL;
   }

   /* PENDING: identical re-request must stay PENDING without
    * restarting, then the refresh must fire, then it must consume. */
   if (menu_dirwalk_request(dir, ext, include_dirs, include_hidden,
         include_compressed, sort_mode, tag, &out)
         != MENU_DIRWALK_PENDING)
   {
      fprintf(stderr, "re-request did not stay PENDING\n");
      return NULL;
   }
   if (!menu_dirwalk_pending())
   {
      fprintf(stderr, "pending() false while PENDING\n");
      return NULL;
   }
   if (!pump_until_refresh(had_fired, max_stall_usec))
      return NULL;
   if (refresh_last_tag != tag)
   {
      fprintf(stderr, "refresh tag %u, wanted %u\n",
            refresh_last_tag, tag);
      return NULL;
   }

   t0 = real_clock_usec();
   st = menu_dirwalk_request(dir, ext, include_dirs, include_hidden,
         include_compressed, sort_mode, tag, &out);
   dt = real_clock_usec() - t0;
   if (max_stall_usec && dt > *max_stall_usec)
      *max_stall_usec = dt;

   if (st != MENU_DIRWALK_DONE)
   {
      fprintf(stderr, "post-refresh request returned %d, not DONE\n",
            (int)st);
      return NULL;
   }
   return out;
}

/* ------------------------------------------------------------------ */
/* Lanes                                                               */
/* ------------------------------------------------------------------ */

static bool check_parity(const char *dir, const char *lane)
{
   /* The flag/sort combinations the displaylist callers use:
    * filebrowser (dirs, hidden x2, compressed, DIR_FIRST, ext on/off)
    * and the playlist-directory walks (no dirs, "lpl", DIR_FIRST or
    * IGNORE_EXT). */
   static const struct
   {
      const char *ext;
      bool include_dirs;
      bool include_hidden;
      bool include_compressed;
      enum menu_dirwalk_sort sort_mode;
   } cases[] = {
      { NULL,  true,  false, true,  MENU_DIRWALK_SORT_DIR_FIRST },
      { NULL,  true,  true,  true,  MENU_DIRWALK_SORT_DIR_FIRST },
      { "bin", true,  false, true,  MENU_DIRWALK_SORT_DIR_FIRST },
      { "bin", true,  false, false, MENU_DIRWALK_SORT_DIR_FIRST },
      { "txt", false, false, false, MENU_DIRWALK_SORT_DIR_FIRST },
      { "txt", false, false, false, MENU_DIRWALK_SORT_IGNORE_EXT },
      { NULL,  true,  false, true,  MENU_DIRWALK_SORT_NONE },
   };
   size_t ci;

   for (ci = 0; ci < sizeof(cases) / sizeof(cases[0]); ci++)
   {
      struct dir_listing *ref = reference_list(dir, cases[ci].ext,
            cases[ci].include_dirs, cases[ci].include_hidden,
            cases[ci].include_compressed, cases[ci].sort_mode);
      struct menu_dirwalk_list *got = drive_to_done(dir, cases[ci].ext,
            cases[ci].include_dirs, cases[ci].include_hidden,
            cases[ci].include_compressed, cases[ci].sort_mode,
            (unsigned)ci, NULL, NULL);
      bool equal;

      if (!ref || !got)
      {
         if (ref)
            dir_listing_free(ref);
         if (got)
            menu_dirwalk_list_free(got);
         fprintf(stderr, "%s: case %u did not produce lists\n",
               lane, (unsigned)ci);
         return false;
      }
      /* SORT_NONE parity holds because dir_list_iter documents its
       * completed list as pre-sort-identical to dir_paths_new(). */
      equal = lists_equal(ref, got, lane);
      dir_listing_free(ref);
      menu_dirwalk_list_free(got);
      if (!equal)
      {
         fprintf(stderr, "%s: case %u parity failed\n",
               lane, (unsigned)ci);
         return false;
      }
   }
   return true;
}

static bool count_entry(void *ctx, const char *path, int type, const int64_t *key)
{
   if (!*path || type == RARCH_DIRECTORY || !key)
      return false;
   (*(size_t*)ctx)++;
   return true;
}

static bool check_entry_span(void *ctx, const char *path, size_t len,
      int type, const int64_t *key, size_t offset)
{
   const char *ext = path_get_extension(path);
   if (strlen(path) != len || offset > len || (offset && strcmp(path + offset, ext)))
      return false;
   return count_entry(ctx, path, type, key);
}

static bool check_entry_sinks(const char *dir)
{
   size_t counts[4] = {0};
   unsigned i;
   for (i = 0; i < 4; i++)
   {
      dir_list_iter_t *iter = i & 1
            ? dir_list_iter_new_entry_spans(dir, "bin", false, false, false,
                  i >= 2, check_entry_span, &counts[i])
            : dir_list_iter_new_entries(dir, "bin", false, false, false,
                  i >= 2, count_entry, &counts[i]);
      int result;
      if (!iter)
         return false;
      dir_list_iter_collect_stat(iter, false);
      result = dir_list_iter_step(iter, NULL, NULL);
      dir_list_iter_free(iter);
      if (result != 1 || !counts[i] || counts[i] != counts[0])
         return false;
   }
   return true;
}

/* Compare the progressive representation with independently owned stat
 * keys. The small fixture stays below the preview publication threshold. */
static bool check_stat_names(const char *dir)
{
   static const enum menu_dirwalk_sort modes[] = {
      MENU_DIRWALK_SORT_SIZE, MENU_DIRWALK_SORT_SIZE_DESC,
      MENU_DIRWALK_SORT_DATE, MENU_DIRWALK_SORT_DATE_DESC
   };
   size_t pass;
   for (pass = 0; pass < sizeof(modes) / sizeof(modes[0]); pass++)
   {
      struct menu_dirwalk_list *ref = drive_to_done(dir, "bin", true, false,
            false, modes[pass], MENU_DIRWALK_TAG_FILEBROWSER, NULL, NULL);
      struct menu_dirwalk_list *names = drive_to_done(dir, "bin", true, false,
            false, modes[pass], MENU_DIRWALK_TAG_FILEBROWSER_PROGRESSIVE, NULL, NULL);
      bool ok = ref && names && ref->size == names->size;
      size_t i, keys = 0;
      for (i = 0; ok && i < ref->size; i++)
      {
         const struct menu_dirwalk_entry *a = &ref->rows[i];
         const struct menu_dirwalk_entry *b = &names->rows[i];
         bool present = b->has_stat;
         ok = a->type == b->type
               && !strcmp(path_basename_nocompression(a->name), b->name)
               && present == a->has_stat
               && (!present || menu_dirwalk_stat(b) == menu_dirwalk_stat(a));
         if (present)
            keys++;
      }
      menu_dirwalk_list_free(ref);
      menu_dirwalk_list_free(names);
      if (!ok || !keys)
         return false;
   }
   fprintf(stderr, "[pass] inline size/date keys and file types\n");
   return true;
}

#ifdef RETRO_ATOMIC_HAS_PTR
static bool RETRO_CALLCONV visible_read(struct retro_vfs_dir_handle *dir)
{
   static const char *names[] = { ".", "..", ".hidden", "$hidden",
      "System Volume Information", "visible", "unread" };
   unsigned pos = preview_fixture_dir.pos;
   (void)dir;
   if (pos >= (preview_fixture_changed ? 5 : 7))
      return false;
   strcpy(preview_fixture_dir.name, names[pos]);
   preview_fixture_dir.pos++;
   return true;
}

static bool test_visible_entry(void)
{
   struct retro_vfs_interface_info info;
   bool ok;
   if (!preview_fixture_start())
      return false;
   preview_fixture_nested = true;
   preview_fixture_vfs.readdir = visible_read;
   info.required_interface_version = 3;
   info.iface = &preview_fixture_vfs;
   dirent_vfs_init(&info);
   ok = dir_list_has_visible_entry(PREVIEW_FIXTURE_PATH)
         && preview_fixture_dir.pos == 6
         && retro_atomic_load_acquire_int(&preview_fixture_closed);
   preview_fixture_changed = true;
   retro_atomic_store_release_int(&preview_fixture_closed, 0);
   ok = ok && !dir_list_has_visible_entry(PREVIEW_FIXTURE_PATH)
         && retro_atomic_load_acquire_int(&preview_fixture_closed);
   preview_fixture_fail_open = true;
   ok = ok && !dir_list_has_visible_entry(PREVIEW_FIXTURE_PATH);
   return preview_fixture_finish() && ok;
}

/* Exercise unaligned 64-bit keys, plus a missing key that sorts last. */
static int RETRO_CALLCONV preview_stat(struct retro_vfs_dir_handle *dir,
      int64_t *size, int64_t *mtime)
{
   (void)dir;
   if (size)
      *size = ((int64_t)1 << 40) + preview_fixture_dir.pos;
   if (mtime)
      *mtime = 0;
   return preview_fixture_dir.pos != 2;
}

static bool check_preview_sizes(const struct menu_dirwalk_list *list)
{
   size_t i;
   for (i = 0; i + 1 < list->size; i++)
   {
      const struct menu_dirwalk_entry *elem = &list->rows[i];
      int64_t pos = i + 2 == list->size ? 1 : (int64_t)(list->size - i);
      if (!elem->has_stat
            || menu_dirwalk_stat(elem) != ((int64_t)1 << 40) + pos)
         return false;
   }
   return !strcmp(list->rows[i].name, "z_0001.rom")
         && !list->rows[i].has_stat;
}
#endif

static bool test_progressive_walk(void)
{
#ifdef RETRO_ATOMIC_HAS_PTR
   unsigned pass;
   if (!test_visible_entry())
      return false;
   for (pass = 0; pass < 5; pass++)
   {
      struct menu_dirwalk_list *preview = NULL, *full = NULL;
      const char *borrowed = NULL;
      unsigned fired = refresh_fired;
      enum menu_dirwalk_status status;
      bool ok = false;
      size_t i;
      bool sizes = pass >= 3;
      bool cancel = pass == 1 || pass == 2 || pass == 4;
      enum menu_dirwalk_sort mode = sizes ? MENU_DIRWALK_SORT_SIZE_DESC
                                          : MENU_DIRWALK_SORT_DIR_FIRST;
      if (!preview_fixture_start()) return false;
      if (sizes)
      {
         struct retro_vfs_interface_info info;
         preview_fixture_vfs.dirent_stat = preview_stat;
         info.required_interface_version = 5;
         info.iface = &preview_fixture_vfs;
         dirent_vfs_init(&info);
      }
      status = menu_dirwalk_request(PREVIEW_FIXTURE_PATH, NULL, true, false,
            false, mode,
            MENU_DIRWALK_TAG_FILEBROWSER_PROGRESSIVE, &preview);
      if (status != MENU_DIRWALK_PENDING
            || !preview_fixture_wait(&preview_fixture_blocked)) goto finish;
      menu_dirwalk_poll();
      if (refresh_fired != fired + 1) goto finish;
      menu_dirwalk_poll();
      if (refresh_fired != fired + 1) goto finish;
      if (pass == 2)
      {
         menu_dirwalk_cancel();
         ok = !menu_dirwalk_preview_active() && !menu_dirwalk_pending();
         goto finish;
      }
      status = menu_dirwalk_request(PREVIEW_FIXTURE_PATH, NULL, true, false,
            false, mode,
            MENU_DIRWALK_TAG_FILEBROWSER_PROGRESSIVE, &preview);
      if (status != MENU_DIRWALK_PREVIEW || !preview || preview->size != 256
            || !menu_dirwalk_preview_active()) goto finish;
      borrowed = preview->rows[0].name;
      if (strcmp(borrowed, sizes ? "z_0255.rom" : "z_0000.rom")) goto finish;
      if (sizes && !check_preview_sizes(preview)) goto finish;
      if (!sizes)
         for (i = 0; i < preview->size; i++)
         {
            const struct menu_dirwalk_entry *row = &preview->rows[i];
            if (row->has_stat || row->key != sizeof("z_0000.") - 1
                  || strcmp(row->name + row->key, "rom"))
               goto finish;
         }
      if (menu_dirwalk_request(PREVIEW_FIXTURE_PATH, NULL, true, false, false,
               mode, MENU_DIRWALK_TAG_FILEBROWSER_PROGRESSIVE,
               &full) != MENU_DIRWALK_PREVIEW || full != preview) goto finish;
      if (cancel)
      {
         menu_dirwalk_cancel();
         if (menu_dirwalk_preview_active() || menu_dirwalk_pending()) goto finish;
      }
      preview_fixture_resume();
      if (!preview_fixture_wait(&preview_fixture_closed)) goto finish;
      /* The worker can grow/sort its full list without changing the borrow. */
      if (!cancel && strcmp(preview->rows[0].name, borrowed)) goto finish;
      ok = true;
finish:
      if (!ok) menu_dirwalk_cancel();
      if (!preview_fixture_finish()) ok = false;
      if (ok && !cancel)
      {
         full = NULL;
         status = menu_dirwalk_request(PREVIEW_FIXTURE_PATH, NULL, true, false,
               false, mode,
               MENU_DIRWALK_TAG_FILEBROWSER_PROGRESSIVE, &full);
         ok = status == MENU_DIRWALK_DONE && full
               && full->size == PREVIEW_FIXTURE_COUNT && !menu_dirwalk_preview_active();
         if (ok)
         {
            if (sizes)
               ok = check_preview_sizes(full);
            else
            {
               for (i = 1; i < full->size; i++)
                  if (dir_list_compare_paths(full->rows[i - 1].name, full->rows[i].name, false) > 0) ok = false;
            }
            ok = ok && full->rows[768].name == borrowed;
         }
         menu_dirwalk_list_free(full);
      }
      else if (ok && refresh_fired != fired + 1) ok = false;
      menu_dirwalk_cancel();
      if (!ok)
      {
         fprintf(stderr, "FAIL: progressive walk pass %u\n", pass);
         return false;
      }
   }
   {
      struct menu_dirwalk_list *full;
      bool ok;
      task_queue_unset_threaded();
      if (!preview_fixture_start()) return false;
      preview_fixture_resume();
      full = drive_to_done(PREVIEW_FIXTURE_PATH, NULL, true, false, false,
            MENU_DIRWALK_SORT_DIR_FIRST, MENU_DIRWALK_TAG_FILEBROWSER_PROGRESSIVE,
            NULL, NULL);
      ok = full && full->size == PREVIEW_FIXTURE_COUNT
            && !menu_dirwalk_preview_active();
      menu_dirwalk_list_free(full);
      if (!preview_fixture_finish()) ok = false;
      menu_dirwalk_cancel();
      task_queue_set_threaded();
      if (!ok) return false;
   }
   return true;
#else
   return true;
#endif
}

/* Compare directly stored basenames with the blocking full-path walk.
 * Clear and refill the same list to exercise the ownership hand-off. */
static bool check_core_rows(const char *dir)
{
   menu_rows_t list = {0};
   struct dir_listing *ref = reference_list(dir, "bin", true, false,
         false, MENU_DIRWALK_SORT_DIR_FIRST);
   unsigned pass;
   bool ok = false;
   if (!ref)
      return false;
   /* Cancel both a running walk and one awaiting pickup. */
   for (pass = 0; pass < 2; pass++)
   {
      struct menu_dirwalk_names cancelled = {0};
      unsigned fired = refresh_fired;
      if (menu_dirwalk_request_names(dir, "bin", true, false,
               MENU_DIRWALK_TAG_CORES, &list.strings, &cancelled) != MENU_DIRWALK_PENDING)
         goto done;
      if (pass && (!pump_until_refresh(fired, NULL)
               || menu_dirwalk_result_size() != ref->size))
         goto done;
      menu_dirwalk_cancel();
   }
   for (pass = 0; pass < 2; pass++)
   {
      struct menu_dirwalk_names cores = {0};
      unsigned fired = refresh_fired;
      size_t i;
      const char *filter = pass ? ".BIN" : "bin";
      enum menu_dirwalk_status status = menu_dirwalk_request_names(
            dir, filter, true, false, MENU_DIRWALK_TAG_CORES, &list.strings, &cores);
      if (status == MENU_DIRWALK_PENDING)
      {
         if (!pump_until_refresh(fired, NULL))
            goto done;
         status = menu_dirwalk_request_names(dir, filter, true, false,
               MENU_DIRWALK_TAG_CORES, &list.strings, &cores);
      }
      if (status != MENU_DIRWALK_DONE)
         goto done;
      ok = cores.size == ref->size && list.strings == cores.strings;
      for (i = 0; ok && i < cores.size; i++)
      {
         struct menu_dirwalk_name *row = &cores.rows[i];
         ok = row->type == ref->entries[i].type
               && !strcmp(row->name, path_basename_nocompression(ref->entries[i].name))
               && menu_string_store_has(list.strings, row->name)
               && menu_rows_append_owned(&list, row->name, "", 0, 0, i)
               && list.list[i].path == row->name;
      }
      free(cores.rows);
      if (!ok)
         goto done;
      menu_rows_clear(&list);
      ok = false;
   }
   /* Compare full action paths against the original directory walk,
    * including sort order, and check that all three menus reuse storage. */
   dir_listing_free(ref);
   ref = reference_list(dir, "bin", false, false, false,
         MENU_DIRWALK_SORT_DIR_FIRST);
   if (!ref)
      goto done;
   for (pass = 0; pass < 3; pass++)
   {
      static const enum menu_dirwalk_tag tags[] = {
         MENU_DIRWALK_TAG_PL_THUMBNAILS,
         MENU_DIRWALK_TAG_PLAYLIST_MANAGER,
         MENU_DIRWALK_TAG_ADD_TO_PLAYLIST
      };
      struct menu_dirwalk_names files = {0};
      unsigned fired = refresh_fired;
      size_t i;
      enum menu_dirwalk_status status = menu_dirwalk_request_names(
            dir, "bin", false, false, tags[pass], &list.strings, &files);
      if (status == MENU_DIRWALK_PENDING)
      {
         if (!pump_until_refresh(fired, NULL))
            goto done;
         status = menu_dirwalk_request_names(dir, "bin", false, false,
               tags[pass], &list.strings, &files);
      }
      ok = status == MENU_DIRWALK_DONE && files.size == ref->size;
      for (i = 0; ok && i < files.size; i++)
      {
         const char *name = files.rows[i].name;
         char *full = menu_dirwalk_full_path(&files.rows[i]);
         const char *label = pass ? full : name;
         const char *dot = strrchr(name, '.');
         ok = !strcmp(name, path_basename_nocompression(ref->entries[i].name))
               && (!pass || (full && !strcmp(full, ref->entries[i].name)
                     && full + files.prefix_len == name));
         if (!ok)
            break;
         if (tags[pass] == MENU_DIRWALK_TAG_PLAYLIST_MANAGER)
            ok = menu_rows_append_owned(&list, full, "", 0, 0, i)
                  && list.list[i].path == full;
         else
         {
            char *stem = dot ? menu_string_store_dup_len(list.strings,
                  name, (size_t)(dot - name)) : NULL;
            ok = stem && !strcmp(dot, ".bin") && strlen(stem) == (size_t)(dot - name)
                  && !strncmp(stem, name, strlen(stem))
                  && menu_rows_append_owned(&list, stem, label, 0, 0, i)
                  && list.list[i].path == stem && list.list[i].label == label;
         }
      }
      free(files.rows);
      if (!ok)
         goto done;
      menu_rows_clear(&list);
      if (pass < 2)
         ok = false;
   }
done:
   menu_rows_deinitialize(&list);
   dir_listing_free(ref);
   return ok;
}

static void visit_test_packages(void (*visit)(const char*, void*), void *ctx)
{
   char path[512];
   snprintf(path, sizeof(path), "%s/missing-package", fixture_root);
   visit(path, ctx);
   snprintf(path, sizeof(path), "%s/small/d00", fixture_root);
   visit(path, ctx);
}

static bool check_core_packages(const char *dir)
{
   struct menu_dirwalk_names names = {0};
   menu_rows_t menu = {0};
   struct dir_listing *ref = dir_paths_new(dir, "bin", true, false, false, false);
   char path[512], package[512];
   size_t i;
   bool ok = false;
   if (!ref)
      return false;
   snprintf(package, sizeof(package), "%s/d00", dir);
   snprintf(path, sizeof(path), "%s/d00/z-core.bin", dir);
   if (!write_stub_file(path))
      goto done;
   snprintf(path, sizeof(path), "%s/d00/archive.zip", dir);
   if (!write_stub_file(path)
         || !dir_paths_append(ref, package, "bin", true, false, true, false))
      goto done;
   dir_paths_sort(ref, true);
   menu_dirwalk_read_core_packages(dir, "bin", false, visit_test_packages,
         &menu.strings, &names);
   if (!names.size || names.size != ref->size)
      goto done;
   for (i = 0; i < ref->size; i++)
   {
      const char *full = ref->entries[i].name;
      if (names.rows[i].type != ref->entries[i].type
            || strcmp(menu_dirwalk_full_path(&names.rows[i]), full)
            || strcmp(names.rows[i].name, path_basename_nocompression(full))
            || !menu_rows_append_owned(&menu, names.rows[i].name, "", 0, 0, i)
            || menu.list[i].path != names.rows[i].name)
         goto done;
   }
   ok = true;
done:
   free(names.rows);
   menu_rows_deinitialize(&menu);
   dir_listing_free(ref);
   return ok;
}

/* Horizontal tabs must not consume or supersede the main menu's walk. */
static bool check_playlist_rows(const char *root)
{
   char dir[512], request[512], path[768];
   struct menu_dirwalk_names tabs = {0}, menu = {0};
   menu_rows_t horizontal = {0}, regular = {0};
   struct dir_listing *ref;
   unsigned fired = refresh_fired;
   size_t i, n = 0;
   bool ok = false;

   snprintf(dir, sizeof(dir), "%s/d00", root);
   for (i = 0; i < 128; i++)
   {
      snprintf(path, sizeof(path), "%s/set%03u.%s", dir,
            (unsigned)(127 - i), i % 3 == 0 ? "lvw" : i % 3 == 1 ? "LPL" : "txt");
      if (!write_stub_file(path))
         return false;
   }
   ref = reference_list(dir, NULL, true, false, true, MENU_DIRWALK_SORT_IGNORE_EXT);
   if (!ref)
      return false;
   strlcpy(request, dir, sizeof(request));
   if (menu_dirwalk_request_names(request, NULL, true, false,
            MENU_DIRWALK_TAG_PLAYLISTS, &regular.strings, &menu) != MENU_DIRWALK_PENDING)
      goto done;
   /* Deferred rows must survive reuse of the caller's path buffer. */
   memset(request, 'x', strlen(request));
   if (!menu_dirwalk_read_names(dir, false, true, &horizontal.strings, &tabs)
         || !pump_until_refresh(fired, NULL)
         || menu_dirwalk_request_names(dir, NULL, true, false,
               MENU_DIRWALK_TAG_PLAYLISTS, &regular.strings, &menu) != MENU_DIRWALK_DONE)
      goto done;
   for (i = 0; i < ref->size; i++)
   {
      const char *full = ref->entries[i].name;
      const char *file = path_basename_nocompression(full);
      const char *ext = path_get_extension(file);
      bool view = !strcmp(ext, "lvw");
      if (!view && strcmp(ext, "LPL"))
         continue;
      if (n >= menu.size || n >= tabs.size
            || strcmp(menu.rows[n].name, file) || strcmp(tabs.rows[n].name, file)
            || !menu_dirwalk_full_path(&menu.rows[n]) || strcmp(menu_dirwalk_full_path(&menu.rows[n]), full)
            || !menu_string_store_has(regular.strings, menu.rows[n].name)
            || !menu_string_store_has(horizontal.strings, tabs.rows[n].name))
         goto done;
      if (view)
      {
         if (!menu_dirwalk_full_path(&tabs.rows[n]) || strcmp(menu_dirwalk_full_path(&tabs.rows[n]), full))
            goto done;
      }
      else if (menu_dirwalk_full_path(&tabs.rows[n]))
         goto done;
      n++;
   }
   if (n != 86 || n != tabs.size || n != menu.size)
      goto done;
   free(tabs.rows);
   memset(&tabs, 0, sizeof(tabs));
   dir_paths_sort(ref, true);
   if (!menu_dirwalk_read_names(dir, false, false, &horizontal.strings, &tabs)
         || tabs.size != ref->size)
      goto done;
   for (i = 0; i < tabs.size; i++)
   {
      char *full = menu_dirwalk_full_path(&tabs.rows[i]);
      char *name = tabs.rows[i].name;
      if (!full || strcmp(full, ref->entries[i].name)
            || tabs.rows[i].type != ref->entries[i].type
            || !menu_rows_append_owned(&horizontal, name, full, 0, 0, 0)
            || horizontal.list[i].path != name || horizontal.list[i].label != full)
         goto done;
   }
   ok = true;
done:
   free(menu.rows);
   free(tabs.rows);
   menu_rows_deinitialize(&regular);
   menu_rows_deinitialize(&horizontal);
   dir_listing_free(ref);
   return ok;
}

/* Completed walks lend their pool only to unfiltered menus. A filtered
 * menu copies accepted paths so it can release rejected names. */
static bool check_walk_string_handoff(void)
{
   struct menu_dirwalk_list *source = NULL;
   menu_rows_t borrowed = {0}, filtered = {0};
   size_t i;
   bool ok = false;
   char name[64];
   if (!(source = (struct menu_dirwalk_list*)calloc(1, sizeof(*source))))
      return false;
   for (i = 0; i < 32768; i++)
   {
      snprintf(name, sizeof(name), "entry-%04lu.rom", (unsigned long)i);
      if (!menu_dirwalk_list_add(source, name, RARCH_PLAIN_FILE))
         goto done;
   }
   if (!menu_rows_borrow_strings(&borrowed, source->strings))
      goto done;
   for (i = 0; i < source->size; i++)
   {
      size_t j = (i * 7919) % source->size;
      char *path = source->rows[j].name;
      if (!menu_rows_append_owned(&borrowed, path, "", 0, 0, i)
            || borrowed.list[i].path != path)
         goto done;
      if (!(i % 16)
            && (!menu_rows_append(&filtered, path, "", 0, 0, i)
               || filtered.list[i / 16].path == path))
         goto done;
   }
   menu_dirwalk_list_free(source);
   source = NULL;
   for (i = 0; i < borrowed.size; i++)
   {
      size_t j = (i * 7919) % borrowed.size;
      snprintf(name, sizeof(name), "entry-%04lu.rom", (unsigned long)j);
      if (strcmp(borrowed.list[i].path, name))
         goto done;
      if (!(i % 16) && strcmp(filtered.list[i / 16].path, name))
         goto done;
   }
   ok = true;
done:
   menu_dirwalk_list_free(source);
   menu_rows_deinitialize(&borrowed);
   menu_rows_deinitialize(&filtered);
   return ok;
}

/* Cancellation may drop the worker's reference before the visible menu
 * releases its preview. Exercise both oversized and normal later blocks. */
static bool check_frozen_preview(void)
{
   menu_rows_t preview = {0};
   struct menu_string_store *walk = menu_string_store_new(4096);
   struct menu_string_store *snapshot;
   char *name = menu_string_store_dup(walk, "first.rom");
   bool ok = false;
   if (!name || !(snapshot = menu_string_store_freeze_prefix(&walk))
         || !menu_rows_borrow_strings(&preview, snapshot)
         || !menu_rows_append(&preview, name, "", 0, 0, 0)
         || preview.list[0].path != name
         || !menu_string_store_alloc(walk, 8192)
         || !menu_string_store_alloc(walk, 1024)
         || !menu_string_store_has(walk, name))
      goto done;
   menu_string_store_release(walk);
   walk = NULL;
   ok = !strcmp(preview.list[0].path, "first.rom");
done:
   menu_string_store_release(walk);
   menu_rows_deinitialize(&preview);
   return ok;
}

static unsigned archive_reads;

static bool read_search_archive(struct menu_dirwalk_list *list,
      const char *path, const char *ext)
{
   unsigned i;
   (void)path;
   (void)ext;
   archive_reads++;
   for (i = 0; i < 128; i++)
   {
      char name[48];
      snprintf(name, sizeof(name), "Sets/Game %03u.rom", i);
      if (!menu_dirwalk_list_add(list, name, RARCH_COMPRESSED_FILE_IN_ARCHIVE))
         return false;
   }
   return true;
}

static bool check_archive_search(void)
{
   struct menu_dirwalk_list out = {0};
   menu_search_terms_t search = {0};
   bool ok;
   search.size = 1;
   menu_search_set_term(&search, 0, "sets/");
   if (menu_dirwalk_request_listing("test.zip", NULL, MENU_DIRWALK_SORT_DIR_FIRST,
            MENU_DIRWALK_TAG_FILEBROWSER, read_search_archive, &out, &search)
         != MENU_DIRWALK_PENDING)
      return false;
   if (menu_dirwalk_request_listing("test.zip", NULL, MENU_DIRWALK_SORT_DIR_FIRST,
            MENU_DIRWALK_TAG_FILEBROWSER, read_search_archive, &out, &search)
         != MENU_DIRWALK_PENDING || archive_reads != 1)
      return false;
   search.size = 2;
   menu_search_set_term(&search, 1, "GAME 037");
   ok = menu_dirwalk_request_listing("test.zip", NULL, MENU_DIRWALK_SORT_DIR_FIRST,
         MENU_DIRWALK_TAG_FILEBROWSER, read_search_archive, &out, &search)
         == MENU_DIRWALK_DONE && archive_reads == 2 && out.size == 1
         && !strcmp(out.rows[0].name, "Sets/Game 037.rom")
         && menu_string_store_has(out.strings, out.rows[0].name);
   free(out.rows);
   menu_string_store_release(out.strings);
   return ok;
}

int main(int argc, char *argv[])
{
   unsigned sweep;
   char small_dir[320];
   char big_dir[320];
   bool sanitize  = (argc > 1 && !strcmp(argv[1], "sanitize"));
   int rc         = 1;
   retro_time_t blocking_usec = 0;

   if (!check_frozen_preview() || !check_walk_string_handoff())
   {
      fprintf(stderr, "FAIL walk string handoff\n");
      return 1;
   }
   fprintf(stderr, "[pass] walk string handoff and filtered copies\n");

   retro_atomic_size_init(&clock_virtual_now, 1000000);
   if (argc > 1 && !strcmp(argv[1], "preview"))
   {
      bool ok;
      clock_step = VIRTUAL_CLOCK_STEP;
      task_queue_init(true, msgq_push);
      menu_dirwalk_set_refresh_cb(on_refresh);
      ok = test_progressive_walk();
      menu_dirwalk_cancel();
      menu_dirwalk_set_refresh_cb(NULL);
      task_queue_deinit();
      fprintf(stderr, "%s progressive directory preview\n", ok ? "PASS" : "FAIL");
      return ok ? 0 : 1;
   }

   snprintf(fixture_root, sizeof(fixture_root),
         "/tmp/dirwalk_fixture_%ld", (long)getpid());
   snprintf(small_dir, sizeof(small_dir), "%s/small", fixture_root);
   snprintf(big_dir, sizeof(big_dir), "%s/big", fixture_root);

   if (   !path_mkdir(fixture_root)
       || !build_tree(small_dir, SMALL_FILES, SMALL_DIRS)
       || !build_tree(big_dir, BIG_FILES, BIG_DIRS))
   {
      fprintf(stderr, "fixture build failed\n");
      goto out;
   }

   /* One unmeasured blocking warmup walk before any queue exists;
    * the timed blocking walks are paired with the bench rounds. */
   {
      struct dir_listing *warm = reference_list(big_dir, NULL, true,
            false, true, MENU_DIRWALK_SORT_DIR_FIRST);
      if (!warm)
      {
         fprintf(stderr, "blocking reference failed\n");
         goto out;
      }
      dir_listing_free(warm);
   }

   task_queue_init(false, msgq_push);
   menu_dirwalk_set_refresh_cb(on_refresh);

   /* Fast path: the small tree completes on the first request.
    * SORT_NONE, because the build shrinks MENU_DIRWALK_SORT_SYNC_MAX
    * to 64 so that sort-only deferral is testable below; an unsorted
    * request is the one whose fast path is size-independent.
    *
    * This lane and the sort-only deferral lane run with the window
    * held open.  What they pin is the mechanism - a walk that fits
    * the window completes inline with no task and no refresh, and a
    * completed walk too large to sort inline hands only the sort to
    * the task - not whether 200-odd entries fit 4ms of wall-clock.
    * Under TSan on a CI runner they do not, and the lane would be
    * grading the runner.  The pacing lane owns the wall-clock
    * claim. */
   clock_frozen = true;
   if (!check_archive_search())
   {
      fprintf(stderr, "FAIL changed archive search\n");
      goto out_queue;
   }
   {
      struct menu_dirwalk_list *out = NULL;
      menu_search_terms_t search = {0};
      bool ok;
      search.size = 1;
      menu_search_set_term(&search, 0, ".BIN");
      ok = menu_dirwalk_request_search(small_dir, NULL, true, false, true,
            MENU_DIRWALK_SORT_DIR_FIRST, MENU_DIRWALK_TAG_FILEBROWSER_PROGRESSIVE,
            &out, &search) == MENU_DIRWALK_PENDING;
      /* Mutate the caller's buffer while the first sort is pending. */
      menu_search_set_term(&search, 0, ".TXT");
      search.size = 2;
      menu_search_set_term(&search, 1, "F00002");
      ok = ok && menu_dirwalk_request_search(small_dir, NULL, true, false, true,
            MENU_DIRWALK_SORT_DIR_FIRST, MENU_DIRWALK_TAG_FILEBROWSER_PROGRESSIVE,
            &out, &search) == MENU_DIRWALK_DONE
            && out && out->size == 1 && !strcmp(out->rows[0].name, "f00002.txt")
            && menu_string_store_has(out->strings, out->rows[0].name);
      menu_dirwalk_list_free(out);
      if (!ok)
      {
         fprintf(stderr, "FAIL changed directory search\n");
         goto out_queue;
      }
   }
   {
      struct menu_dirwalk_list *out = NULL;
      size_t i;
      /* Counting files would push this mixed tree over the inline sort limit. */
      bool ok = menu_dirwalk_request_search(small_dir, NULL, true, false, true,
            MENU_DIRWALK_SORT_DIR_FIRST, MENU_DIRWALK_TAG_DIRECTORIES,
            &out, NULL) == MENU_DIRWALK_DONE
            && out && out->size == SMALL_DIRS && !menu_dirwalk_pending();
      for (i = 0; ok && i < out->size; i++)
         ok = out->rows[i].type == RARCH_DIRECTORY
               && menu_string_store_has(out->strings, out->rows[i].name)
               && !strcmp(out->rows[i].name, path_basename(out->rows[i].name));
      menu_dirwalk_list_free(out);
      if (!ok)
      {
         fprintf(stderr, "FAIL directory-only walk\n");
         goto out_queue;
      }
   }

   {
      menu_rows_t list = {0};
      struct menu_dirwalk_names cores = {0};
      /* No matching files, just the directories, below the sort limit. */
      bool ok = menu_dirwalk_request_names(small_dir, "zzz", true, false,
            MENU_DIRWALK_TAG_CORES, &list.strings, &cores) == MENU_DIRWALK_DONE
            && cores.size == SMALL_DIRS && !menu_dirwalk_pending();
      free(cores.rows);
      menu_rows_deinitialize(&list);
      if (!ok)
      {
         fprintf(stderr, "FAIL inline core rows\n");
         goto out_queue;
      }
   }
   {
      struct menu_dirwalk_list *out = NULL;
      unsigned had_fired      = refresh_fired;
      if (menu_dirwalk_request(small_dir, NULL, true, false, true,
            MENU_DIRWALK_SORT_NONE, 0, &out) != MENU_DIRWALK_DONE)
      {
         fprintf(stderr, "small dir did not take the fast path\n");
         goto out_queue;
      }
      menu_dirwalk_list_free(out);
      if (menu_dirwalk_pending() || refresh_fired != had_fired)
      {
         fprintf(stderr, "fast path left residue\n");
         goto out_queue;
      }
   }
   fprintf(stderr, "[pass] fast path lane\n");

   /* Sort-only deferral: with the window held open the small tree's
    * walk fits one window, but with the shrunken threshold its 200+
    * entries are "too many to sort inline".  The request must go
    * PENDING carrying a completed walk, the task must do nothing but
    * the resumable sort, and the consumed listing must have full
    * parity - which, with the tiny run/batch constants, drives the
    * run-sorting and merge machinery across many invocations. */
   {
      struct dir_listing *ref = reference_list(small_dir, NULL, true,
            false, true, MENU_DIRWALK_SORT_DIR_FIRST);
      struct menu_dirwalk_list *got = NULL;
      bool deferred           = false;
      bool equal;

      got = drive_to_done(small_dir, NULL, true, false, true,
            MENU_DIRWALK_SORT_DIR_FIRST, 1, NULL, &deferred);
      if (!ref || !got)
      {
         if (ref)
            dir_listing_free(ref);
         if (got)
            menu_dirwalk_list_free(got);
         goto out_queue;
      }
      equal = lists_equal(ref, got, "sort-deferral");
      dir_listing_free(ref);
      menu_dirwalk_list_free(got);
      if (!equal)
         goto out_queue;
      if (!deferred)
      {
         fprintf(stderr, "sort-only path was not deferred\n");
         goto out_queue;
      }
   }
   fprintf(stderr, "[pass] sort-only deferral lane\n");
   clock_frozen = false;

   if (!check_parity(small_dir, "parity/small"))
      goto out_queue;
   if (!check_parity(big_dir, "parity/big"))
      goto out_queue;
   fprintf(stderr, "[pass] parity lanes (small + big, 7 cases each)\n");

   /* Unreadable directory: FAILED, nothing pending. */
   {
      struct menu_dirwalk_list *out = NULL;
      char nodir[384];
      snprintf(nodir, sizeof(nodir), "%s/does_not_exist", fixture_root);
      if (menu_dirwalk_request(nodir, NULL, true, false, true,
            MENU_DIRWALK_SORT_DIR_FIRST, 0, &out) != MENU_DIRWALK_FAILED
            || menu_dirwalk_pending())
      {
         fprintf(stderr, "unreadable dir not FAILED-and-idle\n");
         goto out_queue;
      }
   }
   fprintf(stderr, "[pass] unreadable-directory lane\n");

   /* Deferred mechanics under the virtual clock: with every clock
    * observation costing a fixed slice of the window, even the small
    * tree cannot finish in one request, deterministically, on any
    * machine.  This is where PENDING, the pending re-request, the
    * refresh hand-off and full parity of a deferred result are
    * pinned. */
   clock_step = VIRTUAL_CLOCK_STEP;
   if (!check_core_packages(small_dir)) goto out_queue;
   if (!check_playlist_rows(small_dir))
   {
      fprintf(stderr, "FAIL playlist rows\n");
      goto out_queue;
   }
   if (!check_entry_sinks(small_dir) || !check_stat_names(small_dir)) goto out_queue;
   if (!check_core_rows(small_dir))
   {
      fprintf(stderr, "FAIL core rows\n");
      goto out_queue;
   }
   {
      struct dir_listing *ref = NULL;
      struct menu_dirwalk_list *got = NULL;
      bool deferred           = false;
      bool equal;

      ref = reference_list(small_dir, NULL, true, false, true,
            MENU_DIRWALK_SORT_DIR_FIRST);
      got = drive_to_done(small_dir, NULL, true, false, true,
            MENU_DIRWALK_SORT_DIR_FIRST, 3, NULL, &deferred);
      if (!ref || !got)
      {
         if (ref)
            dir_listing_free(ref);
         if (got)
            menu_dirwalk_list_free(got);
         goto out_queue;
      }
      equal = lists_equal(ref, got, "deferred");
      dir_listing_free(ref);
      menu_dirwalk_list_free(got);
      if (!equal)
         goto out_queue;
      if (!deferred)
      {
         fprintf(stderr,
               "deferred lane: virtual clock did not force PENDING\n");
         goto out_queue;
      }
   }
   fprintf(stderr, "[pass] deferred mechanics lane (virtual clock)\n");

   /* Cancel semantics, same deterministic footing.  Start a walk,
    * supersede it with a different request; start again and cancel
    * outright; then drain the cancelled tasks and prove their
    * completions are no-ops.  LSan owns the leak verdict. */
   {
      struct menu_dirwalk_list *out = NULL;
      unsigned had_fired;

      if (menu_dirwalk_request(small_dir, NULL, true, false, true,
            MENU_DIRWALK_SORT_DIR_FIRST, 7, &out) != MENU_DIRWALK_PENDING)
      {
         fprintf(stderr, "cancel lane: walk not PENDING\n");
         goto out_queue;
      }
      /* Supersede with a different identity (ext filter differs). */
      if (menu_dirwalk_request(small_dir, "bin", true, false, true,
            MENU_DIRWALK_SORT_DIR_FIRST, 8, &out) != MENU_DIRWALK_PENDING)
      {
         fprintf(stderr, "cancel lane: superseding request not PENDING\n");
         goto out_queue;
      }

      /* Cancel outright */
      menu_dirwalk_cancel();
      if (menu_dirwalk_pending())
      {
         fprintf(stderr, "cancel lane: pending after cancel\n");
         goto out_queue;
      }

      /* Drain the two cancelled tasks; no refresh may fire for them
       * and no result may appear. */
      had_fired = refresh_fired;
      {
         unsigned spins;
         for (spins = 0; spins < 1000; spins++)
            task_queue_check();
      }
      task_queue_wait(NULL, NULL);
      task_queue_check();
      if (refresh_fired != had_fired || menu_dirwalk_pending())
      {
         fprintf(stderr, "cancel lane: stale completion leaked through\n");
         goto out_queue;
      }
   }
   fprintf(stderr, "[pass] cancel lane (virtual clock)\n");

   /* Cancel at every step of a walk: in the walk, in the qsorted runs
    * and in each merge pass, including those merging back into the
    * listing's own array. Whatever the listing holds then is freed:
    * ASan/LSan own the verdict (a merge stopped part way left that
    * array half overwritten, some strings in it twice). */
   for (sweep = 0; sweep < 2; sweep++)
   {
      enum menu_dirwalk_sort mode = sweep ? MENU_DIRWALK_SORT_TYPE_DESC
                                      : MENU_DIRWALK_SORT_DIR_FIRST;
      unsigned stop, steps_max = 0;
      for (stop = 1; stop < 5000; stop++)
      {
         struct menu_dirwalk_list *out = NULL;
         unsigned spins;
         unsigned fired = refresh_fired;
         if (menu_dirwalk_request(small_dir, NULL, true, false, true,
               mode, 9, &out) != MENU_DIRWALK_PENDING)
         {
            fprintf(stderr, "cancel sweep: walk not PENDING\n");
            goto out_queue;
         }
         for (spins = 0; spins < stop && refresh_fired == fired; spins++)
            task_queue_check();
         if (refresh_fired != fired)
         {
            /* Ran to the end before this stop: every step was covered */
            steps_max = spins;
            if (menu_dirwalk_request(small_dir, NULL, true, false, true,
                  mode, 9, &out) == MENU_DIRWALK_DONE
                  && out)
               menu_dirwalk_list_free(out);
            break;
         }
         menu_dirwalk_cancel();
         for (spins = 0; spins < 1000; spins++)
            task_queue_check();
         task_queue_wait(NULL, NULL);
         task_queue_check();
      }
      if (!steps_max)
      {
         fprintf(stderr, "cancel sweep: the walk never finished\n");
         goto out_queue;
      }
      fprintf(stderr, "[pass] cancel sweep (mode %u, %u stop points)\n", (unsigned)mode, steps_max);
   }
   clock_step = 0;

   /* Deferred + pacing + bench on the big tree, parity checked on
    * every round.  Pacing rounds run the real clock: worst stall
    * across all rounds (pacing must hold in every round, not the
    * friendliest one).  Bench rounds run with the window held open:
    * best per-pair ratio of deferred total to blocking walk. */
   {
      struct dir_listing *ref = NULL;
      retro_time_t max_stall  = 0;
      retro_time_t paced      = 0;
      retro_time_t total      = 0;
      bool deferred           = false;
      int paced_rounds, bench_rounds;
      int round;

      ref = reference_list(big_dir, NULL, true, false, true,
            MENU_DIRWALK_SORT_DIR_FIRST);
      if (!ref)
         goto out_queue;

      /* PACED_ROUNDS on the real clock, then BENCH_ROUNDS frozen,
       * each frozen round paired with a blocking walk just before. */
      /* Under a sanitizer the wall-clock asserts are skipped, so the
       * rounds only check parity: one of each does that, and the 40k
       * fixture walked eight times is most of this job's sanitizer
       * time. */
      paced_rounds = sanitize ? 1 : PACED_ROUNDS;
      bench_rounds = sanitize ? 1 : BENCH_ROUNDS;
      for (round = 0; round < paced_rounds + bench_rounds; round++)
      {
         struct menu_dirwalk_list *got = NULL;
         retro_time_t t0, dt;
         retro_time_t bdt        = 0;
         bool this_deferred      = false;
         bool frozen             = (round >= paced_rounds);
         bool equal;

         if (frozen)
         {
            struct dir_listing *blk;
            t0  = real_clock_usec();
            blk = reference_list(big_dir, NULL, true, false, true,
                  MENU_DIRWALK_SORT_DIR_FIRST);
            bdt = real_clock_usec() - t0;
            if (!blk)
            {
               fprintf(stderr, "blocking reference failed\n");
               dir_listing_free(ref);
               goto out_queue;
            }
            dir_listing_free(blk);
            if (bdt < 1)
               bdt = 1;
         }

         clock_frozen = frozen;
         t0  = real_clock_usec();
         got = drive_to_done(big_dir, NULL, true, false, true,
               MENU_DIRWALK_SORT_DIR_FIRST, 3,
               frozen ? NULL : &max_stall, &this_deferred);
         dt  = real_clock_usec() - t0;
         clock_frozen = false;

         if (!got)
         {
            dir_listing_free(ref);
            goto out_queue;
         }
         equal = lists_equal(ref, got, frozen ? "bench" : "pacing");
         menu_dirwalk_list_free(got);
         if (!equal)
         {
            dir_listing_free(ref);
            goto out_queue;
         }
         if (frozen)
         {
            /* Keep the pair with the best ratio. */
            if (!total || (double)dt * (double)blocking_usec
                  < (double)total * (double)bdt)
            {
               total         = dt;
               blocking_usec = bdt;
            }
         }
         else
         {
            deferred = deferred || this_deferred;
            if (!paced || dt < paced)
               paced = dt;
         }
      }
      dir_listing_free(ref);

      /* Whether this machine's real clock took the fast or the
       * deferred path (any paced round deferring counts), the worst
       * stall is bounded by the window either way; the frozen
       * rounds always defer the sort (the fixture exceeds
       * MENU_DIRWALK_SORT_SYNC_MAX) and their total may not regress
       * past the paired blocking baseline.  The deterministic deferred
       * coverage lives in the virtual-clock lanes above. */
      fprintf(stderr,
            "[metrics] big=%u files path=%s paced=%.1fms "
            "max_stall=%.2fms total=%.1fms blocking_ref=%.1fms "
            "ratio=%.2f\n",
            (unsigned)BIG_FILES, deferred ? "deferred" : "fast",
            paced / 1000.0, max_stall / 1000.0, total / 1000.0,
            blocking_usec / 1000.0, (double)total / (double)blocking_usec);

      if (!sanitize)
      {
         retro_time_t limit = 4000 * PACING_SLACK_MULTIPLIER;
         if (max_stall > limit)
         {
            fprintf(stderr,
                  "FAIL pacing: worst stall %.2fms exceeds %.2fms\n",
                  max_stall / 1000.0, limit / 1000.0);
            goto out_queue;
         }
         if ((double)total > (double)blocking_usec * BENCH_FACTOR)
         {
            fprintf(stderr,
                  "FAIL bench: %.1fms vs blocking %.1fms (limit x%.2f)\n",
                  total / 1000.0, blocking_usec / 1000.0, BENCH_FACTOR);
            goto out_queue;
         }
      }
   }
   fprintf(stderr, "[pass] pacing + bench lane%s\n",
         sanitize ? " (wall-clock asserts skipped)" : "");

   menu_dirwalk_cancel();
   menu_dirwalk_set_refresh_cb(NULL);
   task_queue_deinit();

   /* Threaded lane: same deferred flow, handler on a worker.  The
    * virtual clock forces the fast path to yield, so the hand-off
    * from worker handler to main-thread callback happens every run
    * (the TSan target). */
   clock_step = VIRTUAL_CLOCK_STEP;
   task_queue_init(true, msgq_push);
   menu_dirwalk_set_refresh_cb(on_refresh);
   if (!check_playlist_rows(small_dir))
   {
      fprintf(stderr, "FAIL playlist rows\n");
      goto out_queue;
   }
   if (!check_stat_names(small_dir)) goto out_queue;
   if (!check_core_rows(small_dir))
   {
      fprintf(stderr, "FAIL core rows\n");
      goto out_queue;
   }
   {
      struct dir_listing *ref = reference_list(small_dir, NULL, true,
            false, true, MENU_DIRWALK_SORT_DIR_FIRST);
      struct menu_dirwalk_list *got = drive_to_done(small_dir, NULL, true,
            false, true, MENU_DIRWALK_SORT_DIR_FIRST, 4, NULL, NULL);
      bool equal = false;
      if (ref && got)
         equal = lists_equal(ref, got, "threaded");
      if (ref)
         dir_listing_free(ref);
      if (got)
         menu_dirwalk_list_free(got);
      if (!equal)
         goto out_queue;
   }
   if (!test_progressive_walk()) goto out_queue;
   fprintf(stderr, "[pass] progressive preview, borrowed paths, cancellation\n");
   fprintf(stderr, "[pass] threaded lane\n");
   clock_step = 0;

   menu_dirwalk_cancel();
   menu_dirwalk_set_refresh_cb(NULL);
   task_queue_deinit();

   fprintf(stderr, "PASS dirwalk_budget_test\n");
   rc = 0;
   goto out;

out_queue:
   menu_dirwalk_cancel();
   menu_dirwalk_set_refresh_cb(NULL);
   task_queue_deinit();
out:
   rm_rf(fixture_root);
   return rc;
}
