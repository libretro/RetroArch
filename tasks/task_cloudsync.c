/*  RetroArch - A frontend for libretro.
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <encodings/utf.h>
#include <features/features_cpu.h>
#include <file/file_path.h>
#include <retro_dirent.h>
#include <formats/rjson.h>
#include <formats/rjson_stream.h>
#include <lists/dir_list.h>
#include "task_cloudsync_manifest.h"
#include <lrc_hash.h>
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif
#include <streams/file_stream.h>
#include <inttypes.h>
#include <limits.h>
#include <string/stdstring.h>
#include <time/rtime.h>
#include <retro_atomic.h>
#include <retro_inline.h>
#include <vfs/vfs_implementation.h>

#include "../configuration.h"
#include "../file_path_special.h"
#include "../msg_hash.h"
#include "../network/cloud_sync_driver.h"
#include "../paths.h"
#include "../retroarch.h"
#include "../runloop.h"
#include "../tasks/tasks_internal.h"
#include "../verbosity.h"
#include <compat/strl.h>

#include "task_cloudsync_path.h"

/* Completion callbacks hand manifest entries and downloads to the task
 * thread on lock-free lists where the atomics backend has pointer
 * operations, and under tcs_manifest_lock where it does not.
 * TASK_CLOUDSYNC_FORCE_LOCK takes the locked path on any backend, for
 * the tests that cover it on hosts whose backends all have them. */
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_HAS_PTR) && !defined(TASK_CLOUDSYNC_FORCE_LOCK)
#define TCS_LOCK_FREE 1
#endif

#define CSPFX "[CloudSync] "
#define CS_TITLE      "Cloud Sync in progress"
#define CS_TITLE_LOST "Cloud Sync stopped: the server no longer answers"
/* Watchdog on a parked sync; a finished transfer wakes it. */
#define CS_PARK_USEC 1000000

/* How often a server manifest that another device replaced meanwhile is
 * merged and sent again */
#define CS_MANIFEST_TRIES 3

#define MANIFEST_FILENAME_LOCAL  "manifest.local"
#define MANIFEST_FILENAME_SERVER CLOUD_SYNC_SERVER_MANIFEST

/* What this device has sent and fetched since the local manifest was
 * written, a line a file: its MD5, or CS_JOURNAL_GONE for a delete, a
 * space and its key. A sync that is cut off leaves it, for the next one to
 * know such a file on the server for this device's own, whatever has been
 * played since: it is not another's change. The records below come first,
 * as the notes are of that server and those directories alone. */
#define CS_JOURNAL_FILENAME "cloudsync.journal"
#define CS_JOURNAL_GONE     "-"

/* Rows of the local manifest that are not files. Under CS_RECORD_ROOT and
 * a root's name, the directory it was synced from
 * (task_cloud_sync_dir_id()), and in place of a size when that sync began,
 * with CS_RECORD_DATED for a date. */
#define CS_RECORD      "sync-"
#define CS_RECORD_ROOT CS_RECORD "root/"
/* of one that cannot be told: the same as no other, nor as itself. The
 * journal is read back with no hashes but these and CS_JOURNAL_GONE. */
#define CS_DIR_UNTOLD  CS_JOURNAL_GONE
/* and the server it was synced with (task_cloud_sync_server_id()) */
#define CS_RECORD_SERVER CS_RECORD "server"
/* and under this and its key each directory that was held
 * (task_cloud_sync_check_emptied()), with one of these for a hash: found by
 * a sync that has not ended yet, told of as the last one did, or before */
#define CS_RECORD_HELD   CS_RECORD "held/"
#define CS_HELD_FOUND "found"
#define CS_HELD_NEW   "new"
#define CS_HELD_TOLD  "told"
/* and one that has all its files again, which is not recorded */
#define CS_HELD_BACK  "back"
/* nor is an empty one that the server has nothing of to lose */
#define CS_HELD_AWAY  "away"
/* A build that does not know the records syncs the root as well, and would
 * leave its old date there: it only drops one that is later than its own
 * sync. 18 digits, the most that tcs_parse_stat() takes. */
#define CS_RECORD_DATED ((int64_t)1 << 59)

/* task_cloud_sync_check_emptied(): how many files gone count, of a root and
 * of a directory in it, and how many levels of those are looked at. Below
 * them only one that is empty or held is. */
#define CS_GONE_ROOT  10
#define CS_GONE_DIR   3
#define CS_GONE_DEPTH 3
/* The characters the title has for the directory's key, alone and with a
 * count: a title is one line, and cut at the end of the screen */
#define CS_TITLE_KEY       34
#define CS_TITLE_KEY_COUNT 20

/* MD5 of an empty file */
#define CS_HASH_EMPTY "d41d8cd98f00b204e9800998ecf8427e"

#define CS_FILE_HASH(row) ((row) ? (row)->hash : NULL)
#define CS_FILE_KEY(row) ((row) ? (row)->key : NULL)

enum task_cloud_sync_phase
{
   CLOUD_SYNC_PHASE_BEGIN,
   CLOUD_SYNC_PHASE_FETCH_SERVER_MANIFEST,
   CLOUD_SYNC_PHASE_READ_LOCAL_MANIFEST,
   CLOUD_SYNC_PHASE_BUILD_CURRENT_MANIFEST,
   CLOUD_SYNC_PHASE_FIND_SERVER_FILES,
   CLOUD_SYNC_PHASE_DIFF,
   CLOUD_SYNC_PHASE_UPDATE_MANIFESTS,
   CLOUD_SYNC_PHASE_END
};

/* An MD5 taken a chunk at a time across runs of the handler; see
 * task_cloud_sync_hash_step(). */
typedef struct
{
   MD5_CTX        md5;
   RFILE         *file;  /* NULL when idle */
} tcs_hash_t;

struct tcs_fetch;

struct tcs_root
{
   const char *name;
   const char *path;
   /* From the command line or an override, or used while the drive of the
    * configured one is away: not where the player keeps it */
   bool temporary;
};

/* A directory in task_cloud_sync_check_emptied(), the first @len of @key:
 * the files both the last sync and the server have in it, and how many of
 * those are here */
struct tcs_emptied
{
   const char *key;
   size_t      len;
   size_t      known;
   size_t      left;
   /* CS_HELD_*, where it is recorded as held */
   const char *held;
   /* Some of them are where the walk could not read */
   bool        unread;
   /* The one of task_cloud_sync_walk_empty()'s that it is, and whether files
    * are gone from that very name: the counts take in one whose name differs
    * only in case */
   const char *empty;
   bool        lost;
   /* Files are gone here that the server has deleted as well */
   bool        gone_there;
};

typedef struct
{
   /* Current phase.  Written by the task thread during dispatch AND
    * by driver completion callbacks (other threads) on phase
    * transitions; read by the task thread's poll while transfers are
    * still in flight.  The pre-atomic code wrote it unlocked in the
    * callbacks while the poll read it under the old lock, which was
    * a data race (the lock never covered the write side).  Atomic
    * with release stores / acquire loads via the accessors below. */
   retro_atomic_int_t phase;
   /* In-flight async transfer count.  Written by the task thread when
    * dispatching cloud_sync_* operations and by driver completion
    * callbacks, which a driver is free to invoke from another thread.
    * All accesses go through the task_cloud_sync_waiting_* helpers
    * below; see the comment there for the ordering contract. */
   retro_atomic_int_t waiting;
   /* Set, by the callbacks too, when the server did not answer whether
    * it has a file; see task_cloud_sync_find_server_files(). */
   retro_atomic_int_t find_failed;
   /* A row for the updated manifests, or a part of one, was lost for want
    * of memory: neither is to be written */
   retro_atomic_int_t rows_lost;
   /* Manifest present on the server (may be modified by other clients)*/
   cloud_manifest_t *server_manifest;
   size_t server_idx;
   /* The same, read again before it is replaced: what other devices have
    * changed since. NULL when the server has none. */
   cloud_manifest_t *server_now;
   /* Server entries under a directory this sync does not cover (its
    * toggle is off), counted once when the diff starts, and how many of
    * them the diff has stepped over so far.  Progress leaves both out:
    * they are carried into the updated manifest, not synced. */
   size_t server_out_of_scope;
   size_t server_skipped;
   /* Last-known state to compare agasint.*/
   cloud_manifest_t *local_manifest;
   size_t local_idx;
   cloud_manifest_t *current_manifest;
   unsigned          large;      /* uploads under way of large files */
   /* What hashes its files on a worker, NULL without one */
   struct tcs_ahead *ahead;
   int               ahead_beat; /* the last one seen, */
   retro_time_t      ahead_time; /* and when */
   size_t current_idx;
   cloud_manifest_t *updated_server_manifest;
   /* local manifest is sometimes different due to conflicts */
   cloud_manifest_t *updated_local_manifest;
#if defined(TCS_LOCK_FREE)
   /* Entries on their way into the two lists above; see
    * tcs_manifest_add_t. */
   retro_atomic_ptr_t manifest_adds;
#endif
   /* Hashes taken a chunk at a time between runs: the diff's current
    * file (which owns hash_cur.file) and the download being checked
    * (whose stream is its fetch state's). hash_buf is the read
    * buffer for both, allocated once per sync. */
   tcs_hash_t hash_cur;
   tcs_hash_t hash_fetched;
   uint8_t *hash_buf;
   /* Downloads waiting to be hashed: handed over by the fetch callback,
    * on whatever thread it runs (fetched_in), and taken by the task
    * thread, which works through them in order (fetched). */
#if defined(TCS_LOCK_FREE)
   retro_atomic_ptr_t fetched_in;
#else
   struct tcs_fetch *fetched_in;
#endif
   struct tcs_fetch *fetched;
   /* The walk of the synced directories that builds current_manifest,
    * a few entries per run: the directories open from the root of
    * dirlist[walk_root_idx] down, each with the length of its path in
    * walk_path; walk_bufs holds walk_root, walk_path and two scratch
    * paths, PATH_MAX_LENGTH each. */
   struct tcs_walk_dir *walk;
   size_t walk_depth;
   size_t walk_cap;
   size_t walk_root_idx;
   char *walk_bufs;
   /* The directories the walk could not open, or that lost their files
    * (task_cloud_sync_check_emptied()), as keys ending in a slash. What
    * is under them is left out of the diff. Those that are a conflict have
    * a hash: what was recorded of them, or "". */
   cloud_manifest_t *unread;
   /* The empty ones in the walk that nothing was deleted from since the
    * last sync, and when the local manifest was written */
   cloud_manifest_t *emptied;
   int64_t local_date;
   /* Those held until this sync, or until the one this was asked for
    * during (@followup). A file changed here in one is a conflict,
    * and waits for the next choice: the player was told of missing files,
    * not of this one. */
   cloud_manifest_t *unheld;
   /* What to ask a server without a manifest for, and how far that is
    * (task_cloud_sync_find_server_files()) */
   cloud_manifest_t *find;
   size_t find_idx;
   /* What the server says it has, where its driver can ask: a version
    * for each, never NULL, and its MD5 for a hash where the server names
    * one */
   cloud_manifest_t *listed;
   bool list_asked;
   bool server_unlisted;
   bool server_read_again;
   bool versions_inherited;
   /* The server manifest's version as last read, which is the one the
    * updated manifest replaces */
   cloud_sync_version_t manifest_version;
   /* CS_JOURNAL_FILENAME's lines, and it while they are added to. The task
    * thread's, or a callback's while it waits for the manifest. */
   cloud_manifest_t *journal;
   size_t journal_was;        /* so many are of before, and sorted */
   RFILE *journal_file;
   uint8_t manifest_tries;
   bool need_manifest_uploaded;
   bool failures;
   bool conflicts;
   bool waits;                /* the title says that it does, for the server */
   const char *fatal_error;
   /* Conflict resolution mode: 0=none, 1=keep_local, 2=keep_server */
   int conflict_resolution;
   /* Asked for while the last sync ran, which had yet to tell what it held */
   bool followup;
   uint32_t uploads;
   uint32_t downloads;
   /* The task's, for task_queue_wake() */
   uint32_t ident;
   retro_time_t start_time;
   int64_t      start_date; /* as path_get_mtime() has it */
   /* Captured on the main thread when the task is pushed: the handler
    * runs on the threaded task queue's worker, and a worker takes what
    * it needs as arguments rather than reading the settings mid-sync. */
   bool destructive;
   char dir_core_assets[DIR_MAX_LENGTH];
   /* task_cloud_sync_server_id() */
   char server_id[33];
   /* task_cloud_sync_place_id() */
   char place_id[33];
   /* What is asked for while this sync runs, without a pusher waiting on
    * it - Sync Now, Resolve: Keep Local, Resolve: Keep Server, or a content
    * load's or close's sync - and for which server: 0 for nothing, or the
    * conflict resolution plus one. It runs once this one is through. The
    * frame thread's: every push and this task's callback run there. */
   int  next_sync;
   char next_server_id[33];
   /* The directory map for this sync, built at push. Per task rather
    * than a process-wide cache: a fresh list per sync is a handful of
    * strdups, and it cannot go stale against the sync toggles. */
   struct tcs_root *dirlist;
   /* Whoever pushed the sync, told when it is done. */
   retro_task_callback_t cb;
   void *cb_data;
} task_cloud_sync_state_t;

/* An entry for updated_server_manifest or updated_local_manifest, on
 * its way there.  Fetch/upload/delete completion callbacks can add
 * entries concurrently with each other and with the task thread's
 * dispatch-failure paths, so each pushes a record on a lock-free list
 * and the two manifests stay the task thread's alone: it folds the
 * records in once `waiting` has drained to zero, which is the first
 * time the manifests are read.  A manifest is sorted before it is
 * written, so the order the records arrive in does not matter.
 *
 * A backend with no pointer atomics appends under a lock instead. */
#ifdef HAVE_THREADS
#ifdef TCS_LOCK_FREE
typedef struct tcs_manifest_add
{
   struct tcs_manifest_add *next;
   char *key;     /* a copy, until the manifest has its own */
   char *hash;    /* a copy: the manifest's from here on */
   char *version; /* the same */
   char *was;     /* the same */
   bool server;
} tcs_manifest_add_t;
#else
static slock_t *tcs_manifest_lock = NULL;
#endif
#endif

/* Ordering contract for `waiting`: a completion callback publishes
 * its side effects (phase, failures, need_manifest_uploaded, list
 * appends) *before* dropping the counter with a release/acq_rel
 * operation; the task handler's poll reads the counter with an
 * acquire load, so once it observes the drained count all of those
 * writes are visible to it.  This reproduces the release/acquire
 * chain the old lock provided on the decrement side while also
 * covering the increments that previously raced.  A drop wakes the
 * parked task; the ident is read first, as the task may finish and
 * free @sync_state as soon as it sees the drop. */
static INLINE void task_cloud_sync_waiting_set(
      task_cloud_sync_state_t *sync_state, int v)
{
   uint32_t ident = sync_state->ident;
   retro_atomic_store_release_int(&sync_state->waiting, v);
   if (!v)
      task_queue_wake(ident);
}

static INLINE void task_cloud_sync_waiting_inc(
      task_cloud_sync_state_t *sync_state)
{
   retro_atomic_fetch_add_int(&sync_state->waiting, 1);
}

static INLINE void task_cloud_sync_waiting_dec(
      task_cloud_sync_state_t *sync_state)
{
   uint32_t ident = sync_state->ident;
   retro_atomic_fetch_sub_int(&sync_state->waiting, 1);
   task_queue_wake(ident);
}

static INLINE int task_cloud_sync_waiting_get(
      task_cloud_sync_state_t *sync_state)
{
   return retro_atomic_load_acquire_int(&sync_state->waiting);
}

static INLINE void task_cloud_sync_phase_set(
      task_cloud_sync_state_t *sync_state,
      enum task_cloud_sync_phase phase)
{
   retro_atomic_store_release_int(&sync_state->phase, (int)phase);
}

static INLINE enum task_cloud_sync_phase task_cloud_sync_phase_get(
      task_cloud_sync_state_t *sync_state)
{
   return (enum task_cloud_sync_phase)
         retro_atomic_load_acquire_int(&sync_state->phase);
}

/* Forward declarations for conflict resolution */
static void task_cloud_sync_upload_current_file(task_cloud_sync_state_t *sync_state);
static void task_cloud_sync_fetch_server_file(task_cloud_sync_state_t *sync_state);
static bool task_cloud_sync_is_ruined(task_cloud_sync_state_t *sync_state,
      const struct cloud_file *item);
static void task_cloud_sync_ahead_begin(task_cloud_sync_state_t *sync_state);
static void task_cloud_sync_delete_server_file(task_cloud_sync_state_t *sync_state);
static void task_cloud_sync_follow_delete(task_cloud_sync_state_t *sync_state);
static void task_cloud_sync_server_id(char *s, const settings_t *settings);
/* Defined below task_cloud_sync_write_updated_manifest(), used above it
 * by the server-manifest upload callback. */
static void task_cloud_sync_commit_local_manifest(task_cloud_sync_state_t *sync_state);
static bool task_cloud_sync_write_local_manifest(
      const task_cloud_sync_state_t *sync_state, cloud_manifest_t *manifest);
struct tcs_fetch;
static bool task_cloud_sync_refused(struct tcs_fetch *rec, bool there, const char *hash);
static void task_cloud_sync_see_refused(struct tcs_fetch *rec);
static void task_cloud_sync_send_looked(struct tcs_fetch *rec);
static void task_cloud_sync_delete_cb(void *user_data, const char *path, bool success, RFILE *file);
static void task_cloud_sync_upload_cb(void *user_data, const char *path, bool success, RFILE *file);

static void task_cloud_sync_title(retro_task_t *task, const char *title)
{
   task_free_title(task);
   task_set_title(task, strdup(title));
}

static const char *task_cloud_sync_failed(void)
{
   return cloud_sync_server_status() == CLOUD_SYNC_SERVER_LOST
      ? "Cloud Sync failed: the server cannot be reached"
      : "Cloud Sync failed";
}

static void task_cloud_sync_begin_handler(void *user_data, const char *path, bool success, RFILE *file)
{
   retro_task_t            *task       = (retro_task_t *)user_data;
   task_cloud_sync_state_t *sync_state = NULL;

   if (!task)
      return;

   if (!(sync_state = (task_cloud_sync_state_t *)task->state))
      return;

   if (success)
   {
      RARCH_LOG(CSPFX "Begin succeeded.\n");
      task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_FETCH_SERVER_MANIFEST);
   }
   else
   {
      RARCH_WARN(CSPFX "Begin failed.\n");
      sync_state->failures = true;
      task_cloud_sync_title(task, task_cloud_sync_failed());
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
   }
   task_cloud_sync_waiting_set(sync_state, 0);
}

static bool tcs_object_member_handler(void *ctx, const char *s, size_t len)
{
   cloud_manifest_t      *list = (cloud_manifest_t *)ctx;
   if (!list->size)
      return false;
   /* Any member but these is the hash, as it always was */
   if (string_is_equal(s, "path"))
      list->parsing = CLOUD_MANIFEST_MEMBER_KEY;
   else if (string_is_equal(s, "etag"))
      list->parsing = CLOUD_MANIFEST_MEMBER_VERSION;
   else if (string_is_equal(s, "was"))
      list->parsing = CLOUD_MANIFEST_MEMBER_WAS;
   else if (string_is_equal(s, "stat"))
      list->parsing = CLOUD_MANIFEST_MEMBER_STAT;
   else
      list->parsing = CLOUD_MANIFEST_MEMBER_HASH;
   return true;
}

/* "<bytes>:<mtime>", 18 digits each at most; anything else is none */
static void tcs_parse_stat(struct cloud_file *row, const char *s)
{
   int64_t  n[2];
   unsigned i;
   for (i = 0; i < 2; i++)
   {
      unsigned digits = 0;
      n[i] = 0;
      for (; ISDIGIT((unsigned char)*s) && digits < 19; s++, digits++)
         n[i] = n[i] * 10 + (*s - '0');
      if (!digits || digits > 18 || *s != (i ? '\0' : ':'))
         return;
      s++;
   }
   row->bytes = n[0];
   row->mtime = n[1];
}

static bool tcs_string_handler(void *ctx, const char *s, size_t len)
{
   cloud_manifest_t      *list = (cloud_manifest_t *)ctx;
   struct cloud_file *item;
   char **field;
   char *copy;
   if (!list->size)
      return false;
   if (list->parsing == CLOUD_MANIFEST_MEMBER_STAT)
   {
      tcs_parse_stat(&list->list[list->size - 1], s);
      return true;
   }
   if (!(copy = strdup(s)))
   {
      list->no_memory = true;
      return false;
   }
   item = &list->list[list->size - 1];
   field = list->parsing == CLOUD_MANIFEST_MEMBER_KEY     ? &item->key
         : list->parsing == CLOUD_MANIFEST_MEMBER_VERSION ? &item->version
         : list->parsing == CLOUD_MANIFEST_MEMBER_WAS     ? &item->was
         : &item->hash;
   free(*field);
   *field = copy;
   return true;
}

static bool tcs_start_object_handler(void *ctx)
{
   cloud_manifest_t *list = (cloud_manifest_t *)ctx;
   list->parsing = CLOUD_MANIFEST_MEMBER_HASH;
   if (cloud_manifest_push(list))
      return true;
   list->no_memory = true;
   return false;
}

static bool tcs_end_object_handler(void *ctx)
{
   cloud_manifest_t      *list = (cloud_manifest_t *)ctx;
   struct cloud_file *item;

   if (!list->size)
      return false;

   item = &list->list[list->size - 1];
   if (!CS_FILE_KEY(item))
      cloud_manifest_pop(list);
   return true;
}

/* NULL when it cannot be read; @broken, if not NULL, is whether that is for
 * what is in the file, rather than for want of memory or a failed read */
static cloud_manifest_t *task_cloud_sync_create_manifest(RFILE *file, bool *broken)
{
   cloud_manifest_t    *list         = NULL;
   rjson_t        *json         = NULL;
   enum rjson_type parse_result = RJSON_ERROR;

   if (broken)
      *broken = false;
   if (!(list = (cloud_manifest_t *)calloc(1, sizeof(cloud_manifest_t))))
      return NULL;

   if (!(json = rjson_open_filestream(file)))
   {
      free(list);
      return NULL;
   }

   parse_result = rjson_parse(json, list,
               tcs_object_member_handler,
               tcs_string_handler,
               NULL,
               tcs_start_object_handler,
               tcs_end_object_handler,
               NULL,
               NULL,
               NULL,
               NULL);

   if (parse_result != RJSON_DONE)
   {
      const char *error = rjson_get_error(json);
      RARCH_ERR(CSPFX "Invalid manifest at line %u, column %u: %s\n",
            (unsigned)rjson_get_source_line(json),
            (unsigned)rjson_get_source_column(json),
            list->no_memory ? "out of memory"
            : string_is_empty(error) ? "invalid structure" : error);
      if (broken)
         *broken = !list->no_memory && !filestream_error(file)
            && !string_is_equal(error, "out of memory");
      rjson_free(json);
      cloud_manifest_free(list);
      return NULL;
   }

   rjson_free(json);

   cloud_manifest_sort(list);

   RARCH_LOG(CSPFX "Created manifest with %u files.\n", (unsigned)list->size);

   return list;
}

static void task_cloud_sync_manifest_filename(char *s, size_t len, bool server,
      const char *dir_core_assets)
{
   fill_pathname_join_special(s, dir_core_assets,
         server ? MANIFEST_FILENAME_SERVER : MANIFEST_FILENAME_LOCAL,
         len);
}

static void task_cloud_sync_manifest_handler(void *user_data, const char *path,
      bool success, RFILE *file)
{
   task_cloud_sync_state_t *sync_state = (task_cloud_sync_state_t *)user_data;

   if (!sync_state)
      return;

   if (!success)
   {
      RARCH_WARN(CSPFX "Server manifest fetch failed.\n");
      sync_state->failures = true;
      task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
      task_cloud_sync_waiting_set(sync_state, 0);
      return;
   }

   RARCH_LOG(CSPFX "Server manifest fetch succeeded.\n");
   /* An empty body is no manifest too: rjson rejects empty input,
    * and the drivers now hand back an empty file as an open RFILE. */
   if (file && filestream_get_size(file) == 0)
   {
      filestream_close(file);
      file = NULL;
   }
   /* it is valid for there not to be a server manifest */
   if (file)
   {
      sync_state->server_manifest = task_cloud_sync_create_manifest(file, NULL);
      filestream_close(file);
      if (!sync_state->server_manifest)
      {
         sync_state->failures    = true;
         sync_state->fatal_error = "Invalid server manifest";
         task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
         task_cloud_sync_waiting_set(sync_state, 0);
         return;
      }
   }
   else
      sync_state->server_unlisted = true;
   task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_READ_LOCAL_MANIFEST);
   task_cloud_sync_waiting_set(sync_state, 0);
}

static void task_cloud_sync_fetch_server_manifest(task_cloud_sync_state_t *sync_state)
{
   char        manifest_path[PATH_MAX_LENGTH];

   task_cloud_sync_manifest_filename(manifest_path, sizeof(manifest_path), true,
         sync_state->dir_core_assets);

   task_cloud_sync_waiting_set(sync_state, 1);
   if (!cloud_sync_read(MANIFEST_FILENAME_SERVER, manifest_path,
            &sync_state->manifest_version,
            task_cloud_sync_manifest_handler, sync_state))
   {
      RARCH_WARN(CSPFX "Could not read server manifest.\n");
      task_cloud_sync_waiting_set(sync_state, 0);
      task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
   }
}

/* Its path, to be freed: what notes a file is called from deep down, and
 * the task runs on small stacks */
static char *task_cloud_sync_journal_path(const task_cloud_sync_state_t *sync_state)
{
   size_t len = strlen(sync_state->dir_core_assets) + sizeof(CS_JOURNAL_FILENAME) + 1;
   char  *s   = (char*)malloc(len);
   if (s)
      fill_pathname_join_special(s, sync_state->dir_core_assets,
            CS_JOURNAL_FILENAME, len);
   return s;
}

/* What a sync that did not get to its end has left. False when its share
 * did not say. */
static bool task_cloud_sync_journal_read(task_cloud_sync_state_t *sync_state)
{
   char   *path;
   void   *buf = NULL;
   int64_t len = 0;
   char   *line, *end;
   bool    ok  = true;

   if (sync_state->journal || !(path = task_cloud_sync_journal_path(sync_state)))
      return true;
   if (path_presence_soon(path) && !filestream_read_file(path, &buf, &len))
   {
      buf = NULL;
      ok  = !path_is_share(path);
   }
   free(path);
   if (!buf)
      return ok;
   sync_state->journal = (cloud_manifest_t*)calloc(1, sizeof(*sync_state->journal));
   /* A line without its end was cut off in its name */
   for (line = (char*)buf; sync_state->journal && (end = strchr(line, '\n')); line = end + 1)
   {
      char *key = strchr(line, ' ');
      *end      = '\0';
      if (key && key < end && key[1])
      {
         *key++ = '\0';
         if (string_is_equal(line, CS_JOURNAL_GONE) || strlen(line) == 32)
            cloud_manifest_append(sync_state->journal, NULL, key, line);
      }
   }
   free(buf);
   if (sync_state->journal)
   {
      cloud_manifest_sort(sync_state->journal);
      sync_state->journal_was = sync_state->journal->size;
   }
   return true;
}

/* Whether the server's file at @key with this @hash, or none without, is
 * there of an earlier sync's doing on this device */
static bool task_cloud_sync_journal_has(const task_cloud_sync_state_t *sync_state,
      const char *key, const char *hash)
{
   cloud_manifest_t was;
   size_t           i;
   if (!sync_state->journal || !sync_state->journal_was || !key)
      return false;
   if (string_is_empty(hash))
      hash = CS_JOURNAL_GONE;
   was      = *sync_state->journal;
   was.size = sync_state->journal_was;
   for (     i = cloud_manifest_place(&was, key);
             i < was.size && !strcasecmp(was.list[i].key, key); i++)
      if (string_is_equal(was.list[i].hash, hash))
         return true;
   return false;
}

/* Whole or not at all: should it not fit, the file there has to go on saying
 * what an earlier sync that was cut off did, and where. */
static bool task_cloud_sync_journal_write(
      const task_cloud_sync_state_t *sync_state, const char *path)
{
   const cloud_manifest_t *journal = sync_state->journal;
   char                   *text;
   size_t                  _len    = 0;
   size_t                  cap     = 1;
   size_t                  i;
   int                     pass;
   bool                    ok;

   for (i = 0; i < journal->size; i++)
      cap += strlen(journal->list[i].hash) + strlen(journal->list[i].key) + 2;
   if (!(text = (char*)malloc(cap)))
      return false;
   /* The records first: cut off by a power loss, the notes alone would count
    * anywhere */
   for (pass = 0; pass < 2; pass++)
      for (i = 0; i < journal->size; i++)
         if (string_starts_with(journal->list[i].key, CS_RECORD) == !pass)
            _len += snprintf(text + _len, cap - _len, "%s %s\n",
                  journal->list[i].hash, journal->list[i].key);
   ok = filestream_write_file_atomic(path, text, (int64_t)_len);
   free(text);
   return ok;
}

/* Ahead of what changes the server's file, since that may be done without
 * this device hearing of it; and once a file fetched is in place, since it
 * is not this device's before. */
static void task_cloud_sync_journal_add(task_cloud_sync_state_t *sync_state,
      const char *key, const char *hash)
{
   char *path;
   bool  ok = false;

   if (     !key || strchr(key, '\n')
         || task_cloud_sync_journal_has(sync_state, key, hash))
      return;
   if (string_is_empty(hash))
      hash = CS_JOURNAL_GONE;
   if (     !sync_state->journal
         && !(sync_state->journal = (cloud_manifest_t*)calloc(1, sizeof(*sync_state->journal))))
   {
      RARCH_WARN(CSPFX "Could not note what is done with \"%s\".\n", key);
      return;
   }
   if (!cloud_manifest_append(sync_state->journal, NULL, key, hash))
   {
      RARCH_WARN(CSPFX "Could not note what is done with \"%s\".\n", key);
      return;
   }
   if (sync_state->journal_file)
   {
      ok = filestream_printf(sync_state->journal_file, "%s %s\n", hash, key) >= 0
         && filestream_flush(sync_state->journal_file) == 0;
      /* Can be cut off in that name: the next note writes them all anew */
      if (!ok)
      {
         filestream_close(sync_state->journal_file);
         sync_state->journal_file = NULL;
      }
   }
   /* Written anew: the file can have notes that no longer count */
   else if ((path = task_cloud_sync_journal_path(sync_state)))
   {
      ok = task_cloud_sync_journal_write(sync_state, path);
      if (     ok
            && (sync_state->journal_file = filestream_open(path,
                  RETRO_VFS_FILE_ACCESS_READ_WRITE
                  | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING,
                  RETRO_VFS_FILE_ACCESS_HINT_NONE))
            && filestream_seek(sync_state->journal_file, 0,
                  RETRO_VFS_SEEK_POSITION_END) < 0)
      {
         filestream_close(sync_state->journal_file);
         sync_state->journal_file = NULL;
      }
      free(path);
   }
   if (!ok)
      RARCH_WARN(CSPFX "Could not note what is done with \"%s\".\n", key);
}

/* The local manifest is written: what it has is no longer noted, only the
 * files whose last word is not in it, one whose upload failed say. */
static void task_cloud_sync_journal_settle(task_cloud_sync_state_t *sync_state)
{
   char                   *path;
   const cloud_manifest_t *local = sync_state->updated_local_manifest;
   char                   *text  = NULL;
   size_t                  _len  = 0;
   size_t                  cap   = 1;
   size_t                  i, r;

   if (sync_state->journal_file)
      filestream_close(sync_state->journal_file);
   sync_state->journal_file = NULL;
   if (     !sync_state->journal
         || !(path = task_cloud_sync_journal_path(sync_state)))
      return;
   /* This sync's are among them now */
   cloud_manifest_sort(sync_state->journal);
   sync_state->journal_was = sync_state->journal->size;
   for (i = 0; i < sync_state->journal->size; i++)
      cap += strlen(sync_state->journal->list[i].hash)
           + strlen(sync_state->journal->list[i].key) + 2;
   for (i = 0; i < sync_state->journal->size; i++)
   {
      const struct cloud_file *item = &sync_state->journal->list[i];
      const struct cloud_file *row  = cloud_manifest_find(local, item->key);
      bool                     root = string_starts_with(item->key, CS_RECORD_ROOT);
      /* Where a root is that the manifest does not say: what leaves it out
       * of a sync from elsewhere, see task_cloud_sync_leave_temporary() */
      if (     (root && row)
            || (!root && string_starts_with(item->key, CS_RECORD))
            || (row && task_cloud_sync_journal_has(sync_state, item->key, row->hash)))
         continue;
      if (!text)
      {
         if (!(text = (char*)malloc(cap)))
         {
            free(path);
            return;
         }
         for (r = 0; r < sync_state->journal->size; r++)
            if (string_starts_with(sync_state->journal->list[r].key, CS_RECORD))
               _len += snprintf(text + _len, cap - _len, "%s %s\n",
                     sync_state->journal->list[r].hash, sync_state->journal->list[r].key);
      }
      if (root)
         continue;
      _len        += strlcpy(text + _len, item->hash, cap - _len);
      text[_len++] = ' ';
      _len        += strlcpy(text + _len, item->key, cap - _len);
      text[_len++] = '\n';
   }
   /* Whole or not at all: the one there says no less, should it stay */
   if (!text && path_is_valid(path))
      filestream_delete(path);
   else if (text && !filestream_write_file_atomic(path, text, (int64_t)_len))
      RARCH_WARN(CSPFX "Could not write \"%s\".\n", path);
   free(text);
   free(path);
}

static size_t task_cloud_sync_forget_root(cloud_manifest_t *list,
      const char *root, size_t *sorted);

static void task_cloud_sync_read_local_manifest(task_cloud_sync_state_t *sync_state)
{
   const struct cloud_file *last;
   char manifest_path[PATH_MAX_LENGTH];

   task_cloud_sync_manifest_filename(manifest_path, sizeof(manifest_path), false,
         sync_state->dir_core_assets);

   /* it is valid for there not to be a local manifest, if we have never done a sync before */
   if (path_presence_soon(manifest_path))
   {
      RFILE *rfile = filestream_open(manifest_path,
            RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
      if (!path_get_mtime(manifest_path, &sync_state->local_date))
         sync_state->local_date = 0;
      if (!rfile)
      {
         RARCH_ERR(CSPFX "Could not open local manifest.\n");
         sync_state->failures    = true;
         sync_state->fatal_error = "Cannot read local manifest";
         task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
         return;
      }
      else
      {
         bool broken;
         RARCH_WARN(CSPFX "Opened local manifest.\n");
         sync_state->local_manifest = task_cloud_sync_create_manifest(rfile, &broken);
         filestream_close(rfile);
         /* The local manifest is rewritten in place, so an interrupted
          * write can leave it empty or truncated. Treating that as fatal
          * would block every later sync with no way out from the UI.
          * Drop it and continue as a first sync instead: files that
          * differ between local and server become conflicts rather
          * than being overwritten. */
         if (!sync_state->local_manifest && broken)
         {
            RARCH_WARN(CSPFX "Discarding invalid local manifest.\n");
            filestream_delete(manifest_path);
         }
         /* Not one that may well be read the next time */
         else if (!sync_state->local_manifest)
         {
            sync_state->failures    = true;
            sync_state->fatal_error = "Cannot read local manifest";
            task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
            return;
         }
      }
   }
   if (!task_cloud_sync_journal_read(sync_state))
   {
      sync_state->failures    = true;
      sync_state->fatal_error = "Cannot read local manifest";
      task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
      return;
   }

   /* A sync with another server was cut off since: what it put here is no
    * change to the files of this one */
   last = cloud_manifest_find(sync_state->journal, CS_RECORD_SERVER);
   if (     last && sync_state->local_manifest && *sync_state->server_id
         && !string_is_equal(last->hash, sync_state->server_id))
   {
      task_cloud_sync_forget_root(sync_state->local_manifest, "", NULL);
      /* Where the roots are is still to be known if this one is cut off */
      if (     !sync_state->local_manifest->size
            || !task_cloud_sync_write_local_manifest(sync_state, sync_state->local_manifest))
         filestream_delete(manifest_path);
   }

   task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_BUILD_CURRENT_MANIFEST);
}

/* ".old", or ".old2" to ".old99" (retro_vfs_file_rename_impl) */
static bool task_cloud_sync_is_old_aside(const char *filename)
{
   size_t len    = strlen(filename);
   size_t digits = 0;

   while (digits < len && ISDIGIT((unsigned char)filename[len - 1 - digits]))
      digits++;
   if (digits > 2)
      return false;
   len -= digits;
   if (     (digits == 1 && filename[len] < '2')
         || (digits == 2 && filename[len] < '1'))
      return false;
   return string_ends_with_size(filename, ".old", len, STRLEN_CONST(".old"));
}

/* What a download is named until it is whole */
#define CS_FETCHING_SUFFIX ".rafetching"

/* takes the filename in manifest format, e.g. "config/retroarch.cfg" */
static bool task_cloud_sync_should_ignore_file(const char *filename)
{
   if (string_starts_with(filename, "config/"))
   {
      const char *path = filename + STRLEN_CONST("config/");

      /* need to exclude FILE_PATH_MAIN_CONFIG, those don't get sync'd */
      if (string_is_equal(path, FILE_PATH_MAIN_CONFIG))
         return true;

      /* ignore playlist files */
      if (string_starts_with(path, "content_") && string_ends_with(path, FILE_PATH_LPL_EXTENSION))
         return true;
   }

   if (string_ends_with(filename, "/.DS_Store"))
       return true;

   /* a download still being written, or left by one that never
    * finished (CS_FETCHING_SUFFIX) */
   if (string_ends_with(filename, CS_FETCHING_SUFFIX))
       return true;

   /* what the drivers note of an upload under way: this device's own,
    * wherever the user has that directory */
   if (     string_starts_with(path_basename_nocompression(filename), "cloud_sync_")
         && (   string_ends_with(filename, ".part")
             || string_ends_with(filename, ".upload")))
       return true;

   /* a save, state or disk index still being written, or left by one
    * that never finished (filestream_atomic_temp_name) */
   if (string_ends_with(filename, ".tmp"))
       return true;

   /* the old file an atomic write moved aside, or left by one that
    * never finished (filestream_finish_atomic) */
   if (string_ends_with(filename, ".prev"))
       return true;

   if (     task_cloud_sync_is_old_aside(filename)
         && retro_vfs_rename_leaves_aside_impl())
       return true;

   return false;
}

/* A directory open in the walk, and the length of its path. */
struct tcs_walk_dir
{
   struct RDIR *dir;
   size_t       len;
   bool         any;    /* there is something in it */
};

#define CS_WALK_ROOT(s) ((s)->walk_bufs)
#define CS_WALK_PATH(s) ((s)->walk_bufs + PATH_MAX_LENGTH)
#define CS_WALK_REL(s)  ((s)->walk_bufs + 2 * PATH_MAX_LENGTH)
#define CS_WALK_ALT(s)  ((s)->walk_bufs + 3 * PATH_MAX_LENGTH)

static void task_cloud_sync_walk_free(task_cloud_sync_state_t *sync_state)
{
   while (sync_state->walk_depth)
      retro_closedir(sync_state->walk[--sync_state->walk_depth].dir);
   free(sync_state->walk);
   free(sync_state->walk_bufs);
   sync_state->walk      = NULL;
   sync_state->walk_cap  = 0;
   sync_state->walk_bufs = NULL;
}

/* Opens CS_WALK_PATH(sync_state), @len long, as the next level down. */
static bool task_cloud_sync_walk_push(task_cloud_sync_state_t *sync_state,
      size_t len)
{
   struct RDIR *dir;
   if (sync_state->walk_depth == sync_state->walk_cap)
   {
      size_t cap = sync_state->walk_cap ? sync_state->walk_cap * 2 : 8;
      struct tcs_walk_dir *walk = (struct tcs_walk_dir*)realloc(
            sync_state->walk, cap * sizeof(*walk));
      if (!walk)
         return false;
      sync_state->walk     = walk;
      sync_state->walk_cap = cap;
   }
   if (!(dir = retro_opendir_include_hidden(CS_WALK_PATH(sync_state), true)))
      return false;
   if (retro_dirent_error(dir))
   {
      retro_closedir(dir);
      return false;
   }
   sync_state->walk[sync_state->walk_depth].dir = dir;
   sync_state->walk[sync_state->walk_depth].len = len;
   sync_state->walk[sync_state->walk_depth].any = false;
   sync_state->walk_depth++;
   return true;
}

/* CS_WALK_ALT(sync_state): the key of CS_WALK_PATH(sync_state) */
static void task_cloud_sync_walk_key(task_cloud_sync_state_t *sync_state)
{
   path_relative_to(CS_WALK_REL(sync_state), CS_WALK_PATH(sync_state),
         CS_WALK_ROOT(sync_state), PATH_MAX_LENGTH);
   fill_pathname_join_special(CS_WALK_ALT(sync_state),
         sync_state->dirlist[sync_state->walk_root_idx].name,
         CS_WALK_REL(sync_state), PATH_MAX_LENGTH);
}

/* Notes the directory at CS_WALK_PATH(sync_state) in unread: what is in
 * it is left alone on both sides. False when it could not be noted. */
static bool task_cloud_sync_walk_unread(task_cloud_sync_state_t *sync_state)
{
   RARCH_ERR(CSPFX "Could not read \"%s\", leaving what is in it alone.\n",
         CS_WALK_PATH(sync_state));
   sync_state->failures = true;
   task_cloud_sync_walk_key(sync_state);
   pathname_make_slashes_portable(CS_WALK_ALT(sync_state));
   return strlcat(CS_WALK_ALT(sync_state), "/", PATH_MAX_LENGTH)
            < PATH_MAX_LENGTH
         && cloud_manifest_append(sync_state->unread, NULL,
               CS_WALK_ALT(sync_state), NULL);
}

/* When the root of the walk was last synced, 0 if not known. The local
 * manifest is also written by a sync that is cut off later, and by one that
 * leaves this root out: its own date is only for one without the record's. */
static int64_t task_cloud_sync_last_date(const task_cloud_sync_state_t *sync_state)
{
   char                     key[48];
   const struct cloud_file *row;
   size_t                   _len = strlcpy_lit(key, CS_RECORD_ROOT, sizeof(key));
   strlcpy(key + _len, sync_state->dirlist[sync_state->walk_root_idx].name,
         sizeof(key) - _len);
   row = cloud_manifest_find(sync_state->local_manifest, key);
   return row && row->mtime == CS_RECORD_DATED ? row->bytes : sync_state->local_date;
}

/* The directory at CS_WALK_PATH(sync_state) has nothing in it. Deleting a
 * file dates its directory: one that is older than the last sync did not
 * lose its files since, and is what is left where a drive was mounted.
 * False when it could not be noted. */
static bool task_cloud_sync_walk_empty(task_cloud_sync_state_t *sync_state)
{
   int64_t date;
   int64_t last = task_cloud_sync_last_date(sync_state);
   if (     !last
         || !path_get_mtime(CS_WALK_PATH(sync_state), &date)
         || date >= last)
      return true;
   task_cloud_sync_walk_key(sync_state);
   pathname_make_slashes_portable(CS_WALK_ALT(sync_state));
   /* A root's may have its slash */
   return (  string_ends_with(CS_WALK_ALT(sync_state), "/")
          || strlcat(CS_WALK_ALT(sync_state), "/", PATH_MAX_LENGTH)
            < PATH_MAX_LENGTH)
         && cloud_manifest_append(sync_state->emptied, NULL,
               CS_WALK_ALT(sync_state), NULL);
}

/* cloud_manifest_find() takes names that differ in case for one */
static const struct cloud_file *task_cloud_sync_same_name(
      const cloud_manifest_t *list, const char *key)
{
   const struct cloud_file *row = list ? cloud_manifest_find(list, key) : NULL;
   return row && string_is_equal(row->key, key) ? row : NULL;
}

/* <file>.<tag>.rafetching: only the same server, root, key and version's
 * bytes can go on with the download. */
#define CS_PARTIAL_DIGITS 32
static void task_cloud_sync_dir_id(char *s, const char *path);
static void task_cloud_sync_md5_hex(char *hash, MD5_CTX *md5);

static bool task_cloud_sync_partial_tag(char *tag,
      const task_cloud_sync_state_t *sync_state, const char *dir,
      const struct cloud_file *row)
{
   char root[33];
   MD5_CTX md5;
   if (     !*sync_state->server_id || !row || !row->hash
         || strlen(row->hash) != 32
         || strspn(row->hash, "0123456789abcdef") != 32)
      return false;
   task_cloud_sync_dir_id(root, dir);
   if (string_is_equal(root, CS_DIR_UNTOLD))
      return false;
   MD5_Init(&md5);
   MD5_Update(&md5, sync_state->server_id,
         (unsigned long)strlen(sync_state->server_id) + 1);
   MD5_Update(&md5, root, sizeof(root));
   MD5_Update(&md5, row->hash, 32);
   MD5_Update(&md5, row->key, (unsigned long)strlen(row->key));
   task_cloud_sync_md5_hex(tag, &md5);
   return true;
}

static bool task_cloud_sync_is_partial(const char *path)
{
   size_t i, len = strlen(path);
   size_t suffix = STRLEN_CONST(CS_FETCHING_SUFFIX) + CS_PARTIAL_DIGITS + 1;
   if (len <= suffix || path[len - suffix] != '.')
      return false;
   for (i = len - suffix + 1; i < len - STRLEN_CONST(CS_FETCHING_SUFFIX); i++)
      if (!IS_XDIGIT((unsigned char)path[i]))
         return false;
   return true;
}

/* A download that a sync was cut off in, RetroArch closed say, which the
 * next one need not fetch again: @path, if it is one. One still written
 * to is another RetroArch's. */
#define CS_UNFINISHED_AGE  (60 * 60)
/* What there is of a large one is gone on with, for a week */
#define CS_PARTIAL_AGE     (7 * 24 * 60 * 60)
#define CS_PARTIAL_MIN     (64 * 1024)
static void task_cloud_sync_drop_unfinished(
      const task_cloud_sync_state_t *sync_state, const char *dir,
      const char *path, char *key)
{
   int64_t written;
   int64_t age = CS_UNFINISHED_AGE;
   if (task_cloud_sync_is_partial(key))
   {
      /* and for as long as it is what the server has */
      size_t i = strlen(key) - STRLEN_CONST(CS_FETCHING_SUFFIX) - CS_PARTIAL_DIGITS;
      const struct cloud_file *row;
      char tag[CS_PARTIAL_DIGITS + 1];
      key[i - 1] = '\0';
      row        = task_cloud_sync_same_name(sync_state->server_manifest, key);
      key[i - 1] = '.';
      if (     task_cloud_sync_partial_tag(tag, sync_state, dir, row)
            && !strncmp(tag, key + i, CS_PARTIAL_DIGITS))
         age = CS_PARTIAL_AGE;
   }
   if (     string_ends_with(path, CS_FETCHING_SUFFIX)
         && path_get_mtime(path, &written)
         && written < (int64_t)time(NULL) - age
         && filestream_delete(path) == 0)
      RARCH_LOG(CSPFX "Removed what was left of a download, \"%s\".\n", path);
}

/* The last file added to the walk, at @dir's entry: one of the size and
 * date that it was last synced with has the hash that it had then, and is
 * not read. A link to a file or a directory that is not there is left
 * alone, with what was in it. False when that could not be noted. */
static bool task_cloud_sync_walk_known(task_cloud_sync_state_t *sync_state,
      struct RDIR *dir)
{
   cloud_manifest_t        *current = sync_state->current_manifest;
   struct cloud_file       *row     = &current->list[current->size - 1];
   const struct cloud_file *known   = task_cloud_sync_same_name(
         sync_state->local_manifest, row->key);
   int64_t                  bytes   = -1;
   int64_t                  mtime   = 0;
   bool                     there   = retro_dirent_stat(dir, &bytes, &mtime);

   if (!there)
   {
      /* Nor does it say so where it has no dates */
      if (path_get_size(row->path) >= 0)
         return true;
      return cloud_manifest_append(sync_state->unread, NULL, row->key, NULL)
         && task_cloud_sync_walk_unread(sync_state);
   }
#ifdef _WIN32
   /* The entry of a link has the link's date, and no size, and that of
    * a file with more than one name may be out of date */
   if (     path_get_size(row->path) != bytes
         || !path_get_mtime(row->path, &mtime))
      return true;
#endif
   if (bytes < 0 || mtime <= 0)
      return true;
   row->bytes = bytes;
   row->mtime = mtime;
   if (     known && known->mtime == mtime && known->bytes == bytes
         && !string_is_empty(known->hash))
      row->hash = strdup(known->hash);
   return true;
}

/* One entry of the walk: the next name in the deepest open directory,
 * which adds a file to current_manifest or opens a subdirectory, or
 * the end of that directory. Lists what dir_list_new() lists for the
 * root, recursively, hidden entries included and directories left
 * out; a subdirectory that cannot be opened, or read to its end, is
 * noted in unread. False when an entry could not be, or the root's
 * listing broke off: a file missing from current_manifest is one the
 * diff takes for deleted. */
static bool task_cloud_sync_walk_step(task_cloud_sync_state_t *sync_state)
{
   struct tcs_walk_dir *top  = &sync_state->walk[sync_state->walk_depth - 1];
   char                *path = CS_WALK_PATH(sync_state);
   const char          *name;
   size_t               len;
   bool                 is_dir;

   if (!retro_readdir(top->dir))
   {
      bool cut = retro_dirent_error(top->dir);
      retro_closedir(top->dir);
      sync_state->walk_depth--;
      if (!cut && top->any)
         return true;
      if (cut && !sync_state->walk_depth)
         return false;
      path[top->len] = '\0';
      if (!cut)
         return task_cloud_sync_walk_empty(sync_state);
      return task_cloud_sync_walk_unread(sync_state);
   }
   name = retro_dirent_get_name(top->dir);
   if (     (name[0] == '.' || name[0] == '$')
         && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0')))
      return true;

   top->any = true;
   len      = top->len;
   if (len && path[len - 1] != '/' && path[len - 1] != '\\')
      path[len++] = '/';
   len += strlcpy(path + len, name, PATH_MAX_LENGTH - len);
   if (len >= PATH_MAX_LENGTH)
      return true;

   is_dir = retro_dirent_is_dir(top->dir, NULL);
#if TARGET_OS_IPHONE || TARGET_OS_OSX
   /* listed as a file, as dir_list_new() lists it */
   if (is_dir && len >= 10 && !memcmp(path + len - 10, ".framework", 10))
      is_dir = false;
#endif
   if (is_dir)
   {
      if (task_cloud_sync_walk_push(sync_state, len))
         return true;
      return task_cloud_sync_walk_unread(sync_state);
   }

   task_cloud_sync_walk_key(sync_state);

   /* The "alt" refers to the relative path of whatever we're syncing relative to the retroarch folder
    * whereas the full_path is the absolute disk path of the file. When building the manifest, adhere
    * to a portable standard, but use that as the portable representation of paths. While the actual
    * "manifest" is comprised of full, local-style paths associated with "alt"s which are portable. */
   pathname_make_slashes_portable(CS_WALK_ALT(sync_state));
   if (task_cloud_sync_should_ignore_file(CS_WALK_ALT(sync_state)))
   {
      task_cloud_sync_drop_unfinished(sync_state,
            sync_state->dirlist[sync_state->walk_root_idx].path,
            path, CS_WALK_ALT(sync_state));
      return true;
   }
   if (!cloud_manifest_append(sync_state->current_manifest, path,
         CS_WALK_ALT(sync_state), NULL))
      return false;
   return task_cloud_sync_walk_known(sync_state, top->dir);
}

/* Root names are literals; paths must survive changes to the main-thread
 * settings. Store the enabled rows, a sentinel and their paths together. */
static struct tcs_root *task_cloud_sync_copy_roots(
      const struct tcs_root *roots, size_t count)
{
   size_t i, n = 0, bytes = sizeof(struct tcs_root);
   struct tcs_root *map;
   char *out;
   for (i = 0; i < count; i++)
   {
      size_t len;
      /* "" is a directory that is not set, and not one to sync */
      if (string_is_empty(roots[i].path))
         continue;
      len = strlen(roots[i].path) + 1;
      if (len > SIZE_MAX - sizeof(*map) ||
            bytes > SIZE_MAX - sizeof(*map) - len)
         return NULL;
      bytes += sizeof(*map) + len;
      n++;
   }
   if (!(map = (struct tcs_root*)malloc(bytes)))
      return NULL;
   out = (char*)(map + n + 1);
   n = 0;
   for (i = 0; i < count; i++)
   {
      size_t len;
      if (string_is_empty(roots[i].path))
         continue;
      len = strlen(roots[i].path) + 1;
      memcpy(out, roots[i].path, len);
      map[n].name = roots[i].name;
      map[n].path = out;
      map[n].temporary = roots[i].temporary;
      n++;
      out += len;
   }
   map[n].name = NULL;
   map[n].path = NULL;
   return map;
}

static struct tcs_root *task_cloud_sync_directory_map_new(settings_t *settings)
{
   char dir[DIR_MAX_LENGTH];
   bool active = (runloop_get_flags() & RUNLOOP_FLAG_OVERRIDES_ACTIVE) != 0;
   bool saves_away, states_away;
   struct tcs_root roots[] = {
      { "config", NULL, false }, { "saves", NULL, false },
      { "states", NULL, false }, { "thumbnails", NULL, false },
      { "system", NULL, false }
   };
   config_dirs_away_get(&saves_away, &states_away);
   roots[1].temporary = active || saves_away
         || retroarch_override_setting_is_set(
            RARCH_OVERRIDE_SETTING_SAVE_PATH, NULL);
   roots[2].temporary = active || states_away
         || retroarch_override_setting_is_set(
            RARCH_OVERRIDE_SETTING_STATE_PATH, NULL);
   roots[3].temporary = active;
   roots[4].temporary = active;
   if (settings->bools.cloud_sync_sync_configs)
   {
      fill_pathname_application_special(dir, sizeof(dir),
            APPLICATION_SPECIAL_DIRECTORY_CONFIG);
      roots[0].path = dir;
   }
   if (settings->bools.cloud_sync_sync_save_files &&
         !(roots[1].path = dir_get_ptr(RARCH_DIR_SAVEFILE)))
      return NULL;
   if (settings->bools.cloud_sync_sync_save_states &&
         !(roots[2].path = dir_get_ptr(RARCH_DIR_SAVESTATE)))
      return NULL;
   if (settings->bools.cloud_sync_sync_thumbs)
      roots[3].path = settings->paths.directory_thumbnails;
   if (settings->bools.cloud_sync_sync_system)
      roots[4].path = settings->paths.directory_system;
   return task_cloud_sync_copy_roots(roots, ARRAY_SIZE(roots));
}

/* False when @key lies under one of the first @count of @unread, or is
 * one of its files */
static bool task_cloud_sync_key_read(const cloud_manifest_t *unread,
      size_t count, const char *key)
{
   size_t i;
   for (i = 0; i < count; i++)
   {
      /* A directory ends in a slash; the rest are files */
      const char *left = unread->list[i].key;
      size_t      len  = strlen(left);
      if (     string_starts_with_case_insensitive(key, left)
            && (key[len] == '\0' || (len && left[len - 1] == '/')))
         return false;
   }
   return true;
}

/* True when @key lies under a directory held until this sync */
static bool task_cloud_sync_was_held(const task_cloud_sync_state_t *sync_state,
      const char *key)
{
   return !task_cloud_sync_key_read(sync_state->unheld, sync_state->unheld->size, key);
}

/* True when @key lies under one of the directories this sync covers, and
 * not under one of those it could not read, nor is a file in use. */
static bool task_cloud_sync_key_in_scope(
      const task_cloud_sync_state_t *sync_state, const char *key)
{
   size_t i;
   const struct tcs_root *dirlist = sync_state->dirlist;
   if (     sync_state->unread
         && !task_cloud_sync_key_read(sync_state->unread, sync_state->unread->size, key))
      return false;
   for (i = 0; dirlist[i].name; i++)
      if (string_starts_with(key, dirlist[i].name))
         return true;
   return false;
}

static size_t task_cloud_sync_count_out_of_scope(
      const task_cloud_sync_state_t *sync_state)
{
   const cloud_manifest_t        *server  = sync_state->server_manifest;
   size_t                    count   = 0;
   size_t                    i;

   if (!sync_state->dirlist || !server)
      return 0;

   for (i = 0; i < server->size; i++)
      if (!task_cloud_sync_key_in_scope(sync_state,
               CS_FILE_KEY(&server->list[i])))
         count++;

   return count;
}

/* The entries of @root taken out of @list, and how many: all for "" but
 * where the roots are, which holds with any server. @sorted, if not NULL,
 * is the sorted prefix length to adjust with it */
static size_t task_cloud_sync_forget_root(cloud_manifest_t *list,
      const char *root, size_t *sorted)
{
   size_t i, n = 0;
   size_t was  = sorted ? *sorted : 0;
   if (!list)
      return 0;
   for (i = 0; i < list->size; i++)
   {
      struct cloud_file row = list->list[i];
      if (     row.key && string_starts_with_case_insensitive(row.key, root)
            && (*root || !string_starts_with(row.key, CS_RECORD_ROOT)))
      {
         if (i < was)
            (*sorted)--;
         free(row.path);
         free(row.key);
         free(row.hash);
         free(row.version);
         free(row.was);
      }
      else
         list->list[n++] = row;
   }
   i         -= n;
   list->size = n;
   return i;
}

/* @path without its trailing slashes, in the directory that @in stands for
 * if not NULL, hashed into @s (33 bytes) */
static void task_cloud_sync_path_id(char *s, const char *in, const char *path)
{
   MD5_CTX md5;
   size_t  len   = strlen(path);
   size_t  least = in ? 0 : 1;

   while (len > least && PATH_CHAR_IS_SLASH(path[len - 1]))
      len--;
   MD5_Init(&md5);
   /* With its terminator, which no path has */
   if (in)
      MD5_Update(&md5, in, (unsigned long)strlen(in) + 1);
   MD5_Update(&md5, path, (unsigned long)len);
   task_cloud_sync_md5_hex(s, &md5);
}

/* As an earlier version recorded @path: the same for /home/ann/saves and
 * /home/annsaves, with /home/ann the user's directory */
static void task_cloud_sync_dir_id_was(char *s, const char *path)
{
   char dir[DIR_MAX_LENGTH];
   fill_pathname_abbreviate_special(dir, path, sizeof(dir));
   task_cloud_sync_path_id(s, NULL, dir);
}

/* The directory at @path, hashed into @s (33 bytes), as its name need not
 * be text a manifest can hold. One inside the app's directory or the
 * user's is told by its place there: moving all of that is no change.
 * CS_DIR_UNTOLD where it cannot be told. */
static void task_cloud_sync_dir_id(char *s, const char *path)
{
#if !defined(RARCH_CONSOLE) && defined(RARCH_INTERNAL)
   char   full[DIR_MAX_LENGTH];
   char   dir[DIR_MAX_LENGTH];
   size_t len;

   if (!path_is_absolute(path))
   {
      /* One that fills it was cut */
      if (     strlcpy(full, path, sizeof(full)) >= sizeof(full)
            || !path_resolve_realpath(full, sizeof(full), false)
            || strlen(full) + 1 >= sizeof(full))
      {
         strlcpy_lit(s, CS_DIR_UNTOLD, 33);
         return;
      }
      path = full;
   }
   fill_pathname_abbreviate_special(dir, path, sizeof(dir));
   if (*dir == ':')
      path = dir;
   else if (*dir == '~')
   {
      len = fill_pathname_home_dir(dir, sizeof(dir));
      while (len && PATH_CHAR_IS_SLASH(dir[len - 1]))
         len--;
      if (!path[len] || PATH_CHAR_IS_SLASH(path[len]))
      {
         task_cloud_sync_path_id(s, "~", path + len);
         return;
      }
   }
#endif
   task_cloud_sync_path_id(s, NULL, path);
}

/* Leaves out the roots that this run or this game has elsewhere, or that
 * are elsewhere until their drive is back, as if they were switched off:
 * what the last sync recorded is where the player keeps them, and the whole
 * library has no business in the other directory. With nothing recorded, or
 * what may be this directory or another, it is synced as for the first
 * time. The notes of a sync that was cut off leave out a root as well, but
 * say nothing of the files in the manifest. */
static void task_cloud_sync_leave_temporary(task_cloud_sync_state_t *sync_state)
{
   struct tcs_root *root = sync_state->dirlist;
   while (root && root->name)
   {
      char                     key[48], id[33], was[33];
      struct tcs_root         *next = root;
      const struct cloud_file *known, *row;
      size_t                   _len = strlcpy_lit(key, CS_RECORD_ROOT, sizeof(key));
      if (!root->temporary)
      {
         root++;
         continue;
      }
      strlcpy(key + _len, root->name, sizeof(key) - _len);
      known = cloud_manifest_find(sync_state->local_manifest, key);
      row   = known ? known : cloud_manifest_find(sync_state->journal, key);
      task_cloud_sync_dir_id(id, root->path);
      task_cloud_sync_dir_id_was(was, root->path);
      if (     row && !string_is_equal(row->hash, id)
            && !string_is_equal(row->hash, was))
      {
         RARCH_WARN(CSPFX "\"%s\" is in \"%s\" for now, not syncing it.\n",
               root->name, root->path);
         do
            next[0] = next[1];
         while ((next++)->name);
         continue;
      }
      if (!known)
      {
         _len  = strlcpy_lit(key, CS_RECORD_HELD, sizeof(key));
         _len += strlcpy(key + _len, root->name, sizeof(key) - _len);
         strlcpy_lit(key + _len, "/", sizeof(key) - _len);
         task_cloud_sync_forget_root(sync_state->local_manifest,
               key + STRLEN_CONST(CS_RECORD_HELD), NULL);
         task_cloud_sync_forget_root(sync_state->local_manifest, key, NULL);
      }
      root++;
   }
}

/* A root that is another directory than at the last sync has nothing to
 * do with what that one left. Its files leave the local manifest and are
 * synced as for the first time: sent, fetched or a conflict, and never
 * deleted. So does every file where the server is another. The notes in the
 * journal go the same way: a file they name on the server is not what this
 * directory's was made from, or not on this server. A @list without any
 * record is an older version's, and says nothing about it. With roots
 * recorded and no server, that could have been any; and with a server and
 * no root, as a sync that left out its only one has it, so could those. */
static void task_cloud_sync_check_moved(
      task_cloud_sync_state_t *sync_state, cloud_manifest_t *list)
{
   const struct cloud_file *server = cloud_manifest_find(list, CS_RECORD_SERVER);
   const struct tcs_root   *root;
   size_t                  *sorted = list == sync_state->journal
      ? &sync_state->journal_was : NULL;
   size_t                   i      = 0;
   bool                     known  = server != NULL;
   bool                     placed;

   while (     list && i < list->size
            && !string_starts_with(list->list[i].key, CS_RECORD_ROOT))
      i++;
   placed = list && i < list->size;

   if (     (server || placed) && *sync_state->server_id
         && !(server && string_is_equal(server->hash, sync_state->server_id)))
   {
      /* A sync that was cut off can have left nothing but the roots */
      if (!task_cloud_sync_forget_root(list, "", sorted))
         return;
      if (known)
         RARCH_WARN(CSPFX "Another server than at the last sync, syncing as for the first time.\n");
      else
         RARCH_WARN(CSPFX "The last sync did not record its server, syncing as for the first time.\n");
   }
   if (!placed && !known)
      return;

   for (root = sync_state->dirlist; root && root->name; root++)
   {
      char                     key[48], id[33];
      size_t                   _len = strlcpy_lit(key, CS_RECORD_ROOT, sizeof(key));
      const struct cloud_file *row;
      strlcpy(key + _len, root->name, sizeof(key) - _len);
      row = cloud_manifest_find(list, key);
      task_cloud_sync_dir_id(id, root->path);
      if (     row && !string_is_equal(id, CS_DIR_UNTOLD)
            && string_is_equal(row->hash, id))
         continue;
      _len  = strlcpy_lit(key, CS_RECORD_HELD, sizeof(key));
      _len += strlcpy(key + _len, root->name, sizeof(key) - _len);
      strlcpy_lit(key + _len, "/", sizeof(key) - _len);
      task_cloud_sync_forget_root(list, key, sorted);
      if (task_cloud_sync_forget_root(list,
               key + STRLEN_CONST(CS_RECORD_HELD), sorted))
         RARCH_WARN(CSPFX "\"%s\" was not synced from \"%s\" before, syncing it as for the first time.\n",
               root->name, root->path);
   }
}

/* Records the directory @key as held in @list; false when out of memory */
static bool task_cloud_sync_add_held(cloud_manifest_t *list,
      const char *key, const char *held)
{
   struct cloud_file *row;
   size_t             cap = STRLEN_CONST(CS_RECORD_HELD) + strlen(key) + 1;
   if (!cloud_manifest_append(list, NULL, NULL, held))
      return false;
   row = &list->list[list->size - 1];
   if (!(row->key = (char*)malloc(cap)))
   {
      cloud_manifest_pop(list);
      return false;
   }
   strlcpy_lit(row->key, CS_RECORD_HELD, cap);
   strlcpy(row->key + STRLEN_CONST(CS_RECORD_HELD), key,
         cap - STRLEN_CONST(CS_RECORD_HELD));
   return true;
}

/* Records the server and where this sync's roots are in @list, the manifest
 * about to be written or the journal; the other roots keep the record they
 * had. False when out of memory. */
static bool task_cloud_sync_record_roots(
      task_cloud_sync_state_t *sync_state, cloud_manifest_t *list)
{
   const struct tcs_root *root;
   size_t                *sorted = list == sync_state->journal
      ? &sync_state->journal_was : NULL;
   if (*sync_state->server_id)
   {
      task_cloud_sync_forget_root(list, CS_RECORD_SERVER, sorted);
      if (!cloud_manifest_append(list, NULL, CS_RECORD_SERVER, sync_state->server_id))
         return false;
   }
   for (root = sync_state->dirlist; root && root->name; root++)
   {
      char   key[48], id[33];
      size_t _len = strlcpy_lit(key, CS_RECORD_ROOT, sizeof(key));
      strlcpy(key + _len, root->name, sizeof(key) - _len);
      task_cloud_sync_dir_id(id, root->path);
      task_cloud_sync_forget_root(list, key, sorted);
      if (!cloud_manifest_append(list, NULL, key, id))
         return false;
      list->list[list->size - 1].bytes = sync_state->start_date;
      list->list[list->size - 1].mtime = CS_RECORD_DATED;
   }
   return true;
}

/* Whether a file under @dir, held until this sync, is begun anew or missing
 * and the server's manifest still has no word of it, as where the server did
 * not answer: without the hold, the next sync would take it for this
 * device's own change. */
static bool task_cloud_sync_unsettled(const task_cloud_sync_state_t *sync_state,
      const char *dir)
{
   const cloud_manifest_t *local = sync_state->updated_local_manifest;
   size_t                  i;
   for (i = 0; i < local->size; i++)
   {
      const struct cloud_file *row = &local->list[i];
      const struct cloud_file *here;
      if (     string_is_empty(row->hash)
            || !string_starts_with_case_insensitive(row->key, dir)
            || cloud_manifest_find(sync_state->updated_server_manifest, row->key))
         continue;
      here = cloud_manifest_find(sync_state->current_manifest, row->key);
      if (!here || !string_is_equal(here->hash, row->hash))
         return true;
   }
   return false;
}

/* Records what this sync leaves held in the manifest about to be written.
 * The roots it does not cover keep their records. False when out of
 * memory. */
static bool task_cloud_sync_record_held(task_cloud_sync_state_t *sync_state)
{
   const struct tcs_root *root;
   size_t                 i;
   for (root = sync_state->dirlist; root && root->name; root++)
   {
      char   key[48];
      size_t _len = strlcpy_lit(key, CS_RECORD_HELD, sizeof(key));
      _len += strlcpy(key + _len, root->name, sizeof(key) - _len);
      strlcpy_lit(key + _len, "/", sizeof(key) - _len);
      task_cloud_sync_forget_root(sync_state->updated_local_manifest, key, NULL);
   }
   for (i = 0; sync_state->unread && i < sync_state->unread->size; i++)
   {
      const struct cloud_file *dir = &sync_state->unread->list[i];
      if (dir->hash && !task_cloud_sync_add_held(
               sync_state->updated_local_manifest, dir->key,
                  string_is_equal(dir->hash, CS_HELD_NEW)
               || string_is_equal(dir->hash, CS_HELD_TOLD)
               ? CS_HELD_TOLD : CS_HELD_NEW))
         return false;
   }
   for (i = 0; sync_state->unheld && i < sync_state->unheld->size; i++)
   {
      const char *key = sync_state->unheld->list[i].key;
      if (     task_cloud_sync_key_read(sync_state->unread, sync_state->unread->size, key)
            && task_cloud_sync_unsettled(sync_state, key)
            && !task_cloud_sync_add_held(sync_state->updated_local_manifest,
               key, CS_HELD_TOLD))
         return false;
   }
   return true;
}

/* Records what check_emptied() found from @i on, before anything is done
 * about it: a sync cut short would leave no word of it, and a file begun
 * anew would hide the loss from the next one. */
static bool task_cloud_sync_record_found(task_cloud_sync_state_t *sync_state,
      size_t i)
{
   const cloud_manifest_t *unread = sync_state->unread;
   cloud_manifest_t       *local  = sync_state->local_manifest;
   size_t                  size   = local->size;
   for (; i < unread->size; i++)
      if (     !*unread->list[i].hash
            && !task_cloud_sync_add_held(local, unread->list[i].key, CS_HELD_FOUND))
         return false;
   if (local->size == size)
      return true;
   cloud_manifest_sort(local);
   return task_cloud_sync_write_local_manifest(sync_state, local);
}

/* Takes what is under the directories of unread from @i on and not here out
 * of the local manifest, but for what the server's does not list, unless it
 * was looked through, and for what the server has deleted: that is settled
 * by task_cloud_sync_lost_hash(). All are sorted. */
static void task_cloud_sync_forget_held(task_cloud_sync_state_t *sync_state,
      size_t i)
{
   const cloud_manifest_t *unread = sync_state->unread;
   cloud_manifest_t       *local  = sync_state->local_manifest;
   size_t                  r, n   = 0;
   for (r = 0; r < local->size; r++)
   {
      struct cloud_file        row   = local->list[r];
      const struct cloud_file *there;
      int                      cmp   = -1;
      while (  row.key && i < unread->size
            && (cmp = strncasecmp(row.key, unread->list[i].key,
                  strlen(unread->list[i].key))) > 0)
         i++;
      there = cmp ? NULL : cloud_manifest_find(sync_state->server_manifest, row.key);
      if (     cmp || cloud_manifest_find(sync_state->current_manifest, row.key)
            || (there ? string_is_empty(there->hash) : !sync_state->server_unlisted))
         local->list[n++] = row;
      else
      {
         free(row.path);
         free(row.key);
         free(row.hash);
         free(row.version);
         free(row.was);
      }
   }
   local->size = n;
}

/* The row of @list that is @record and then the first @len of @key, or NULL.
 * @r is how far it was looked at: both come sorted. */
static const struct cloud_file *task_cloud_sync_dir_row(
      const cloud_manifest_t *list, size_t *r, const char *record,
      const char *key, size_t len)
{
   size_t _len = strlen(record);
   for (; *r < list->size
         && string_starts_with(list->list[*r].key, record); (*r)++)
   {
      const char *dir = list->list[*r].key + _len;
      int         cmp = strncasecmp(dir, key, len);
      if (!cmp && !dir[len])
         return &list->list[*r];
      if (cmp >= 0)
         break;
   }
   return NULL;
}

/* Starts on the directory that is the first @len of @key. @r and @e are
 * task_cloud_sync_dir_row()'s, of the held ones in @rows and the empty. */
static void task_cloud_sync_open_emptied(
      const task_cloud_sync_state_t *sync_state, struct tcs_emptied *dir,
      const char *key, size_t len, const cloud_manifest_t *rows,
      size_t *r, size_t *e)
{
   const struct cloud_file *held  = task_cloud_sync_dir_row(rows, r,
         CS_RECORD_HELD, key, len);
   const struct cloud_file *empty = task_cloud_sync_dir_row(
         sync_state->emptied, e, "", key, len);
   memset(dir, 0, sizeof(*dir));
   dir->key   = key;
   dir->len   = len;
   dir->held  = CS_FILE_HASH(held);
   dir->empty = CS_FILE_KEY(empty);
}

/* One held before stays held until all its files are back */
static bool task_cloud_sync_still_held(const struct tcs_emptied *dir)
{
   return dir->held && (dir->left < dir->known || dir->unread);
}

/* Keep Local is only for what the player had been told of by then */
static bool task_cloud_sync_held_told(const task_cloud_sync_state_t *sync_state,
      const char *held)
{
   return   string_is_equal(held, CS_HELD_TOLD)
         || (!sync_state->followup && string_is_equal(held, CS_HELD_NEW));
}

/* Notes @dir in @out if it is @gone or still held, or as back if it was, in
 * place of those under it that are past @first. A Keep Local that knew of
 * the hold has settled one that is back. One with nothing for the server to
 * lose is only noted where it is empty and had nothing deleted. */
static bool task_cloud_sync_note_emptied(const task_cloud_sync_state_t *sync_state,
      cloud_manifest_t *out, size_t first, const struct tcs_emptied *dir, bool gone)
{
   const char *held = dir->held ? dir->held : "";
   if (!gone && !task_cloud_sync_still_held(dir))
   {
      bool away = !dir->known && dir->gone_there;
      if (away ? !dir->empty : (!dir->held
            || (  sync_state->conflict_resolution == 1
               && task_cloud_sync_held_told(sync_state, held))))
         return true;
      held = away ? CS_HELD_AWAY : CS_HELD_BACK;
   }
   while (     out->size > first
            && !strncasecmp(out->list[out->size - 1].key, dir->key, dir->len))
      cloud_manifest_pop(out);
   if (!cloud_manifest_append(out, NULL, dir->key, held))
      return false;
   out->list[out->size - 1].key[dir->len] = '\0';
   return true;
}

/* Not only with none left: a save begun since does not hide the loss. Where
 * nothing was deleted, one file gone is enough. */
static bool task_cloud_sync_mostly_gone(const struct tcs_emptied *dir)
{
   return   (dir->empty && dir->left < dir->known && (dir->lost || !dir->left))
         || (  dir->known - dir->left >= CS_GONE_DIR
            && dir->left * 4 <= dir->known);
}

/* Closes the directories in @dirs that @key is not under, but the root's,
 * and notes each that is mostly gone, still held or back */
static bool task_cloud_sync_close_emptied(const task_cloud_sync_state_t *sync_state,
      cloud_manifest_t *out, size_t first, const struct tcs_emptied *dirs,
      size_t *depth, const char *key)
{
   while (     *depth > 1
            && strncasecmp(key, dirs[*depth - 1].key, dirs[*depth - 1].len))
   {
      const struct tcs_emptied *d = &dirs[--*depth];
      if (!task_cloud_sync_note_emptied(sync_state, out, first, d,
               task_cloud_sync_mostly_gone(d)))
         return false;
   }
   return true;
}

/* What is kept on this device until its share takes it, and deleted then
 * (kept_sender_start(), playlist_late_keep()) */
static bool task_cloud_sync_is_kept(const char *key)
{
   return   strstr(key, "/saves_unsaved/")
         || strstr(key, "/states_unsaved/")
         || strstr(key, "/runtime_unsaved/")
         || strstr(key, "/playlists_unsaved/")
         || string_starts_with(path_basename_nocompression(key),
               "RetroArch-recovery-");
}

/* Counts which of @rows are here, in the root that @dirs[0] is set to and
 * the directories in it, and appends to @out each that has lost its files:
 * with CS_GONE_DIR or more gone and at most a quarter left, and the root
 * also with fewer gone and less than a quarter left, or with more than
 * CS_GONE_ROOT gone and those more than half; and each that is empty but had
 * nothing deleted, at any depth. Rows the walk could not read,
 * by the first @unread_dirs of the list, do not count, nor with @server
 * those deleted there, or gone here that a search of it did not find. One
 * its own manifest does not list can be there still (a file only found empty
 * is left out), and counts where it is gone, with the others lost beside it.
 * Where it is here it counts as left while fewer than CS_GONE_DIR are gone.
 * What is kept for a share (task_cloud_sync_is_kept()) never counts. All
 * are sorted. False when out of memory. */
static bool task_cloud_sync_find_emptied(const task_cloud_sync_state_t *sync_state,
      const cloud_manifest_t *rows, const cloud_manifest_t *server,
      size_t unread_dirs, const char *root, struct tcs_emptied *dirs,
      cloud_manifest_t *out)
{
   const cloud_manifest_t  *current = sync_state->current_manifest;
   const struct cloud_file *last    = NULL;
   size_t                   i, d, gone, s = 0, c = 0, r = 0, depth = 1;
   size_t                   e       = 0;
   size_t                   unlisted = 0;
   size_t                   first   = out->size;

   while (     r < rows->size
            && !string_starts_with(rows->list[r].key, CS_RECORD_HELD))
      r++;
   task_cloud_sync_open_emptied(sync_state, &dirs[0], root, strlen(root),
         rows, &r, &e);

   for (i = 0; i < rows->size; i++)
   {
      const struct cloud_file *row = &rows->list[i];
      const char              *slash;
      bool                     here, readable, listed = true, deleted = false;
      /* an ignored name is never in the listing, and the journal can have
       * one file more than once */
      if (     string_is_empty(row->hash)
            || string_is_equal(row->hash, CS_JOURNAL_GONE)
            || !string_starts_with(row->key, root)
            || task_cloud_sync_should_ignore_file(row->key)
            || task_cloud_sync_is_kept(row->key)
            || (last && cloud_manifest_compare(last, row) == 0))
         continue;
      while (     server && s < server->size
            && cloud_manifest_compare(&server->list[s], row) < 0)
         s++;
      while (     c < current->size
            && cloud_manifest_compare(&current->list[c], row) < 0)
         c++;
      here     =    c < current->size
            && cloud_manifest_compare(&current->list[c], row) == 0;
      if (server)
      {
         listed = s < server->size
            && cloud_manifest_compare(&server->list[s], row) == 0;
         deleted     = listed && string_is_empty(server->list[s].hash);
         if (listed ? (deleted && here) : (!here && sync_state->server_unlisted))
            continue;
      }
      readable = task_cloud_sync_key_read(sync_state->unread, unread_dirs, row->key);
      last     = row;

      if (!task_cloud_sync_close_emptied(sync_state, out, first, dirs, &depth, row->key))
         return false;
      for (slash = strchr(row->key + dirs[depth - 1].len, '/');
            slash && depth <= CS_GONE_DEPTH; slash = strchr(slash + 1, '/'))
      {
         task_cloud_sync_open_emptied(sync_state, &dirs[depth], row->key,
               (size_t)(slash + 1 - row->key), rows, &r, &e);
         if (depth < CS_GONE_DEPTH || dirs[depth].empty || dirs[depth].held)
            depth++;
      }
      for (d = 0; d < depth; d++)
      {
         if (!readable)
            dirs[d].unread = true;
         else if (deleted)
            dirs[d].gone_there = true;
         else if (listed || !here)
         {
            dirs[d].known++;
            if (here)
               dirs[d].left++;
            else if (dirs[d].empty && string_starts_with(row->key, dirs[d].empty))
               dirs[d].lost = true;
         }
         else if (d == 0)
            unlisted++;
      }
   }

   gone = dirs[0].known - dirs[0].left;
   /* One save deleted would be all there were */
   if (gone < CS_GONE_DIR)
   {
      dirs[0].known += unlisted;
      dirs[0].left  += unlisted;
   }
   return   task_cloud_sync_close_emptied(sync_state, out, first, dirs, &depth, "")
         && task_cloud_sync_note_emptied(sync_state, out, first, &dirs[0],
               dirs[0].left * 4 < dirs[0].known
            || task_cloud_sync_mostly_gone(&dirs[0])
            || (gone > CS_GONE_ROOT && gone * 2 > dirs[0].known));
}

/* A directory that opens and has next to nothing of what the last sync
 * left there is more likely a card or a share that is not mounted, or one
 * lost by mistake, than one its files were deleted from, and the diff
 * would delete the server's. It is a conflict: held, which leaves it alone
 * on both sides until the player keeps the local side, which deletes them,
 * or the server's, which brings them back. The local side only for what
 * the player had been told of when choosing it.
 * A game played since makes a new save there, which says nothing of the
 * others: what is held stays so until all of them are back. One changed
 * since is a conflict then, as it can have been begun anew. False when that
 * cannot be recorded. */
static bool task_cloud_sync_check_emptied(task_cloud_sync_state_t *sync_state)
{
   struct tcs_emptied      dirs[CS_GONE_DEPTH + 1];
   cloud_manifest_t       *local   = sync_state->local_manifest;
   cloud_manifest_t       *unread  = sync_state->unread;
   const struct tcs_root  *root;
   size_t                  unread_dirs = unread->size;

   if (!local)
      return true;

   for (root = sync_state->dirlist; root && root->name; root++)
   {
      char   key[32];
      size_t i, n, gone, first = unread->size;
      size_t _len = strlcpy(key, root->name, sizeof(key));
      strlcpy_lit(key + _len, "/", sizeof(key) - _len);
      /* only what the server could lose, which without its manifest is
       * anything (Keep Local, before it looks) */
      if (!task_cloud_sync_find_emptied(sync_state, local,
               sync_state->server_manifest, unread_dirs, key, dirs, unread))
         return false;
      if (!sync_state->server_manifest)
      {
         if (unread->size > first)
            return true;
         continue;
      }
      gone = dirs[0].known - dirs[0].left;
      if (!task_cloud_sync_record_found(sync_state, first))
         return false;

      for (i = first; i < unread->size; i++)
         if (     (  string_is_equal(unread->list[i].hash, CS_HELD_BACK)
                  || (  sync_state->conflict_resolution == 2
                     && !string_is_equal(unread->list[i].hash, CS_HELD_AWAY)))
               && !cloud_manifest_append(sync_state->unheld, NULL,
                  unread->list[i].key, NULL))
            return false;
      /* Never synced, as far as the diff knows: the server has them. The
       * unlisted are only known from here, unless it was looked through. */
      if (sync_state->conflict_resolution == 2)
         task_cloud_sync_forget_held(sync_state, first);
      for (i = n = first; i < unread->size; i++)
      {
         struct cloud_file dir = unread->list[i];
         if (string_is_equal(dir.hash, CS_HELD_BACK))
            RARCH_LOG(CSPFX "Nothing is missing from \"%s\" any more.\n", dir.key);
         /* Left alone without a conflict: taken for known here, those
          * deletes would not be followed when it is back, and its files
          * sent again */
         else if (string_is_equal(dir.hash, CS_HELD_AWAY))
         {
            RARCH_LOG(CSPFX "The server has deleted what was in \"%s\", which is empty here. Is it mounted?\n",
                  dir.key);
            free(dir.hash);
            dir.hash          = NULL;
            unread->list[n++] = dir;
            continue;
         }
         else if (sync_state->conflict_resolution == 2
               || (sync_state->conflict_resolution == 1
                  && task_cloud_sync_held_told(sync_state, dir.hash)))
            RARCH_LOG(CSPFX "Files are gone from \"%s\" (%u of %u in \"%s\"), %s.\n",
                  dir.key, (unsigned)gone, (unsigned)dirs[0].known, root->path,
                  sync_state->conflict_resolution == 2
                  ? "keeping the server's" : "deleting the server's");
         else
         {
            RARCH_WARN(CSPFX "Files are gone from \"%s\" (%u of %u in \"%s\"), leaving the server's alone. Is it mounted?\n",
                  dir.key, (unsigned)gone, (unsigned)dirs[0].known, root->path);
            sync_state->conflicts = true;
            unread->list[n++]     = dir;
            continue;
         }
         free(dir.key);
         free(dir.hash);
      }
      unread->size = n;
   }
   return true;
}

/* What a sync sent before it was cut off is only known from the journal.
 * Where such a file is gone, what else is there can be begun anew since, and
 * is not this device's own to replace: the notes of its directory go, and
 * those of any that task_cloud_sync_find_emptied() has for lost, as a file
 * can be alone in its own. False when out of memory. */
static bool task_cloud_sync_forget_lost_notes(task_cloud_sync_state_t *sync_state)
{
   struct tcs_emptied     dirs[CS_GONE_DEPTH + 1];
   const struct tcs_root *root;
   size_t                 i;
   bool                   ret  = true;
   cloud_manifest_t      *lost = (cloud_manifest_t*)calloc(1, sizeof(*lost));
   if (!lost)
      return false;
   for (root = sync_state->dirlist; ret && root && root->name; root++)
   {
      char   key[32];
      size_t _len = strlcpy(key, root->name, sizeof(key));
      strlcpy_lit(key + _len, "/", sizeof(key) - _len);
      ret = task_cloud_sync_find_emptied(sync_state, sync_state->journal, NULL,
            sync_state->unread->size, key, dirs, lost);
   }
   for (i = 0; ret && i < sync_state->journal->size; i++)
   {
      const struct cloud_file *item = &sync_state->journal->list[i];
      const char              *name = strrchr(item->key, '/');
      const char              *last = lost->size ? lost->list[lost->size - 1].key : "";
      size_t                   len  = name ? (size_t)(name + 1 - item->key) : 0;
      if (     !len || string_is_equal(item->hash, CS_JOURNAL_GONE)
            || !task_cloud_sync_key_in_scope(sync_state, item->key)
            || cloud_manifest_find(sync_state->current_manifest, item->key)
            || cloud_manifest_find(sync_state->local_manifest, item->key)
            || (strlen(last) == len && !strncasecmp(last, item->key, len)))
         continue;
      if ((ret = cloud_manifest_append(lost, NULL, item->key, NULL)))
         lost->list[lost->size - 1].key[len] = '\0';
   }
   for (i = 0; ret && i < lost->size; i++)
      task_cloud_sync_forget_root(sync_state->journal, lost->list[i].key,
            &sync_state->journal_was);
   cloud_manifest_free(lost);
   return ret;
}

/**
 * task_cloud_sync_build_current_manifest:
 * @sync_state       : pointer to the current sync state
 *
 * Create an in-memory manifest of actual, current disk data
 */
/* Builds current_manifest from the synced directories, as many entries
 * per run as @b allows and at least one, so a large directory does not
 * hold up one run of the handler - the frame loop, with Threaded Tasks
 * off. */
/* All three states are known: what is left to settle before the diff */
static void task_cloud_sync_diff_begin(task_cloud_sync_state_t *sync_state)
{
   size_t i, unread = sync_state->unread->size;
   if (!task_cloud_sync_check_emptied(sync_state))
   {
      sync_state->failures = true;
      task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
      return;
   }
   /* Keep Local has to know which of the held files that server has */
   if (!sync_state->server_manifest && sync_state->unread->size > unread)
   {
      while (sync_state->unread->size > unread)
         cloud_manifest_pop(sync_state->unread);
      sync_state->conflicts = false;
      task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_FIND_SERVER_FILES);
      return;
   }
   /* What was sent before the loss may be all there is of a file that was
    * begun anew since: no longer this device's own to replace */
   for (i = 0; i < sync_state->unheld->size; i++)
      task_cloud_sync_forget_root(sync_state->journal,
            sync_state->unheld->list[i].key, &sync_state->journal_was);
   if (!task_cloud_sync_forget_lost_notes(sync_state))
   {
      sync_state->failures = true;
      task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
      return;
   }
   sync_state->server_out_of_scope =
      task_cloud_sync_count_out_of_scope(sync_state);
   task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_DIFF);
}

/* A server without a manifest need not be empty: the manifest can be
 * lost, or not have reached this device yet, with another device's saves
 * there. Lists what to look for: every file here, and every file synced
 * before. False when out of memory. */
static bool task_cloud_sync_find_list(task_cloud_sync_state_t *sync_state)
{
   size_t i, idx;
   cloud_manifest_t *find;
   /* The upload of one never synced finds what is in its place by itself,
    * for a conflict that is not to be settled in this sync */
   bool finds = !sync_state->destructive && !sync_state->conflict_resolution
      && cloud_sync_finds();

   if (     !(sync_state->server_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t)))
         || !(sync_state->find = find     = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t))))
      return false;
   /* The server's own list is all there is to look for */
   for (i = 0; sync_state->listed && i < sync_state->listed->size; i++)
   {
      const struct cloud_file *row = &sync_state->listed->list[i];
      if (     task_cloud_sync_key_in_scope(sync_state, row->key)
            && !cloud_manifest_append_version(find, row->key,
               row->hash ? row->hash : "-", row->version))
         return false;
   }
   /* Without one, a row with a hash, any hash, is one to look for; the
    * one this device last had is what the server is most likely to have */
   for (i = 0; !sync_state->listed && i < sync_state->current_manifest->size; i++)
   {
      const char *key = sync_state->current_manifest->list[i].key;
      if (finds && !(sync_state->local_manifest
               && cloud_manifest_search(sync_state->local_manifest, key, &idx)))
         continue;
      if (!cloud_manifest_append(find, NULL, key, "-"))
         return false;
   }
   for (i = 0; sync_state->local_manifest && i < sync_state->local_manifest->size; i++)
      if (     !string_starts_with(sync_state->local_manifest->list[i].key, CS_RECORD)
            && !cloud_manifest_append(find, NULL,
               sync_state->local_manifest->list[i].key,
               string_is_empty(sync_state->local_manifest->list[i].hash) ? NULL
               : sync_state->local_manifest->list[i].hash))
         return false;
   /* and what a sync that was cut off has sent */
   for (i = 0; !sync_state->listed && i < sync_state->journal->size; i++)
      if (     !string_is_equal(sync_state->journal->list[i].hash, CS_JOURNAL_GONE)
            && !string_starts_with(sync_state->journal->list[i].key, CS_RECORD)
            && !cloud_manifest_append(find, NULL, sync_state->journal->list[i].key, "-"))
         return false;
   cloud_manifest_sort(find);
   return true;
}

static void task_cloud_sync_build_current_manifest(
      task_cloud_sync_state_t *sync_state, nbio_budget_t *b)
{
   struct tcs_root *dirlist = sync_state->dirlist;

   if (!dirlist)
   {
      task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
      return;
   }

   if (!sync_state->current_manifest)
   {
      if (     (  !sync_state->journal
               && !(sync_state->journal              = (cloud_manifest_t *)calloc(1, sizeof(cloud_manifest_t))))
            || !(sync_state->current_manifest        = (cloud_manifest_t *)calloc(1, sizeof(cloud_manifest_t)))
            || !(sync_state->updated_server_manifest = (cloud_manifest_t *)calloc(1, sizeof(cloud_manifest_t)))
            || !(sync_state->updated_local_manifest  = (cloud_manifest_t *)calloc(1, sizeof(cloud_manifest_t)))
            || !(sync_state->unread                  = (cloud_manifest_t *)calloc(1, sizeof(cloud_manifest_t)))
            || !(sync_state->emptied                 = (cloud_manifest_t *)calloc(1, sizeof(cloud_manifest_t)))
            || (  !sync_state->unheld
               && !(sync_state->unheld               = (cloud_manifest_t *)calloc(1, sizeof(cloud_manifest_t))))
            || !(sync_state->walk_bufs               = (char*)malloc(4 * PATH_MAX_LENGTH)))
      {
         sync_state->failures = true;
         task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
         return;
      }
      sync_state->walk_root_idx = 0;
      task_cloud_sync_leave_temporary(sync_state);
      task_cloud_sync_check_moved(sync_state, sync_state->local_manifest);
      task_cloud_sync_check_moved(sync_state, sync_state->journal);
      if (!task_cloud_sync_record_roots(sync_state, sync_state->journal))
      {
         sync_state->failures = true;
         task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
         return;
      }
      cloud_manifest_sort(sync_state->journal);
      sync_state->journal_was = sync_state->journal->size;
   }

   while (task_nbio_slice_within_budget(b, 0, 0))
   {
      if (sync_state->walk_depth)
      {
         if (!task_cloud_sync_walk_step(sync_state))
         {
            RARCH_ERR(CSPFX "Not syncing, the current state of the disk could not be established.\n");
            task_cloud_sync_walk_free(sync_state);
            sync_state->failures = true;
            task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
            return;
         }
         if (!sync_state->walk_depth)
            sync_state->walk_root_idx++;
         continue;
      }
      if (!dirlist[sync_state->walk_root_idx].name)
         break;

      strlcpy(CS_WALK_ROOT(sync_state),
            dirlist[sync_state->walk_root_idx].path,
            PATH_MAX_LENGTH);
      fill_pathname_slash(CS_WALK_ROOT(sync_state), PATH_MAX_LENGTH);
      strlcpy(CS_WALK_PATH(sync_state), CS_WALK_ROOT(sync_state), PATH_MAX_LENGTH);
      /* A root that cannot be opened is not the same as an empty
       * directory: an empty one says every file under it is gone, which
       * is a statement the diff acts on by deleting the server's copies.
       * A directory that could not be read says nothing at all, and half
       * a picture of local state is worse than none, so the sync stops
       * rather than letting the manifest claim a deletion that never
       * happened. */
      if (!task_cloud_sync_walk_push(sync_state, strlen(CS_WALK_PATH(sync_state))))
      {
         RARCH_ERR(CSPFX "Could not read \"%s\".\n", CS_WALK_ROOT(sync_state));
         RARCH_ERR(CSPFX "Not syncing, the current state of the disk could not be established.\n");
         task_cloud_sync_walk_free(sync_state);
         sync_state->failures = true;
         task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
         return;
      }
   }
   if (sync_state->walk_depth || dirlist[sync_state->walk_root_idx].name)
      return;

   task_cloud_sync_walk_free(sync_state);
   cloud_manifest_sort(sync_state->current_manifest);
   cloud_manifest_sort(sync_state->emptied);
   RARCH_LOG(CSPFX "Created in-memory manifest of current disk state with %u files.\n", (unsigned)sync_state->current_manifest->size);
   task_cloud_sync_ahead_begin(sync_state);
   if (!sync_state->server_unlisted || sync_state->conflict_resolution == 1)
      task_cloud_sync_diff_begin(sync_state);
   else
   {
      RARCH_LOG(CSPFX "No manifest on the server, looking for its files.\n");
      task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_FIND_SERVER_FILES);
   }
}

/**
 * task_cloud_sync_update_progress:
 * @task       : pointer to the retro_task executing us
 *
 * Updates the percentage of the current task's progress based on
 * current sync progress. It results in a percentage which is
 * computed based on the total number of files to deal with and
 * the current cumulative count that's been dealt with across
 * the three types of manifests (server, old local, current local)
 */
static void task_cloud_sync_update_progress(retro_task_t *task)
{
   task_cloud_sync_state_t *sync_state = NULL;
   unsigned long            val   = 0;
   unsigned long            count = 0;

   if (!task)
      return;

   if (!(sync_state = (task_cloud_sync_state_t *)task->state))
      return;

   /* Entries of a directory whose sync toggle is off are stepped over
    * in one go, so counting them would leave the bar short of 100 when
    * they sort last - and stuck below the in-scope share otherwise. */
   val = (unsigned long)((sync_state->server_idx - sync_state->server_skipped)
       + sync_state->current_idx);

   if (sync_state->server_manifest)
      count += sync_state->server_manifest->size
             - sync_state->server_out_of_scope;
   if (sync_state->current_manifest)
      count += sync_state->current_manifest->size;

   if (count != 0)
	   task_set_progress(task, (val * 100) / count);
   else
	   task_set_progress(task, 100);
}

/* The manifests would no longer say what was done, and another device take
 * a file that is not in the server's for one the server is to have: they
 * stay as they are (task_cloud_sync_update_manifests()), as after a sync
 * that was cut off, and the journal has what this one did. */
static void task_cloud_sync_row_lost(task_cloud_sync_state_t *sync_state)
{
   sync_state->failures = true;
   retro_atomic_store_release_int(&sync_state->rows_lost, 1);
}

/* Adds @key to the updated server manifest, with its @version there: an
 * empty one where the file was written or read and the server named none,
 * NULL where it was neither and has the version it had
 * (task_cloud_sync_inherit_versions()). @was is its line where this device
 * replaced it, likewise. */
#if defined(TCS_LOCK_FREE)
static void task_cloud_sync_add_server_row(task_cloud_sync_state_t *sync_state,
      const char *key, const char *hash, const char *version,
      const char *was, bool server)
{
   void *head;
   tcs_manifest_add_t *add = (tcs_manifest_add_t*)malloc(sizeof(*add));

   if (add)
   {
      add->key     = key  ? strdup(key)  : NULL;
      add->hash    = hash ? strdup(hash) : NULL;
      add->version = version ? strdup(version) : NULL;
      add->was     = was ? strdup(was) : NULL;
      if (     (key && !add->key) || (hash && !add->hash)
            || (version && !add->version) || (was && !add->was))
      {
         free(add->was);
         free(add->key);
         free(add->hash);
         free(add->version);
         free(add);
         add = NULL;
      }
   }
   if (!add)
   {
      task_cloud_sync_row_lost(sync_state);
      return;
   }
   add->server = server;
   do
   {
      head      = retro_atomic_load_acquire_ptr(&sync_state->manifest_adds);
      add->next = (tcs_manifest_add_t*)head;
   } while (!retro_atomic_cas_ptr(&sync_state->manifest_adds, head, add));
}

/* Fold the entries added so far into the manifests.  The task thread,
 * with `waiting` at zero, or the last holder of the state. */
static void task_cloud_sync_fold_manifest_adds(task_cloud_sync_state_t *sync_state)
{
   tcs_manifest_add_t *add = (tcs_manifest_add_t*)
      retro_atomic_exchange_ptr(&sync_state->manifest_adds, NULL);

   while (add)
   {
      tcs_manifest_add_t *next = add->next;
      cloud_manifest_t *list        = add->server
         ? sync_state->updated_server_manifest
         : sync_state->updated_local_manifest;

      struct cloud_file *row = list ? cloud_manifest_push(list) : NULL;
      if (row)
      {
         row->key     = add->key;
         row->hash    = add->hash;
         row->version = add->version;
         row->was     = add->was;
      }
      else
      {
         task_cloud_sync_row_lost(sync_state);
         free(add->key);
         free(add->hash);
         free(add->version);
         free(add->was);
      }
      free(add);
      add = next;
   }
}
#else
static void task_cloud_sync_add_server_row(task_cloud_sync_state_t *sync_state,
      const char *key, const char *hash, const char *version,
      const char *was, bool server)
{
   cloud_manifest_t *list;
#ifdef HAVE_THREADS
   slock_lock(tcs_manifest_lock);
#endif
   list = server ? sync_state->updated_server_manifest : sync_state->updated_local_manifest;
   if (     !cloud_manifest_append_version(list, key, hash, version)
         || (was && !(list->list[list->size - 1].was = strdup(was))))
      task_cloud_sync_row_lost(sync_state);
#ifdef HAVE_THREADS
   slock_unlock(tcs_manifest_lock);
#endif
}

#define task_cloud_sync_fold_manifest_adds(sync_state) ((void)0)
#endif

/* Whether the server's empty @server_file is what the save is, as its
 * manifest says so. One that is only found there can be what an upload cut
 * short left. */
static bool task_cloud_sync_confirmed_empty(
      const task_cloud_sync_state_t *sync_state,
      const struct cloud_file *server_file)
{
   return !sync_state->server_unlisted
      && string_is_equal(CS_FILE_HASH(server_file), CS_HASH_EMPTY);
}

static void task_cloud_sync_add_to_updated_manifest(
      task_cloud_sync_state_t *sync_state, const char *key,
      const char *hash, bool server)
{
   /* In the manifest made for a server without one it would be confirmed
    * from the next sync on */
   if (     server && sync_state->server_unlisted
         && string_is_equal(hash, CS_HASH_EMPTY))
      return;
   task_cloud_sync_add_server_row(sync_state, key, hash, NULL, NULL, server);
}

/* The rows for a file this device has put in the place of the server's,
 * or removed with no @hash, that later ones are told from another's by */
static void task_cloud_sync_add_own_rows(task_cloud_sync_state_t *sync_state,
      const char *key, const char *hash, const char *version)
{
   char   was[CLOUD_MANIFEST_WAS_SIZE];
   size_t idx;
   cloud_manifest_succeed(was,
         cloud_manifest_search(sync_state->server_manifest, key, &idx)
         ? &sync_state->server_manifest->list[idx] : NULL, hash);
   task_cloud_sync_add_server_row(sync_state, key, hash, version,
         *was ? was : NULL, true);
   cloud_manifest_own(was);
   task_cloud_sync_add_server_row(sync_state, key, hash, NULL,
         *was && hash ? was : NULL, false);
}

/* What the server named the version of a file just read or written */
static const char *task_cloud_sync_version_name(const cloud_sync_version_t *v)
{
   return v->known ? v->etag : "";
}

/* The rows of the updated @now for files this sync neither wrote nor read
 * have the versions @was had for them, as long as it has the same file.
 * They have its line too, the server's in any case: one found to be
 * another than its manifest said took the same place. False when out of
 * memory. */
static bool task_cloud_sync_inherit_from(cloud_manifest_t *was,
      cloud_manifest_t *now, bool server)
{
   size_t i, j = 0;

   if (!was || !now)
      return true;
   cloud_manifest_sort(was);
   cloud_manifest_sort(now);
   for (i = 0; i < now->size; i++)
   {
      struct cloud_file *row = &now->list[i];
      int                c   = 1;
      bool               same;
      while (j < was->size && (c = cloud_manifest_compare(&was->list[j], row)) < 0)
         j++;
      if (c)
         continue;
      same = row->hash && string_is_equal(row->hash, was->list[j].hash);
      if (     server && same && !row->version && was->list[j].version
            && !(row->version = strdup(was->list[j].version)))
         return false;
      if (     (server || same) && !row->was && was->list[j].was
            && !(row->was     = strdup(was->list[j].was)))
         return false;
   }
   return true;
}

/* Once, with nothing in flight */
static void task_cloud_sync_inherit_versions(task_cloud_sync_state_t *sync_state)
{
   if (sync_state->versions_inherited)
      return;
   sync_state->versions_inherited = true;
   if (     !task_cloud_sync_inherit_from(sync_state->server_manifest,
               sync_state->updated_server_manifest, true)
         || !task_cloud_sync_inherit_from(sync_state->local_manifest,
               sync_state->updated_local_manifest, false))
      task_cloud_sync_row_lost(sync_state);
}

/* Records for @key what the two manifests hold for it now, for a file this
 * sync did not get to change on either side: the next one sees the same
 * difference and tries again. */
static void task_cloud_sync_keep_records(
      task_cloud_sync_state_t *sync_state, const char *key)
{
   size_t idx;
   if (cloud_manifest_search(sync_state->server_manifest, key, &idx))
      task_cloud_sync_add_to_updated_manifest(sync_state, key,
            CS_FILE_HASH(&sync_state->server_manifest->list[idx]), true);
   if (cloud_manifest_search(sync_state->local_manifest, key, &idx))
      task_cloud_sync_add_to_updated_manifest(sync_state, key,
            CS_FILE_HASH(&sync_state->local_manifest->list[idx]), false);
}

/* @md5's digest as 32 hex digits into @hash (33 bytes). */
static void task_cloud_sync_md5_hex(char *hash, MD5_CTX *md5)
{
   unsigned char digest[16];
   MD5_Final(digest, md5);
   cloud_sync_md5_hex(hash, digest);
}

/* Octets per chunk of a file's hash. */
#define CS_HASH_CHUNK (256 * 1024)

/* NULL when the file could not be read to its end: an entry with no hash
 * is one that says the file is deleted. */
static char *task_cloud_sync_md5_rfile(RFILE *file)
{
   MD5_CTX        md5;
   unsigned char *buf  = NULL;
   char          *hash = (char*)malloc(33);

   if (!hash)
      return NULL;

   MD5_Init(&md5);

   /* Hash the whole file, from the start, whichever path is taken.
    * The mapped branch below always covered the entire file while the
    * read branch started wherever the stream happened to be, and one
    * caller hands this a stream it got from a fetch callback rather
    * than one it just opened - so on a platform with mappings and a
    * non-zero position the two branches hashed different bytes and
    * produced different manifest entries for the same content.  A
    * partial hash is not a useful answer to "what is this file", so
    * the read path is squared up with the mapped one rather than the
    * other way round. */
   filestream_seek(file, 0, RETRO_VFS_SEEK_POSITION_START);

   /* Hashed where it lies when the stream can lend it - the files are
    * opened with HINT_FREQUENT_ACCESS, so where the platform maps them
    * nothing is copied - and read into a buffer made on first need
    * otherwise. 256 KB at a time either way, same reasoning as
    * intfstream_get_crc: at 4 KB a call it is call overhead, not
    * hashing. */
   for (;;)
   {
      const uint8_t *ptr = NULL;
      int64_t        n   = filestream_view(file, CS_HASH_CHUNK, &ptr);

      if (n < 0)
      {
         if (!buf && !(buf = (unsigned char*)malloc(CS_HASH_CHUNK)))
         {
            free(hash);
            return NULL;
         }
         n   = filestream_read(file, buf, CS_HASH_CHUNK);
         ptr = buf;
      }
      if (n < 0)
      {
         free(buf);
         free(hash);
         return NULL;
      }
      if (!n)
         break;
      MD5_Update(&md5, ptr, (unsigned long)n);
   }
   free(buf);

   task_cloud_sync_md5_hex(hash, &md5);
   return hash;
}

/* Starts @h on @file, from its start. */
static void task_cloud_sync_hash_begin(tcs_hash_t *h, RFILE *file)
{
   MD5_Init(&h->md5);
   filestream_seek(file, 0, RETRO_VFS_SEEK_POSITION_START);
   h->file = file;
}

/* Hashes @h's file a chunk at a time while @b allows. True once it is
 * done, with the digest in @hash (33 bytes), or "" where the file could
 * not be read to its end; the stream is left to its owner. False when the budget ran out first: the next call carries on.
 * Reads and hashes the same bytes as task_cloud_sync_md5_rfile(). */
static bool task_cloud_sync_hash_step(tcs_hash_t *h, uint8_t *buf,
      nbio_budget_t *b, char *hash)
{
   for (;;)
   {
      const uint8_t *ptr = NULL;
      int64_t        n;
      if (!task_nbio_slice_within_budget(b, 0, 0))
         return false;
      if ((n = filestream_view(h->file, CS_HASH_CHUNK, &ptr)) < 0)
      {
         n   = filestream_read(h->file, buf, CS_HASH_CHUNK);
         ptr = buf;
      }
      if (n < 0)
      {
         hash[0] = '\0';
         h->file = NULL;
         return true;
      }
      if (!n)
         break;
      MD5_Update(&h->md5, ptr, (unsigned long)n);
   }
   task_cloud_sync_md5_hex(hash, &h->md5);
   h->file = NULL;
   return true;
}

/* Hashes the current manifest's files in order, on a worker while the
 * diff goes on: reading them all is most of a sync, and the diff is made
 * on the frame thread. Its files' paths are read by both and the rest is
 * the diff's own, so the manifest goes with the last of the two. */
typedef struct tcs_ahead
{
   cloud_manifest_t  *list;
   char             (*hash)[33]; /* by row, "" for one it has none of */
   uint8_t           *buf;
   tcs_hash_t         at;
   RFILE             *file;
   retro_atomic_int_t refs;
   retro_atomic_int_t stop;      /* nobody asks any more */
   retro_atomic_int_t over;      /* and nobody answers */
   retro_atomic_int_t done;      /* rows, from the first */
   retro_atomic_int_t beat;      /* runs, to tell a slow file from none */
} tcs_ahead_t;

static void task_cloud_sync_ahead_release(tcs_ahead_t *ahead)
{
   if (retro_atomic_fetch_sub_int(&ahead->refs, 1) != 1)
      return;
   cloud_manifest_free(ahead->list);
   free(ahead->hash);
   free(ahead->buf);
   free(ahead);
}

static void task_cloud_sync_ahead_handler(retro_task_t *task)
{
   tcs_ahead_t  *ahead = (tcs_ahead_t*)task->state;
   int           row   = retro_atomic_load_relaxed_int(&ahead->done);
   nbio_budget_t b;

   task_nbio_slice_open(&b);
   retro_atomic_fetch_add_int(&ahead->beat, 1);
   while (  !(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
         && !retro_atomic_load_acquire_int(&ahead->stop)
         && (size_t)row < ahead->list->size)
   {
      const char *path = ahead->list->list[row].path;
      /* Known already */
      if (!ahead->file && ahead->hash[row][0])
      {
         retro_atomic_store_release_int(&ahead->done, ++row);
         continue;
      }
      if (!ahead->file)
      {
         if (
#ifdef HAVE_BSV_MOVIE
               !movie_is_recorded_to(path) &&
#endif
               (ahead->file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
                     RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS)))
            task_cloud_sync_hash_begin(&ahead->at, ahead->file);
         else if (!task_nbio_slice_within_budget(&b, 0, 0))
            return;
      }
      if (ahead->file)
      {
         if (!task_cloud_sync_hash_step(&ahead->at, ahead->buf, &b, ahead->hash[row]))
            return;
         filestream_close(ahead->file);
         ahead->file = NULL;
      }
      retro_atomic_store_release_int(&ahead->done, ++row);
   }
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void task_cloud_sync_ahead_cleanup(retro_task_t *task)
{
   tcs_ahead_t *ahead = (tcs_ahead_t*)task->state;
   if (!ahead)
      return;
   task->state = NULL;
   if (ahead->file)
      filestream_close(ahead->file);
   ahead->file = NULL;
   retro_atomic_store_release_int(&ahead->over, 1);
   task_cloud_sync_ahead_release(ahead);
}

/* Without threads, or memory, the diff hashes each file as it gets there */
static void task_cloud_sync_ahead_begin(task_cloud_sync_state_t *sync_state)
{
   size_t        rows  = sync_state->current_manifest->size;
   size_t        i, known = 0;
   tcs_ahead_t  *ahead;
   retro_task_t *task;

   for (i = 0; i < rows; i++)
      if (sync_state->current_manifest->list[i].hash)
         known++;
   if (known)
      RARCH_LOG(CSPFX "%u of them are as they were last synced.\n", (unsigned)known);
   if (known == rows || rows > INT_MAX || !task_queue_is_threaded()
         || !(ahead = (tcs_ahead_t*)calloc(1, sizeof(*ahead))))
      return;
   ahead->hash = (char(*)[33])calloc(rows, sizeof(*ahead->hash));
   ahead->buf  = (uint8_t*)malloc(CS_HASH_CHUNK);
   retro_atomic_int_init(&ahead->refs, 2);
   retro_atomic_int_init(&ahead->stop, 0);
   retro_atomic_int_init(&ahead->over, 0);
   retro_atomic_int_init(&ahead->done, 0);
   retro_atomic_int_init(&ahead->beat, 0);
   if (ahead->hash && ahead->buf && (task = task_init()))
   {
      ahead->list            = sync_state->current_manifest;
      for (i = 0; i < rows; i++)
         if (ahead->list->list[i].hash)
            strlcpy(ahead->hash[i], ahead->list->list[i].hash, sizeof(*ahead->hash));
      task->state            = ahead;
      task->handler          = task_cloud_sync_ahead_handler;
      task->cleanup          = task_cloud_sync_ahead_cleanup;
      task->flags           |= RETRO_TASK_FLG_MUTE | RETRO_TASK_FLG_PARALLEL;
      sync_state->ahead_beat = 0;
      sync_state->ahead_time = cpu_features_get_time_usec();
      if (task_queue_push(task))
      {
         sync_state->ahead = ahead;
         return;
      }
      free(task);
   }
   free(ahead->hash);
   free(ahead->buf);
   free(ahead);
}

/* The hash of @item, the diff's current file, from the worker. False while
 * it is to come. Where the worker has none, or has not run for a while, or
 * the file may have been written to since, the diff hashes it. */
#define CS_AHEAD_SILENT 2000000
static bool task_cloud_sync_ahead_take(task_cloud_sync_state_t *sync_state,
      struct cloud_file *item)
{
   tcs_ahead_t *ahead = sync_state->ahead;
   size_t       row   = sync_state->current_idx;
   int64_t      written;

   if (!ahead || retro_atomic_load_relaxed_int(&ahead->stop))
      return true;
   if ((size_t)retro_atomic_load_acquire_int(&ahead->done) > row)
   {
      if (     ahead->hash[row][0]
            && path_get_mtime(item->path, &written)
            && written < sync_state->start_date)
         item->hash = strdup(ahead->hash[row]);
      return true;
   }
   if (!retro_atomic_load_acquire_int(&ahead->over))
   {
      int          beat = retro_atomic_load_acquire_int(&ahead->beat);
      retro_time_t now  = cpu_features_get_time_usec();
      if (beat != sync_state->ahead_beat)
      {
         sync_state->ahead_beat = beat;
         sync_state->ahead_time = now;
      }
      if (now - sync_state->ahead_time < CS_AHEAD_SILENT)
         return false;
   }
   retro_atomic_store_release_int(&ahead->stop, 1);
   return true;
}

/* Whether the diff's current file, hashed, is to wait for a large one to be
 * through. Two fill a link as well as eight do. At an eighth of a slow one
 * each is silent for long, and none is there yet when a sync is cut off. */
#define CS_LARGE_FILE  (1024 * 1024)
#define CS_LARGE_FILES 2
static bool task_cloud_sync_large_waits(const task_cloud_sync_state_t *sync_state)
{
   const struct cloud_file *item, *synced;
   if (     sync_state->large < CS_LARGE_FILES
         || !sync_state->current_manifest
         || sync_state->current_idx >= sync_state->current_manifest->size)
      return false;
   item = &sync_state->current_manifest->list[sync_state->current_idx];
   if (item->bytes < CS_LARGE_FILE)
      return false;
   /* An unchanged file can still need sending if the server has no row. */
   synced = task_cloud_sync_same_name(sync_state->local_manifest, item->key);
   return !synced || !string_is_equal(synced->hash, item->hash)
      || !cloud_manifest_find(sync_state->server_manifest, item->key);
}

/* The diff's current file hashed inside @b, so a large one is spread
 * over several runs of the handler instead of holding up one - the
 * frame loop's, with Threaded Tasks off. True once the diff step can
 * run: the hash is in ->hash, or there is no current file, or it
 * could not be opened and the step that needs it will find that out
 * itself. False when the budget ran out first. */
static bool task_cloud_sync_hash_current(task_cloud_sync_state_t *sync_state,
      nbio_budget_t *b)
{
   struct cloud_file *item;
   RFILE            *file;
   char              hash[33];

   if (     !sync_state->current_manifest
         || sync_state->current_idx >= sync_state->current_manifest->size)
      return true;
   item = &sync_state->current_manifest->list[sync_state->current_idx];
#ifdef HAVE_BSV_MOVIE
   /* Left alone on both sides until a sync finds it whole */
   if (     movie_is_recorded_to(item->path)
         && task_cloud_sync_key_in_scope(sync_state, CS_FILE_KEY(item))
         && cloud_manifest_append(sync_state->unread, NULL, CS_FILE_KEY(item), NULL))
   {
      RARCH_LOG(CSPFX "Leaving \"%s\" for the next sync, it is being recorded to.\n",
            CS_FILE_KEY(item));
      return true;
   }
#endif

   if (item->hash)
      return true;

   if (!sync_state->hash_cur.file)
   {
      if (!task_cloud_sync_ahead_take(sync_state, item))
         return false;
      if (item->hash)
         return true;
   }
   if (!(file = sync_state->hash_cur.file))
   {
      if (     !sync_state->hash_buf
            && !(sync_state->hash_buf = (uint8_t*)malloc(CS_HASH_CHUNK)))
         return true;
      if (!(file = filestream_open(item->path, RETRO_VFS_FILE_ACCESS_READ,
                  RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS)))
         return true;
      task_cloud_sync_hash_begin(&sync_state->hash_cur, file);
   }
   if (!task_cloud_sync_hash_step(&sync_state->hash_cur,
            sync_state->hash_buf, b, hash))
      return false;
   filestream_close(file);
   /* None: the step tries once more, then leaves the file be */
   if (hash[0])
      item->hash = strdup(hash);
   return true;
}

/* don't pass a server/local row to this, only current has ->path set */
/* Returns false when the local file is still where it was, which leaves
 * the caller holding a file it must not replace or remove: non-destructive
 * mode promises a local copy of anything it displaces, and without the
 * backup there is nothing to fall back on. Where it is now is put in
 * @kept, if not NULL, to be freed. With @moved the caller replaces the
 * file, which is then left in place where it has to be copied: @moved is
 * set when it is gone from there. */
static bool task_cloud_sync_backup_file(struct cloud_file *file,
      const char *dir_core_assets, char **kept, bool *moved)
{
   struct tm   tm_;
   size_t      len;
   unsigned    n                    = 1;
   bool        ok                   = false;
   /* one heap block for the three paths: the task runs on small stacks */
   char       *new_dir              = (char*)malloc(2 * DIR_MAX_LENGTH + PATH_MAX_LENGTH);
   char       *backup_dir           = new_dir + DIR_MAX_LENGTH;
   char       *new_path             = backup_dir + DIR_MAX_LENGTH;
   const char *path_dir_core_assets = dir_core_assets;
   time_t      cur_time             = time(NULL);

   if (!new_dir)
      return false;
   rtime_localtime(&cur_time, &tm_);

   fill_pathname_join_special(backup_dir,
                              path_dir_core_assets,
                              "cloud_backups",
                              DIR_MAX_LENGTH);
   len = fill_pathname_join_special(new_path,
                                    backup_dir,
                                    CS_FILE_KEY(file),
                                    PATH_MAX_LENGTH);
   if (len < PATH_MAX_LENGTH)
      len += strftime(new_path + len, PATH_MAX_LENGTH - len, "-%y%m%d-%H%M%S", &tm_);
   pathname_conform_slashes_to_os(new_path);
   fill_pathname_basedir(new_dir, new_path, DIR_MAX_LENGTH);

   /* A rename or a copy replaces what is there */
   while (path_is_valid(new_path) && ++n <= CLOUD_SYNC_BACKUP_NAMES
         && len + 2 < PATH_MAX_LENGTH)
      snprintf(new_path + len, PATH_MAX_LENGTH - len, "-%u", n);

   if (path_is_valid(new_path))
      RARCH_ERR(CSPFX "No free name to back \"%s\" up to.\n", file->path);
   else if (!path_mkdir(new_dir))
      RARCH_ERR(CSPFX "Could not create backup directory \"%s\".\n", new_dir);
   else if (filestream_rename(file->path, new_path) == 0)
   {
      ok = true;
      if (moved)
         *moved = true;
   }
   /* A rename cannot cross volumes, or leave a SAF tree on Android, and
    * the backups live under the assets directory wherever saves are.
    * This runs on the task thread, so a blocking copy holds up nothing. */
   else if (filestream_copy(file->path, new_path) != 0)
   {
      /* The rename may have been done, and only its answer lost */
      if (path_presence(new_path) > 0 && path_presence(file->path) == 0)
      {
         ok = true;
         if (moved)
            *moved = true;
      }
      else
         RARCH_ERR(CSPFX "Could not back \"%s\" up to \"%s\".\n",
               file->path, new_path);
   }
   /* What is to take its place replaces it in one step */
   else if (moved || filestream_delete(file->path) == 0)
      ok = true;
   else
   {
      /* So may the delete have been, and then the backup is all there is.
       * One of a file that is still there would only pile up. */
      int there = path_presence(file->path);
      if (there == 0)
         ok = true;
      else
      {
         if (there > 0)
            filestream_delete(new_path);
         RARCH_ERR(CSPFX "Could not remove \"%s\" after backing it up.\n",
               file->path);
      }
   }

   if (ok && kept)
   {
      memmove(new_dir, new_path, strlen(new_path) + 1);
      *kept = new_dir;
   }
   else
      free(new_dir);
   return ok;
}

/* A save or a state: what cannot be had again, and is never left empty */
static bool task_cloud_sync_is_save(const char *key)
{
   return string_starts_with(key, "saves/") || string_starts_with(key, "states/");
}

/* Puts the backup @kept back at @path, as what was to take its place did
 * not: no game is to find its save gone until the next sync. */
static void task_cloud_sync_restore_file(const char *kept, const char *path)
{
   if (filestream_rename(kept, path) == 0)
      return;
   if (filestream_copy(kept, path) == 0)
      filestream_delete(kept);
   /* It is back, when the rename was done and its answer lost */
   else if (path_presence(kept) != 0)
      RARCH_ERR(CSPFX "Could not put \"%s\" back, it is in \"%s\".\n", path, kept);
}

/**
 * task_cloud_sync_carry_manifests_forward:
 * @sync_state       : sync state
 * @key              : portable manifest key for the file
 * @server_hash      : hash the server manifest holds for @key
 *
 * Records what both manifests already hold for @key, for the cases where
 * this sync leaves the local file exactly as it found it. The server side
 * keeps the hash the server reported, if it lists the file at all (Keep
 * Server asks for some that it does not), and the local side the hash the
 * last sync recorded, so the next sync sees the same difference between the
 * two and acts on it rather than treating the skipped work as done.
 **/
static void task_cloud_sync_carry_manifests_forward(
      task_cloud_sync_state_t *sync_state,
      const char *key,
      const char *server_hash)
{
   size_t idx;

   if (cloud_manifest_search(sync_state->server_manifest, key, &idx))
      task_cloud_sync_add_to_updated_manifest(sync_state, key, server_hash, true);

   if (cloud_manifest_search(sync_state->local_manifest, key, &idx))
      task_cloud_sync_add_to_updated_manifest(sync_state, key,
            CS_FILE_HASH(&sync_state->local_manifest->list[idx]), false);
}

/* A save of the running core, or a replay being recorded: what a sync
 * put in its place would be lost, or lose it. */
static bool task_cloud_sync_is_live(const char *path)
{
#ifdef HAVE_BSV_MOVIE
   if (movie_is_recorded_to(path))
      return true;
#endif
   return content_savefile_is_live(path);
}

/**
 * task_cloud_sync_defer_live_savefile:
 * @sync_state       : sync state
 * @key              : portable manifest key for the file
 * @local_path       : absolute path the operation would write or remove
 * @server_hash      : hash the server manifest holds for @key
 *
 * A loaded core holds its save RAM in memory and writes it back over
 * @local_path when the content closes, so a file this sync puts there in
 * the meantime is overwritten from that memory and then uploaded in place
 * of the server's copy. Where @local_path belongs to the running core,
 * leave the file alone. The next sync runs once the core has written its
 * save RAM out, sees the real difference and resolves it, raising a
 * conflict where both sides moved.
 *
 * Returns: true when the operation was deferred.
 **/
static bool task_cloud_sync_defer_live_savefile(
      task_cloud_sync_state_t *sync_state,
      const char *key,
      const char *local_path,
      char *server_hash)
{
   if (!task_cloud_sync_is_live(local_path))
      return false;

   RARCH_LOG(CSPFX "Deferring \"%s\", the running core owns it.\n", key);
   task_cloud_sync_carry_manifests_forward(sync_state, key, server_hash);

   return true;
}

typedef struct tcs_fetch
{
   task_cloud_sync_state_t *sync_state;
   struct cloud_file        *server_file;
   /* Once downloaded, queued for the task thread to hash */
   struct tcs_fetch        *next;
   RFILE                   *file;
   /* In the same block: where the download goes once it is complete,
    * and where the driver writes it until then. */
   char                    *local;
   char                    *fetching;
   /* The file's version on the server: what the driver read, or wrote */
   cloud_sync_version_t     version;
   /* Only to see what the server has; there is no local then */
   bool                     find;
   /* A download its manifest does not list: server_file is the row of the
    * last sync, which says nothing of what the server has now */
   bool                     unlisted;
   /* An upload, with server_file the current manifest's row, or a delete
    * (deleting), with the server manifest's; refused, the same to see what
    * the server has in the file's place */
   bool                     upload;
   bool                     deleting;
   /* It was asked a second time, of the version just read */
   bool                     again;
   /* The server has none in the place of the refused */
   bool                     gone;
   /* The download is hashed, and file is the one that it is to replace */
   bool                     replaces;
   /* Holds a large upload slot, including a look before sending. */
   bool                     large;
   /* That one is not what the diff saw: written since */
   bool                     written;
   /* Its share did not say what that one is now */
   bool                     untold;
   /* The upload is of a file the server's manifest has no word of, and
    * waits for a look at whether the server has it (CS_LOOK_*) */
   uint8_t                  look;
   char                     hash[33];
} task_cloud_sync_fetch_state_t;

#define CS_LOOK_ASK  1 /* not looked yet */
#define CS_LOOK_SEND 2 /* it has none: to be sent */

static void task_cloud_sync_large_begin(task_cloud_sync_fetch_state_t *rec)
{
   if (!rec->large && rec->server_file->bytes >= CS_LARGE_FILE)
   {
      rec->large = true;
      rec->sync_state->large++;
   }
}

static void task_cloud_sync_large_end(task_cloud_sync_fetch_state_t *rec)
{
   if (rec->large)
   {
      rec->sync_state->large--;
      rec->large = false;
   }
}

static bool task_cloud_sync_send(task_cloud_sync_fetch_state_t *rec, RFILE *file)
{
   struct cloud_file *item = rec->server_file;
   /* A preceding read's result does not describe the upload. */
   rec->version.same    = false;
   rec->version.refused = false;
   rec->version.md5[0]  = '\0';
   strlcpy(rec->version.have, item->hash, sizeof(rec->version.have));
   task_cloud_sync_large_begin(rec);
   if (cloud_sync_update(item->key, file, &rec->version, task_cloud_sync_upload_cb, rec))
      return true;
   task_cloud_sync_large_end(rec);
   return false;
}

/* A download is written here first and moved into place only once it
 * is whole, so a transfer that fails part-way leaves the local file as
 * it was, and a file a core took meanwhile is never replaced. The walk
 * skips names ending in it (CS_FETCHING_SUFFIX). */

/* Moves a whole download into place. A core that has taken the file
 * since the fetch began keeps it, and the download goes, as at the
 * start of the fetch. @hash is the download's. False when it did not
 * land. */
static bool task_cloud_sync_fetch_commit(
      task_cloud_sync_fetch_state_t *fetch_state, const char *key,
      const char *hash)
{
   task_cloud_sync_state_t *sync_state = fetch_state->sync_state;
   const char *server_hash = CS_FILE_HASH(fetch_state->server_file);
   const char *tmp         = fetch_state->fetching;
   char       *kept        = NULL;
   bool        moved       = false;
   bool        empty       = string_is_equal(hash, CS_HASH_EMPTY);
   const struct cloud_file *here;
   int         there;
   bool        ok          = true;

   if (task_cloud_sync_is_live(fetch_state->local))
   {
      RARCH_LOG(CSPFX "Deferring \"%s\", the running core took it during the fetch.\n", key);
      filestream_delete(tmp);
      task_cloud_sync_carry_manifests_forward(sync_state, key, server_hash);
      return false;
   }
   /* Its share does not answer: there may be a save */
   if (     fetch_state->untold
         || (there = path_presence_soon(fetch_state->local)) < 0)
   {
      RARCH_WARN(CSPFX "Could not tell whether there is a \"%s\" to replace.\n", key);
      filestream_delete(tmp);
      task_cloud_sync_keep_records(sync_state, key);
      sync_state->failures = true;
      return false;
   }
   here = cloud_manifest_find(sync_state->current_manifest, key);
   /* Of a file that is new here, one question had no answer */
   if (fetch_state->written && (there || here))
   {
      /* Both sides have a change of their own */
      RARCH_WARN(CSPFX "Conflicting change of %s: it was written to during the fetch.\n", key);
      filestream_delete(tmp);
      task_cloud_sync_carry_manifests_forward(sync_state, key, server_hash);
      sync_state->conflicts = true;
      return false;
   }
   /* Another device's upload cut short, say: a conflict until a whole one
    * is there. The player can keep this device's file, or the server's if
    * its manifest has it as empty. This device's is as the diff saw it, whose
    * hash tells without asking for its size. */
   if (     empty && there && !(here && string_is_equal(here->hash, CS_HASH_EMPTY))
         && (  sync_state->conflict_resolution != 2
            || !task_cloud_sync_confirmed_empty(sync_state, fetch_state->server_file)))
   {
      const struct cloud_file *mine = sync_state->conflict_resolution == 1
         ? here : NULL;
      RARCH_WARN(CSPFX "The server's \"%s\" is empty, keeping this device's.\n", key);
      filestream_delete(tmp);
      if (mine)
      {
         size_t at               = sync_state->current_idx;
         sync_state->current_idx = (size_t)(mine - sync_state->current_manifest->list);
         task_cloud_sync_upload_current_file(sync_state);
         sync_state->current_idx = at;
         return false;
      }
      task_cloud_sync_carry_manifests_forward(sync_state, key, server_hash);
      sync_state->conflicts = true;
      return false;
   }
   /* Nor is it put where there is nothing to lose: a later sync would send
    * it as this device's own */
   if (     empty
         && (  fetch_state->unlisted
            || !task_cloud_sync_confirmed_empty(sync_state, fetch_state->server_file)))
   {
      const struct cloud_file *had = cloud_manifest_find(sync_state->local_manifest, key);
      filestream_delete(tmp);
      if (there)
      {
         /* Empty here too */
         task_cloud_sync_add_to_updated_manifest(sync_state, key, server_hash, true);
         task_cloud_sync_add_to_updated_manifest(sync_state, key, CS_HASH_EMPTY, false);
         return false;
      }
      RARCH_WARN(CSPFX "The server's \"%s\" is empty, not downloading it.\n", key);
      /* An unlisted one is not to be asked for again */
      if (!fetch_state->unlisted)
         task_cloud_sync_keep_records(sync_state, key);
      /* There was a save, by its manifest or the last sync, or the player
       * asked for the server's */
      if (     !string_is_equal(server_hash, CS_HASH_EMPTY)
            || (  !fetch_state->unlisted
               && (  sync_state->conflict_resolution == 2
                  || (had && !string_is_empty(had->hash)))))
         sync_state->failures = true;
      return false;
   }
   if (!sync_state->destructive && there)
   {
      struct cloud_file local_file = {0};
      local_file.key  = (char*)key;
      local_file.path = fetch_state->local;
      ok = task_cloud_sync_backup_file(&local_file,
            sync_state->dir_core_assets, &kept, &moved);
   }
   /* On the disk ahead of the local manifest, which says that it is here.
    * What can be fetched again is not waited for, there may be thousands. */
   if (task_cloud_sync_is_save(key) && !task_is_on_main_thread())
      path_sync(tmp);
   /* Nothing else takes the download from where it is: when it is gone, it
    * was moved, and only the answer was lost */
   if (     !ok
         || (  filestream_rename(tmp, fetch_state->local) != 0
            && (  (there = path_presence(tmp)) != 0
               || path_presence(fetch_state->local) <= 0)))
   {
      RARCH_WARN(CSPFX "Could not move the download of \"%s\" into place.\n", key);
      filestream_delete(tmp);
      if (kept && moved)
         task_cloud_sync_restore_file(kept, fetch_state->local);
      /* The file that it is of was not touched */
      else if (kept && there > 0)
         filestream_delete(kept);
      free(kept);
      /* Where it is gone, or may be, it must not look deleted by the player,
       * which one that is held (task_cloud_sync_unsettled()) does not */
      if (path_is_valid(fetch_state->local) || fetch_state->unlisted)
         task_cloud_sync_keep_records(sync_state, key);
      else
         task_cloud_sync_add_to_updated_manifest(sync_state, key, server_hash, true);
      sync_state->failures = true;
      return false;
   }
   free(kept);
   return true;
}

/* The files the look for the server's files kept for the diff, which did
 * not fetch them. */
static void task_cloud_sync_found_discard(cloud_manifest_t *found)
{
   size_t i;
   for (i = 0; found && i < found->size; i++)
      if (found->list[i].path)
      {
         filestream_delete(found->list[i].path);
         free(found->list[i].path);
         found->list[i].path = NULL;
      }
}

/* What a fetch that never completed left beside its file. */
static void task_cloud_sync_fetch_discard(
      task_cloud_sync_fetch_state_t *fetch_state)
{
   filestream_delete(fetch_state->fetching);
}

/* A download that failed, @fetch_state's: the next sync goes on with it */
static void task_cloud_sync_fetch_keep(
      task_cloud_sync_fetch_state_t *fetch_state)
{
   if (     !fetch_state->version.keep
         || path_get_size(fetch_state->fetching) < CS_PARTIAL_MIN)
      task_cloud_sync_fetch_discard(fetch_state);
}

/* What a complete download leaves in the manifests. */
static void task_cloud_sync_fetched(task_cloud_sync_state_t *sync_state,
      struct cloud_file *server_file, const char *path, const char *hash,
      const char *version)
{
   RARCH_LOG(CSPFX "Successfully fetched \"%s\".\n", path);
   task_cloud_sync_add_to_updated_manifest(sync_state, path, hash, false);
   task_cloud_sync_add_server_row(sync_state, path, hash, version, NULL, true);
   /* if the file fetched from the server does not match its own hash, the manifest needs to be updated */
   if (!string_is_equal(hash, CS_FILE_HASH(server_file)))
      sync_state->need_manifest_uploaded = true;
   sync_state->downloads++;
}

/* Hands a download to the task thread to hash a chunk at a time. The
 * fetch stays in flight (`waiting`) until then. */
static void task_cloud_sync_fetched_push(
      task_cloud_sync_fetch_state_t *fetch_state, RFILE *file)
{
   task_cloud_sync_state_t *sync_state = fetch_state->sync_state;
   uint32_t                 ident      = sync_state->ident;
#if defined(TCS_LOCK_FREE)
   void                    *head;
#endif

   fetch_state->file = file;
#if defined(TCS_LOCK_FREE)
   do
   {
      head              = retro_atomic_load_acquire_ptr(&sync_state->fetched_in);
      fetch_state->next = (task_cloud_sync_fetch_state_t*)head;
   } while (!retro_atomic_cas_ptr(&sync_state->fetched_in, head, fetch_state));
#else
#ifdef HAVE_THREADS
   slock_lock(tcs_manifest_lock);
#endif
   fetch_state->next      = sync_state->fetched_in;
   sync_state->fetched_in = fetch_state;
#ifdef HAVE_THREADS
   slock_unlock(tcs_manifest_lock);
#endif
#endif
   task_queue_wake(ident);
}

/* Moves what was handed over to the end of the task thread's queue,
 * oldest first. */
static void task_cloud_sync_fetched_take(task_cloud_sync_state_t *sync_state)
{
   task_cloud_sync_fetch_state_t *in, *rev = NULL, **tail;
#if defined(TCS_LOCK_FREE)
   if (!retro_atomic_load_acquire_ptr(&sync_state->fetched_in))
      return;
   in = (task_cloud_sync_fetch_state_t*)retro_atomic_exchange_ptr(
         &sync_state->fetched_in, NULL);
#else
#ifdef HAVE_THREADS
   slock_lock(tcs_manifest_lock);
#endif
   in                     = sync_state->fetched_in;
   sync_state->fetched_in = NULL;
#ifdef HAVE_THREADS
   slock_unlock(tcs_manifest_lock);
#endif
   if (!in)
      return;
#endif
   while (in)
   {
      task_cloud_sync_fetch_state_t *next = in->next;
      in->next = rev;
      rev      = in;
      in       = next;
   }
   for (tail = &sync_state->fetched; *tail; tail = &(*tail)->next);
   *tail = rev;
}

/* A download comes back on the stream it was written through, which
 * cannot lend its bytes, so hashing it would read the whole file back
 * into the hash buffer.  Opened again to read with the mapping hint it
 * lends them where they lie, out of the page cache the write just
 * filled.  Under one hash chunk the file is a single read, cheaper
 * than another open, so it stays as it is; where the platform has no
 * mapping the new stream reads as the old one did. */
static void task_cloud_sync_fetched_lend(task_cloud_sync_fetch_state_t *rec)
{
   RFILE *lent;

   if (     filestream_get_size(rec->file) < CS_HASH_CHUNK
         || filestream_flush(rec->file) != 0)
      return;
   if (!(lent = filestream_open(rec->fetching, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS)))
      return;
   filestream_close(rec->file);
   rec->file = lent;
}

/* What a read left: @hash is the file's, empty when it could not be read
 * back. Ends the read, and what it was part of unless that goes on. */
static void task_cloud_sync_fetched_done(task_cloud_sync_state_t *sync_state,
      task_cloud_sync_fetch_state_t *rec, const char *hash)
{
   const char *key = CS_FILE_KEY(rec->server_file);

   if (rec->upload)
   {
      task_cloud_sync_fetch_discard(rec);
      if (task_cloud_sync_refused(rec, true, hash))
         return;
   }
   else if (rec->find)
   {
      /* Kept where the diff is to fetch it: this device has no such
       * file, or had another from the server. Sent once, that way. */
      const struct cloud_file *had  = cloud_manifest_find(sync_state->local_manifest, key);
      char                    *keep = NULL;
      if (     rec->local && hash[0] && !rec->version.same
            && (     !cloud_manifest_find(sync_state->current_manifest, key)
                 || (had && !string_is_empty(had->hash) && !string_is_equal(had->hash, hash))))
         keep = strdup(rec->fetching);
      if (!keep)
         task_cloud_sync_fetch_discard(rec);
      if (!hash[0] || !cloud_manifest_append_version(sync_state->server_manifest,
               key, hash, task_cloud_sync_version_name(&rec->version)))
      {
         retro_atomic_store_release_int(&sync_state->find_failed, 1);
         if (keep)
            task_cloud_sync_fetch_discard(rec);
         free(keep);
      }
      else
         sync_state->server_manifest->list[sync_state->server_manifest->size - 1].path = keep;
   }
   else if (!hash[0])
   {
      RARCH_WARN(CSPFX "Could not read the download of \"%s\" back.\n", key);
      task_cloud_sync_fetch_discard(rec);
      task_cloud_sync_keep_records(sync_state, key);
      sync_state->failures = true;
   }
   else if (task_cloud_sync_fetch_commit(rec, key, hash))
   {
      task_cloud_sync_journal_add(sync_state, key, hash);
      task_cloud_sync_fetched(sync_state, rec->server_file, key, hash,
            task_cloud_sync_version_name(&rec->version));
      if (rec->unlisted)
         sync_state->need_manifest_uploaded = true;
   }
   free(rec);
   task_cloud_sync_waiting_dec(sync_state);
}

/* What the diff saw in the place of the download @rec: NULL for none */
static const char *task_cloud_sync_fetched_expects(
      const task_cloud_sync_state_t *sync_state,
      const task_cloud_sync_fetch_state_t *rec)
{
   const struct cloud_file *seen = cloud_manifest_find(
         sync_state->current_manifest, CS_FILE_KEY(rec->server_file));
   return seen ? CS_FILE_HASH(seen) : NULL;
}

static void task_cloud_sync_fetch_cb(void *user_data, const char *path,
      bool success, RFILE *file);

/* The first of the queue is hashed, @hash: done, unless it is to replace
 * a file. A save made since the diff is no one's to replace, so that is
 * hashed next. */
static void task_cloud_sync_fetched_hashed(task_cloud_sync_state_t *sync_state,
      task_cloud_sync_fetch_state_t *rec, const char *hash)
{
   rec->file = NULL;
   /* Put together from more than one, and not what it is to be: another
    * file, or parts of two. All of it, once, tells. */
   if (     rec->version.resumed && hash[0]
         && !string_is_equal(hash, CS_FILE_HASH(rec->server_file)))
   {
      const char *key      = CS_FILE_KEY(rec->server_file);
      RARCH_LOG(CSPFX "Fetching %s again, from its start.\n", key);
      sync_state->fetched  = rec->next;
      task_cloud_sync_fetch_discard(rec);
      rec->version.keep    = false;
      rec->version.resumed = false;
      if (!cloud_sync_read(key, rec->fetching, &rec->version,
               task_cloud_sync_fetch_cb, rec))
         task_cloud_sync_fetched_done(sync_state, rec, "");
      return;
   }
   if (     hash[0] && !rec->upload && !rec->find
         && path_presence_soon(rec->local))
   {
      if (     sync_state->hash_buf
            && task_cloud_sync_fetched_expects(sync_state, rec)
            && (rec->file = filestream_open(rec->local, RETRO_VFS_FILE_ACCESS_READ,
                  RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS)))
      {
         rec->replaces = true;
         strlcpy(rec->hash, hash, sizeof(rec->hash));
         task_cloud_sync_hash_begin(&sync_state->hash_fetched, rec->file);
         return;
      }
      /* None was there, or it cannot be told what is */
      rec->written = true;
      rec->untold  = task_cloud_sync_fetched_expects(sync_state, rec)
            && path_is_share(rec->local);
   }
   sync_state->fetched = rec->next;
   task_cloud_sync_fetched_done(sync_state, rec, hash);
}

/* Hashes the downloads handed over, inside @b, finishing each fetch
 * once its file is hashed. */
static void task_cloud_sync_fetched_run(task_cloud_sync_state_t *sync_state,
      nbio_budget_t *b)
{
   task_cloud_sync_fetched_take(sync_state);
   while (sync_state->fetched)
   {
      task_cloud_sync_fetch_state_t *rec = sync_state->fetched;
      char                           hash[33];

      if (!sync_state->hash_buf)
         sync_state->hash_buf = (uint8_t*)malloc(CS_HASH_CHUNK);
      if (rec->replaces)
      {
         if (!task_cloud_sync_hash_step(&sync_state->hash_fetched,
                  sync_state->hash_buf, b, hash))
            return;
         filestream_close(rec->file);
         rec->file           = NULL;
         rec->written        = !string_is_equal(hash,
               task_cloud_sync_fetched_expects(sync_state, rec));
         /* Not read: an empty one has a hash */
         rec->untold         = !hash[0] && path_is_share(rec->local);
         sync_state->fetched = rec->next;
         task_cloud_sync_fetched_done(sync_state, rec, rec->hash);
         continue;
      }
      if (!rec->file)
      {
         if (rec->gone)
         {
            sync_state->fetched = rec->next;
            if (!task_cloud_sync_refused(rec, true, NULL))
            {
               task_cloud_sync_waiting_dec(sync_state);
               free(rec);
            }
            continue;
         }
         if (rec->look == CS_LOOK_SEND)
         {
            sync_state->fetched = rec->next;
            task_cloud_sync_send_looked(rec);
            continue;
         }
         /* The server has the file the read named, and sent none */
         if (rec->version.same)
         {
            strlcpy(hash, rec->version.have, sizeof(hash));
            task_cloud_sync_fetched_hashed(sync_state, rec, hash);
         }
         /* A refused upload or delete: asked of the driver here, as
          * every read is */
         else
         {
            sync_state->fetched = rec->next;
            task_cloud_sync_see_refused(rec);
         }
         continue;
      }
      /* Hashed by its driver as it came: not read back for that */
      if (rec->version.md5[0])
      {
         strlcpy(hash, rec->version.md5, sizeof(hash));
         /* The last of it may not have been written */
         if (filestream_close(rec->file) != 0)
            hash[0] = '\0';
         task_cloud_sync_fetched_hashed(sync_state, rec, hash);
         continue;
      }
      if (!sync_state->hash_fetched.file)
      {
         task_cloud_sync_fetched_lend(rec);
         if (sync_state->hash_buf)
            task_cloud_sync_hash_begin(&sync_state->hash_fetched, rec->file);
      }
      if (sync_state->hash_fetched.file)
      {
         if (!task_cloud_sync_hash_step(&sync_state->hash_fetched,
                  sync_state->hash_buf, b, hash))
            return;
      }
      else
      {
         /* no buffer: the whole file now, as before */
         char *h = task_cloud_sync_md5_rfile(rec->file);
         strlcpy(hash, h ? h : "", sizeof(hash));
         free(h);
      }
      filestream_close(rec->file);
      task_cloud_sync_fetched_hashed(sync_state, rec, hash);
   }
}

static void task_cloud_sync_fetch_cb(void *user_data, const char *path, bool success, RFILE *file)
{
   task_cloud_sync_fetch_state_t *fetch_state = (task_cloud_sync_fetch_state_t *)user_data;
   task_cloud_sync_state_t       *sync_state;

   if (!fetch_state)
      return;

   sync_state = fetch_state->sync_state;

   if (success && file)
   {
      /* hashed by the task thread, a chunk at a time; the fetch stays
       * in flight until then */
      task_cloud_sync_fetched_push(fetch_state, file);
      return;
   }
   else if (success && fetch_state->version.same)
   {
      /* The file the read named: for the task thread, as one sent */
      task_cloud_sync_fetched_push(fetch_state, NULL);
      return;
   }
   else if (fetch_state->upload)
   {
      if (file)
         filestream_close(file);
      task_cloud_sync_fetch_discard(fetch_state);
      /* None there: for the task thread, which sends the file or may ask
       * again */
      if (success)
      {
         if (fetch_state->look)
            fetch_state->look = CS_LOOK_SEND;
         else
            fetch_state->gone = true;
         task_cloud_sync_fetched_push(fetch_state, NULL);
         return;
      }
      task_cloud_sync_refused(fetch_state, false, NULL);
   }
   else if (fetch_state->find)
   {
      if (!success)
      {
         RARCH_WARN(CSPFX "Could not tell whether the server has \"%s\".\n", path);
         if (file)
            filestream_close(file);
         task_cloud_sync_fetch_discard(fetch_state);
         retro_atomic_store_release_int(&sync_state->find_failed, 1);
      }
   }
   else if (success && fetch_state->unlisted)
   {
      /* Nor is it asked for again: neither manifest has it from here on */
      RARCH_WARN(CSPFX "The server has no \"%s\" any more.\n", path);
      if (fetch_state->version.keep)
         task_cloud_sync_fetch_discard(fetch_state);
      sync_state->failures = true;
   }
   else if (success)
   {
      /* The drivers report success with no file only when the server
       * does not have it.  Keeping it in the server manifest would fail
       * the same fetch on every sync, so drop it there and leave the
       * local copy and local manifest alone: if this device has the
       * file, the next sync sees it as new here and uploads it. */
      RARCH_WARN(CSPFX "\"%s\" is in the server manifest but missing on the server, removing it from the manifest.\n", path);
      if (fetch_state->version.keep)
         task_cloud_sync_fetch_discard(fetch_state);
      sync_state->need_manifest_uploaded = true;
      sync_state->failures               = true;
   }
   else
   {
      /* On failure both manifests stay as they are, and the next sync
       * fetches again. Without its local record, a file we have would be
       * a conflict then. */
      RARCH_WARN(CSPFX "Failed to fetch \"%s\".\n", path);
      if (file)
         filestream_close(file);
      task_cloud_sync_fetch_keep(fetch_state);
      task_cloud_sync_keep_records(sync_state, path);
      sync_state->failures = true;
   }

   task_cloud_sync_waiting_dec(sync_state);

   free(fetch_state);
}

/* A fetch's state for the file at @path under @dir, whose directory is
 * made: where it goes, and where it is written until it is whole. With
 * @row, the server's, what an earlier fetch of that left there goes on. */
#define CS_NAME_MAX 143 /* of what there is, the least a name can be long */
static task_cloud_sync_fetch_state_t *task_cloud_sync_fetch_beside(
      task_cloud_sync_state_t *sync_state, const char *dir, const char *path,
      const struct cloud_file *row)
{
   /* Both paths in the state's own block, built in place */
   size_t                         _len, cap = strlen(dir) + strlen(path) + 2;
   task_cloud_sync_fetch_state_t *rec = (task_cloud_sync_fetch_state_t*)calloc(1,
         sizeof(*rec) + 2 * cap + STRLEN_CONST(CS_FETCHING_SUFFIX)
         + CS_PARTIAL_DIGITS + 1);
   char tag[CS_PARTIAL_DIGITS + 1];

   if (!rec)
      return NULL;
   rec->sync_state = sync_state;
   rec->local      = (char*)(rec + 1);
   rec->fetching   = rec->local + cap;
   _len            = fill_pathname_join_special(rec->local, dir, path, cap);
   if (_len + STRLEN_CONST(CS_FETCHING_SUFFIX) >= PATH_MAX_LENGTH)
   {
      free(rec);
      return NULL;
   }
   pathname_conform_slashes_to_os(rec->local);
   fill_pathname_basedir(rec->fetching, rec->local, cap);
   path_mkdir(rec->fetching);
   memcpy(rec->fetching, rec->local, _len);
   if (     _len + CS_PARTIAL_DIGITS + 1
               + STRLEN_CONST(CS_FETCHING_SUFFIX) < PATH_MAX_LENGTH
         && strlen(path_basename_nocompression(rec->local)) + CS_PARTIAL_DIGITS + 1
               + STRLEN_CONST(CS_FETCHING_SUFFIX) <= CS_NAME_MAX
         && task_cloud_sync_partial_tag(tag, sync_state, dir, row))
   {
      cloud_sync_version_t *v = &rec->version;
      rec->fetching[_len++]   = '.';
      memcpy(rec->fetching + _len, tag, CS_PARTIAL_DIGITS);
      _len    += CS_PARTIAL_DIGITS;
      v->keep  = true;
      v->known = !string_is_empty(row->version)
         && strlcpy(v->etag, row->version, sizeof(v->etag)) < sizeof(v->etag);
      if (!v->known)
         v->etag[0] = '\0';
   }
   memcpy(rec->fetching + _len, CS_FETCHING_SUFFIX, sizeof(CS_FETCHING_SUFFIX));
   return rec;
}

/* @unlisted: @server_file is the last sync's row, as the server has none */
static void task_cloud_sync_fetch_row(task_cloud_sync_state_t *sync_state,
      struct cloud_file *server_file, bool unlisted)
{
   size_t                         i;
   const char                    *dir         = NULL;
   struct tcs_root            *dirlist     = sync_state->dirlist;
   const char                    *key         = CS_FILE_KEY(server_file);
   /* The key from the server file is in "portable" format, use '/'.
    * Server-supplied; treat as untrusted. cloud_sync_manifest_key_path()
    * returns the relative path portion, or NULL for a malformed/traversal
    * key (NULL, no '/', empty, absolute, or containing "..") that would
    * otherwise let a hostile manifest write outside the cloud-sync base
    * directory via fill_pathname_join_special. Regression coverage:
    * samples/tasks/cloudsync/cloudsync_path_safety_test.c. */
   const char                    *path        = cloud_sync_manifest_key_path(key);
   task_cloud_sync_fetch_state_t *fetch_state;

   if (!path)
   {
      RARCH_WARN(CSPFX "Refusing malformed/traversal key from server: %s\n",
            key ? key : "(null)");
      task_cloud_sync_add_to_updated_manifest(sync_state, key, CS_FILE_HASH(server_file), true);
      sync_state->failures = true;
      return;
   }

   /* there is a weird thing that can happen, where the server file changes but
    * the manifest does not have the updated hash. in that case when the file is
    * downloaded we have an opportunity to check that the hash matches and
    * update the server manifest, and correct the issue. to do this the server
    * manifest cannot be updated early; only on error or after the download is
    * successful. on error just add to the updated manifest without marking
    * need_manifest_uplaod. */

   if (task_cloud_sync_should_ignore_file(key))
   {
      /* don't fetch a file we're supposed to ignore, even if the server has it */
      RARCH_LOG(CSPFX "Ignoring %s.\n", key);
      task_cloud_sync_add_to_updated_manifest(sync_state, key, CS_FILE_HASH(server_file), true);
      return;
   }
   RARCH_LOG(CSPFX "Fetching %s.\n", key);

   for (i = 0; dirlist && dirlist[i].name; i++)
   {
      if (string_starts_with(key, dirlist[i].name))
      {
         dir = dirlist[i].path;
         break;
      }
   }
   if (!dir)
   {
      /* how did this end up here? we don't know where to put it... */
      RARCH_WARN(CSPFX "Don't know where to put %s!\n", key);
      task_cloud_sync_add_to_updated_manifest(sync_state,
            key, CS_FILE_HASH(server_file), true);
      return;
   }

   /* One that is here already has the name it was given then */
   if (!(fetch_state = task_cloud_sync_fetch_beside(sync_state, dir, path,
               server_file->path ? NULL : server_file)))
   {
      RARCH_WARN(CSPFX "Wanted to fetch %s but failed.\n", key);
      task_cloud_sync_keep_records(sync_state, key);
      sync_state->failures = true;
      return;
   }
   fetch_state->server_file = server_file;
   fetch_state->unlisted    = unlisted;

   if (task_cloud_sync_defer_live_savefile(sync_state, key,
            fetch_state->local, CS_FILE_HASH(server_file)))
   {
      free(fetch_state);
      return;
   }

   /* Here already, from the look for the server's files: as one the
    * server did not have to send */
   if (server_file->path)
   {
      free(server_file->path);
      server_file->path = NULL;
      if (path_is_valid(fetch_state->fetching))
      {
         cloud_sync_version_t *v = &fetch_state->version;
         v->same  = true;
         v->known = !string_is_empty(server_file->version)
            && strlcpy(v->etag, server_file->version, sizeof(v->etag)) < sizeof(v->etag);
         strlcpy(v->have, server_file->hash, sizeof(v->have));
         task_cloud_sync_waiting_inc(sync_state);
         task_cloud_sync_fetched_push(fetch_state, NULL);
         return;
      }
   }

   if (cloud_sync_read(key, fetch_state->fetching, &fetch_state->version,
            task_cloud_sync_fetch_cb, fetch_state))
      task_cloud_sync_waiting_inc(sync_state);
   else
   {
      RARCH_WARN(CSPFX "Wanted to fetch %s but failed.\n", key);
      task_cloud_sync_keep_records(sync_state, key);
      sync_state->failures = true;
      free(fetch_state);
   }
}

static void task_cloud_sync_fetch_server_file(task_cloud_sync_state_t *sync_state)
{
   task_cloud_sync_fetch_row(sync_state,
         &sync_state->server_manifest->list[sync_state->server_idx], false);
}

/* @deleted: we no longer have the file, and the current one is another */
static void task_cloud_sync_resolve_conflict(
      task_cloud_sync_state_t *sync_state, bool deleted)
{
   struct cloud_file *server_file = &sync_state->server_manifest->list[sync_state->server_idx];
   int                resolution  = task_cloud_sync_was_held(sync_state,
         CS_FILE_KEY(server_file)) ? 0 : sync_state->conflict_resolution;

   if (resolution == 1)
   {
      /* Keep local: upload local file to server */
      RARCH_LOG(CSPFX "Conflict on %s, keeping local.\n", CS_FILE_KEY(server_file));
      if (deleted)
         task_cloud_sync_delete_server_file(sync_state);
      else
         task_cloud_sync_upload_current_file(sync_state);
   }
   else if (resolution == 2)
   {
      /* Keep server: download server file */
      RARCH_LOG(CSPFX "Conflict on %s, keeping server.\n", CS_FILE_KEY(server_file));
      if (!string_is_empty(CS_FILE_HASH(server_file)))
         task_cloud_sync_fetch_server_file(sync_state);
      /* What it has is a delete */
      else
         task_cloud_sync_follow_delete(sync_state);
   }
   else
   {
      /* Default: ignore the conflict, keep file out of local manifest.
       * A delete has nothing else to tell of it, and without its row
       * the server's would be one never seen here. */
      RARCH_WARN(CSPFX "Conflicting change of %s.\n", CS_FILE_KEY(server_file));
      task_cloud_sync_add_to_updated_manifest(sync_state, CS_FILE_KEY(server_file), CS_FILE_HASH(server_file), true);
      if (deleted)
         task_cloud_sync_add_to_updated_manifest(sync_state, CS_FILE_KEY(server_file),
               CS_FILE_HASH(&sync_state->local_manifest->list[sync_state->local_idx]), false);
      /* no need to mark need_manifest_uploaded, nothing changed */
      sync_state->conflicts = true;
   }
}

static void task_cloud_sync_upload_cb(void *user_data, const char *path, bool success, RFILE *file)
{
   task_cloud_sync_fetch_state_t *rec = (task_cloud_sync_fetch_state_t *)user_data;
   task_cloud_sync_state_t       *sync_state;

   if (file)
      filestream_close(file);

   if (!rec)
      return;
   sync_state = rec->sync_state;

   if (success)
   {
      /* need to update server manifest as well */
      const char *hash = CS_FILE_HASH(rec->server_file);

      /* Written to since it was hashed, or damaged on the way. Both
       * manifests say what the server has: next to that this device has
       * a change of its own, which the next sync sends. */
      if (     *rec->version.md5
            && !string_is_equal(rec->version.md5, hash))
      {
         RARCH_WARN(CSPFX "\"%s\" changed while it was uploaded, or was damaged on the way: the next sync compares it again.\n",
                  path);
         hash                 = rec->version.md5;
         sync_state->failures = true;
      }
      task_cloud_sync_add_own_rows(sync_state, path, hash,
            task_cloud_sync_version_name(&rec->version));
      sync_state->need_manifest_uploaded = true;
      RARCH_LOG(CSPFX "Uploading \"%s\" succeeded.\n", path);
      sync_state->uploads++;
   }
   else if (rec->version.refused)
   {
      /* Not the file this sync knew of: the task thread looks at what is
       * there (task_cloud_sync_see_refused()), and the upload stays in
       * flight until it has */
      RARCH_WARN(CSPFX "The server has another \"%s\" than the one to replace.\n", path);
      task_cloud_sync_fetched_push(rec, NULL);
      return;
   }
   else
   {
      task_cloud_sync_keep_records(sync_state, path);
      RARCH_WARN(CSPFX "Uploading \"%s\" failed.\n", path);
      sync_state->failures = true;
   }

   task_cloud_sync_large_end(rec);
   task_cloud_sync_waiting_dec(sync_state);
   free(rec);
}

/* What a refused upload or delete found on the server in its file's
 * place: @hash when @there, nothing when it is gone, and no answer without
 * @there or with an empty @hash. Ends the upload or delete, unless it is
 * asked again, which it says. */
static bool task_cloud_sync_refused(task_cloud_sync_fetch_state_t *rec,
      bool there, const char *hash)
{
   task_cloud_sync_state_t *sync_state = rec->sync_state;
   const char              *key        = CS_FILE_KEY(rec->server_file);
   bool                     same       = hash
      && string_is_equal(hash, CS_FILE_HASH(rec->server_file));
   bool                     outdated   = false;
   const struct cloud_file *synced;
   size_t                   idx;
   /* As in task_cloud_sync_check_server_current(): the next sync fetches */
   bool                     ruined     = there && !rec->deleting && !same
      && !string_is_empty(hash) && !string_is_equal(hash, CS_HASH_EMPTY)
      && sync_state->conflict_resolution != 1
      && task_cloud_sync_is_ruined(sync_state, rec->server_file);

   task_cloud_sync_large_end(rec);
   if (!there || (hash && !*hash))
   {
      RARCH_WARN(CSPFX "Could not tell what the server has for \"%s\".\n", key);
      task_cloud_sync_keep_records(sync_state, key);
      sync_state->failures = true;
      return false;
   }
   if (rec->deleting && !hash)
   {
      /* Gone already */
      RARCH_LOG(CSPFX "The server has no \"%s\" any more.\n", key);
      task_cloud_sync_add_own_rows(sync_state, key, NULL, NULL);
      sync_state->need_manifest_uploaded = true;
      return false;
   }
   /* This device's own, of a sync that was cut off before the manifest said
    * so, or empty as this device last had it: replaced as the one just read,
    * or as none, once */
   if (     !rec->deleting && !same && !rec->again && !ruined
         && (  task_cloud_sync_journal_has(sync_state, key, hash)
            || (  string_is_equal(hash, CS_HASH_EMPTY)
               && (synced = cloud_manifest_find(sync_state->local_manifest, key))
               && string_is_equal(synced->hash, hash))))
   {
      RFILE *file   = filestream_open(rec->server_file->path,
            RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);
      bool   looked = rec->look != 0;
      rec->again           = true;
      rec->look            = 0;
      rec->gone            = false;
      rec->file            = NULL;
      if (!hash)
      {
         rec->version.known   = true;
         rec->version.etag[0] = '\0';
      }
      RARCH_LOG(CSPFX "The server has \"%s\" as this device last left it.\n", key);
      if (file)
      {
         /* Not noted yet after a look */
         if (looked)
            task_cloud_sync_journal_add(sync_state, key, CS_FILE_HASH(rec->server_file));
         if (task_cloud_sync_send(rec, file))
            return true;
         filestream_close(file);
      }
      RARCH_WARN(CSPFX "Uploading \"%s\" failed.\n", key);
      task_cloud_sync_keep_records(sync_state, key);
      sync_state->failures = true;
      return false;
   }
   if (     rec->deleting
         && (same || task_cloud_sync_journal_has(sync_state, key, hash)))
   {
      /* The file the manifest has, under another version than the
       * manifest's: removed as the one just read, once */
      if (!rec->again)
      {
         rec->again           = true;
         rec->file            = NULL;
         rec->version.have[0] = '\0';
         if (cloud_sync_free(key, &rec->version, task_cloud_sync_delete_cb, rec))
            return true;
      }
      RARCH_WARN(CSPFX "Deleting \"%s\" failed.\n", key);
      task_cloud_sync_keep_records(sync_state, key);
      sync_state->failures = true;
      return false;
   }
   /* The server's file is empty, and its manifest does not say so: that
    * stays as it is, and this is a conflict unless ours is empty too */
   if (     string_is_equal(hash, CS_HASH_EMPTY)
         && !task_cloud_sync_confirmed_empty(sync_state,
               cloud_manifest_find(sync_state->server_manifest, key)))
   {
      if (same)
      {
         RARCH_LOG(CSPFX "\"%s\" is empty here and on the server.\n", key);
         if (cloud_manifest_search(sync_state->server_manifest, key, &idx))
            task_cloud_sync_add_to_updated_manifest(sync_state, key,
                  CS_FILE_HASH(&sync_state->server_manifest->list[idx]), true);
         task_cloud_sync_add_to_updated_manifest(sync_state, key, hash, false);
         return false;
      }
      RARCH_WARN(CSPFX "The server's \"%s\" is empty, not taking it for the save.\n", key);
      task_cloud_sync_keep_records(sync_state, key);
      sync_state->conflicts = true;
      return false;
   }
   if (same)
   {
      /* Ours already: an earlier sync got this far and no further, or
       * another device has the same file */
      RARCH_LOG(CSPFX "The server has this \"%s\" already.\n", key);
      task_cloud_sync_add_own_rows(sync_state, key, hash,
            task_cloud_sync_version_name(&rec->version));
      sync_state->need_manifest_uploaded = true;
      return false;
   }
   /* Another device's, or its delete: the server manifest says what is
    * there now and ours what we last had from it, which is a conflict
    * for this sync and for the next. Unless this device did not change
    * its own, a look found: then the next sync downloads the other. */
   if (hash)
      task_cloud_sync_add_server_row(sync_state, key, hash,
            task_cloud_sync_version_name(&rec->version), NULL, true);
   else if (cloud_manifest_search(sync_state->server_manifest, key, &idx))
      task_cloud_sync_add_to_updated_manifest(sync_state, key, NULL, true);
   if (cloud_manifest_search(sync_state->local_manifest, key, &idx))
   {
      const char *was  = CS_FILE_HASH(&sync_state->local_manifest->list[idx]);
      bool        mine = string_is_equal(was, CS_FILE_HASH(rec->server_file));
      outdated         = rec->look && mine;
      /* Not beside one begun anew: the next sync would send that over it */
      if (rec->deleting || mine || !task_cloud_sync_was_held(sync_state, key))
         task_cloud_sync_add_to_updated_manifest(sync_state, key, was, false);
   }
   sync_state->need_manifest_uploaded = true;
   if (ruined)
      RARCH_WARN(CSPFX "\"%s\" is empty or all zeros here, the next sync takes the server's.\n", key);
   else if (outdated)
      RARCH_LOG(CSPFX "The server has a newer \"%s\", for the next sync.\n", key);
   else
   {
      RARCH_WARN(CSPFX "Conflicting change of %s: another device %s it during this sync.\n",
            key, hash ? "replaced" : "deleted");
      sync_state->conflicts = true;
   }
   return false;
}

/* Reads what the server has in place of the file @rec's upload was to
 * replace, or its delete to remove: not sent where the server can tell
 * that it is the very file. The task thread. */
static void task_cloud_sync_see_refused(task_cloud_sync_fetch_state_t *rec)
{
   task_cloud_sync_state_t *sync_state = rec->sync_state;
   const char              *hash       = CS_FILE_HASH(rec->server_file);

   if (hash && strlen(hash) == 32)
      strlcpy(rec->version.have, hash, sizeof(rec->version.have));
   if (cloud_sync_read(CS_FILE_KEY(rec->server_file), rec->fetching,
            &rec->version, task_cloud_sync_fetch_cb, rec))
      return;
   task_cloud_sync_refused(rec, false, NULL);
   task_cloud_sync_waiting_dec(sync_state);
   free(rec);
}

/* Sends the file of @rec's upload, which the server was found not to have.
 * The task thread. */
static void task_cloud_sync_send_looked(task_cloud_sync_fetch_state_t *rec)
{
   task_cloud_sync_state_t *sync_state = rec->sync_state;
   const char              *key        = CS_FILE_KEY(rec->server_file);
   RFILE                   *file       = filestream_open(rec->server_file->path,
         RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);

   /* None, still */
   rec->look            = 0;
   rec->version.known   = true;
   rec->version.etag[0] = '\0';
   if (file)
   {
      task_cloud_sync_journal_add(sync_state, key, CS_FILE_HASH(rec->server_file));
      if (task_cloud_sync_send(rec, file))
         return;
      filestream_close(file);
   }
   task_cloud_sync_large_end(rec);
   RARCH_WARN(CSPFX "Uploading \"%s\" failed.\n", key);
   task_cloud_sync_keep_records(sync_state, key);
   sync_state->failures = true;
   task_cloud_sync_waiting_dec(sync_state);
   free(rec);
}

/* The version of @key the server is to replace with an upload: the one its
 * manifest has, none where the manifest has no such file, any where it
 * does not say or the player chose to keep this device's files. */
static void task_cloud_sync_version_to_replace(
      task_cloud_sync_state_t *sync_state, const char *key,
      cloud_sync_version_t *v)
{
   size_t                   idx;
   const struct cloud_file *row = NULL;

   v->known   = false;
   v->refused = false;
   v->etag[0] = '\0';
   if (sync_state->conflict_resolution == 1)
      return;
   if (cloud_manifest_search(sync_state->server_manifest, key, &idx))
      row = &sync_state->server_manifest->list[idx];
   if (!row || string_is_empty(row->hash))
      v->known = true;
   else if (row->version && *row->version
         && strlcpy(v->etag, row->version, sizeof(v->etag)) < sizeof(v->etag))
      v->known = true;
   else
      v->etag[0] = '\0';
}

/**
 * task_cloud_sync_upload_current_file:
 * @sync_state 	: pointer to the current sync task
 *
 * Uploads the current file to the cloud. The current file is defined
 * as whatever file is indicated by the current manifest (that is, the
 * local, actually true manifest) combined with whatever the iteration
 * variable indicates (the one specific to the current manifest).
 *
 * One the last sync had and the server's manifest does not is looked for
 * on the server first: the manifest can have been lost and made again by
 * a device that does not know the file. A server that refuses to replace
 * another device's makes a conflict of it even where this device changed
 * nothing, and one that cannot refuse loses it. One that a power loss has
 * ruined is looked for too: a sync that was cut off can have sent it whole.
 */
static void task_cloud_sync_upload_current_file(task_cloud_sync_state_t *sync_state)
{
   struct cloud_file *item     = &sync_state->current_manifest->list[sync_state->current_idx];
   const char       *path     = CS_FILE_KEY(item);
   const char       *filename = item->path;
   RFILE            *file;
   char              name[48];
   size_t            cap;
   const struct cloud_file       *row, *synced;
   task_cloud_sync_fetch_state_t *rec;

   if (task_cloud_sync_should_ignore_file(path))
   {
      RARCH_LOG(CSPFX "Ignoring \"%s\", not uploading.\n", path);
      return;
   }

#ifdef HAVE_BSV_MOVIE
   /* begun since it was hashed */
   if (movie_is_recorded_to(filename))
   {
      RARCH_LOG(CSPFX "Leaving \"%s\" for the next sync, it is being recorded to.\n", path);
      task_cloud_sync_keep_records(sync_state, path);
      return;
   }
#endif

   file = filestream_open(filename,
         RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);
   if (file && !item->hash)
      item->hash = task_cloud_sync_md5_rfile(file);
   if (!file || !item->hash)
   {
      size_t idx;
      RARCH_WARN(CSPFX "Could not read \"%s\", not uploading.\n", path);
      if (file)
         filestream_close(file);
      /* One never synced is no failure, a dangling link say */
      if (     cloud_manifest_search(sync_state->server_manifest, path, &idx)
            || cloud_manifest_search(sync_state->local_manifest, path, &idx))
      {
         task_cloud_sync_keep_records(sync_state, path);
         sync_state->failures = true;
      }
      return;
   }

   RARCH_LOG(CSPFX "Uploading \"%s\".\n", path);

   /* The upload's own, with where a look at the server's file would go
    * should the upload be refused */
   snprintf(name, sizeof(name), "cloudsync-u%u" CS_FETCHING_SUFFIX,
         (unsigned)sync_state->current_idx);
   cap = strlen(sync_state->dir_core_assets) + strlen(name) + 2;
   if ((rec = (task_cloud_sync_fetch_state_t*)calloc(1, sizeof(*rec) + cap)))
   {
      rec->sync_state  = sync_state;
      rec->server_file = item;
      rec->fetching    = (char*)(rec + 1);
      rec->upload      = true;
      fill_pathname_join_special(rec->fetching, sync_state->dir_core_assets, name, cap);
      task_cloud_sync_version_to_replace(sync_state, path, &rec->version);
   }

   task_cloud_sync_waiting_inc(sync_state);
   /* A server without a manifest was asked for every file already */
   row    = cloud_manifest_find(sync_state->server_manifest, path);
   synced = cloud_manifest_find(sync_state->local_manifest, path);
   if (     rec && sync_state->conflict_resolution != 1
         && !sync_state->server_unlisted
         && (  (!row && !string_is_empty(CS_FILE_HASH(synced)))
            || (  string_is_empty(CS_FILE_HASH(row))
               && task_cloud_sync_is_ruined(sync_state, item))))
   {
      rec->look = CS_LOOK_ASK;
      task_cloud_sync_large_begin(rec);
      filestream_close(file);
      task_cloud_sync_fetched_push(rec, NULL);
      return;
   }
   if (rec)
      task_cloud_sync_journal_add(sync_state, path, item->hash);
   filestream_seek(file, 0, SEEK_SET);
   if (!rec || !task_cloud_sync_send(rec, file))
   {
      task_cloud_sync_keep_records(sync_state, path);
      filestream_close(file);
      task_cloud_sync_waiting_dec(sync_state);
      sync_state->failures = true;
      RARCH_WARN(CSPFX "Uploading \"%s\" failed.\n", path);
      free(rec);
   }
}

/* Returns false when the local file was left in place, in which case the
 * caller must not record the delete as sync'd. */
static bool task_cloud_sync_delete_current_file(task_cloud_sync_state_t *sync_state)
{
   struct cloud_file *item        = &sync_state->current_manifest->list[sync_state->current_idx];
   struct cloud_file *server_file = &sync_state->server_manifest->list[sync_state->server_idx];
   bool cloud_sync_destructive   = sync_state->destructive;
   bool dated;
   int64_t written;

   if (task_cloud_sync_defer_live_savefile(sync_state, CS_FILE_KEY(item),
            item->path, CS_FILE_HASH(server_file)))
      return false;

   /* Written since this sync began, it need not be what was hashed: the
    * next one tells. A date to come tells nothing. */
   dated = path_get_mtime(item->path, &written);
   if (     dated
         && written > sync_state->start_date
         && written <= (int64_t)time(NULL))
   {
      RARCH_LOG(CSPFX "Leaving \"%s\" for the next sync, it was written to during this one.\n",
            CS_FILE_KEY(item));
      task_cloud_sync_carry_manifests_forward(sync_state, CS_FILE_KEY(item),
            CS_FILE_HASH(server_file));
      return false;
   }

   RARCH_WARN(CSPFX "Server has deleted \"%s\", so shall we.\n", CS_FILE_KEY(item));

   /* Without its date, nothing says that it was not written to: on a share,
    * where asking for that can fail, it stays */
   if (     (!dated && path_is_share(item->path))
         || (cloud_sync_destructive
            ? (filestream_delete(item->path) != 0)
            : !task_cloud_sync_backup_file(item, sync_state->dir_core_assets, NULL, NULL)))
   {
      RARCH_ERR(CSPFX "Keeping \"%s\", the local file could not be removed.\n",
            CS_FILE_KEY(item));
      task_cloud_sync_carry_manifests_forward(sync_state, CS_FILE_KEY(item),
            CS_FILE_HASH(server_file));
      sync_state->failures = true;
      return false;
   }

   return true;
}

/* Removes the file that the server says is deleted. The server's manifest
 * goes on saying so: a device that has yet to hear of it would send the
 * file again. */
static void task_cloud_sync_follow_delete(task_cloud_sync_state_t *sync_state)
{
   const char *key = CS_FILE_KEY(&sync_state->server_manifest->list[sync_state->server_idx]);
   if (!task_cloud_sync_delete_current_file(sync_state))
      return;
   task_cloud_sync_add_to_updated_manifest(sync_state, key, NULL, true);
   task_cloud_sync_add_to_updated_manifest(sync_state, key, NULL, false);
}

/* Whether a power loss has left @item empty, or zeros for its contents.
 * An empty one of another kind may be one that was cleared. */
static bool task_cloud_sync_is_ruined(task_cloud_sync_state_t *sync_state,
      const struct cloud_file *item)
{
   int64_t got  = 0;
   int64_t size = 0;
   bool    ret  = true;
   RFILE  *file;
   if (     !sync_state->hash_buf
         && !(sync_state->hash_buf = (uint8_t*)malloc(CS_HASH_CHUNK)))
      return false;
   if (!(file = filestream_open(item->path, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      return false;
   while (ret && (got = filestream_read(file, sync_state->hash_buf,
               size ? CS_HASH_CHUNK : 512)) > 0)
   {
      const uint8_t *s = sync_state->hash_buf;
      /* each octet is the one before it, and the first is zero */
      ret   = !s[0] && !memcmp(s, s + 1, (size_t)got - 1);
      size += got;
   }
   /* A share that is gone can end a read early without an error */
   ret = ret && got == 0 && filestream_get_size(file) == size;
   filestream_close(file);
   return ret
      && (size || task_cloud_sync_is_save(CS_FILE_KEY(item)));
}

static void task_cloud_sync_check_server_current(task_cloud_sync_state_t *sync_state, bool include_local)
{
   bool server_changed, current_changed;
   struct cloud_file *server_file  = &sync_state->server_manifest->list[sync_state->server_idx];
   struct cloud_file *local_file   = NULL;
   struct cloud_file *current_file = &sync_state->current_manifest->list[sync_state->current_idx];
   const char       *filename     = current_file->path;
   RFILE            *file;

   if (task_cloud_sync_should_ignore_file(CS_FILE_KEY(server_file)))
   {
      RARCH_LOG(CSPFX "Ignoring \"%s\" (despite possible conflict).\n", CS_FILE_KEY(server_file));
      return;
   }

   /* normally hashed already, a chunk at a time, before this step */
   if (!current_file->hash)
   {
      file = filestream_open(filename,
            RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);
      if (file)
      {
         current_file->hash = task_cloud_sync_md5_rfile(file);
         filestream_close(file);
      }
      if (!current_file->hash)
      {
         RARCH_WARN(CSPFX "Could not read \"%s\", leaving it alone.\n", filename);
         task_cloud_sync_keep_records(sync_state, CS_FILE_KEY(server_file));
         sync_state->failures = true;
         return;
      }
   }

   if (string_is_equal(CS_FILE_HASH(server_file), CS_FILE_HASH(current_file)))
   {
      char was[CLOUD_MANIFEST_WAS_SIZE];
      was[0] = '\0';
      /* This device's own, of a sync that was cut off before it said so */
      if (     server_file->was
            && task_cloud_sync_journal_has(sync_state, CS_FILE_KEY(server_file),
               CS_FILE_HASH(server_file)))
      {
         strlcpy(was, server_file->was, sizeof(was));
         cloud_manifest_own(was);
      }
      task_cloud_sync_add_to_updated_manifest(sync_state, CS_FILE_KEY(current_file), CS_FILE_HASH(current_file), true);
      task_cloud_sync_add_server_row(sync_state, CS_FILE_KEY(current_file), CS_FILE_HASH(current_file),
            NULL, *was ? was : NULL, false);
      /* No need to mark need_manifest_uploaded, nothing changed */
      return;
   }

   /* Nothing that the player has done: neither sent over the server's, nor
    * a conflict with it. The player can still have the local side kept. */
   if (     sync_state->conflict_resolution != 1
         && !string_is_empty(CS_FILE_HASH(server_file))
         && task_cloud_sync_is_ruined(sync_state, current_file))
   {
      RARCH_WARN(CSPFX "\"%s\" is empty or all zeros here, taking the server's.\n",
            CS_FILE_KEY(server_file));
      task_cloud_sync_fetch_server_file(sync_state);
      return;
   }

   /* This device's own, whatever the local manifest says of it */
   if (task_cloud_sync_journal_has(sync_state, CS_FILE_KEY(server_file),
            CS_FILE_HASH(server_file)))
   {
      task_cloud_sync_upload_current_file(sync_state);
      return;
   }

   if (!include_local)
   {
      task_cloud_sync_resolve_conflict(sync_state, false);
      return;
   }

   local_file      = &sync_state->local_manifest->list[sync_state->local_idx];
   server_changed  = !string_is_equal(CS_FILE_HASH(local_file), CS_FILE_HASH(server_file));
   current_changed = !string_is_equal(CS_FILE_HASH(local_file), CS_FILE_HASH(current_file));

   /* Back after it was lost with its directory: deleted since */
   if (     string_is_empty(CS_FILE_HASH(server_file))
         && string_is_empty(CS_FILE_HASH(local_file))
         && string_is_equal(local_file->was, CS_FILE_HASH(current_file)))
      task_cloud_sync_follow_delete(sync_state);
   else if (current_changed
         && (server_changed || task_cloud_sync_was_held(sync_state, CS_FILE_KEY(server_file))))
      task_cloud_sync_resolve_conflict(sync_state, false);
   else if (current_changed)
      task_cloud_sync_upload_current_file(sync_state);
   /* Sent by this device, and the server's manifest has forgotten: sent
    * again, to find what is there now if that is another's */
   else if (cloud_manifest_undone(local_file->was, server_file))
      task_cloud_sync_upload_current_file(sync_state);
   /* Sent by this device, but the one there took no notice of it: both
    * were synced at the same time */
   else if (cloud_manifest_skipped(local_file->was, CS_FILE_HASH(local_file),
            server_file->was))
      task_cloud_sync_resolve_conflict(sync_state, false);
   else if (!string_is_empty(CS_FILE_HASH(server_file)))
      task_cloud_sync_fetch_server_file(sync_state);
   else
      task_cloud_sync_follow_delete(sync_state);
}

static void task_cloud_sync_delete_cb(void *user_data, const char *path, bool success, RFILE *file)
{
   task_cloud_sync_fetch_state_t *rec = (task_cloud_sync_fetch_state_t *)user_data;
   task_cloud_sync_state_t       *sync_state;

   if (!rec)
      return;
   sync_state = rec->sync_state;

   if (success)
   {
      RARCH_LOG(CSPFX "Deleting \"%s\" succeeded.\n", path);
      /* need to update server manifest. we don't set the hash as that indicates a
       * deleted file. need to update the local manifest to indicate we sync'd that
       * it is deleted */
      task_cloud_sync_add_own_rows(sync_state, path, NULL, NULL);
      sync_state->need_manifest_uploaded = true;
   }
   else if (rec->version.refused)
   {
      /* Not the file this sync knew of: the task thread looks at what is
       * there (task_cloud_sync_see_refused()), and the delete stays in
       * flight until it has */
      RARCH_WARN(CSPFX "The server has another \"%s\" than the one to delete.\n", path);
      task_cloud_sync_fetched_push(rec, NULL);
      return;
   }
   else
   {
      task_cloud_sync_keep_records(sync_state, path);
      RARCH_WARN(CSPFX "Deleting \"%s\" failed.\n", path);
      sync_state->failures = true;
   }
   task_cloud_sync_waiting_dec(sync_state);
   free(rec);
}

static void task_cloud_sync_delete_server_file(task_cloud_sync_state_t *sync_state)
{
   struct cloud_file *server_file = &sync_state->server_manifest->list[sync_state->server_idx];
   const char       *key = CS_FILE_KEY(server_file);
   char              name[48];
   size_t            cap;
   task_cloud_sync_fetch_state_t *rec;

   if (task_cloud_sync_should_ignore_file(key))
   {
      RARCH_LOG(CSPFX "Ignoring \"%s\", instead of removing from server.\n", key);
      task_cloud_sync_keep_records(sync_state, key);
      return;
   }

   RARCH_LOG(CSPFX "Deleting \"%s\".\n", key);

   /* The delete's own, as an upload's */
   snprintf(name, sizeof(name), "cloudsync-d%u" CS_FETCHING_SUFFIX,
         (unsigned)sync_state->server_idx);
   cap = strlen(sync_state->dir_core_assets) + strlen(name) + 2;
   if ((rec = (task_cloud_sync_fetch_state_t*)calloc(1, sizeof(*rec) + cap)))
   {
      rec->sync_state  = sync_state;
      rec->server_file = server_file;
      rec->fetching    = (char*)(rec + 1);
      rec->upload      = true;
      rec->deleting    = true;
      fill_pathname_join_special(rec->fetching, sync_state->dir_core_assets, name, cap);
      task_cloud_sync_version_to_replace(sync_state, key, &rec->version);
   }

   task_cloud_sync_journal_add(sync_state, key, NULL);
   task_cloud_sync_waiting_inc(sync_state);
   if (!rec || !cloud_sync_free(key, &rec->version, task_cloud_sync_delete_cb, rec))
   {
      task_cloud_sync_keep_records(sync_state, key);
      /* we don't mark need_manifest_uploaded here, nothing has changed */
      sync_state->failures = true;
      task_cloud_sync_waiting_dec(sync_state);
      free(rec);
   }
}

/* The server's list, a line a file: the key, and after a tab each, its
 * version and its MD5 where the server said them. */
static cloud_manifest_t *task_cloud_sync_parse_list(RFILE *file)
{
   int64_t           len  = file ? filestream_get_size(file) : 0;
   cloud_manifest_t *list = (cloud_manifest_t*)calloc(1, sizeof(*list));
   char             *buf  = NULL;
   char             *line, *end;

   if (     !list || len < 0
         || !(buf = (char*)malloc((size_t)len + 1))
         || (len && filestream_read(file, buf, len) != len))
   {
      cloud_manifest_free(list);
      free(buf);
      return NULL;
   }
   buf[len] = '\0';
   for (line = buf; *line; line = end)
   {
      char *version, *md5 = NULL;
      if ((end = strchr(line, '\n')))
         *end++ = '\0';
      else
         end = line + strlen(line);
      if ((version = strchr(line, '\t')))
      {
         *version++ = '\0';
         if ((md5 = strchr(version, '\t')))
            *md5++ = '\0';
      }
      if (     *line
            && !cloud_manifest_append_version(list, line,
               md5 && strlen(md5) == 32 ? md5 : NULL, version ? version : ""))
      {
         cloud_manifest_free(list);
         free(buf);
         return NULL;
      }
   }
   free(buf);
   cloud_manifest_sort(list);
   return list;
}

static void task_cloud_sync_list_cb(void *user_data, const char *path,
      bool success, RFILE *file)
{
   task_cloud_sync_state_t *sync_state = (task_cloud_sync_state_t *)user_data;
   char                     list_path[PATH_MAX_LENGTH];

   if (!sync_state)
      return;
   if (success && !(sync_state->listed = task_cloud_sync_parse_list(file)))
      success = false;
   if (file)
      filestream_close(file);
   fill_pathname_join_special(list_path, sync_state->dir_core_assets,
         "cloudsync-list" CS_FETCHING_SUFFIX, sizeof(list_path));
   filestream_delete(list_path);
   /* Without it, the files this device knows of are looked for */
   if (!success)
      RARCH_WARN(CSPFX "The server did not list its files.\n");
   else
      RARCH_LOG(CSPFX "The server lists %u files.\n", (unsigned)sync_state->listed->size);
   task_cloud_sync_waiting_set(sync_state, 0);
}

/* Asks the server for the next file of the list. */
static void task_cloud_sync_find_next(task_cloud_sync_state_t *sync_state)
{
   cloud_manifest_t              *find   = sync_state->find;
   struct cloud_file             *row    = &find->list[sync_state->find_idx];
   struct cloud_file             *want   = NULL;
   struct cloud_file             *listed = NULL;
   task_cloud_sync_fetch_state_t *fetch_state = NULL;
   const char                    *have   = NULL;
   const char                    *path;
   char                           name[48];
   size_t                         i, cap;

   /* The same file from each list */
   for (; sync_state->find_idx < find->size
         && !cloud_manifest_compare(&find->list[sync_state->find_idx], row);
         sync_state->find_idx++)
   {
      struct cloud_file *r = &find->list[sync_state->find_idx];
      if (r->version)
         listed = r;
      else
      {
         /* One deleted here is asked for too: another device may have made
          * it again */
         want = r;
         if (r->hash && strlen(r->hash) == 32)
            have = r->hash;
      }
   }

   if (task_cloud_sync_should_ignore_file(row->key))
      return;
   if (sync_state->listed)
   {
      /* Not one of the server's: nothing to ask it */
      if (!(want = listed))
         return;
      /* The file this device last had, by the server's own word */
      if (have && string_is_equal(listed->hash, have))
      {
         if (!cloud_manifest_append_version(sync_state->server_manifest,
                  row->key, have, listed->version))
            retro_atomic_store_release_int(&sync_state->find_failed, 1);
         return;
      }
   }

   /* Read to where the diff would fetch it, to stay if it does; one deleted
    * here has no directory there to be made for a mere question */
   if (want->hash && (path = cloud_sync_manifest_key_path(want->key)))
      for (i = 0; sync_state->dirlist[i].name; i++)
         if (string_starts_with(want->key, sync_state->dirlist[i].name))
         {
            fetch_state = task_cloud_sync_fetch_beside(sync_state,
                  sync_state->dirlist[i].path, path, NULL);
            break;
         }
   if (fetch_state && task_cloud_sync_is_live(fetch_state->local))
   {
      free(fetch_state);
      fetch_state = NULL;
   }
   if (!fetch_state)
   {
      snprintf(name, sizeof(name), "cloudsync-%u" CS_FETCHING_SUFFIX,
            (unsigned)sync_state->find_idx);
      cap = strlen(sync_state->dir_core_assets) + strlen(name) + 2;
      if (!(fetch_state = (task_cloud_sync_fetch_state_t*)calloc(1, sizeof(*fetch_state) + cap)))
      {
         retro_atomic_store_release_int(&sync_state->find_failed, 1);
         return;
      }
      fetch_state->sync_state = sync_state;
      fetch_state->fetching   = (char*)(fetch_state + 1);
      fill_pathname_join_special(fetch_state->fetching, sync_state->dir_core_assets, name, cap);
   }
   fetch_state->server_file = want;
   fetch_state->find        = true;
   /* Not sent by a server that can tell it has this very file */
   if (have)
      strlcpy(fetch_state->version.have, have, sizeof(fetch_state->version.have));
   if (cloud_sync_read(want->key, fetch_state->fetching, &fetch_state->version,
            task_cloud_sync_fetch_cb, fetch_state))
      task_cloud_sync_waiting_inc(sync_state);
   else
   {
      retro_atomic_store_release_int(&sync_state->find_failed, 1);
      free(fetch_state);
   }
}

/* What the last sync knew to be deleted, and the server does not have, the
 * manifest made for it says too. False when out of memory. */
static bool task_cloud_sync_find_gone(task_cloud_sync_state_t *sync_state)
{
   cloud_manifest_t       *server = sync_state->server_manifest;
   const cloud_manifest_t *local  = sync_state->local_manifest;
   size_t                  i, j   = 0, n;

   cloud_manifest_sort(server);
   n = server->size;
   for (i = 0; local && i < local->size; i++)
   {
      const struct cloud_file *row = &local->list[i];
      /* The list was not searched for what this sync does not cover */
      if (     !string_is_empty(row->hash)
            || (sync_state->listed && !task_cloud_sync_key_in_scope(sync_state, row->key)))
         continue;
      while (j < n && cloud_manifest_compare(&server->list[j], row) < 0)
         j++;
      if (     (j >= n || cloud_manifest_compare(&server->list[j], row) != 0)
            && !cloud_manifest_append(server, NULL, row->key, NULL))
         return false;
   }
   cloud_manifest_sort(server);
   return true;
}

/* Makes the manifest the server does not have from the files it does,
 * and goes on to the diff with it. One answer missing and nothing is
 * synced: what was not seen could be replaced. */
static void task_cloud_sync_find_server_files(task_cloud_sync_state_t *sync_state,
      nbio_budget_t *b)
{
   if (!sync_state->find)
   {
      /* What the server has, by its own list where it has one */
      if (!sync_state->list_asked)
      {
         char list_path[PATH_MAX_LENGTH];
         sync_state->list_asked = true;
         fill_pathname_join_special(list_path, sync_state->dir_core_assets,
               "cloudsync-list" CS_FETCHING_SUFFIX, sizeof(list_path));
         task_cloud_sync_waiting_set(sync_state, 1);
         if (cloud_sync_list(list_path, task_cloud_sync_list_cb, sync_state))
            return;
         task_cloud_sync_waiting_set(sync_state, 0);
      }
      /* Nothing else is in flight yet: the list is still to come */
      if (task_cloud_sync_waiting_get(sync_state))
         return;
      if (!task_cloud_sync_find_list(sync_state))
      {
         sync_state->failures = true;
         task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
         return;
      }
   }
   while (     sync_state->find_idx < sync_state->find->size
            && !retro_atomic_load_acquire_int(&sync_state->find_failed)
            && task_cloud_sync_waiting_get(sync_state) < cloud_sync_transfers()
            && task_nbio_slice_within_budget(b, 0, 0))
      task_cloud_sync_find_next(sync_state);

   if (task_cloud_sync_waiting_get(sync_state))
      return;
   if (     retro_atomic_load_acquire_int(&sync_state->find_failed)
         || (     sync_state->find_idx >= sync_state->find->size
               && !task_cloud_sync_find_gone(sync_state)))
   {
      sync_state->failures    = true;
      sync_state->fatal_error = "Cannot read the files on the server";
      task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
   }
   else if (sync_state->find_idx >= sync_state->find->size)
   {
      if (sync_state->listed)
         RARCH_LOG(CSPFX "The server has %u files of this sync's.\n",
               (unsigned)sync_state->server_manifest->size);
      else
         RARCH_LOG(CSPFX "The server has %u of %u files.\n",
               (unsigned)sync_state->server_manifest->size,
               (unsigned)sync_state->find->size);
      sync_state->need_manifest_uploaded = true;
      task_cloud_sync_diff_begin(sync_state);
   }
}

static void task_cloud_sync_maybe_ignore(task_cloud_sync_state_t *sync_state)
{
   bool found;

   if (!sync_state->dirlist)
      return;

   /* What a directory left alone does have is not sent either: a save
    * begun without the one the server has must not replace it */
   if (sync_state->current_manifest && sync_state->unread
         && sync_state->unread->size)
      while (     sync_state->current_idx < sync_state->current_manifest->size
            && !task_cloud_sync_key_in_scope(sync_state, CS_FILE_KEY(
                  &sync_state->current_manifest->list[sync_state->current_idx])))
         sync_state->current_idx++;

   if (sync_state->local_manifest)
   {
      for (found = false; !found && sync_state->local_idx < sync_state->local_manifest->size; )
      {
         struct cloud_file *local_file  = &sync_state->local_manifest->list[sync_state->local_idx];
         const char *key = CS_FILE_KEY(local_file);
         found = task_cloud_sync_key_in_scope(sync_state, key);
         /* we have a record of doing a sync for this file but now no longer
          * wish to sync it. keep the record? might as well, in case the option
          * gets turned back on later. */
         if (!found)
         {
            task_cloud_sync_add_to_updated_manifest(sync_state, key, CS_FILE_HASH(local_file), false);
            sync_state->local_idx++;
         }
      }
   }

   if (sync_state->server_manifest)
   {
      for (found = false; !found && sync_state->server_idx < sync_state->server_manifest->size; )
      {
         struct cloud_file *server_file  = &sync_state->server_manifest->list[sync_state->server_idx];
         const char *key = CS_FILE_KEY(server_file);
         found = task_cloud_sync_key_in_scope(sync_state, key);
         /* must keep the server's manifest complete */
         if (!found)
         {
            task_cloud_sync_add_to_updated_manifest(sync_state, key, CS_FILE_HASH(server_file), true);
            sync_state->server_idx++;
            sync_state->server_skipped++;
         }
      }
   }
}

/* The hash by which the file of @row, gone here and deleted on the server,
 * is known when it is back, or NULL: one lost with its directory, and not
 * deleted by the player, is not to be sent as a new one. */
static const char *task_cloud_sync_lost_hash(
      const task_cloud_sync_state_t *sync_state, const struct cloud_file *row)
{
   const cloud_manifest_t *local = sync_state->local_manifest;
   size_t                  i;
   if (string_is_empty(row->hash))
      return row->was;
   for (i = 0; i < local->size; i++)
      if (     string_starts_with(local->list[i].key, CS_RECORD_HELD)
            && string_starts_with_case_insensitive(row->key,
               local->list[i].key + STRLEN_CONST(CS_RECORD_HELD)))
         return row->hash;
   return NULL;
}

static void task_cloud_sync_diff_next(task_cloud_sync_state_t *sync_state)
{
   int server_local_key_cmp;
   int server_current_key_cmp;
   int current_local_key_cmp;
   struct cloud_file *server_file  = NULL;
   struct cloud_file *local_file   = NULL;
   struct cloud_file *current_file = NULL;

   /* Move past files that are deliberately not being sync'd. In the current
    * state only a directory left alone has any, but there may be in the server
    * or local state.
    * If there are in the server state, make sure to leave them in the server's
    * manifest. */
   task_cloud_sync_maybe_ignore(sync_state);

   if (   sync_state->server_manifest
       && sync_state->server_idx < sync_state->server_manifest->size)
      server_file = &sync_state->server_manifest->list[sync_state->server_idx];
   if (   sync_state->local_manifest
       && sync_state->local_idx < sync_state->local_manifest->size)
      local_file = &sync_state->local_manifest->list[sync_state->local_idx];
   if (   sync_state->current_manifest
       && sync_state->current_idx < sync_state->current_manifest->size)
      current_file = &sync_state->current_manifest->list[sync_state->current_idx];

   if (!server_file && !local_file && !current_file)
   {
      RARCH_LOG(CSPFX "Finished processing manifests.\n");
      task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_UPDATE_MANIFESTS);
      return;
   }

   /* Doing a three-way diff of sorted lists of files. grab the first one from
    * each, resolve any difference, move on. */
   server_local_key_cmp = cloud_manifest_compare(server_file, local_file);

   if (server_local_key_cmp < 0)
   {
      /* server has a file not in the last sync'd manifest */
      server_current_key_cmp = cloud_manifest_compare(server_file, current_file);
      if (server_current_key_cmp < 0)
      {
         /* the server has a file we don't have, we check the hash */
         if (!string_is_empty(CS_FILE_HASH(server_file)))
            task_cloud_sync_fetch_server_file(sync_state);
         else
         {
            /* it's deleted on the server, remember that and mark the sync of the delete */
            task_cloud_sync_add_to_updated_manifest(sync_state, CS_FILE_KEY(server_file), NULL, true);
            task_cloud_sync_add_to_updated_manifest(sync_state, CS_FILE_KEY(server_file), NULL, false);
            /* we don't mark need_manifest_uploaded here, nothing has changed */
         }
         sync_state->server_idx++;
      }
      else if (server_current_key_cmp == 0)
      {
         /* the server has a file that we also have locally but haven't fetched from the server previously */
         task_cloud_sync_check_server_current(sync_state, false);
         sync_state->server_idx++;
         sync_state->current_idx++;
      }
      else
      {
         /* we have a file locally that the server doesn't have */
         task_cloud_sync_upload_current_file(sync_state);
         sync_state->current_idx++;
      }
   }
   else if (server_local_key_cmp == 0)
   {
      /* we've seen this file from the server before */
      current_local_key_cmp = cloud_manifest_compare(current_file, local_file);
      if (current_local_key_cmp < 0)
      {
         /* we have a file locally that the server doesn't have */
         task_cloud_sync_upload_current_file(sync_state);
         sync_state->current_idx++;
      }
      else if (current_local_key_cmp == 0)
      {
         /* we're all looking at the same file */
         task_cloud_sync_check_server_current(sync_state, true);
         sync_state->current_idx++;
         sync_state->local_idx++;
         sync_state->server_idx++;
      }
      else
      {
         /* the file has been deleted locally */
         if (!string_is_empty(CS_FILE_HASH(server_file)))
         {
            if (string_is_empty(CS_FILE_HASH(local_file)))
               /* previously saw the delete, now it's resurrected */
               task_cloud_sync_fetch_server_file(sync_state);
            else if (   string_is_equal(CS_FILE_HASH(server_file), CS_FILE_HASH(local_file))
                     || task_cloud_sync_journal_has(sync_state,
                        CS_FILE_KEY(server_file), CS_FILE_HASH(server_file)))
               /* server didn't change, delete from the server */
               task_cloud_sync_delete_server_file(sync_state);
            else
               /* the server changed and local deleted, that's a conflict */
               task_cloud_sync_resolve_conflict(sync_state, true);
         }
         else
         {
            /* already deleted, oh well */
            task_cloud_sync_add_to_updated_manifest(sync_state, CS_FILE_KEY(server_file), NULL, true);
            task_cloud_sync_add_server_row(sync_state, CS_FILE_KEY(server_file), NULL, NULL,
                  task_cloud_sync_lost_hash(sync_state, local_file), false);
            /* we don't mark need_manifest_uploaded here, nothing has changed */
         }
         sync_state->local_idx++;
         sync_state->server_idx++;
      }
   }
   else
   {
      /* the server is missing a file that we've sync'd before? should have at
       * least had a deleted record? assume the server state got reset and treat
       * as a missing file on the server */
      current_local_key_cmp = cloud_manifest_compare(current_file, local_file);
      if (current_local_key_cmp < 0)
      {
         task_cloud_sync_upload_current_file(sync_state);
         sync_state->current_idx++;
      }
      else if (current_local_key_cmp == 0)
      {
         task_cloud_sync_upload_current_file(sync_state);
         sync_state->current_idx++;
         sync_state->local_idx++;
      }
      /* Keep Server is for what the server has, and its manifest can have
       * been made anew by a device that did not know of the file */
      else if (sync_state->conflict_resolution == 2
            && !sync_state->server_unlisted
            && !string_is_empty(CS_FILE_HASH(local_file))
            && task_cloud_sync_was_held(sync_state, CS_FILE_KEY(local_file))
            && !task_cloud_sync_should_ignore_file(CS_FILE_KEY(local_file)))
      {
         task_cloud_sync_fetch_row(sync_state, local_file, true);
         sync_state->local_idx++;
      }
      else
      {
         /* this is odd, it exists in the last sync manifest but not on the
          * server and not on disk? wtf? */
         RARCH_WARN(CSPFX "%s only exists in previous manifest?\n", CS_FILE_KEY(local_file));
         sync_state->local_idx++;
      }
   }
}

static void task_cloud_sync_update_manifest_cb(void *user_data, const char *path, bool success, RFILE *file)
{
   task_cloud_sync_state_t *sync_state = (task_cloud_sync_state_t *)user_data;

   if (file)
      filestream_close(file);

   if (!sync_state)
      return;

   /* `success` used to be ignored here: a failed server-manifest upload
    * was logged as a success and never set ->failures, so the task
    * finished titled "Cloud Sync finished" while the server's record of
    * what this device holds was left behind.  Every other completion
    * callback in this file honours it. */
   if (success)
   {
      RARCH_LOG(CSPFX "Uploading updated manifest succeeded.\n");
      /* Only now is the local manifest true.  See
       * task_cloud_sync_commit_local_manifest(). */
      task_cloud_sync_commit_local_manifest(sync_state);
   }
   /* Refused where another device has replaced it since it was read, by
    * the drivers that can ask for that: read once more, merged and sent */
   else if (sync_state->manifest_tries < CS_MANIFEST_TRIES)
   {
      RARCH_WARN(CSPFX "Uploading updated manifest failed, reading it again.\n");
      sync_state->manifest_tries++;
      sync_state->server_read_again = false;
      task_cloud_sync_waiting_set(sync_state, 0);
      return;
   }
   else
   {
      RARCH_ERR(CSPFX "Uploading updated manifest failed.\n");
      sync_state->failures = true;
   }

   task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
   task_cloud_sync_waiting_set(sync_state, 0);
}

static RFILE *task_cloud_sync_write_updated_manifest(cloud_manifest_t *manifest, char *path)
{
   rjsonwriter_t *writer = NULL;
   size_t         idx    = 0;
   RFILE *file           = filestream_open(path,
         RETRO_VFS_FILE_ACCESS_READ_WRITE, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (!file)
      return NULL;

   if (!(writer = rjsonwriter_open_filestream(file)))
   {
      filestream_close(file);
      return NULL;
   }

   /* since we may be transferring files at the same time,
    * the newly created manifest might be out of order */
   cloud_manifest_sort(manifest);

   rjsonwriter_raw(writer, "[\n", 2);

   for (; idx < manifest->size; idx++)
   {
      struct cloud_file *item = &manifest->list[idx];

      if (idx)
         rjsonwriter_raw(writer, ",\n", 2);

      rjsonwriter_add_spaces(writer, 2);
      rjsonwriter_raw(writer, "{\n", 2);

      rjsonwriter_add_spaces(writer, 4);
      rjsonwriter_add_string(writer, "path");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_add_string(writer, CS_FILE_KEY(item));
      rjsonwriter_raw(writer, ",\n", 2);

      /* Ahead of the hash, and never without one: a build that knows no
       * versions takes the last string in a row for its hash */
      if (!string_is_empty(item->version) && !string_is_empty(item->hash))
      {
         rjsonwriter_add_spaces(writer, 4);
         rjsonwriter_add_string(writer, "etag");
         rjsonwriter_raw(writer, ": ", 2);
         rjsonwriter_add_string(writer, item->version);
         rjsonwriter_raw(writer, ",\n", 2);
      }
      /* Likewise ahead of it; a file deleted has "" for one */
      if (!string_is_empty(item->was))
      {
         rjsonwriter_add_spaces(writer, 4);
         rjsonwriter_add_string(writer, "was");
         rjsonwriter_raw(writer, ": ", 2);
         rjsonwriter_add_string(writer, item->was);
         rjsonwriter_raw(writer, ",\n", 2);
      }
      /* The local one's alone, and likewise */
      if (item->mtime > 0 && !string_is_empty(item->hash))
      {
         char stat[48];
         snprintf(stat, sizeof(stat), "%" PRId64 ":%" PRId64, item->bytes, item->mtime);
         rjsonwriter_add_spaces(writer, 4);
         rjsonwriter_add_string(writer, "stat");
         rjsonwriter_raw(writer, ": ", 2);
         rjsonwriter_add_string(writer, stat);
         rjsonwriter_raw(writer, ",\n", 2);
      }

      rjsonwriter_add_spaces(writer, 4);
      rjsonwriter_add_string(writer, "hash");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_add_string(writer, CS_FILE_HASH(item));
      rjsonwriter_raw(writer, "\n", 1);

      rjsonwriter_add_spaces(writer, 2);
      rjsonwriter_raw(writer, "}", 1);
   }

   rjsonwriter_raw(writer, "\n]\n", 3);

   /* What the writer has left goes to the stream, and what that has to
    * the file: only then has a full disk said so, and an incomplete
    * manifest is neither to be uploaded nor to replace another. */
   if (!rjsonwriter_free(writer) || filestream_flush(file) != 0)
   {
      RARCH_ERR(CSPFX "Failed to write \"%s\".\n", path);
      filestream_close(file);
      return NULL;
   }

   RARCH_LOG(CSPFX "Wrote \"%s\".\n", path);

   return file;
}

/* Replaces the local manifest with @manifest; when false, the old one is
 * still there. */
static bool task_cloud_sync_write_local_manifest(
      const task_cloud_sync_state_t *sync_state, cloud_manifest_t *manifest)
{
   /* both paths in one heap block: the task runs on small stacks */
   char  *manifest_path = (char*)malloc(2 * PATH_MAX_LENGTH);
   char  *tmp_path      = manifest_path + PATH_MAX_LENGTH;
   RFILE *file;

   if (!manifest_path)
      return false;

   task_cloud_sync_manifest_filename(manifest_path, PATH_MAX_LENGTH, false,
         sync_state->dir_core_assets);

   /* Write the new manifest beside the old one and rename it into
    * place.  Written in place, a crash, full disk or power cut part
    * way through left an empty or truncated manifest.local, which the
    * next sync can only throw away (see
    * task_cloud_sync_read_local_manifest()).  With the rename, the old
    * manifest stays intact until the new one is complete, and keeping
    * the old one is the safe outcome described below. */
   if (strlcpy(tmp_path, manifest_path, PATH_MAX_LENGTH) >= PATH_MAX_LENGTH
         || strlcat(tmp_path, ".tmp", PATH_MAX_LENGTH) >= PATH_MAX_LENGTH)
   {
      RARCH_ERR(CSPFX "Local manifest path too long.\n");
      free(manifest_path);
      return false;
   }

   if ((file = task_cloud_sync_write_updated_manifest(manifest, tmp_path)))
   {
      if (     filestream_close(file) == 0
            && path_sync(tmp_path)
            && filestream_rename(tmp_path, manifest_path) == 0)
      {
         free(manifest_path);
         return true;
      }
      RARCH_ERR(CSPFX "Failed to replace \"%s\" with \"%s\".\n",
            manifest_path, tmp_path);
   }
   else
      RARCH_ERR(CSPFX "Failed to write local manifest to \"%s\".\n", tmp_path);

   filestream_delete(tmp_path);
   free(manifest_path);
   return false;
}

/* Notes the size and date of each file that the updated local manifest has
 * the hash of. Those of a file written to as late as this sync say nothing:
 * dates are in whole seconds, two on some disks, and it may be written to
 * again in the same one. */
#define CS_STAT_AGE 3
static void task_cloud_sync_note_stats(task_cloud_sync_state_t *sync_state)
{
   size_t i;
   cloud_manifest_t *local = sync_state->updated_local_manifest;
   for (i = 0; local && i < local->size; i++)
   {
      struct cloud_file       *row  = &local->list[i];
      const struct cloud_file *seen = task_cloud_sync_same_name(sync_state->current_manifest, row->key);
      /* Not looked at this time */
      if (!seen)
         seen = task_cloud_sync_same_name(sync_state->local_manifest, row->key);
      /* A root that this sync left out keeps its date */
      if (string_starts_with(row->key, CS_RECORD_ROOT))
      {
         if (row->mtime <= 0 && seen)
         {
            row->bytes = seen->bytes;
            row->mtime = seen->mtime;
         }
         continue;
      }
      row->mtime = 0;
      if (     seen && seen->mtime > 0 && !string_is_empty(row->hash)
            && seen->mtime <= sync_state->start_date - CS_STAT_AGE
            && string_is_equal(seen->hash, row->hash))
      {
         row->bytes = seen->bytes;
         row->mtime = seen->mtime;
      }
   }
}

/**
 * task_cloud_sync_commit_local_manifest:
 *
 * Writes the "what this device had at the end of the last sync" record.
 *
 * Deliberately not called before the server manifest upload has
 * completed.  It used to be written first, unconditionally, and a
 * failed server upload then left the local manifest asserting hashes
 * the server had never been told about.  The next sync reads that as
 * local == current and local != server, concludes the server changed,
 * and fetches - so a transient upload failure could pull an older
 * server copy over a newer local file.  Leaving the local manifest
 * behind instead means the next sync re-examines the same files and
 * re-uploads, which is wasteful and safe rather than quiet and lossy.
 */
static void task_cloud_sync_commit_local_manifest(task_cloud_sync_state_t *sync_state)
{
   if (     !task_cloud_sync_record_roots(sync_state, sync_state->updated_local_manifest)
         || !task_cloud_sync_record_held(sync_state))
   {
      sync_state->failures = true;
      return;
   }
   cloud_manifest_sort(sync_state->updated_local_manifest);
   task_cloud_sync_note_stats(sync_state);
   if (!task_cloud_sync_write_local_manifest(sync_state,
            sync_state->updated_local_manifest))
      sync_state->failures = true;
   else
      task_cloud_sync_journal_settle(sync_state);
}

static void task_cloud_sync_manifest_again_cb(void *user_data, const char *path,
      bool success, RFILE *file)
{
   task_cloud_sync_state_t *sync_state = (task_cloud_sync_state_t *)user_data;

   if (!sync_state)
      return;
   if (success && file && filestream_get_size(file) > 0
         && !(sync_state->server_now = task_cloud_sync_create_manifest(file, NULL)))
      success = false;
   if (file)
      filestream_close(file);
   if (success)
      sync_state->server_read_again = true;
   else
   {
      RARCH_ERR(CSPFX "Could not read the server manifest again, not replacing it.\n");
      sync_state->failures = true;
      task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
   }
   task_cloud_sync_waiting_set(sync_state, 0);
}

/* Whether two manifests say the same of a file; no row is unlike a row
 * without a hash, which is a file deleted. */
static bool task_cloud_sync_same_row(const struct cloud_file *a,
      const struct cloud_file *b)
{
   if (!a || !b)
      return a == b;
   return string_is_equal(a->hash ? a->hash : "", b->hash ? b->hash : "");
}

/* Puts what other devices have changed in the server's manifest during
 * this sync into the one about to replace it. Where one changed a file
 * this sync changed too, its word stands and the file leaves the local
 * manifest, which makes it a conflict from the next sync on. */
static bool task_cloud_sync_merge_manifest(task_cloud_sync_state_t *sync_state)
{
   /* as it was, as it is, and as this sync would have it */
   cloud_manifest_t *list[3];
   size_t            at[3] = { 0, 0, 0 };
   cloud_manifest_t *merged;
   size_t            i;

   if (!sync_state->server_now)
      return true;
   if (!(merged = (cloud_manifest_t*)calloc(1, sizeof(*merged))))
      return false;

   list[0] = sync_state->server_manifest;
   list[1] = sync_state->server_now;
   list[2] = sync_state->updated_server_manifest;
   for (i = 0; i < 3; i++)
      cloud_manifest_sort(list[i]);
   cloud_manifest_sort(sync_state->updated_local_manifest);

   for (;;)
   {
      struct cloud_file *row[3];
      struct cloud_file *first = NULL;
      struct cloud_file *keep;
      const char              *version;
      const char              *was;

      for (i = 0; i < 3; i++)
      {
         row[i] = list[i] && at[i] < list[i]->size ? &list[i]->list[at[i]] : NULL;
         if (row[i] && (!first || cloud_manifest_compare(row[i], first) < 0))
            first = row[i];
      }
      if (!first)
         break;
      for (i = 0; i < 3; i++)
      {
         if (row[i] && cloud_manifest_compare(row[i], first) != 0)
            row[i] = NULL;
         if (row[i])
            at[i]++;
      }

      keep = row[2];
      /* An empty file found there, which this sync leaves out */
      if (!keep && sync_state->server_unlisted)
         keep = row[1];
      else if (!task_cloud_sync_same_row(row[0], row[1]))
      {
         keep = row[1];
         if (     !task_cloud_sync_same_row(row[0], row[2])
               && !task_cloud_sync_same_row(row[1], row[2]))
         {
            cloud_manifest_t *local = sync_state->updated_local_manifest;
            RARCH_WARN(CSPFX "\"%s\" was changed by another device during this sync.\n", first->key);
            sync_state->conflicts = true;
            if (cloud_manifest_search(local, first->key, &i))
            {
               /* in place: the list stays sorted */
               struct cloud_file row_gone = local->list[i];
               memmove(&local->list[i], &local->list[i + 1],
                     (local->size - 1 - i) * sizeof(*local->list));
               local->list[local->size - 1] = row_gone;
               cloud_manifest_pop(local);
            }
         }
      }
      /* The same file in both: theirs is the later word on its version */
      if (     keep && keep == row[2] && row[1] && row[1]->version
            && task_cloud_sync_same_row(row[1], row[2]))
         version = row[1]->version;
      else
         version = keep ? keep->version : NULL;
      was = keep ? keep->was : NULL;
      if (keep && keep == row[1] && !was && row[2] && task_cloud_sync_same_row(row[1], row[2]))
         was = row[2]->was;
      /* As this sync has it: handed over, that list goes */
      if (keep && keep == row[2] && version == keep->version)
      {
         struct cloud_file *into = cloud_manifest_push(merged);
         if (!into)
         {
            cloud_manifest_free(merged);
            return false;
         }
         *into = *keep;
         memset(keep, 0, sizeof(*keep));
      }
      else if (     keep
            && (  !cloud_manifest_append_version(merged, keep->key, keep->hash, version)
               || (was && !(merged->list[merged->size - 1].was = strdup(was)))))
      {
         cloud_manifest_free(merged);
         return false;
      }
   }
   cloud_manifest_free(sync_state->updated_server_manifest);
   sync_state->updated_server_manifest = merged;
   return true;
}

static bool task_cloud_sync_same_manifest(const cloud_manifest_t *a,
      const cloud_manifest_t *b)
{
   size_t i, n = a ? a->size : 0;
   if (n != (b ? b->size : 0))
      return false;
   for (i = 0; i < n; i++)
      if (     cloud_manifest_compare(&a->list[i], &b->list[i]) != 0
            || !task_cloud_sync_same_row(&a->list[i], &b->list[i])
            || !string_is_equal(
               a->list[i].version ? a->list[i].version : "",
               b->list[i].version ? b->list[i].version : ""))
         return false;
   return true;
}

static void task_cloud_sync_update_manifests(task_cloud_sync_state_t *sync_state)
{
   char   manifest_path[PATH_MAX_LENGTH];
   RFILE *file   = NULL;

   /* The diff is over and nothing is in flight: the manifests are
    * read from here on, so they take what was added to them. */
   task_cloud_sync_fold_manifest_adds(sync_state);
   task_cloud_sync_inherit_versions(sync_state);

   if (retro_atomic_load_acquire_int(&sync_state->rows_lost))
   {
      RARCH_ERR(CSPFX "Out of memory, not replacing the manifests.\n");
      task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
      return;
   }

   if (sync_state->need_manifest_uploaded)
   {
      task_cloud_sync_manifest_filename(manifest_path, sizeof(manifest_path), true,
            sync_state->dir_core_assets);
      if (!sync_state->server_read_again)
      {
         /* A further try starts from what the last one merged with */
         if (sync_state->manifest_tries)
         {
            task_cloud_sync_found_discard(sync_state->server_manifest);
            cloud_manifest_free(sync_state->server_manifest);
            sync_state->server_manifest = sync_state->server_now;
            sync_state->server_now      = NULL;
         }
         task_cloud_sync_waiting_set(sync_state, 1);
         if (!cloud_sync_read(MANIFEST_FILENAME_SERVER, manifest_path,
                  &sync_state->manifest_version,
                  task_cloud_sync_manifest_again_cb, sync_state))
            task_cloud_sync_manifest_again_cb(sync_state, NULL, false, NULL);
         return;
      }
      cloud_manifest_sort(sync_state->server_now);
      /* Nobody replaced it: the server will not have ours */
      if (     sync_state->manifest_tries
            && task_cloud_sync_same_manifest(sync_state->server_manifest,
               sync_state->server_now))
      {
         RARCH_ERR(CSPFX "Uploading updated manifest failed.\n");
         sync_state->failures = true;
         task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
         return;
      }
      if (!task_cloud_sync_merge_manifest(sync_state))
      {
         RARCH_ERR(CSPFX "Out of memory, not replacing the server manifest.\n");
         sync_state->failures = true;
         task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
         return;
      }
      RARCH_LOG(CSPFX "Uploading updated manifest to server...\n");
      file = task_cloud_sync_write_updated_manifest(sync_state->updated_server_manifest, manifest_path);
      /* task_cloud_sync_write_updated_manifest() returns NULL when the
       * manifest cannot be opened for writing or the json writer cannot
       * be attached to it. filestream_seek() dereferences the stream
       * without a NULL check, so bail out the same way a failed upload
       * does instead of crashing the task thread. */
      if (!file)
      {
         RARCH_ERR(CSPFX "Failed to write updated manifest to \"%s\".\n",
               manifest_path);
         sync_state->failures = true;
         task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
         return;
      }
      filestream_seek(file, 0, SEEK_SET);
      task_cloud_sync_waiting_set(sync_state, 1);
      if (!cloud_sync_update(MANIFEST_FILENAME_SERVER, file,
               &sync_state->manifest_version,
               task_cloud_sync_update_manifest_cb, sync_state))
      {
         RARCH_ERR(CSPFX "Uploading updated manifest failed.\n");
         filestream_close(file);
         task_cloud_sync_waiting_set(sync_state, 0);
         sync_state->failures = true;
         /* Dispatch failed, so the callback will not run and the local
          * manifest is deliberately left unwritten. */
         task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
      }
      return;
   }

   /* Nothing to tell the server, so nothing to wait for: the local
    * manifest is already true and can be written here. */
   task_cloud_sync_commit_local_manifest(sync_state);
   task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
}

/* The title of a sync that held directories names the first one, by its
 * last part where the whole key is long, and counts the others */
static void task_cloud_sync_held_title(const task_cloud_sync_state_t *sync_state,
      char *s, size_t len)
{
   char        dir[64];
   size_t      i, _len, max;
   unsigned    held = 0;
   const char *beg, *key = NULL;
   for (i = 0; sync_state->unread && i < sync_state->unread->size; i++)
      if (sync_state->unread->list[i].hash && !held++)
         key = sync_state->unread->list[i].key;
   if (!key)
      return;
   max = held > 1 ? CS_TITLE_KEY_COUNT : CS_TITLE_KEY;
   beg = key;
   if (utf8len(key) > max + 1 || strlen(key) > sizeof(dir))
      for (beg = key + strlen(key) - 1; beg > key && beg[-1] != '/'; beg--) { }
   _len = utf8cpy(dir, sizeof(dir), beg, max);
   while (_len && (dir[_len - 1] == '/' || dir[_len - 1] == ' '))
      dir[--_len] = '\0';
   snprintf(s, len, msg_hash_to_str(held > 1
            ? MSG_CLOUD_SYNC_FILES_MISSING_MORE
            : MSG_CLOUD_SYNC_FILES_MISSING), dir, held - 1);
}

static void task_cloud_sync_end_handler(void *user_data, const char *path, bool success, RFILE *file)
{
   retro_task_t            *task       = (retro_task_t *)user_data;
   task_cloud_sync_state_t *sync_state = NULL;
   retro_time_t             end_time   = cpu_features_get_time_usec();

   if (!task)
      return;

   if ((sync_state = (task_cloud_sync_state_t *)task->state))
   {
      char title[256];
      bool lost = sync_state->failures
         && cloud_sync_server_status() == CLOUD_SYNC_SERVER_LOST;
      if (lost && sync_state->fatal_error)
         sync_state->fatal_error = CS_TITLE_LOST;
      if (sync_state->fatal_error)
      {
         strlcpy(title, sync_state->fatal_error, sizeof(title));
         task_set_error(task, strdup(sync_state->fatal_error));
      }
      else
      {
         bool   failures = sync_state->failures && !lost;
         size_t _len     = lost
            ? strlcpy_lit(title, CS_TITLE_LOST, sizeof(title))
            : strlcpy_lit(title, "Cloud Sync finished", sizeof(title));
         if (lost && sync_state->conflicts)
            _len += strlcpy_lit(title + _len, ",", sizeof(title) - _len);
         if (failures || sync_state->conflicts)
            _len += strlcpy_lit(title + _len, " with ", sizeof(title) - _len);
         if (failures)
            _len += strlcpy_lit(title + _len, "failures", sizeof(title) - _len);
         if (failures && sync_state->conflicts)
            _len += strlcpy_lit(title + _len, " and ", sizeof(title) - _len);
         if (sync_state->conflicts)
            strlcpy_lit(title + _len, "conflicts", sizeof(title) - _len);
         task_cloud_sync_held_title(sync_state, title, sizeof(title));
      }
      task_cloud_sync_title(task, title);

      /* Inside the guard: every field below belongs to sync_state, and
       * the branch above exists precisely because task->state can be
       * NULL here. */
      RARCH_LOG(CSPFX "Finished after %lld.%06lld seconds, %d files uploaded, %d files downloaded.\n",
            (end_time - sync_state->start_time) / 1000 / 1000,
            (end_time - sync_state->start_time) % (1000 * 1000),
            sync_state->uploads, sync_state->downloads);
   }

   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void task_cloud_sync_task_step(retro_task_t *task,
      task_cloud_sync_state_t *sync_state, nbio_budget_t *b)
{
   enum task_cloud_sync_phase phase = task_cloud_sync_phase_get(sync_state);

   /* We can transfer more than one file at a time.  Both loads are
    * acquire: completion callbacks may transition `phase` and drop
    * `waiting` concurrently with this poll, and everything they
    * published beforehand is visible once the loads observe it. */
   if (task_cloud_sync_waiting_get(sync_state) >
         ((     phase == CLOUD_SYNC_PHASE_DIFF
             || phase == CLOUD_SYNC_PHASE_FIND_SERVER_FILES) ? cloud_sync_transfers() - 1 : 0))
   {
      /* Until a transfer is done; downloads left to hash keep it going */
      if (!sync_state->fetched)
         task_queue_park(task, CS_PARK_USEC);
      return;
   }

   if (task_get_flags(task) & RETRO_TASK_FLG_FINISHED)
       goto task_finished;

   switch (task_cloud_sync_phase_get(sync_state))
   {
      case CLOUD_SYNC_PHASE_BEGIN:
         if (*sync_state->server_id)
         {
            char server_id[33];
            task_cloud_sync_server_id(server_id, config_get_ptr());
            if (!string_is_equal(server_id, sync_state->server_id))
            {
               RARCH_WARN(CSPFX "The server was changed before the sync began, leaving both alone.\n");
               sync_state->failures = true;
               task_cloud_sync_title(task, "Cloud Sync cancelled: the server was changed");
               goto task_finished;
            }
         }
         cloud_sync_wake_set(sync_state->ident);
         task_cloud_sync_waiting_set(sync_state, 1);
         if (!cloud_sync_begin(task_cloud_sync_begin_handler, task))
         {
            RARCH_WARN(CSPFX "Could not begin.\n");
            sync_state->failures = true;
            task_cloud_sync_title(task, "Cloud Sync failed");
            goto task_finished;
         }
         break;
      case CLOUD_SYNC_PHASE_FETCH_SERVER_MANIFEST:
         task_cloud_sync_fetch_server_manifest(sync_state);
         break;
      case CLOUD_SYNC_PHASE_READ_LOCAL_MANIFEST:
         task_cloud_sync_read_local_manifest(sync_state);
         break;
      case CLOUD_SYNC_PHASE_BUILD_CURRENT_MANIFEST:
         task_cloud_sync_build_current_manifest(sync_state, b);
         break;
      case CLOUD_SYNC_PHASE_FIND_SERVER_FILES:
         task_cloud_sync_find_server_files(sync_state, b);
         if (     task_cloud_sync_phase_get(sync_state) == CLOUD_SYNC_PHASE_FIND_SERVER_FILES
               && sync_state->find
               && sync_state->find_idx >= sync_state->find->size
               && !sync_state->fetched)
            task_queue_park(task, CS_PARK_USEC);
         break;
      case CLOUD_SYNC_PHASE_DIFF:
         {
            /* As many steps as the shared I/O window allows; a step
             * waits until its file is hashed, and no more transfers are
             * in flight than the driver has it. Each chunk and each step is one
             * unit of the window. */
            while (     task_cloud_sync_phase_get(sync_state) == CLOUD_SYNC_PHASE_DIFF
                     && task_cloud_sync_waiting_get(sync_state) < cloud_sync_transfers()
                     && task_cloud_sync_hash_current(sync_state, b)
                     && !task_cloud_sync_large_waits(sync_state)
                     && task_nbio_slice_within_budget(b, 0, 0))
               task_cloud_sync_diff_next(sync_state);
         }
         /* After the steps, not before: the step that finishes the diff
          * moves on to UPDATE_MANIFESTS, and a figure taken ahead of it
          * would be the last one the bar ever shows. */
         task_cloud_sync_update_progress(task);
         break;
      case CLOUD_SYNC_PHASE_UPDATE_MANIFESTS:
         task_cloud_sync_update_manifests(sync_state);
         break;
      case CLOUD_SYNC_PHASE_END:
         task_cloud_sync_waiting_set(sync_state, 1);
         if (!cloud_sync_end(task_cloud_sync_end_handler, task))
         {
            RARCH_WARN(CSPFX "Could not end?!\n");
            sync_state->failures = true;
            goto task_finished;
         }
         break;
   }

   return;

task_finished:
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void task_cloud_sync_task_handler(retro_task_t *task)
{
   task_cloud_sync_state_t *sync_state;
   nbio_budget_t            b;

   if (!task)
      return;
   if (!(sync_state = (task_cloud_sync_state_t *)task->state))
   {
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }

   /* One window per run, shared by the results of calls a blocking
    * driver finished on its worker, the downloads being hashed and the
    * diff; every run makes at least one unit of progress. The results'
    * handlers run here, on this thread, before the in-flight count is
    * read. */
   task_nbio_slice_open(&b);
   cloud_sync_poll(task_nbio_slice_within_budget, &b);
   task_cloud_sync_fetched_run(sync_state, &b);
   if (!(task_get_flags(task) & RETRO_TASK_FLG_FINISHED))
   {
      bool waits = cloud_sync_server_status() == CLOUD_SYNC_SERVER_WAITS;
      if (waits != sync_state->waits)
         task_cloud_sync_title(task,
               waits ? "Cloud Sync: waiting for the server" : CS_TITLE);
      sync_state->waits = waits;
   }
   task_cloud_sync_task_step(task, sync_state, &b);
   task_nbio_slice_close(&b);
}

/* @after: the sync it was asked for during, or NULL */
static bool task_push_cloud_sync_with_mode(int conflict_resolution,
      task_cloud_sync_state_t *after, retro_task_callback_t cb, void *cb_data);
static task_cloud_sync_state_t *task_cloud_sync_find_active(void);
static bool task_cloud_sync_in_place(const task_cloud_sync_state_t *sync_state);

/* Starts what was asked for during @sync_state, which is through. A choice
 * is for the conflicts and the held directories of that sync alone: not for
 * another server's or directory's, nor for a sync begun since. */
static void task_cloud_sync_push_next(retro_task_t *task,
      task_cloud_sync_state_t *sync_state)
{
   char        server_id[33];
   const char *why      = NULL;
   int         mode     = sync_state->next_sync - 1;
   bool        in_place = task_cloud_sync_in_place(sync_state);

   task_cloud_sync_server_id(server_id, config_get_ptr());
   if (!mode)
   {
      if (!string_is_equal(server_id, sync_state->next_server_id))
         why = "the server was changed since";
   }
   else if (runloop_get_flags() & RUNLOOP_FLAG_SHUTDOWN_INITIATED)
      why = "RetroArch is closing";
   else if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
      why = "that one was cancelled";
   else if (!in_place)
      why = "the server or a directory was changed since";
   else if (task_cloud_sync_find_active())
      why = "another has begun since";

   if (why)
      RARCH_WARN(CSPFX "Not running the sync asked for during the last one: %s.\n", why);
   else
      task_push_cloud_sync_with_mode(mode, in_place ? sync_state : NULL,
            NULL, NULL);
}

/* Runs on the main thread before the state is released. A sync that
 * failed, or finished with failures or conflicts, reports its title -
 * the sync's own summary - as the error. */
static void task_cloud_sync_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   task_cloud_sync_state_t *sync_state = (task_cloud_sync_state_t *)task->state;

   if (sync_state && sync_state->cb)
   {
      if (!error && (sync_state->failures || sync_state->conflicts))
         error = task->title ? task->title : "Cloud Sync failed";
      sync_state->cb(task, NULL, sync_state->cb_data, error);
   }

   if (sync_state && sync_state->next_sync)
      task_cloud_sync_push_next(task, sync_state);
}

/* Releases the sync's state when the task retires. Every manifest owns
 * its entries' hashes: an entry added to the updated manifests is a
 * copy of the hash it was given. */
static void task_cloud_sync_cleanup(retro_task_t *task)
{
   task_cloud_sync_state_t *sync_state = (task_cloud_sync_state_t *)task->state;

   if (!sync_state)
      return;
   task->state = NULL;

   /* A sync that ended before its manifests were read: what was added
    * goes into them all the same, to be freed with them. */
   task_cloud_sync_fold_manifest_adds(sync_state);

   task_cloud_sync_found_discard(sync_state->server_manifest);
   if (sync_state->server_manifest)
      cloud_manifest_free(sync_state->server_manifest);
   if (sync_state->server_now)
      cloud_manifest_free(sync_state->server_now);
   if (sync_state->listed)
      cloud_manifest_free(sync_state->listed);
   if (sync_state->local_manifest)
      cloud_manifest_free(sync_state->local_manifest);
   if (sync_state->ahead)
   {
      retro_atomic_store_release_int(&sync_state->ahead->stop, 1);
      task_cloud_sync_ahead_release(sync_state->ahead);
   }
   else if (sync_state->current_manifest)
      cloud_manifest_free(sync_state->current_manifest);
   if (sync_state->updated_server_manifest)
      cloud_manifest_free(sync_state->updated_server_manifest);
   if (sync_state->updated_local_manifest)
      cloud_manifest_free(sync_state->updated_local_manifest);
   if (sync_state->journal_file)
      filestream_close(sync_state->journal_file);
   cloud_manifest_free(sync_state->journal);
   if (sync_state->unread)
      cloud_manifest_free(sync_state->unread);
   if (sync_state->emptied)
      cloud_manifest_free(sync_state->emptied);
   if (sync_state->unheld)
      cloud_manifest_free(sync_state->unheld);
   if (sync_state->find)
      cloud_manifest_free(sync_state->find);
   free(sync_state->dirlist);
   task_cloud_sync_walk_free(sync_state);
   if (sync_state->hash_cur.file)
      filestream_close(sync_state->hash_cur.file);
   task_cloud_sync_fetched_take(sync_state);
   while (sync_state->fetched)
   {
      task_cloud_sync_fetch_state_t *rec = sync_state->fetched;
      sync_state->fetched = rec->next;
      if (rec->file)
         filestream_close(rec->file);
      task_cloud_sync_fetch_discard(rec);
      free(rec);
   }
   free(sync_state->hash_buf);

   free(sync_state);
}

/* What a sync task runs and releases: the one place that says so. */
static void task_cloud_sync_task_setup(retro_task_t *task,
      task_cloud_sync_state_t *sync_state, const char *title)
{
   sync_state->ident = task->ident;
   task->state       = sync_state;
   task->title       = strdup(title);
   task->handler     = task_cloud_sync_task_handler;
   task->callback    = task_cloud_sync_cb;
   task->cleanup     = task_cloud_sync_cleanup;
   task->progress_cb = task_window_progress_cb;
   /* Save ownership and local mutations share the content thread. */
   task->flags     |= RETRO_TASK_FLG_MAIN_THREAD;
}

static bool task_cloud_sync_task_finder(retro_task_t *task, void *user_data)
{
   /* there can be only one; a finished one, waiting for its callback,
    * is no longer running and starts the follow-up from there */
   if (     !task || task->handler != task_cloud_sync_task_handler
         || (task_get_flags(task) & RETRO_TASK_FLG_FINISHED))
      return false;
   *(task_cloud_sync_state_t**)user_data = (task_cloud_sync_state_t*)task->state;
   return true;
}

static task_cloud_sync_state_t *task_cloud_sync_find_active(void)
{
   task_cloud_sync_state_t *active = NULL;
   task_finder_data_t       find_data;
   find_data.func     = task_cloud_sync_task_finder;
   find_data.userdata = &active;
   return task_queue_find(&find_data) ? active : NULL;
}

/* One part of the server's address into @md5, with no slashes at either
 * end, as the drivers join it into their paths */
static void task_cloud_sync_id_part(MD5_CTX *md5, const char *s)
{
   size_t len;
   while (*s == '/')
      s++;
   for (len = strlen(s); len && s[len - 1] == '/';)
      len--;
   MD5_Update(md5, s, (unsigned long)len);
   MD5_Update(md5, "", 1);
}

/* An account's name: with a slash more it is another */
static void task_cloud_sync_id_name(MD5_CTX *md5, const char *s)
{
   MD5_Update(md5, s, (unsigned long)strlen(s) + 1);
}

/* The server and account the settings name, hashed into @s (33 bytes).
 * Passwords, keys and tokens are left out: a new one is no other server.
 * Google Drive and iCloud have no account in the settings, so another one
 * there is not told apart. An earlier version's ID that could be of two
 * servers must not come out here for either. S3's is as it was: it could
 * only be of another with a backslash in the URL, which is no valid one. */
static void task_cloud_sync_server_id(char *s, const settings_t *settings)
{
   const char *driver = settings->arrays.cloud_sync_driver;
   MD5_CTX     md5;

   MD5_Init(&md5);
   task_cloud_sync_id_part(&md5, driver);
   if (string_is_equal(driver, "webdav"))
   {
      task_cloud_sync_id_part(&md5, settings->arrays.webdav_url);
      task_cloud_sync_id_name(&md5, settings->arrays.webdav_username);
      /* The earlier ID has the name without its slashes: never that one */
      task_cloud_sync_id_name(&md5, "name");
   }
#ifdef HAVE_S3
   else if (string_is_equal(driver, "s3"))
      task_cloud_sync_id_part(&md5, settings->arrays.s3_url);
#endif
#ifdef HAVE_SMBCLIENT
   else if (string_is_equal(driver, "smb"))
   {
      task_cloud_sync_id_part(&md5, settings->arrays.smb_client_server_address);
      task_cloud_sync_id_part(&md5, settings->arrays.smb_client_share);
      task_cloud_sync_id_part(&md5, settings->arrays.smb_client_subdir);
      task_cloud_sync_id_name(&md5, settings->arrays.smb_client_username);
      task_cloud_sync_id_name(&md5, settings->arrays.smb_client_workgroup);
   }
#endif
#ifdef HAVE_NFSCLIENT
   else if (string_is_equal(driver, "nfs"))
   {
      /* as libretro-common/net/net_nfs3.c takes them: 3 unless 4, which
       * has a port of its own and no mount service */
      char     service[48];
      bool     v4    = settings->uints.nfs_version == 4;
      unsigned port  = (uint16_t)settings->uints.nfs_port;
      unsigned mount = v4 ? 0 : (uint16_t)settings->uints.nfs_mount_port;
      if (v4 && !port)
         port        = 2049;
      snprintf(service, sizeof(service), "%d %u %u", v4 ? 4 : 3, port, mount);
      task_cloud_sync_id_part(&md5, settings->arrays.nfs_server);
      task_cloud_sync_id_part(&md5, settings->arrays.nfs_export);
      /* as network/cloud_sync/nfs.c picks it */
      task_cloud_sync_id_part(&md5,
            string_is_empty(settings->arrays.cloud_sync_nfs_subdir)
            ? settings->arrays.nfs_subdir
            : settings->arrays.cloud_sync_nfs_subdir);
      task_cloud_sync_id_name(&md5, service);
   }
#endif
   task_cloud_sync_md5_hex(s, &md5);
}

/* The server and the directories synced with it, hashed into @s (33 bytes) */
static void task_cloud_sync_place_id(char *s, const char *server_id,
      const struct tcs_root *roots)
{
   MD5_CTX md5;
   MD5_Init(&md5);
   task_cloud_sync_id_name(&md5, server_id);
   for (; roots->name; roots++)
   {
      task_cloud_sync_id_name(&md5, roots->name);
      task_cloud_sync_id_name(&md5, roots->path);
   }
   task_cloud_sync_md5_hex(s, &md5);
}

/* Whether the settings name the server and directories of @sync_state */
static bool task_cloud_sync_in_place(const task_cloud_sync_state_t *sync_state)
{
   char             id[33];
   settings_t      *settings = config_get_ptr();
   struct tcs_root *roots    = task_cloud_sync_directory_map_new(settings);
   if (!roots)
      return false;
   task_cloud_sync_server_id(id, settings);
   task_cloud_sync_place_id(id, id, roots);
   free(roots);
   return string_is_equal(id, sync_state->place_id);
}

static bool task_push_cloud_sync_with_mode(int conflict_resolution,
      task_cloud_sync_state_t *after, retro_task_callback_t cb, void *cb_data)
{
   task_cloud_sync_state_t *active     = NULL;
   task_cloud_sync_state_t *sync_state = NULL;
   retro_task_t            *task       = NULL;
   settings_t              *settings   = config_get_ptr();

   if (!settings->bools.cloud_sync_enable)
      return false;

#if defined(HAVE_THREADS) && !defined(TCS_LOCK_FREE)
   if (!tcs_manifest_lock)
      tcs_manifest_lock = slock_new();
#endif

   if ((active = task_cloud_sync_find_active()))
   {
      bool in_place;
      /* A pusher waiting on its own sync is told it was not run */
      if (cb)
      {
         RARCH_LOG(CSPFX "Already in progress.\n");
         return false;
      }
      in_place = task_cloud_sync_in_place(active);
      if (conflict_resolution && !in_place)
      {
         RARCH_WARN(CSPFX "In progress with another server or directory, whose conflicts these are: not resolving any.\n");
         return false;
      }
      /* The last choice wins, and one that can be carried out wins over a
       * plain sync */
      if (conflict_resolution || active->next_sync <= 1 || !in_place)
      {
         active->next_sync = conflict_resolution + 1;
         task_cloud_sync_server_id(active->next_server_id, settings);
      }
      RARCH_LOG(CSPFX "In progress: another sync follows it.\n");
      return true;
   }

   sync_state = (task_cloud_sync_state_t *)calloc(1, sizeof(task_cloud_sync_state_t));
   if (!sync_state)
      return false;

   /* Keep this sync's settings across subsequent frames. */
   sync_state->destructive = settings->bools.cloud_sync_destructive;
   strlcpy(sync_state->dir_core_assets,
         settings->paths.directory_core_assets,
         sizeof(sync_state->dir_core_assets));
   task_cloud_sync_server_id(sync_state->server_id, settings);
   if (!(sync_state->dirlist = task_cloud_sync_directory_map_new(settings)))
   {
      free(sync_state);
      return false;
   }
   task_cloud_sync_place_id(sync_state->place_id, sync_state->server_id,
         sync_state->dirlist);
   /* An override can name another driver than the one selected at startup */
   cloud_sync_find_driver(settings->arrays.cloud_sync_driver,
         "cloud sync driver", false);
   cloud_sync_capture();

   if (!(task = task_init()))
   {
      free(sync_state->dirlist);
      free(sync_state);
      return false;
   }

   /* calloc zero-fill is not a portable initializer for an atomic
    * (illegal formally under C11 stdatomic, and a class type on the
    * C++11 backend) - initialize it explicitly. */
   retro_atomic_int_init(&sync_state->waiting, 0);
   retro_atomic_int_init(&sync_state->find_failed, 0);
   retro_atomic_int_init(&sync_state->rows_lost, 0);
   retro_atomic_int_init(&sync_state->phase, (int)CLOUD_SYNC_PHASE_BEGIN);

   task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_BEGIN);
   sync_state->start_time          = cpu_features_get_time_usec();
   sync_state->start_date          = (int64_t)time(NULL);
   sync_state->conflict_resolution = conflict_resolution;
   if (after)
   {
      sync_state->followup         = true;
      sync_state->unheld           = after->unheld;
      after->unheld                = NULL;
   }
   sync_state->cb                  = cb;
   sync_state->cb_data             = cb_data;

   task_cloud_sync_task_setup(task, sync_state, CS_TITLE);

   task_queue_push(task);
   return true;
}

bool task_push_cloud_sync(retro_task_callback_t cb, void *cb_data)
{
   return task_push_cloud_sync_with_mode(0, NULL, cb, cb_data);
}

void task_push_cloud_sync_update_driver(void)
{
   char manifest_path[PATH_MAX_LENGTH];
   settings_t *settings = config_get_ptr();

   cloud_sync_find_driver(settings->arrays.cloud_sync_driver,
         "cloud sync driver", verbosity_is_enabled());

   /* The sync does a three-way diff: current local <- last sync -> current server.
    * When the server changes it becomes a four way diff, which can lead to odd
    * conflicts or data loss. The easiest way to resolve it is to reset the last sync
    */
   task_cloud_sync_manifest_filename(manifest_path, sizeof(manifest_path), false,
         settings->paths.directory_core_assets);
   filestream_delete(manifest_path);
}

void task_push_cloud_sync_resolve_keep_local(void)
{
   RARCH_LOG(CSPFX "Starting sync with conflict resolution: keep local.\n");
   task_push_cloud_sync_with_mode(1, NULL, NULL, NULL);
}

void task_push_cloud_sync_resolve_keep_server(void)
{
   RARCH_LOG(CSPFX "Starting sync with conflict resolution: keep server.\n");
   task_push_cloud_sync_with_mode(2, NULL, NULL, NULL);
}
