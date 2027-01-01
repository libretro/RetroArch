/* Cloud sync's diff is paced by the shared per-frame I/O window.
 *
 * Every sync hashes every local file it covers. The diff used to take
 * one file per run of the task handler and hash it whole there, so a
 * large file - a big savestate, a memory card, a BIOS under "sync
 * system" - held one run of the handler, which with Threaded Tasks off
 * is the frame loop, for as long as reading and hashing it took; and a
 * thousand small files took a thousand frames.
 *
 * The diff now runs as many steps as task_nbio_slice_within_budget()
 * grants, and hashes the current file a 256 KiB chunk at a time between
 * steps, carrying a file over to the next run when the window closes.
 * Here the window is a stub granting a fixed number of work units per
 * run, and the real tasks/task_cloudsync.c handler is driven through a
 * diff of files whose hashes the server already has:
 *
 *  - a 9 MiB file is hashed over many runs, never more than the grant
 *    per run, and its hash matches a one-shot MD5 of the file;
 *  - small files go several to a run instead of one per run;
 *  - with a window that is always spent, every run still makes
 *    progress (the floor) and the diff finishes;
 *  - the result is the same as before: every file found unchanged,
 *    nothing transferred;
 *  - a 9 MiB download, reported from another thread, is hashed by the
 *    task thread over many runs within the grant, and its hash goes
 *    into both updated manifests (the fetch callback used to hash the
 *    whole file itself, on the thread it ran on);
 *  - the directory walk that lists the local files runs as many entries
 *    per run as the grant allows, at least one, instead of reading every
 *    synced directory in one run, and lists what dir_paths_new() listed:
 *    nested and hidden files, ignored names left out, two roots; a root
 *    that cannot be read still stops the sync, and so does one whose
 *    listing breaks off, while a folder in it is left alone;
 *  - an ignored name on the server only is not fetched;
 *  - pushed on the task queue and run to its end, the sync releases
 *    everything it held (LeakSanitizer): the state used to be left
 *    behind by every sync, because it was freed from a callback that
 *    was handed task_data, which the task never set.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <utime.h>

#include <rthreads/rthreads.h>
#include <retro_timers.h>
#include <retro_dirent.h>
#include <vfs/vfs_implementation.h>

#ifdef OLD_ASIDES
#define retro_vfs_rename_leaves_aside_impl() true
#endif

/* Breaks a folder's listing off at the entry called cut_name. */
static const char  *cut_name;
static struct RDIR *cut_dir;

static int test_readdir(struct RDIR *rdir)
{
   if (!retro_readdir(rdir))
      return 0;
   if (!cut_name || strcmp(retro_dirent_get_name(rdir), cut_name))
      return 1;
   cut_dir = rdir;
   return 0;
}

static bool test_dirent_error(struct RDIR *rdir)
{
   if (!cut_dir || rdir != cut_dir)
      return retro_dirent_error(rdir);
   cut_dir = NULL;
   return true;
}

#define retro_readdir(rdir)      test_readdir(rdir)
#define retro_dirent_error(rdir) test_dirent_error(rdir)
#include "../../../tasks/task_cloudsync.c"
#undef retro_readdir
#undef retro_dirent_error
#define SAMPLE_FIXTURE_HOME
#include "../../sample_fixture.h"

/* The locked hand-over (TASK_CLOUDSYNC_FORCE_LOCK, or a backend with no
 * pointer atomics) appends under the lock task_push_cloud_sync() makes;
 * these tests make it themselves. */
static void tcs_test_lock(void)
{
#if defined(HAVE_THREADS) && !defined(TCS_LOCK_FREE)
   if (!tcs_manifest_lock)
      tcs_manifest_lock = slock_new();
#endif
}

static unsigned transfers;

/* --- what the task links against and this test never reaches ---------- */

const char *msg_hash_to_str(enum msg_hash_enums msg) { (void)msg; return ""; }
void RARCH_LOG(const char *fmt, ...)  { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...)  { (void)fmt; }
bool verbosity_is_enabled(void)       { return false; }
/* NULL but for the follow-up lane, which pushes real syncs */
static settings_t *test_settings;
settings_t *config_get_ptr(void)      { return test_settings; }
char *dir_get_ptr(enum rarch_dir_type type) { (void)type; return NULL; }
bool retroarch_override_setting_is_set(enum rarch_override_setting enum_idx,
      void *data) { (void)enum_idx; (void)data; return false; }
void config_dirs_away_get(bool *savefiles, bool *savestates)
{ *savefiles = *savestates = false; }
uint32_t runloop_get_flags(void) { return 0; }
/* The file a running core owns, if any. */
static char live_path[256];
bool content_savefile_is_live(const char *path)
{
   return *live_path && path && !strcmp(path, live_path);
}
void task_window_progress_cb(retro_task_t *task) { (void)task; }
size_t fill_pathname_application_special(char *s, size_t len,
      enum application_special_type type)
{ (void)s; (void)len; (void)type; return 0; }
void cloud_sync_find_driver(const char *drv, const char *prefix,
      bool verbosity_enabled)
{ (void)drv; (void)prefix; (void)verbosity_enabled; }
void cloud_sync_capture(void) { }
static unsigned begins;
static int      begun_mode;
bool cloud_sync_begin(cloud_sync_complete_handler_t cb, void *user_data)
{
   (void)cb;
   begun_mode = ((task_cloud_sync_state_t*)
         ((retro_task_t*)user_data)->state)->conflict_resolution;
   begins++;
   return false;
}
/* Nonzero: the driver ends the sync, and reports it at once. */
static int end_ok;
bool cloud_sync_end(cloud_sync_complete_handler_t cb, void *user_data)
{
   if (!end_ok)
      return false;
   cb(user_data, NULL, true, NULL);
   return true;
}
/* A fetch writes @fetch_size bytes to the local file and reports it from
 * another thread, as a WebDAV or S3 transfer reports from the main
 * thread while the task runs on the queue's worker. Unset, a fetch is
 * an unexpected transfer. */
static size_t fetch_size;
static retro_atomic_int_t fetches_reported;

typedef struct
{
   cloud_sync_complete_handler_t cb;
   void *ud;
   char  key[64];
   char  file[256];
} fetch_job_t;

static void write_file(const char *path, size_t size, unsigned seed);

/* Nonzero: a fetch writes half its bytes and then reports failure, as
 * a transfer cut off part-way. */
static int fetch_fail;
static bool fetch_missing;
/* What a fetch was asked, and whether it says to have gone on from what
 * was there; that many times, with other bytes each time */
static char fetch_file[256];
static int  fetch_kept;
static int  fetch_saves;
static int  fetch_resumes;

static void fetch_thread(void *data)
{
   fetch_job_t job = *(fetch_job_t*)data;
   RFILE      *f;
   free(data);
   if (fetch_fail)
   {
      write_file(job.file, fetch_size / 2, 9);
      job.cb(job.ud, job.key, false, NULL);
      retro_atomic_inc_int(&fetches_reported);
      return;
   }
   write_file(job.file, fetch_size, 9);
   f = filestream_open(job.file, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   job.cb(job.ud, job.key, f != NULL, f);
   retro_atomic_inc_int(&fetches_reported);
}

bool cloud_sync_read(const char *path, const char *file,
      cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data)
{
   fetch_job_t *job;
   sthread_t   *t;
   if (fetch_missing && string_starts_with(path, "saves/"))
   {
      cb(user_data, path, true, NULL);
      return true;
   }
   if (!fetch_size || !(job = (fetch_job_t*)calloc(1, sizeof(*job))))
   {
      transfers++;
      return false;
   }
   if (string_starts_with(path, "saves/"))
   {
      strlcpy(fetch_file, file, sizeof(fetch_file));
      fetch_kept = version && version->keep;
      fetch_saves++;
   }
   if (fetch_resumes)
   {
      fetch_resumes--;
      version->resumed = true;
   }
   job->cb = cb;
   job->ud = user_data;
   strlcpy(job->key,  path, sizeof(job->key));
   strlcpy(job->file, file, sizeof(job->file));
   if (!(t = sthread_create(fetch_thread, job)))
   {
      free(job);
      return false;
   }
   sthread_detach(t);
   return true;
}
/* Set, an upload is under way until upload_finish(); unset, it is an
 * unexpected transfer. */
#define UPLOADS_MAX 16
static int uploads_hold;
static struct
{
   cloud_sync_complete_handler_t cb;
   void  *ud;
   RFILE *file;
   char   key[64];
} uploads[UPLOADS_MAX];
static unsigned uploads_started, uploads_finished;

bool cloud_sync_update(const char *path, RFILE *file,
      cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data)
{
   (void)version;
   if (!uploads_hold || uploads_started == UPLOADS_MAX)
   {
      transfers++;
      return false;
   }
   uploads[uploads_started].cb   = cb;
   uploads[uploads_started].ud   = user_data;
   uploads[uploads_started].file = file;
   strlcpy(uploads[uploads_started].key, path, sizeof(uploads[0].key));
   uploads_started++;
   return true;
}

/* The named upload, or the oldest one still under way. */
static bool upload_finish(const char *key, int ok)
{
   unsigned i;
   for (i = 0; i < uploads_started; i++)
      if (uploads[i].file && (!key || string_is_equal(key, uploads[i].key)))
      {
         RFILE *file = uploads[i].file;
         uploads[i].file = NULL;
         uploads_finished++;
         if (ok < 0)
         {
            task_cloud_sync_fetch_state_t *rec =
               (task_cloud_sync_fetch_state_t*)uploads[i].ud;
            rec->version.refused = true;
         }
         uploads[i].cb(uploads[i].ud, uploads[i].key, ok > 0, file);
         return true;
      }
   return false;
}
bool cloud_sync_free(const char *path, cloud_sync_version_t *version, cloud_sync_complete_handler_t cb,
      void *user_data)
{ (void)path; (void)cb; (void)user_data; transfers++; return false; }
bool cloud_sync_finds(void) { return false; }
int cloud_sync_transfers(void) { return 5; }
bool cloud_sync_list(const char *file, cloud_sync_complete_handler_t cb,
      void *user_data)
{ (void)file; (void)cb; (void)user_data; return false; }
void cloud_sync_poll(cloud_sync_poll_budget_t within, void *budget) { (void)within; (void)budget; }
void cloud_sync_wake_set(uint32_t ident) { (void)ident; }
enum cloud_sync_server cloud_sync_server_status(void) { return CLOUD_SYNC_SERVER_OK; }

/* --- the I/O window: @grant units per run on top of the floor ------- */

static unsigned grant;
static unsigned granted;      /* units handed out in the open run */
static unsigned max_granted;  /* most units any run used */
static unsigned runs;

void task_nbio_slice_open(nbio_budget_t *b)
{
   b->floor = 1;
   granted  = 0;
   runs++;
}

void task_nbio_slice_close(nbio_budget_t *b)
{
   (void)b;
   if (granted > max_granted)
      max_granted = granted;
}

bool task_nbio_slice_within_budget(void *ud, size_t avail, size_t len)
{
   nbio_budget_t *b = (nbio_budget_t*)ud;
   (void)avail; (void)len;
   if (b->floor)
   {
      b->floor = 0;
      granted++;
      return true;
   }
   if (granted < grant + 1)
   {
      granted++;
      return true;
   }
   return false;
}

/* --- the test ----------------------------------------------------------- */

static int fails;

static void check(const char *what, int ok)
{
   printf("  %-62s %s\n", what, ok ? "ok" : "FAIL");
   if (!ok)
      fails++;
}

static char dir[128];

static struct tcs_root *test_roots(const char *saves, const char *states)
{
   struct tcs_root roots[] = { { "saves", NULL }, { "states", NULL } };
   roots[0].path = saves;
   roots[1].path = states;
   return task_cloud_sync_copy_roots(roots, ARRAY_SIZE(roots));
}


static void write_file(const char *path, size_t size, unsigned seed)
{
   FILE   *f = fopen(path, "wb");
   size_t  i;
   for (i = 0; f && i < size; i++)
      fputc((int)((i * 131 + seed * 7 + (i >> 9)) & 0xff), f);
   if (f)
      fclose(f);
}

static char *hash_of(const char *path)
{
   RFILE *f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   char  *h = f ? task_cloud_sync_md5_rfile(f) : NULL;
   if (f)
      filestream_close(f);
   return h;
}

static void list_add(cloud_manifest_t *list, const char *key, const char *path,
      char *hash)
{
   size_t idx = list->size;
   cloud_manifest_append(list, path, key, NULL);
   list->list[idx].hash = hash;
}

static int in_manifest(cloud_manifest_t *list, const char *key)
{
   size_t i;
   for (i = 0; list && i < list->size; i++)
      if (!strcmp(list->list[i].key, key))
         return 1;
   return 0;
}

/* A sync at the diff with @n files of @size bytes, all unchanged on the
 * server since the last sync. Runs the handler until the diff ends and
 * returns the number of runs. */
static unsigned run_diff(unsigned n, size_t size, unsigned grant_units,
      int *hashes_ok)
{
   task_cloud_sync_state_t *st   = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
   retro_task_t            *task = task_init();
   unsigned                 i;

   st->dirlist                 = test_roots(dir, NULL);
   st->server_manifest         = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->local_manifest          = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->current_manifest        = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->updated_server_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->updated_local_manifest  = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   retro_atomic_int_init(&st->waiting, 0);
   retro_atomic_int_init(&st->phase, (int)CLOUD_SYNC_PHASE_DIFF);

   for (i = 0; i < n; i++)
   {
      char key[64], path[256];
      snprintf(key,  sizeof(key),  "saves/f%04u.srm", i);
      snprintf(path, sizeof(path), "%s/f%04u.srm", dir, i);
      write_file(path, size, i);
      list_add(st->server_manifest,  key, NULL, hash_of(path));
      list_add(st->local_manifest,   key, NULL, hash_of(path));
      list_add(st->current_manifest, key, path, NULL);
   }

   task->state   = st;
   task->handler = task_cloud_sync_task_handler;
   grant = grant_units; runs = 0; max_granted = 0; transfers = 0;
   for (i = 0; i < 100000
         && task_cloud_sync_phase_get(st) == CLOUD_SYNC_PHASE_DIFF; i++)
      task_cloud_sync_task_handler(task);

   *hashes_ok = task_cloud_sync_phase_get(st) != CLOUD_SYNC_PHASE_DIFF;
   for (i = 0; i < n; i++)
   {
      const char *a = (const char*)st->current_manifest->list[i].hash;
      const char *b = (const char*)st->server_manifest->list[i].hash;
      if (!a || !b || strcmp(a, b))
         *hashes_ok = 0;
   }
   task_cloud_sync_fold_manifest_adds(st);
   if (     st->updated_server_manifest->size != n
         || st->updated_local_manifest->size  != n)
      *hashes_ok = 0;

   for (i = 0; i < n; i++)
   {
      char path[256];
      snprintf(path, sizeof(path), "%s/f%04u.srm", dir, i);
      unlink(path);
   }
   task_cloud_sync_cleanup(task);
   free(task->title);
   free(task);
   return runs;
}

/* One file on the server only: fetched, then hashed by the task. */
static void fetch_lane(void)
{
   task_cloud_sync_state_t *st   = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
   retro_task_t            *task = task_init();
   char     path[256];
   char    *want;
   unsigned i;
   int      ok_server = 0, ok_local = 0;

   st->dirlist                 = test_roots(dir, NULL);
   st->server_manifest         = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->local_manifest          = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->current_manifest        = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->updated_server_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->updated_local_manifest  = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->destructive             = true;
   strlcpy(st->dir_core_assets, dir, sizeof(st->dir_core_assets));
   retro_atomic_int_init(&st->waiting, 0);
   retro_atomic_int_init(&st->phase, (int)CLOUD_SYNC_PHASE_DIFF);
   retro_atomic_int_init(&fetches_reported, 0);

   /* what the download will hold, hashed beforehand */
   snprintf(path, sizeof(path), "%s/dl.srm", dir);
   fetch_size = 9 * 1024 * 1024;
   write_file(path, fetch_size, 9);
   want = hash_of(path);
   unlink(path);
   list_add(st->server_manifest, "saves/dl.srm", NULL, strdup(want));

   task_cloud_sync_task_setup(task, st, "Cloud Sync in progress");
   grant = 3; runs = 0; max_granted = 0; transfers = 0;
   /* start the fetch and wait for its report */
   for (i = 0; i < 5000 && !task_cloud_sync_waiting_get(st)
         && !retro_atomic_load_acquire_int(&fetches_reported); i++)
      task_cloud_sync_task_handler(task);
   /* Leave completed downloads queued until the fixture is ready. */
   for (i = 0; i < 5000 && !retro_atomic_load_acquire_int(&fetches_reported); i++)
      retro_sleep(1);
   check("fetch: callback returned before processing",
         retro_atomic_load_acquire_int(&fetches_reported) != 0);
   /* the callback has returned: the file is not hashed yet, and one run
    * of the handler hashes only what its grant allows */
   task_cloud_sync_task_handler(task);
   check("download: not hashed by the callback nor in one run",
         task_cloud_sync_waiting_get(st) == 1 && st->downloads == 0);
   for (i = 0; i < 200000 && (task_cloud_sync_phase_get(st) == CLOUD_SYNC_PHASE_DIFF
            || task_cloud_sync_waiting_get(st) > 0); i++)
      task_cloud_sync_task_handler(task);
   check("download: fetched and hashed, nothing in flight",
         task_cloud_sync_waiting_get(st) == 0 && st->downloads == 1);
   check("download: hashed over many runs", runs >= 36 / 4);
   check("download: no run past its grant", max_granted <= 4);
   task_cloud_sync_fold_manifest_adds(st);
   for (i = 0; i < st->updated_server_manifest->size; i++)
      if (!strcmp(st->updated_server_manifest->list[i].key, "saves/dl.srm"))
         ok_server = st->updated_server_manifest->list[i].hash
            && !strcmp((const char*)st->updated_server_manifest->list[i].hash, want);
   for (i = 0; i < st->updated_local_manifest->size; i++)
      if (!strcmp(st->updated_local_manifest->list[i].key, "saves/dl.srm"))
         ok_local = st->updated_local_manifest->list[i].hash
            && !strcmp((const char*)st->updated_local_manifest->list[i].hash, want);
   check("download: its hash in both updated manifests", ok_server && ok_local);
   check("download: matches the server, no manifest upload needed",
         !st->need_manifest_uploaded);
   {
      char  tmp[288];
      char *got = hash_of(path);
      snprintf(tmp, sizeof(tmp), "%s.rafetching", path);
      check("download: lands under its own name, nothing left beside it",
            got && !strcmp(got, want) && access(tmp, F_OK) != 0);
      free(got);
   }

   fetch_size = 0;
   free(want);
   unlink(path);
   task_cloud_sync_cleanup(task);
   free(task->title);
   free(task);
}

/* A leftover aside on the server only: kept there, never fetched. */
static void server_aside_lane(const char *key)
{
   task_cloud_sync_state_t *st   = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
   retro_task_t            *task = task_init();
   char     path[128];
   unsigned i;

   st->dirlist                 = test_roots(dir, NULL);
   st->server_manifest         = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->local_manifest          = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->current_manifest        = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->updated_server_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->updated_local_manifest  = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->destructive             = true;
   strlcpy(st->dir_core_assets, dir, sizeof(st->dir_core_assets));
   retro_atomic_int_init(&st->waiting, 0);
   retro_atomic_int_init(&st->phase, (int)CLOUD_SYNC_PHASE_DIFF);
   list_add(st->server_manifest, key, NULL, strdup("0123456789abcdef"));

   task_cloud_sync_task_setup(task, st, "Cloud Sync in progress");
   grant = 3; transfers = 0; fetch_size = 0;
   for (i = 0; i < 5000 && (task_cloud_sync_phase_get(st) == CLOUD_SYNC_PHASE_DIFF
            || task_cloud_sync_waiting_get(st) > 0); i++)
      task_cloud_sync_task_handler(task);
   task_cloud_sync_fold_manifest_adds(st);
   snprintf(path, sizeof(path), "%s/%s", dir, key + STRLEN_CONST("saves/"));
   check("server aside: not fetched",
         transfers == 0 && st->downloads == 0 && access(path, F_OK) != 0);
   check("server aside: kept in the server manifest",
         in_manifest(st->updated_server_manifest, key));

   unlink(path);
   task_cloud_sync_cleanup(task);
   free(task->title);
   free(task);
}

/* A fetch that is cut off, and one that went on from what that left */
static void partial_lane(void)
{
   static const char hash[] = "0123456789abcdef0123456789abcdef";
   unsigned i, k;
   for (k = 0; k < 3; k++)
   {
      task_cloud_sync_state_t *st   = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
      retro_task_t            *task = task_init();
      task_cloud_sync_fetch_state_t *rec;
      char path[300], part[340];

      snprintf(path, sizeof(path), "%s/p.state", dir);
      pathname_conform_slashes_to_os(path);
      strlcpy(st->server_id, "server-a", sizeof(st->server_id));
      st->dirlist                 = test_roots(dir, NULL);
      st->server_manifest         = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
      st->local_manifest          = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
      st->current_manifest        = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
      st->updated_server_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
      st->updated_local_manifest  = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
      strlcpy(st->dir_core_assets, dir, sizeof(st->dir_core_assets));
      retro_atomic_int_init(&st->waiting, 0);
      retro_atomic_int_init(&st->phase, (int)CLOUD_SYNC_PHASE_DIFF);
      list_add(st->server_manifest, "saves/p.state", NULL, strdup(hash));
      rec = task_cloud_sync_fetch_beside(st, dir, "p.state", st->server_manifest->list);
      strlcpy(part, rec->fetching, sizeof(part));
      free(rec);
      task_cloud_sync_task_setup(task, st, "Cloud Sync in progress");
      grant         = 50;
      transfers     = 0;
      /* a small one is not kept */
      fetch_size    = k == 1 ? 1000 : 300 * 1024;
      fetch_fail    = k < 2;
      fetch_resumes = k == 2;
      fetch_saves   = 0;
      retro_atomic_int_init(&fetches_reported, 0);
      for (i = 0; i < 5000 && (task_cloud_sync_phase_get(st) == CLOUD_SYNC_PHASE_DIFF
               || task_cloud_sync_waiting_get(st) > 0); i++)
      {
         task_cloud_sync_task_handler(task);
         retro_sleep(1);
      }
      for (i = 0; i < 1000 && retro_atomic_load_acquire_int(&fetches_reported)
               < (k < 2 ? 1 : 3); i++)
         retro_sleep(1);
      task_cloud_sync_fold_manifest_adds(st);
      if (k < 2)
      {
         check("partial: named for the hash it is to have, and to be kept",
               fetch_kept && !strcmp(fetch_file, part)
               && string_starts_with(part, path) && string_ends_with(part, ".rafetching"));
         check(k ? "partial: a small one goes" : "partial: what came is left there",
               (path_get_size(part) == (k ? -1 : 150 * 1024)) && st->failures);
         unlink(part);
      }
      else
      {
         char *h = hash_of(path);
         check("partial: one that is not what it is to be is fetched whole",
               fetch_saves == 2 && !fetch_kept && h && strcmp(h, hash));
         check("partial: and then taken for what it is, nothing left beside it",
               path_get_size(part) == -1 && st->downloads == 1
               && in_manifest(st->updated_server_manifest, "saves/p.state"));
         free(h);
         unlink(path);
      }
      fetch_fail = 0;
      fetch_size = 0;
      task_cloud_sync_cleanup(task);
      free(task->title);
      free(task);
   }
}

/* Only another read of the same file can continue a partial. */
static void partial_scope_lane(void)
{
   static const char hash[] = "0123456789abcdef0123456789abcdef";
   task_cloud_sync_state_t *st = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
   task_cloud_sync_fetch_state_t *first, *same, *server, *file, *version, *folder;
   struct cloud_file row = {0};
   char child[160];

   snprintf(child, sizeof(child), "%s/sub", dir);
   row.key  = (char*)"saves/sub/p.state";
   row.hash = (char*)hash;
   strlcpy(st->server_id, "server-a", sizeof(st->server_id));
   first = task_cloud_sync_fetch_beside(st, dir, "sub/p.state", &row);
   same  = task_cloud_sync_fetch_beside(st, dir, "sub/p.state", &row);
   folder = task_cloud_sync_fetch_beside(st, child, "p.state", &row);
   strlcpy(st->server_id, "server-b", sizeof(st->server_id));
   server = task_cloud_sync_fetch_beside(st, dir, "sub/p.state", &row);
   strlcpy(st->server_id, "server-a", sizeof(st->server_id));
   row.key = (char*)"states/sub/p.state";
   file = task_cloud_sync_fetch_beside(st, dir, "sub/p.state", &row);
   row.key = (char*)"saves/sub/p.state";
   row.hash = (char*)"0123456789abcdef0123456789abcdee";
   version = task_cloud_sync_fetch_beside(st, dir, "sub/p.state", &row);
   check("partial: the same file can be resumed on the same server",
         first && same && first->version.keep && same->version.keep
         && !strcmp(first->fetching, same->fetching));
   check("partial: another server cannot resume this download",
         first && server && strcmp(first->fetching, server->fetching));
   check("partial: another server key cannot resume this download",
         first && file && strcmp(first->fetching, file->fetching));
   check("partial: a different sync root cannot resume, even at the same local path",
         first && folder && !strcmp(first->local, folder->local)
         && strcmp(first->fetching, folder->fetching));
   check("partial: a different hash with the same prefix starts from scratch",
         first && version && strcmp(first->fetching, version->fetching));
   free(version);
   free(folder);
   free(file);
   free(server);
   free(same);
   free(first);
   /* One in the user's directory, and one beside it that begins the same */
   {
      const char *home = getenv("HOME");
      char        was[1024];
      strlcpy(was, home ? home : "", sizeof(was));
      sample_fixture_set_home("/x/ann");
      first  = task_cloud_sync_fetch_beside(st, "/x/ann" PATH_DEFAULT_SLASH() "saves", "p.state", &row);
      folder = task_cloud_sync_fetch_beside(st, "/x/annsaves", "p.state", &row);
      sample_fixture_set_home(was);
      check("partial: a directory beside the user's is not one in it",
            first && folder && first->version.keep && folder->version.keep
            && strcmp(strstr(first->fetching, "p.state"), strstr(folder->fetching, "p.state")));
      free(folder);
      free(first);
   }
   free(st);
   rmdir(child);
}

/* A partial is there for a week as long as the server has the file */
static void leftover_lane(void)
{
   static const char *const names[] = {
      NULL,                         /* as the server's */
      "a.state.89abcdef.rafetching",  /* another version */
      "b.state.01234567.rafetching",  /* no such file */
      "a.state.rafetching" };
   static const int days[]  = { 0, 2, 8 };
   static const int left[3] = { 15, 1, 0 };
   unsigned i, k;
   for (k = 0; k < 3; k++)
   {
      int is = 0;
      task_cloud_sync_state_t st;
      task_cloud_sync_fetch_state_t *rec;
      memset(&st, 0, sizeof(st));
      strlcpy(st.server_id, "server-a", sizeof(st.server_id));
      st.server_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
      list_add(st.server_manifest, "saves/a.state", NULL,
            strdup("0123456789abcdef0123456789abcdef"));
      rec = task_cloud_sync_fetch_beside(&st, dir, "a.state", st.server_manifest->list);
      for (i = 0; i < 4; i++)
      {
         char path[300], key[80];
         struct utimbuf t;
         if (names[i])
            snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
         else
            strlcpy(path, rec->fetching, sizeof(path));
         snprintf(key, sizeof(key), "saves/%s", path_basename_nocompression(path));
         write_file(path, 10, 1);
         t.actime = t.modtime = time(NULL) - days[k] * 86400;
         utime(path, &t);
         task_cloud_sync_drop_unfinished(&st, dir, path, key);
         if (access(path, F_OK) == 0)
            is |= 1 << i;
         unlink(path);
      }
      check("leftovers: gone with their age, one of use after a week", is == left[k]);
      free(rec);
      cloud_manifest_free(st.server_manifest);
   }
}

/* A local save the server has a newer copy of; the fetch is under way
 * when @what happens. The local file must come through as it was. */
static void fetch_keep_lane(int live, const char *what_keep, const char *what_rest)
{
   task_cloud_sync_state_t *st   = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
   retro_task_t            *task = task_init();
   char     path[256], tmp[288];
   char    *old, *srv, *got;
   unsigned i;
   int      carried = 0;

   st->dirlist                 = test_roots(dir, NULL);
   st->server_manifest         = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->local_manifest          = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->current_manifest        = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->updated_server_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->updated_local_manifest  = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->destructive             = true;
   strlcpy(st->dir_core_assets, dir, sizeof(st->dir_core_assets));
   retro_atomic_int_init(&st->waiting, 0);
   retro_atomic_int_init(&st->phase, (int)CLOUD_SYNC_PHASE_DIFF);
   retro_atomic_int_init(&fetches_reported, 0);

   /* the server's copy, hashed, then the local one in its place */
   snprintf(path, sizeof(path), "%s/keep.srm", dir);
   snprintf(tmp,  sizeof(tmp),  "%s.rafetching", path);
   fetch_size = 64 * 1024;
   write_file(path, fetch_size, 9);
   srv = hash_of(path);
   write_file(path, 4096, 4);
   old = hash_of(path);
   list_add(st->server_manifest, "saves/keep.srm", NULL, strdup(srv));
   fetch_fail = !live;

   task_cloud_sync_task_setup(task, st, "Cloud Sync in progress");
   grant = 100;
   for (i = 0; i < 5000 && !task_cloud_sync_waiting_get(st)
         && !retro_atomic_load_acquire_int(&fetches_reported); i++)
      task_cloud_sync_task_handler(task);
   /* Leave completed downloads queued until the fixture is ready. */
   for (i = 0; i < 5000 && !retro_atomic_load_acquire_int(&fetches_reported); i++)
      retro_sleep(1);
   check("fetch: callback returned before processing",
         retro_atomic_load_acquire_int(&fetches_reported) != 0);
   /* the download is in, not yet in place: a core takes the file now */
   if (live)
   {
      strlcpy(live_path, path, sizeof(live_path));
      pathname_conform_slashes_to_os(live_path);
   }
   for (i = 0; i < 200000 && (task_cloud_sync_phase_get(st) == CLOUD_SYNC_PHASE_DIFF
            || task_cloud_sync_waiting_get(st) > 0); i++)
      task_cloud_sync_task_handler(task);

   got = hash_of(path);
   check(what_keep, got && !strcmp(got, old) && access(tmp, F_OK) != 0);
   task_cloud_sync_fold_manifest_adds(st);
   for (i = 0; i < st->updated_server_manifest->size; i++)
      if (!strcmp(st->updated_server_manifest->list[i].key, "saves/keep.srm"))
         carried = st->updated_server_manifest->list[i].hash
            && !strcmp((const char*)st->updated_server_manifest->list[i].hash, srv);
   check(what_rest, st->downloads == 0 && carried
         && (live ? !st->failures : st->failures));

   *live_path = '\0';
   fetch_fail = 0;
   fetch_size = 0;
   free(got);
   free(old);
   free(srv);
   unlink(path);
   unlink(tmp);
   task_cloud_sync_cleanup(task);
   free(task->title);
   free(task);
}

static int key_cmp(const void *a, const void *b)
{
   return strcmp(*(const char*const*)a, *(const char*const*)b);
}

/* The keys dir_paths_new() gives for @root under @name, as the manifest
 * build made them before the walk. */
static size_t reference_keys(const char *root, const char *name,
      char **keys, size_t at)
{
   char slash[256], rel[256], alt[256];
   struct dir_listing *l;
   size_t i;
   strlcpy(slash, root, sizeof(slash));
   fill_pathname_slash(slash, sizeof(slash));
   if (!(l = dir_paths_new(slash, NULL, false, true, true, true)))
      return at;
   for (i = 0; i < l->size; i++)
   {
      path_relative_to(rel, l->entries[i].name, slash, sizeof(rel));
      fill_pathname_join_special(alt, name, rel, sizeof(alt));
      pathname_make_slashes_portable(alt);
      if (task_cloud_sync_should_ignore_file(alt))
         continue;
      keys[at++] = strdup(alt);
   }
   dir_listing_free(l);
   return at;
}

static task_cloud_sync_state_t *walk_state(const char *root_a, const char *root_b)
{
   task_cloud_sync_state_t *st = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
   st->dirlist = test_roots(root_a, root_b);
   retro_atomic_int_init(&st->waiting, 0);
   retro_atomic_int_init(&st->phase, (int)CLOUD_SYNC_PHASE_BUILD_CURRENT_MANIFEST);
   return st;
}

static unsigned walk_run(task_cloud_sync_state_t *st, retro_task_t *task)
{
   unsigned i;
   task_cloud_sync_task_setup(task, st, "Cloud Sync in progress");
   runs = 0; max_granted = 0;
   for (i = 0; i < 200000
         && task_cloud_sync_phase_get(st) == CLOUD_SYNC_PHASE_BUILD_CURRENT_MANIFEST; i++)
      task_cloud_sync_task_handler(task);
   return runs;
}

static void walk_lane(void)
{
   char      a[160], b[160], path[288];
   static const char *const made[] = { "walk_saves/core1/sub",
      "walk_saves/core2", "walk_saves/.hidden", "walk_states/x" };
   char    **keys = (char**)calloc(4000, sizeof(char*));
   char    **got  = (char**)calloc(4000, sizeof(char*));
   size_t    nkeys = 0, i;
   unsigned  r, k;
   int       same;
   task_cloud_sync_state_t *st;
   retro_task_t *task;

   snprintf(a, sizeof(a), "%s/walk_saves", dir);
   snprintf(b, sizeof(b), "%s/walk_states", dir);
   for (i = 0; i < sizeof(made) / sizeof(made[0]); i++)
   {
      snprintf(path, sizeof(path), "%s/%s", dir, made[i]);
      if (!path_mkdir(path))
         return;
   }
   for (k = 0; k < 2400; k++)
   {
      const char *sub = (k % 4 == 0) ? "core1" : (k % 4 == 1) ? "core1/sub" : (k % 4 == 2) ? "core2" : "";
      snprintf(path, sizeof(path), "%s/%s%sf%04u.srm", a, sub, *sub ? "/" : "", k);
      write_file(path, 16, k);
   }
   for (k = 0; k < 600; k++)
   {
      snprintf(path, sizeof(path), "%s/x/s%04u.state", b, k);
      write_file(path, 16, k);
   }
   snprintf(path, sizeof(path), "%s/.hidden/h.srm", a);      write_file(path, 4, 1);
   snprintf(path, sizeof(path), "%s/.dot.srm", a);           write_file(path, 4, 1);
   snprintf(path, sizeof(path), "%s/core2/p.srm.rafetching", a); write_file(path, 4, 1);
   snprintf(path, sizeof(path), "%s/core2/p.srm.tmp", a);        write_file(path, 4, 1);
   snprintf(path, sizeof(path), "%s/core2/p.srm.prev", a);       write_file(path, 4, 1);
   snprintf(path, sizeof(path), "%s/core2/p.srm.2.prev", a);     write_file(path, 4, 1);
   snprintf(path, sizeof(path), "%s/core2/p.srm.old", a);        write_file(path, 4, 1);
   snprintf(path, sizeof(path), "%s/core2/p.srm.old2", a);       write_file(path, 4, 1);
   snprintf(path, sizeof(path), "%s/core2/p.srm.old17", a);      write_file(path, 4, 1);
   snprintf(path, sizeof(path), "%s/core2/Game.old.srm", a);     write_file(path, 4, 1);
   snprintf(path, sizeof(path), "%s/core2/x.oldy", a);           write_file(path, 4, 1);
   snprintf(path, sizeof(path), "%s/core2/x.old2a", a);          write_file(path, 4, 1);
   snprintf(path, sizeof(path), "%s/core2/x.old1", a);           write_file(path, 4, 1);
   snprintf(path, sizeof(path), "%s/core2/x.old02", a);          write_file(path, 4, 1);
   snprintf(path, sizeof(path), "%s/core2/notes.old2024", a);    write_file(path, 4, 1);
   snprintf(path, sizeof(path), "%s/.DS_Store", b);          write_file(path, 4, 1);

   nkeys = reference_keys(a, "saves", keys, 0);
   nkeys = reference_keys(b, "states", keys, nkeys);
   qsort(keys, nkeys, sizeof(*keys), key_cmp);

   st   = walk_state(a, b);
   task = task_init();
   grant = 20;
   r = walk_run(st, task);
   check("walk: reaches the diff", task_cloud_sync_phase_get(st) == CLOUD_SYNC_PHASE_DIFF);
   check("walk: spread over runs, not one", r >= (unsigned)(nkeys / 21));
   check("walk: no run past its grant", max_granted <= 21);
   same = st->current_manifest && st->current_manifest->size == nkeys && nkeys >= 3002;
   for (i = 0; same && i < nkeys; i++)
      got[i] = st->current_manifest->list[i].key;
   if (same)
      qsort(got, nkeys, sizeof(*got), key_cmp);
   for (i = 0; same && i < nkeys; i++)
      if (strcmp(got[i], keys[i]))
         same = 0;
   check("walk: the same files dir_paths_new() lists, hidden ones too", same);
   for (i = 0; same && i < nkeys; i++)
      if (     strstr(keys[i], ".rafetching") || strstr(keys[i], ".DS_Store")
            || strstr(keys[i], ".tmp") || strstr(keys[i], ".prev"))
         same = 0;
   check("walk: ignored names left out", same);
#ifdef OLD_ASIDES
   check("walk: .old, .old2 and .old17 left out",
            !in_manifest(st->current_manifest, "saves/core2/p.srm.old")
         && !in_manifest(st->current_manifest, "saves/core2/p.srm.old2")
         && !in_manifest(st->current_manifest, "saves/core2/p.srm.old17"));
#else
   check("walk: .old, .old2 and .old17 synced where no rename makes them",
            in_manifest(st->current_manifest, "saves/core2/p.srm.old")
         && in_manifest(st->current_manifest, "saves/core2/p.srm.old2")
         && in_manifest(st->current_manifest, "saves/core2/p.srm.old17"));
#endif
   check("walk: other names with .old in them synced",
            in_manifest(st->current_manifest, "saves/core2/Game.old.srm")
         && in_manifest(st->current_manifest, "saves/core2/x.oldy")
         && in_manifest(st->current_manifest, "saves/core2/x.old2a")
         && in_manifest(st->current_manifest, "saves/core2/x.old1")
         && in_manifest(st->current_manifest, "saves/core2/x.old02")
         && in_manifest(st->current_manifest, "saves/core2/notes.old2024"));
   task_cloud_sync_cleanup(task);
   free(task->title);
   free(task);

   /* a spent window: one entry per run, and it still ends */
   st   = walk_state(a, NULL);
   task = task_init();
   grant = 0;
   r = walk_run(st, task);
   check("walk: one entry per run with a spent window, and it ends",
         task_cloud_sync_phase_get(st) == CLOUD_SYNC_PHASE_DIFF && max_granted == 1);
   task_cloud_sync_cleanup(task);
   free(task->title);
   free(task);

   /* a root that cannot be read stops the sync */
   snprintf(path, sizeof(path), "%s/no_such_dir", dir);
   st   = walk_state(a, path);
   task = task_init();
   grant = 20;
   walk_run(st, task);
   check("walk: an unreadable root stops the sync",
         task_cloud_sync_phase_get(st) == CLOUD_SYNC_PHASE_END && st->failures);
   task_cloud_sync_cleanup(task);
   free(task->title);
   free(task);

   /* so does one whose listing breaks off */
   st       = walk_state(a, NULL);
   task     = task_init();
   cut_name = ".dot.srm";
   walk_run(st, task);
   check("walk: a root listed part-way stops the sync",
         task_cloud_sync_phase_get(st) == CLOUD_SYNC_PHASE_END && st->failures);
   task_cloud_sync_cleanup(task);
   free(task->title);
   free(task);

   /* a folder in it: what it holds is out of the diff's reach */
   st       = walk_state(a, NULL);
   task     = task_init();
   cut_name = "notes.old2024";
   walk_run(st, task);
   cut_name = NULL;
   check("walk: a folder listed part-way is left alone",
            task_cloud_sync_phase_get(st) == CLOUD_SYNC_PHASE_DIFF
         && st->failures && st->unread->size == 1
         && !strcmp(st->unread->list[0].key, "saves/core2/")
         && !task_cloud_sync_key_in_scope(st, "saves/core2/notes.old2024")
         && task_cloud_sync_key_in_scope(st, "saves/core1/f0000.srm")
         && in_manifest(st->current_manifest, "saves/core1/f0000.srm"));
   task_cloud_sync_cleanup(task);
   free(task->title);
   free(task);

   for (i = 0; i < nkeys; i++)
      free(keys[i]);
   free(keys);
   free(got);
   sample_fixture_remove(a);
   sample_fixture_remove(b);
}

/* What a sync's pusher is told when it is done. */
static unsigned done_calls;
static int      done_failed;
static int      done_had_state;

static void on_sync_done(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   (void)task_data;
   done_calls++;
   done_failed    = err != NULL;
   done_had_state = task->state != NULL && user_data == (void*)&done_calls;
}

/* A whole sync's tail through the real task queue: the diff, the local
 * manifest and the end, then retirement. Run under LeakSanitizer in CI.
 * @ends: whether the driver ends the sync. */
static void queue_run(int ends)
{
   task_cloud_sync_state_t *st   = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
   retro_task_t            *task = task_init();
   char     path[256];
   unsigned i;

   st->dirlist                 = test_roots(dir, NULL);
   st->server_manifest         = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->local_manifest          = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->current_manifest        = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->updated_server_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->updated_local_manifest  = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   strlcpy(st->dir_core_assets, dir, sizeof(st->dir_core_assets));
   retro_atomic_int_init(&st->waiting, 0);
   retro_atomic_int_init(&st->phase, (int)CLOUD_SYNC_PHASE_DIFF);
   st->cb      = on_sync_done;
   st->cb_data = &done_calls;
   snprintf(path, sizeof(path), "%s/q.srm", dir);
   write_file(path, 300 * 1024, 3);
   list_add(st->server_manifest,  "saves/q.srm", NULL, hash_of(path));
   list_add(st->local_manifest,   "saves/q.srm", NULL, hash_of(path));
   list_add(st->current_manifest, "saves/q.srm", path, NULL);

   /* set up as task_push_cloud_sync() sets up every sync */
   task_cloud_sync_task_setup(task, st, "Cloud Sync in progress");
   grant      = 2;
   end_ok     = ends;
   done_calls = 0;

   task_queue_init(false, NULL);
   task_queue_push(task);
   for (i = 0; i < 10000; i++)
      task_queue_check();
   task_queue_deinit();
   end_ok = 0;

   unlink(path);
   snprintf(path, sizeof(path), "%s/manifest.local", dir);
   unlink(path);
   snprintf(path, sizeof(path), "%s/manifest.local.tmp", dir);
   unlink(path);
}

/* Large files, one that the server has already among them, and small ones,
 * all uploads left under way by the server. */
static void large_lane(bool look)
{
   /* L: 1 MiB, new; S: the same, synced already; s: small, new */
   static const char files[] = "LLSssLLsL";
   task_cloud_sync_state_t *st   = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
   retro_task_t            *task = task_init();
   char     path[256], key[32];
   unsigned i;

   st->dirlist                 = test_roots(dir, NULL);
   st->server_manifest         = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->local_manifest          = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->current_manifest        = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->updated_server_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->updated_local_manifest  = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   strlcpy(st->dir_core_assets, dir, sizeof(st->dir_core_assets));
   retro_atomic_int_init(&st->waiting, 0);
   retro_atomic_int_init(&st->phase, (int)CLOUD_SYNC_PHASE_DIFF);
   for (i = 0; i < sizeof(files) - 1; i++)
   {
      size_t size = files[i] == 's' ? 1000 : CS_LARGE_FILE;
      snprintf(key,  sizeof(key),  "saves/l%u.srm", i);
      snprintf(path, sizeof(path), "%s/l%u.srm", dir, i);
      write_file(path, size, i);
      list_add(st->current_manifest, key, path, NULL);
      st->current_manifest->list[i].bytes = size;
      if (files[i] == 'S')
      {
         list_add(st->server_manifest, key, NULL, hash_of(path));
         list_add(st->local_manifest,  key, NULL, hash_of(path));
      }
      else if (look && files[i] == 'L')
         list_add(st->local_manifest, key, NULL, hash_of(path));
   }

   task_cloud_sync_task_setup(task, st, "Cloud Sync in progress");
   grant           = 100;
   transfers       = 0;
   uploads_hold    = 1;
   fetch_missing   = look;
   uploads_started = uploads_finished = 0;
#define LARGE_RUN() for (i = 0; i < 200; i++) task_cloud_sync_task_handler(task)
   LARGE_RUN();
   check("large uploads: two under way, small ones next to them",
         uploads_started == 4 && st->large == 2);
   check("large uploads: the first large file is in flight",
         upload_finish("saves/l0.srm", look ? -1 : 1));
   if (look)
      check("large uploads: a refusal keeps its slot until the lookup settles",
            st->large == 2);
   LARGE_RUN();
   check("large uploads: one through, the next starts",
         uploads_started == 5 && st->large == 2);
   check("large uploads: the second large file is in flight",
         upload_finish("saves/l1.srm", 0));
   LARGE_RUN();
   check("large uploads: one failed, likewise, and what follows it",
         uploads_started == 7 && st->large == 2);
   while (upload_finish(NULL, 1))
      LARGE_RUN();
#undef LARGE_RUN
   check("large uploads: every one is sent, and none left counted",
         uploads_started == 8 && uploads_finished == 8 && !st->large
         && task_cloud_sync_phase_get(st) != CLOUD_SYNC_PHASE_DIFF);
   uploads_hold = 0;
   fetch_missing = false;

   for (i = 0; i < sizeof(files) - 1; i++)
   {
      snprintf(path, sizeof(path), "%s/l%u.srm", dir, i);
      unlink(path);
   }
   snprintf(path, sizeof(path), "%s/manifest.local", dir);
   unlink(path);
   task_cloud_sync_cleanup(task);
   free(task->title);
   free(task);
}

static void queue_lane(void)
{
   queue_run(1);
   check("queue: the sync ran to its end and retired", 1);
   check("queue: a clean sync tells its pusher once, with no error, before its state goes",
         done_calls == 1 && !done_failed && done_had_state);

   queue_run(0);
   check("queue: a sync the driver could not end tells its pusher it failed",
         done_calls == 1 && done_failed);
}

/* A sync whose driver cannot begin: its pusher hears it failed. */
static void begin_lane(void)
{
   task_cloud_sync_state_t *st   = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
   retro_task_t            *task = task_init();
   unsigned i;

   retro_atomic_int_init(&st->waiting, 0);
   retro_atomic_int_init(&st->phase, (int)CLOUD_SYNC_PHASE_BEGIN);
   st->cb      = on_sync_done;
   st->cb_data = &done_calls;
   task_cloud_sync_task_setup(task, st, "Cloud Sync in progress");
   done_calls = 0;

   task_queue_init(false, NULL);
   task_queue_push(task);
   for (i = 0; i < 100; i++)
      task_queue_check();
   task_queue_deinit();
   check("begin: a sync that could not begin tells its pusher it failed",
         done_calls == 1 && done_failed);
}

/* Resolve: Keep Local chosen while an automatic sync runs. It was
 * turned away with a log line and nothing on screen; it runs once that
 * sync is through now, keeping its resolution over a plain Sync Now
 * asked for after it. */
static void followup_lane(void)
{
   static settings_t s;
   unsigned i;

   memset(&s, 0, sizeof(s));
   s.bools.cloud_sync_enable = true;
   strlcpy(s.paths.directory_core_assets, dir,
         sizeof(s.paths.directory_core_assets));
   test_settings     = &s;
   begins            = 0;

   task_queue_init(false, NULL);
   check("follow-up: the automatic sync is pushed",
         task_push_cloud_sync(NULL, NULL));
   task_push_cloud_sync_resolve_keep_local();
   check("follow-up: Sync Now during it is taken, not refused",
         task_push_cloud_sync(NULL, NULL));
   for (i = 0; i < 1000; i++)
      task_queue_check();
   check("follow-up: one more sync runs once the first is through",
         begins == 2);
   check("follow-up: and keeps the resolution asked for before Sync Now",
         begun_mode == 1);
   task_queue_deinit();
   test_settings = NULL;
}

int main(void)
{
   unsigned r;
   int      ok;

   tcs_test_lock();
   if (!sample_fixture_make(dir, sizeof(dir), "cs_pacing"))
      return 2;

   printf("cloudsync_pacing_test\n");

   /* one 9 MiB file: 36 chunks; 3 units per run */
   r = run_diff(1, 9 * 1024 * 1024, 3, &ok);
   check("large file: hash matches a one-shot MD5, manifests complete", ok);
   check("large file: spread over runs, not hashed in one", r >= 36 / 4);
   check("large file: no run past its grant", max_granted <= 4);
   check("large file: nothing transferred", transfers == 0);

   /* 40 small files, 10 units per run */
   r = run_diff(40, 1000, 10, &ok);
   check("small files: hashes match, manifests complete", ok);
   check("small files: several per run", r <= 40 / 3);
   check("small files: no run past its grant", max_granted <= 11);

   /* a window that is always spent: the floor alone carries it */
   r = run_diff(5, 600 * 1024, 0, &ok);
   check("spent window: every run progresses, the diff ends", ok && r < 100000);
   check("spent window: one unit per run", max_granted == 1);

   fetch_lane();
   fetch_keep_lane(1,
         "fetch: a save a core took during the download is left as it was",
         "fetch: ... and the server's copy waits for the next sync");
   fetch_keep_lane(0,
         "fetch: a download cut off part-way leaves the save as it was",
         "fetch: ... and is fetched again next sync");
   partial_lane();
   partial_scope_lane();
   leftover_lane();
   walk_lane();
   server_aside_lane("saves/x.srm.prev");
#ifdef OLD_ASIDES
   server_aside_lane("saves/x.srm.old2");
#endif
   large_lane(false);
   large_lane(true);
   queue_lane();
   begin_lane();
   followup_lane();

   rmdir(dir);
   printf("cloudsync_pacing_test: %s\n", fails ? "FAIL" : "PASS");
   return fails ? 1 : 0;
}
