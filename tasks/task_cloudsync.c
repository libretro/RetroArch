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

#include <features/features_cpu.h>
#include <file/file_path.h>
#include <retro_dirent.h>
#include <formats/rjson.h>
#include <formats/rjson_stream.h>
#include <lists/dir_list.h>
#include <lists/string_list.h>
#include "task_cloudsync_manifest.h"
#include <lrc_hash.h>
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif
#include <streams/file_stream.h>
#include <string/stdstring.h>
#include <time/rtime.h>
#include <retro_atomic.h>
#include <retro_inline.h>

#include "../configuration.h"
#include "../content.h"
#include "../file_path_special.h"
#include "../msg_hash.h"
#include "../network/cloud_sync_driver.h"
#include "../paths.h"
#include "../runloop.h"
#include "../save_backups.h"
#include "../tasks/tasks_internal.h"
#include "../verbosity.h"
#ifdef HAVE_MENU
#include "../menu/menu_driver.h"
#endif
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

/* A backup copied across drives is copied on a thread of its own. Its
 * hand-back needs a real exchange; without one the copy runs inline. */
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE)
#define TCS_MOVE_WORKER 1
#endif

#define CSPFX "[CloudSync] "
/* Watchdog on a parked sync; a finished transfer wakes it. */
#define CS_PARK_USEC 1000000

#define MANIFEST_FILENAME_LOCAL  "manifest.local"
/* The folder each root was walked from, beside the local manifest */
#define ROOTS_FILENAME_LOCAL     "manifest.local.roots"
#define MANIFEST_FILENAME_SERVER CLOUD_SYNC_SERVER_MANIFEST

#define CS_FILE_HASH(row) ((row) ? (row)->hash : NULL)
#define CS_FILE_KEY(row) ((row) ? (row)->key : NULL)

enum task_cloud_sync_phase
{
   CLOUD_SYNC_PHASE_BEGIN,
   CLOUD_SYNC_PHASE_FETCH_SERVER_MANIFEST,
   CLOUD_SYNC_PHASE_READ_LOCAL_MANIFEST,
   CLOUD_SYNC_PHASE_BUILD_CURRENT_MANIFEST,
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
struct tcs_move;

struct tcs_root
{
   const char *name;
   const char *path;
   unsigned    flags;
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
   /* Manifest present on the server (may be modified by other clients)*/
   cloud_manifest_t *server_manifest;
   size_t server_idx;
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
#if defined(TCS_MOVE_WORKER)
   /* Backups being copied across drives, oldest first */
   struct tcs_move *moves;
#endif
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
    * is under them is left out of the diff. */
   cloud_manifest_t *unread;
   bool need_manifest_uploaded;
   bool failures;
   bool conflicts;
   /* An old backup due to go stayed; said once a sync */
   bool unpruned;
   const char *fatal_error;
   /* Conflict resolution mode: 0=none, 1=keep_local, 2=keep_server,
    * 3=upload_all (files the server lost, changed here or not),
    * 4=delete_missing (as 0, nothing held) */
   int conflict_resolution;
   uint32_t uploads;
   uint32_t downloads;
   /* The task's, for task_queue_wake() */
   uint32_t ident;
   retro_time_t start_time;
   /* Captured when the task is pushed, so a sync keeps the settings it
    * started with. */
   char dir_core_assets[DIR_MAX_LENGTH];
   /* task_cloud_sync_server_id() */
   char server_id[33];
   /* The directory map for this sync, built at push. Per task rather
    * than a process-wide cache: a fresh list per sync is a handful of
    * strdups, and it cannot go stale against the sync toggles. A
    * root's flags are its CS_ROOT_* flags. */
   struct tcs_root *dirlist;
   /* The roots file as the last sync left it: data is a root's name,
    * userdata the folder it was walked from. NULL when there is none. */
   struct string_list *roots;
   /* Keys this sync did not delete on the server (CS_ROOT_HELD), each
    * with the server's hash as userdata, and how many: the list falls
    * short when out of memory. */
   struct string_list *held;
   unsigned held_count;
   /* The roots file took the held list: held_count is what the server
    * keeps now */
   bool held_written;
   /* Folders whose missing files are held, as "saves/Snes9x/" */
   struct string_list *held_dirs;
   /* task_cloud_sync_find_shadowed() */
   struct string_list *shadowed;
   /* The last sync's held list, from its roots file: mode 4 deletes
    * those, and a folder left alone keeps its own */
   struct string_list *held_before;
   /* of held_count, those the last sync told of */
   unsigned held_left;
   /* Keys whose file on the server was not the one its manifest lists,
    * each with the listed hash as userdata: this sync's, and the last
    * one's from its roots file */
   struct string_list *unlisted;
   struct string_list *unlisted_before;
   /* Roots left alone as emptied, by this sync and by the last one, which
    * told the player so */
   struct string_list *emptied;
   struct string_list *emptied_before;
   /* Keys sent by this or an earlier sync, each with the hash the
    * server listed before it as userdata */
   struct string_list *sent;
   /* files the server lost, not uploaded: unchanged here */
   unsigned unsent_count;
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
static bool task_cloud_sync_delete_current_file(task_cloud_sync_state_t *sync_state);
static void task_cloud_sync_delete_server_file(task_cloud_sync_state_t *sync_state);
static void task_cloud_sync_note_key(task_cloud_sync_state_t *sync_state,
      struct string_list **list, const char *key, const char *hash);
/* Defined below task_cloud_sync_write_updated_manifest(), used above it
 * by the server-manifest upload callback. */
static void task_cloud_sync_commit_local_manifest(task_cloud_sync_state_t *sync_state);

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
      task_free_title(task);
      task_set_title(task, strdup("Cloud Sync failed"));
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
   }
   task_cloud_sync_waiting_set(sync_state, 0);
}

static bool tcs_object_member_handler(void *ctx, const char *s, size_t len)
{
   cloud_manifest_t      *list = (cloud_manifest_t *)ctx;
   if (!list->size)
      return false;
   list->parsing_key = string_is_equal(s, "path");
   return true;
}

static bool tcs_string_handler(void *ctx, const char *s, size_t len)
{
   cloud_manifest_t      *list = (cloud_manifest_t *)ctx;
   struct cloud_file *item;
   char **field;
   char *copy;
   if (!list->size || !(copy = strdup(s)))
      return false;
   item = &list->list[list->size - 1];
   field = list->parsing_key ? &item->key : &item->hash;
   free(*field);
   *field = copy;
   return true;
}

static bool tcs_start_object_handler(void *ctx)
{
   cloud_manifest_t *list = (cloud_manifest_t *)ctx;
   list->parsing_key = false;
   return cloud_manifest_push(list) != NULL;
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

static cloud_manifest_t *task_cloud_sync_create_manifest(RFILE *file)
{
   cloud_manifest_t    *list         = NULL;
   rjson_t        *json         = NULL;
   enum rjson_type parse_result = RJSON_ERROR;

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
            string_is_empty(error) ? "invalid structure" : error);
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
      sync_state->server_manifest = task_cloud_sync_create_manifest(file);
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
   task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_READ_LOCAL_MANIFEST);
   task_cloud_sync_waiting_set(sync_state, 0);
}

static void task_cloud_sync_fetch_server_manifest(task_cloud_sync_state_t *sync_state)
{
   char        manifest_path[PATH_MAX_LENGTH];

   task_cloud_sync_manifest_filename(manifest_path, sizeof(manifest_path), true,
         sync_state->dir_core_assets);

   task_cloud_sync_waiting_set(sync_state, 1);
   if (!cloud_sync_read(MANIFEST_FILENAME_SERVER, manifest_path, task_cloud_sync_manifest_handler, sync_state))
   {
      RARCH_WARN(CSPFX "Could not read server manifest.\n");
      task_cloud_sync_waiting_set(sync_state, 0);
      task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
   }
}

/* A root walked from another folder than the last sync's */
#define CS_ROOT_CHANGED 1
/* A root whose missing files are not deleted on the server */
#define CS_ROOT_HELD    2
/* An emptied root the player was asked about, and kept this side of */
#define CS_ROOT_PICKED  4
/* More missing files than this, and more than half of a root's */
#define CS_HOLD_MIN     10
/* A folder with this many synced files or more, all missing */
#define CS_HOLD_DIR_MIN 3
/* Folder levels a key is checked at */
#define CS_HOLD_DEPTH   32

static void task_cloud_sync_roots_filename(char *s, size_t len,
      const char *dir_core_assets)
{
   fill_pathname_join_special(s, dir_core_assets, ROOTS_FILENAME_LOCAL, len);
}

/* The roots file in @out, NULL when there is none or it can't be
 * read, and then @unreadable; the server it names in @server (33
 * bytes), its unlisted keys in @unlisted, with @held the keys it held,
 * with @sent those it sent and with @emptied the roots it left alone as
 * emptied. @path, @path_len long, is the caller's
 * buffer for its name. False when out of memory. */
static bool task_cloud_sync_read_roots(const char *dir_core_assets,
      struct string_list **out, char *server, struct string_list **held,
      struct string_list **unlisted, struct string_list **sent,
      struct string_list **emptied, bool *unreadable, char *path, size_t path_len)
{
   void               *buf   = NULL;
   int64_t             len   = 0;
   char               *name  = NULL;
   rjson_t            *json  = NULL;
   struct string_list *roots = NULL;
   bool                ok    = true;
   enum rjson_type     type;

   *out = NULL;
   task_cloud_sync_roots_filename(path, path_len, dir_core_assets);
   if (!path_is_valid(path))
      return true;
   if (!filestream_read_file(path, &buf, &len) || !len)
      goto error;
   if (     !(json  = rjson_open_buffer(buf, (size_t)len))
         || !(roots = string_list_new()))
      goto oom;

   /* the root members' strings, and the arrays' that were asked for */
   while ((type = rjson_next(json)) != RJSON_DONE)
   {
      const char *str;
      if (type == RJSON_ERROR)
         goto error;
      if (type != RJSON_STRING)
         continue;
      str = rjson_get_string(json, NULL);
      if (rjson_get_context_type(json) == RJSON_ARRAY)
      {
         /* each key, then the server's hash of it */
         struct string_list **list = NULL;
         if (name && string_is_equal(name, "held_at"))
            list = held;
         else if (name && string_is_equal(name, "unlisted_at"))
            list = unlisted;
         else if (name && string_is_equal(name, "sent_at"))
            list = sent;
         else if (name && string_is_equal(name, "emptied_at"))
            list = emptied;
         if (list)
         {
            if (rjson_get_context_count(json) & 1)
            {
               union string_list_elem_attr attr;
               attr.i = 0;
               if (     (!*list && !(*list = string_list_new()))
                     || !string_list_append(*list, str, attr))
                  goto oom;
            }
            else if (*list && (*list)->size
                  && !(*list)->elems[(*list)->size - 1].userdata
                  && !((*list)->elems[(*list)->size - 1].userdata
                     = strdup(str)))
               goto oom;
         }
         continue;
      }
      if (rjson_get_context_type(json) != RJSON_OBJECT)
         continue;
      if (rjson_get_context_count(json) & 1)
      {
         free(name);
         if (!(name = strdup(str)))
            goto oom;
      }
      else if (name && string_is_equal(name, "server"))
         strlcpy(server, str, 33);
      else if (name)
      {
         union string_list_elem_attr attr;
         char *dir = strdup(str);
         attr.i    = 0;
         if (!dir || !string_list_append(roots, name, attr))
         {
            free(dir);
            goto oom;
         }
         roots->elems[roots->size - 1].userdata = dir;
      }
   }

   free(name);
   rjson_free(json);
   free(buf);
   *out = roots;
   return true;

oom:
   ok = false;
error:
   if (ok)
   {
      RARCH_WARN(CSPFX "Could not read \"%s\": syncing every folder as a first sync.\n", path);
      *unreadable = true;
   }
   free(name);
   if (json)
      rjson_free(json);
   string_list_free(roots);
   if (held)
   {
      string_list_free(*held);
      *held = NULL;
   }
   string_list_free(*unlisted);
   *unlisted = NULL;
   if (sent)
   {
      string_list_free(*sent);
      *sent = NULL;
   }
   if (emptied)
   {
      string_list_free(*emptied);
      *emptied = NULL;
   }
   free(buf);
   return ok;
}

/* The two folders are the same, but for trailing separators */
static bool task_cloud_sync_same_dir(const char *a, const char *b)
{
   size_t la = strlen(a);
   size_t lb = strlen(b);
   while (la > 1 && (a[la - 1] == '/' || a[la - 1] == '\\'))
      la--;
   while (lb > 1 && (b[lb - 1] == '/' || b[lb - 1] == '\\'))
      lb--;
   return la == lb && !memcmp(a, b, la);
}

#define CS_IS_SEP(c) ((c) == '/' || (c) == '\\')

/* The next folder name in @p, past separators of either kind and "."
 * names; its length in @len, 0 at the end. */
static const char *task_cloud_sync_next_name(const char *p, size_t *len)
{
   for (;;)
   {
      size_t n = 0;
      while (CS_IS_SEP(*p))
         p++;
      while (p[n] && !CS_IS_SEP(p[n]))
         n++;
      if (n == 1 && *p == '.')
      {
         p++;
         continue;
      }
      *len = n;
      return p;
   }
}

/* Where @dir goes on below @root, name by name: 0 when it is @root
 * itself, -1 when it is not under it, else the offset of its first
 * name below @root. */
static int task_cloud_sync_dir_within(const char *root, const char *dir)
{
   const char *r = root;
   const char *d = dir;
   size_t      rn;
   size_t      dn;
   for (;;)
   {
      r = task_cloud_sync_next_name(r, &rn);
      d = task_cloud_sync_next_name(d, &dn);
      if (!rn)
         return dn ? (int)(d - dir) : 0;
      if (rn != dn || memcmp(r, d, rn))
         return -1;
      r += rn;
      d += dn;
   }
}

/* Whether @key lies under another root's folder within its own root
 * (task_cloud_sync_find_shadowed()) */
static bool task_cloud_sync_key_shadowed(
      const task_cloud_sync_state_t *sync_state, const char *key)
{
   const struct string_list *shadowed = sync_state->shadowed;
   size_t                    i;
   for (i = 0; shadowed && i < shadowed->size; i++)
      if (string_starts_with(key, shadowed->elems[i].data))
         return true;
   return false;
}

/* Whether @key is a copy save_backups made (a numbered name with a
 * device tag) in a backups/ folder at any depth: it stays on its
 * device, whichever save or state folder was in use for it. */
static bool task_cloud_sync_key_is_copy(const char *key)
{
   struct save_backup_name name;
   const char *base = strrchr(key, '/');
   const char *p;
   if (!base)
      return false;
   for (p = key; p < base; p = strchr(p, '/') + 1)
      if (string_starts_with_case_insensitive(p, SAVE_BACKUPS_DIR "/"))
         return save_backups_parse(base + 1, &name) && name.device[0];
   return false;
}

/* The dirlist root @key lies under, or -1 */
static int task_cloud_sync_key_root(const struct tcs_root *dirlist,
      const char *key)
{
   size_t i;
   for (i = 0; dirlist[i].name; i++)
   {
      size_t len = strlen(dirlist[i].name);
      if (!strncmp(key, dirlist[i].name, len) && key[len] == '/')
         return (int)i;
   }
   return -1;
}

static bool task_cloud_sync_root_named(const struct tcs_root *dirlist,
      const char *name)
{
   size_t i;
   for (i = 0; dirlist && dirlist[i].name; i++)
      if (string_is_equal_noncase(dirlist[i].name, name))
         return true;
   return false;
}

/* A root walked from another folder than the last sync's leaves the
 * local manifest, so the diff runs first-sync rules for its keys:
 * fetch, upload or conflict, never a delete. False when out of
 * memory. */
static bool task_cloud_sync_drop_changed_roots(
      task_cloud_sync_state_t *sync_state)
{
   struct tcs_root    *dirlist = sync_state->dirlist;
   cloud_manifest_t   *local   = sync_state->local_manifest;
   cloud_manifest_t   *kept;
   bool                changed = false;
   size_t              i;

   for (i = 0; dirlist[i].name; i++)
   {
      int at = string_list_find_elem(sync_state->roots,
            dirlist[i].name);
      if (at && !task_cloud_sync_same_dir(
               (const char*)sync_state->roots->elems[at - 1].userdata,
               dirlist[i].path))
      {
         RARCH_WARN(CSPFX "\"%s\" is now \"%s\", was \"%s\": syncing it as a first sync.\n",
               dirlist[i].name,
               dirlist[i].path,
               (const char*)sync_state->roots->elems[at - 1].userdata);
         dirlist[i].flags |= CS_ROOT_CHANGED;
         changed = true;
      }
   }
   if (!changed || !local)
      return true;

   if (!(kept = (cloud_manifest_t*)calloc(1, sizeof(*kept))))
      return false;
   for (i = 0; i < local->size; i++)
   {
      const char        *key = CS_FILE_KEY(&local->list[i]);
      int                at  = task_cloud_sync_key_root(dirlist, key);
      struct cloud_file *row;
      if (at >= 0 && (dirlist[at].flags & CS_ROOT_CHANGED))
         continue;
      if (!(row = cloud_manifest_push(kept)))
      {
         cloud_manifest_free(kept);
         return false;
      }
      *row                = local->list[i];
      local->list[i].path = NULL;
      local->list[i].key  = NULL;
      local->list[i].hash = NULL;
   }
   cloud_manifest_free(local);
   sync_state->local_manifest = kept;
   return true;
}

static void task_cloud_sync_write_root(rjsonwriter_t *writer,
      const char *name, const char *dir, bool *first)
{
   if (!*first)
      rjsonwriter_raw(writer, ",\n", 2);
   *first = false;
   rjsonwriter_add_spaces(writer, 2);
   rjsonwriter_add_string(writer, name);
   rjsonwriter_raw(writer, ": ", 2);
   rjsonwriter_add_string(writer, dir);
}

/* Each key of @keys, then its userdata, the server's hash of it */
static void task_cloud_sync_write_keys(rjsonwriter_t *writer,
      const char *name, const struct string_list *keys, bool *first)
{
   size_t i;
   if (!*first)
      rjsonwriter_raw(writer, ",\n", 2);
   *first = false;
   rjsonwriter_add_spaces(writer, 2);
   rjsonwriter_add_string(writer, name);
   rjsonwriter_raw(writer, ": [", 3);
   for (i = 0; keys && i < keys->size; i++)
   {
      const char *hash = (const char*)keys->elems[i].userdata;
      if (i)
         rjsonwriter_raw(writer, ", ", 2);
      rjsonwriter_add_string(writer, keys->elems[i].data);
      rjsonwriter_raw(writer, ", ", 2);
      rjsonwriter_add_string(writer, hash ? hash : "");
   }
   rjsonwriter_raw(writer, "]", 1);
}

/* A root with keys in the local manifest that this sync did not walk
 * and no roots file named: its folder is unknown, so whichever folder
 * it gets next is a change. */
static void task_cloud_sync_write_unknown_roots(rjsonwriter_t *writer,
      const task_cloud_sync_state_t *sync_state, bool *first)
{
   char               name[32];
   char               last[32];
   const cloud_manifest_t *local = sync_state->updated_local_manifest;
   size_t             i;

   last[0] = '\0';
   for (i = 0; local && i < local->size; i++)
   {
      const char *key   = CS_FILE_KEY(&local->list[i]);
      const char *slash = key ? strchr(key, '/') : NULL;
      size_t      len   = slash ? (size_t)(slash - key) : 0;
      if (!len || len >= sizeof(name))
         continue;
      memcpy(name, key, len);
      name[len] = '\0';
      /* sorted by key, so a root's keys are together */
      if (string_is_equal(name, last))
         continue;
      strlcpy(last, name, sizeof(last));
      if (     !task_cloud_sync_root_named(sync_state->dirlist, name)
            && !string_list_find_elem(sync_state->roots, name))
         task_cloud_sync_write_root(writer, name, "", first);
   }
}

/* Written after the local manifest it describes: the folder each root
 * was walked from, and the roots this sync did not cover as the last
 * one left them. */
static void task_cloud_sync_write_roots(task_cloud_sync_state_t *sync_state)
{
   char                path[PATH_MAX_LENGTH];
   struct tcs_root    *dirlist = sync_state->dirlist;
   struct string_list *roots   = sync_state->roots;
   rjsonwriter_t      *writer  = rjsonwriter_open_memory();
   const char         *buf     = NULL;
   bool                first   = true;
   int                 len     = 0;
   size_t              i;

   task_cloud_sync_roots_filename(path, sizeof(path),
         sync_state->dir_core_assets);
   if (writer)
   {
      rjsonwriter_raw(writer, "{\n", 2);
      if (*sync_state->server_id)
         task_cloud_sync_write_root(writer, "server",
               sync_state->server_id, &first);
      for (i = 0; dirlist[i].name; i++)
         task_cloud_sync_write_root(writer, dirlist[i].name,
               dirlist[i].path, &first);
      for (i = 0; roots && i < roots->size; i++)
         if (!task_cloud_sync_root_named(dirlist, roots->elems[i].data))
            task_cloud_sync_write_root(writer, roots->elems[i].data,
                  (const char*)roots->elems[i].userdata, &first);
      task_cloud_sync_write_unknown_roots(writer, sync_state, &first);
      task_cloud_sync_write_keys(writer, "held_at", sync_state->held, &first);
      task_cloud_sync_write_keys(writer, "unlisted_at",
            sync_state->unlisted, &first);
      task_cloud_sync_write_keys(writer, "sent_at", sync_state->sent, &first);
      task_cloud_sync_write_keys(writer, "emptied_at",
            sync_state->emptied, &first);
      rjsonwriter_raw(writer, "\n}\n", 3);
      buf = rjsonwriter_get_memory_buffer(writer, &len);
   }
   if (!buf || !filestream_write_file_atomic(path, buf, len))
   {
      RARCH_ERR(CSPFX "Failed to write \"%s\".\n", path);
      sync_state->failures = true;
   }
   else
      sync_state->held_written = true;
   if (writer)
      rjsonwriter_free(writer);
}

static void task_cloud_sync_read_local_manifest(task_cloud_sync_state_t *sync_state)
{
   char manifest_path[PATH_MAX_LENGTH];
   char server[33];
   bool unreadable = false;

   task_cloud_sync_manifest_filename(manifest_path, sizeof(manifest_path), false,
         sync_state->dir_core_assets);

   /* it is valid for there not to be a local manifest, if we have never done a sync before */
   if (path_is_valid(manifest_path))
   {
      RFILE *rfile = filestream_open(manifest_path,
            RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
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
         RARCH_WARN(CSPFX "Opened local manifest.\n");
         sync_state->local_manifest = task_cloud_sync_create_manifest(rfile);
         filestream_close(rfile);
         /* The local manifest is rewritten in place, so an interrupted
          * write can leave it empty or truncated. Treating that as fatal
          * would block every later sync with no way out from the UI.
          * Drop it and continue as a first sync instead: files that
          * differ between local and server become conflicts rather
          * than being overwritten. */
         if (!sync_state->local_manifest)
         {
            RARCH_WARN(CSPFX "Discarding invalid local manifest.\n");
            filestream_delete(manifest_path);
         }
      }
   }

   server[0] = '\0';
   if (!task_cloud_sync_read_roots(sync_state->dir_core_assets,
            &sync_state->roots, server, &sync_state->held_before,
            &sync_state->unlisted_before, &sync_state->sent,
            &sync_state->emptied_before, &unreadable,
            manifest_path, sizeof(manifest_path)))
   {
      sync_state->failures = true;
      task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
      return;
   }

   /* What the last sync left is another server's, or can't be told:
    * a first sync */
   if (     unreadable
         || (    *server && *sync_state->server_id
             && !string_is_equal(server, sync_state->server_id)))
   {
      if (!unreadable)
         RARCH_WARN(CSPFX "The server changed since the last sync: syncing as a first sync.\n");
      if (sync_state->local_manifest)
         cloud_manifest_free(sync_state->local_manifest);
      sync_state->local_manifest = NULL;
      string_list_free(sync_state->roots);
      sync_state->roots          = NULL;
      string_list_free(sync_state->held_before);
      sync_state->held_before    = NULL;
      string_list_free(sync_state->unlisted_before);
      sync_state->unlisted_before = NULL;
      string_list_free(sync_state->sent);
      sync_state->sent           = NULL;
      string_list_free(sync_state->emptied_before);
      sync_state->emptied_before = NULL;
   }

   /* A missing roots file, or a root it does not name, is unchanged */
   if (      sync_state->roots
         &&  sync_state->dirlist
         && !task_cloud_sync_drop_changed_roots(sync_state))
   {
      sync_state->failures = true;
      task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
      return;
   }

   task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_BUILD_CURRENT_MANIFEST);
}

/* takes the filename in manifest format, e.g. "config/retroarch.cfg" */
static bool task_cloud_sync_should_ignore_file(const char *filename)
{
   const char *base;
   size_t      len;

   if (string_starts_with(filename, "config/"))
   {
      const char *path = filename + STRLEN_CONST("config/");

      /* need to exclude FILE_PATH_MAIN_CONFIG, those don't get sync'd */
      if (string_is_equal(path, FILE_PATH_MAIN_CONFIG))
         return true;

      /* ignore playlist files */
      if (string_starts_with(path, "content_") && string_ends_with(path, FILE_PATH_LPL_EXTENSION))
         return true;

      /* this device's recovery files (save_backups.c) */
      if (string_starts_with(path, SAVE_BACKUPS_RECOVERY_DIR "/"))
         return true;

      /* this device's save folders list (save_backups.c) */
      if (string_is_equal(path, SAVE_BACKUPS_FOLDERS_FILE))
         return true;
   }

   /* safety copies stay on the device that made them (save_backups.c) */
   if (     string_starts_with_case_insensitive(filename,
               "saves/" SAVE_BACKUPS_DIR "/")
         || string_starts_with_case_insensitive(filename,
               "states/" SAVE_BACKUPS_DIR "/"))
      return true;

   if (string_ends_with(filename, "/.DS_Store"))
       return true;

   /* other tools' files: folder metadata, Syncthing's old versions and
    * sync tools' conflicted copies */
   base = strrchr(filename, '/');
   base = base ? base + 1 : filename;
   if (     string_starts_with(base, "._")
         || string_is_equal_case_insensitive(base, "Thumbs.db")
         || string_is_equal_case_insensitive(base, "desktop.ini")
         || string_is_equal(base, ".nomedia")
         || strstr(filename, "/.stversions/")
         || strstr(base, "conflicted copy")
         || strstr(base, ".sync-conflict-"))
       return true;

   /* a download still being written, or left by one that never
    * finished (CS_FETCHING_SUFFIX) */
   if (string_ends_with(filename, ".rafetching"))
       return true;

   /* a save, state or disk index still being written, or left by one
    * that never finished (filestream_atomic_temp_name) */
   if (string_ends_with(filename, ".tmp"))
       return true;

   /* autosave's, where ".auto.tmp" makes a name longer than 255 bytes
    * or, on Windows, a path, not known here (autosave_tmp_suffix) */
   if (     string_ends_with(base, ".atm")
#ifndef _WIN32
         && strlen(base) + STRLEN_CONST(".auto") > 255
#endif
      )
       return true;

   /* the old file an atomic write moved aside, or left by one that
    * never finished (filestream_finish_atomic) */
   if (string_ends_with(filename, ".prev"))
       return true;

   /* the same, left by a rename that moves its destination aside as
    * ".old", or ".old2" and so on, on some platforms
    * (retro_vfs_file_rename_impl) */
   len = strlen(filename);
   while (len && ISDIGIT(filename[len - 1]))
      len--;
   if (string_ends_with_size(filename, ".old", len, STRLEN_CONST(".old")))
       return true;

   return false;
}

/* Each overlap of synced folders is told once a session: the same
 * folder twice (main thread), one inside another (the sync's handler) */
static bool tcs_told_same_dir   = false;
static bool tcs_told_nested_dir = false;

/* A directory open in the walk, and the length of its path. */
struct tcs_walk_dir
{
   struct RDIR *dir;
   size_t       len;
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
   sync_state->walk_depth++;
   return true;
}

/* A download cut off, left as @path, @len long: deleted when its file
 * is here. Only one whose file went to the backups is still needed
 * (task_cloud_sync_fetch_discard()). */
static void task_cloud_sync_walk_leftover(char *path, size_t len)
{
   bool here;
   if (!string_ends_with(path, ".rafetching"))
      return;
   len      -= STRLEN_CONST(".rafetching");
   path[len] = '\0';
   here      = path_is_valid(path);
   path[len] = '.';
   if (here)
      filestream_delete(path);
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

/* Leaves what is under CS_WALK_PATH(sync_state) out of the diff, a
 * directory that could not be read to its end. False when it could not
 * be noted. */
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

/* One entry of the walk: the next name in the deepest open directory,
 * which adds a file to current_manifest or opens a subdirectory, or
 * the end of that directory. Lists what dir_list_new() lists for the
 * root, recursively, hidden entries included and directories left
 * out; a subdirectory that cannot be opened, or read to its end, is noted
 * in unread. False when an entry could not be, and for the root itself: a
 * file missing from current_manifest is one the diff takes for deleted. */
static bool task_cloud_sync_walk_step(task_cloud_sync_state_t *sync_state)
{
   struct tcs_walk_dir *top  = &sync_state->walk[sync_state->walk_depth - 1];
   char                *path = CS_WALK_PATH(sync_state);
   const char          *name;
   size_t               len;
   bool                 is_dir;

   if (!retro_readdir(top->dir))
   {
      if (retro_dirent_error(top->dir))
      {
         path[top->len] = '\0';
         if (sync_state->walk_depth == 1)
         {
            RARCH_ERR(CSPFX "Could not read \"%s\".\n", path);
            return false;
         }
         retro_closedir(top->dir);
         sync_state->walk_depth--;
         return task_cloud_sync_walk_unread(sync_state);
      }
      retro_closedir(top->dir);
      sync_state->walk_depth--;
      return true;
   }
   name = retro_dirent_get_name(top->dir);
   if (     (name[0] == '.' || name[0] == '$')
         && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0')))
      return true;

   len = top->len;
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
      /* another root's folder syncs once, as that root: the rule
       * task_cloud_sync_key_in_scope() keeps for its keys */
      if (sync_state->shadowed)
      {
         task_cloud_sync_walk_key(sync_state);
         fill_pathname_slash(CS_WALK_ALT(sync_state), PATH_MAX_LENGTH);
         pathname_make_slashes_portable(CS_WALK_ALT(sync_state));
         if (task_cloud_sync_key_shadowed(sync_state,
                  CS_WALK_ALT(sync_state)))
         {
            if (!tcs_told_nested_dir)
               RARCH_WARN(CSPFX "\"%s\" syncs once, as its own folder, not as \"%s\".\n",
                     path, CS_WALK_ALT(sync_state));
            tcs_told_nested_dir = true;
            return true;
         }
      }
      /* a folder the sync ignores is not walked */
      if (sync_state->walk_depth == 1)
      {
         snprintf(CS_WALK_ALT(sync_state), PATH_MAX_LENGTH, "%s/%s/",
               sync_state->dirlist[sync_state->walk_root_idx].name,
               name);
         if (task_cloud_sync_should_ignore_file(CS_WALK_ALT(sync_state)))
            return true;
      }
      return task_cloud_sync_walk_push(sync_state, len)
         || task_cloud_sync_walk_unread(sync_state);
   }

   task_cloud_sync_walk_key(sync_state);
   if (task_cloud_sync_should_ignore_file(CS_WALK_ALT(sync_state)))
   {
      task_cloud_sync_walk_leftover(path, len);
      return true;
   }

   /* The "alt" refers to the relative path of whatever we're syncing relative to the retroarch folder
    * whereas the full_path is the absolute disk path of the file. When building the manifest, adhere
    * to a portable standard, but use that as the portable representation of paths. While the actual
    * "manifest" is comprised of full, local-style paths associated with "alt"s which are portable. */
   pathname_make_slashes_portable(CS_WALK_ALT(sync_state));
   /* out of scope (task_cloud_sync_key_in_scope()) */
   if (task_cloud_sync_key_is_copy(CS_WALK_ALT(sync_state)))
      return true;
   return cloud_manifest_append(sync_state->current_manifest, path,
         CS_WALK_ALT(sync_state), NULL);
}

/* Root names are literals; paths must survive changes to the main-thread
 * settings. Store the enabled rows, a sentinel and their paths together.
 * An unset folder is left out: not walked, its server keys kept; and so
 * is a folder an earlier root syncs. */
static struct tcs_root *task_cloud_sync_copy_roots(
      struct tcs_root *roots, size_t count)
{
   size_t i, j, n = 0, bytes = sizeof(struct tcs_root);
   struct tcs_root *map;
   char *out;
   for (i = 0; i < count; i++)
   {
      size_t len;
      if (string_is_empty(roots[i].path))
      {
         roots[i].path = NULL;
         continue;
      }
      for (j = 0; j < i; j++)
         if (     roots[j].path
               && !task_cloud_sync_dir_within(roots[j].path, roots[i].path))
            break;
      if (j < i)
      {
         if (!tcs_told_same_dir)
            RARCH_WARN(CSPFX "\"%s\" is the same folder as \"%s\": syncing it once, as \"%s\".\n",
                  roots[i].name, roots[j].name, roots[j].name);
         tcs_told_same_dir = true;
         roots[i].path     = NULL;
         continue;
      }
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
      map[n].name  = roots[i].name;
      map[n].path  = out;
      map[n].flags = 0;
      n++;
      out += len;
   }
   map[n].name  = NULL;
   map[n].path  = NULL;
   map[n].flags = 0;
   return map;
}

static struct tcs_root *task_cloud_sync_directory_map_new(settings_t *settings)
{
   char dir[DIR_MAX_LENGTH];
   struct tcs_root roots[] = {
      { "config", NULL }, { "saves", NULL }, { "states", NULL },
      { "thumbnails", NULL }, { "system", NULL }
   };
   if (settings->bools.cloud_sync_sync_configs)
   {
      fill_pathname_application_special(dir, sizeof(dir),
            APPLICATION_SPECIAL_DIRECTORY_CONFIG);
      roots[0].path = dir;
   }
   /* the main config's, not an override's or the command line's */
   if (settings->bools.cloud_sync_sync_save_files &&
         !(roots[1].path = dir_get_ptr(RARCH_DIR_SAVEFILE_BASE)))
      return NULL;
   if (settings->bools.cloud_sync_sync_save_states &&
         !(roots[2].path = dir_get_ptr(RARCH_DIR_SAVESTATE_BASE)))
      return NULL;
   if (settings->bools.cloud_sync_sync_thumbs)
      roots[3].path = settings->paths.directory_thumbnails;
   if (settings->bools.cloud_sync_sync_system)
      roots[4].path = settings->paths.directory_system;
   return task_cloud_sync_copy_roots(roots, ARRAY_SIZE(roots));
}

/* Keys of one root under another root's folder, as "config/saves/":
 * that folder syncs once, as its own root, and what the outer root
 * sent of it before is left alone, as keys out of scope are. False
 * when out of memory. */
static bool task_cloud_sync_find_shadowed(task_cloud_sync_state_t *sync_state)
{
   struct tcs_root *dirlist = sync_state->dirlist;
   char            *prefix  = CS_WALK_ALT(sync_state);
   size_t           o;
   size_t           i;

   for (o = 0; dirlist[o].name; o++)
      for (i = 0; dirlist[i].name; i++)
      {
         union string_list_elem_attr attr;
         const char *inner = dirlist[i].path;
         int         at    = task_cloud_sync_dir_within(
               dirlist[o].path, inner);
         size_t      len;
         size_t      n;
         if (at <= 0)
            continue;
         /* its names below the outer root, as the walk names them */
         len    = strlcpy(prefix, dirlist[o].name, PATH_MAX_LENGTH);
         inner += at;
         for (;;)
         {
            inner = task_cloud_sync_next_name(inner, &n);
            if (!n || len + n + 2 >= PATH_MAX_LENGTH)
               break;
            prefix[len++] = '/';
            memcpy(prefix + len, inner, n);
            len   += n;
            inner += n;
         }
         if (n)
            continue;
         prefix[len++] = '/';
         prefix[len]   = '\0';
         attr.i = 0;
         if (     !sync_state->shadowed
               && !(sync_state->shadowed = string_list_new()))
            return false;
         if (!string_list_append(sync_state->shadowed, prefix, attr))
            return false;
      }
   return true;
}

/* Whether @key is in a folder this sync leaves alone */
static bool task_cloud_sync_key_unread(
      const task_cloud_sync_state_t *sync_state, const char *key)
{
   size_t i;
   if (sync_state->unread)
      for (i = 0; i < sync_state->unread->size; i++)
         if (string_starts_with_case_insensitive(key,
                  sync_state->unread->list[i].key))
            return true;
   return false;
}

/* True when @key lies under one of the directories this sync covers,
 * not under another root's folder within it nor under one of those it
 * could not read, and is not a safety copy (task_cloud_sync_key_is_copy())
 * nor a file the sync ignores: what is left out keeps its records in both
 * manifests, so a sync that covers it again knows what each side had. */
static bool task_cloud_sync_key_in_scope(
      const task_cloud_sync_state_t *sync_state, const char *key)
{
   const struct tcs_root *dirlist = sync_state->dirlist;
   size_t                 i;
   if (     task_cloud_sync_key_shadowed(sync_state, key)
         || task_cloud_sync_key_is_copy(key)
         || task_cloud_sync_should_ignore_file(key)
         || task_cloud_sync_key_unread(sync_state, key))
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

/* The entries of @root taken out of @list */
static void task_cloud_sync_forget_root(cloud_manifest_t *list,
      const char *root)
{
   size_t i, n = 0;
   for (i = 0; i < list->size; i++)
   {
      struct cloud_file row = list->list[i];
      if (row.key && string_starts_with(row.key, root))
      {
         free(row.path);
         free(row.key);
         free(row.hash);
      }
      else
         list->list[n++] = row;
   }
   list->size = n;
}

/* A directory that opens and has next to nothing of what the last sync
 * left there is more likely a card or a share that is not mounted than
 * one its files were deleted from, and the diff would delete the
 * server's. With less than a quarter left it is a conflict: left alone on
 * both sides until the player keeps the local side, which deletes them,
 * or the server's, which brings them back. False when out of memory. */
static bool task_cloud_sync_check_emptied(task_cloud_sync_state_t *sync_state)
{
   const cloud_manifest_t *server  = sync_state->server_manifest;
   const cloud_manifest_t *current = sync_state->current_manifest;
   cloud_manifest_t       *local   = sync_state->local_manifest;
   const struct tcs_root  *root;

   if (!server || !local || sync_state->conflict_resolution == 1)
      return true;

   for (root = sync_state->dirlist; root->name; root++)
   {
      char   key[32];
      size_t i, s = 0, c = 0, known = 0, left = 0;
      size_t _len = strlcpy(key, root->name, sizeof(key));
      strlcpy_lit(key + _len, "/", sizeof(key) - _len);

      /* All three are sorted */
      for (i = 0; i < local->size; i++)
      {
         const struct cloud_file *row = &local->list[i];
         if (     string_is_empty(row->hash)
               || !task_cloud_sync_key_in_scope(sync_state, row->key)
               || !string_starts_with(row->key, key))
            continue;
         while (     s < server->size
               && cloud_manifest_compare(&server->list[s], row) < 0)
            s++;
         /* only what the server could lose */
         if (     s >= server->size
               || cloud_manifest_compare(&server->list[s], row) != 0
               || string_is_empty(server->list[s].hash))
            continue;
         known++;
         while (     c < current->size
               && cloud_manifest_compare(&current->list[c], row) < 0)
            c++;
         if (     c < current->size
               && cloud_manifest_compare(&current->list[c], row) == 0)
            left++;
      }

      if (left * 4 >= known)
         continue;

      if (sync_state->conflict_resolution == 2)
      {
         RARCH_LOG(CSPFX "%u of %u files are gone from \"%s\", keeping the server's.\n",
               (unsigned)(known - left), (unsigned)known, root->path);
         /* Never synced, as far as the diff knows: the server has them */
         task_cloud_sync_forget_root(local, key);
         continue;
      }

      RARCH_WARN(CSPFX "%u of %u files are gone from \"%s\", leaving the server's alone. Is it mounted?\n",
            (unsigned)(known - left), (unsigned)known, root->path);
      sync_state->conflicts = true;
      if (!cloud_manifest_append(sync_state->unread, NULL, key, NULL))
         return false;
   }
   return true;
}

/* Files missing here that the server still has, changed there or not,
 * more than CS_HOLD_MIN of them and more than half of a root's: more
 * likely gone missing (an unmounted card, an emptied folder) than
 * deleted, so the diff deletes none of them on the server. The lists
 * are in cloud_manifest_sort() order. */
static void task_cloud_sync_mark_held_roots(task_cloud_sync_state_t *sync_state)
{
   struct tcs_root    *dirlist = sync_state->dirlist;
   cloud_manifest_t   *local   = sync_state->local_manifest;
   cloud_manifest_t   *current = sync_state->current_manifest;
   cloud_manifest_t   *server  = sync_state->server_manifest;
   size_t              r;

   if (!local || !server || sync_state->conflict_resolution == 4)
      return;

   for (r = 0; dirlist[r].name; r++)
   {
      size_t total   = 0;
      size_t missing = 0;
      size_t c       = 0;
      size_t s       = 0;
      size_t i;

      for (i = 0; i < local->size; i++)
      {
         struct cloud_file *local_file = &local->list[i];
         const char       *key        = CS_FILE_KEY(local_file);
         int               cmp        = 1;

         if (     string_is_empty(CS_FILE_HASH(local_file))
               || task_cloud_sync_key_root(dirlist, key) != (int)r
               || !task_cloud_sync_key_in_scope(sync_state, key))
            continue;
         total++;
         while (c < current->size
               && (cmp = strcasecmp(current->list[c].key, key)) < 0)
            c++;
         if (c < current->size && !cmp)
            continue;
         cmp = 1;
         while (s < server->size
               && (cmp = strcasecmp(server->list[s].key, key)) < 0)
            s++;
         if (     s < server->size && !cmp
               && !string_is_empty(CS_FILE_HASH(&server->list[s])))
            missing++;
      }

      /* asked, as task_cloud_sync_check_emptied() still would */
      if (     sync_state->conflict_resolution == 1
            && (total - missing) * 4 < total
            && string_list_find_elem(sync_state->emptied_before,
               dirlist[r].name))
         dirlist[r].flags |= CS_ROOT_PICKED;
      else if (missing > CS_HOLD_MIN && missing * 2 > total)
      {
         RARCH_WARN(CSPFX "%u of %u files under \"%s\" are missing here, not deleting them on the server.\n",
               (unsigned)missing, (unsigned)total, dirlist[r].name);
         dirlist[r].flags |= CS_ROOT_HELD;
      }
   }
}

/* A folder open in task_cloud_sync_mark_held_dirs(): its key prefix
 * (the first @len of @key) and its synced files. */
struct tcs_hold_dir
{
   const char *key;
   size_t      len;
   unsigned total;
   unsigned missing;
};

static void task_cloud_sync_hold_dir(task_cloud_sync_state_t *sync_state,
      const struct tcs_hold_dir *d)
{
   union string_list_elem_attr attr;
   int root;
   attr.i = 0;
   RARCH_WARN(CSPFX "All %u files under \"%.*s\" are missing here, not deleting them on the server.\n",
         d->total, (int)d->len, d->key);
   if (!sync_state->held_dirs)
      sync_state->held_dirs = string_list_new();
   if (     sync_state->held_dirs
         && string_list_append_n(sync_state->held_dirs, d->key, d->len, attr))
      return;
   /* out of memory: hold its root instead */
   if ((root = task_cloud_sync_key_root(sync_state->dirlist, d->key)) >= 0)
      sync_state->dirlist[root].flags |= CS_ROOT_HELD;
}

/* Every synced file of a root or folder missing here that the server
 * still has, CS_HOLD_DIR_MIN or more of them: a folder more likely
 * lost than emptied, so the diff deletes none of them on the server.
 * The lists are in cloud_manifest_sort() order, so a folder's keys
 * are together. */
static void task_cloud_sync_mark_held_dirs(task_cloud_sync_state_t *sync_state)
{
   struct tcs_hold_dir dirs[CS_HOLD_DEPTH];
   cloud_manifest_t   *local   = sync_state->local_manifest;
   cloud_manifest_t   *current = sync_state->current_manifest;
   cloud_manifest_t   *server  = sync_state->server_manifest;
   size_t              depth   = 0;
   size_t              c       = 0;
   size_t              s       = 0;
   size_t              i;

   if (!local || !server || sync_state->conflict_resolution == 4)
      return;

   for (i = 0; i <= local->size; i++)
   {
      const char *key   = i < local->size ? CS_FILE_KEY(&local->list[i]) : "";
      const char *slash;
      bool        missing;
      int         root;
      int         cmp;
      size_t      d;

      /* the folders this key is not under are complete */
      while (depth && strncasecmp(key, dirs[depth - 1].key,
               dirs[depth - 1].len))
      {
         depth--;
         if (     dirs[depth].total >= CS_HOLD_DIR_MIN
               && dirs[depth].missing == dirs[depth].total)
            task_cloud_sync_hold_dir(sync_state, &dirs[depth]);
      }
      if (     i == local->size
            || string_is_empty(CS_FILE_HASH(&local->list[i]))
            || (root = task_cloud_sync_key_root(sync_state->dirlist, key)) < 0
            || (sync_state->dirlist[root].flags & CS_ROOT_PICKED)
            || !task_cloud_sync_key_in_scope(sync_state, key))
         continue;

      cmp = 1;
      while (c < current->size
            && (cmp = strcasecmp(current->list[c].key, key)) < 0)
         c++;
      missing = !(c < current->size && !cmp);
      if (missing)
      {
         cmp = 1;
         while (s < server->size
               && (cmp = strcasecmp(server->list[s].key, key)) < 0)
            s++;
         missing = s < server->size && !cmp
               && !string_is_empty(CS_FILE_HASH(&server->list[s]));
      }

      for (slash = strchr(key + (depth ? dirs[depth - 1].len : 0), '/');
            slash && depth < CS_HOLD_DEPTH; slash = strchr(slash + 1, '/'))
      {
         dirs[depth].key     = key;
         dirs[depth].len     = (size_t)(slash + 1 - key);
         dirs[depth].total   = 0;
         dirs[depth].missing = 0;
         depth++;
      }
      for (d = 0; d < depth; d++)
      {
         dirs[d].total++;
         if (missing)
            dirs[d].missing++;
      }
   }
}

/* @key in the first @size rows of @list, which are in
 * cloud_manifest_sort() order; NULL when it is not */
static struct cloud_file *task_cloud_sync_find_key(
      const cloud_manifest_t *list, size_t size, const char *key)
{
   size_t lo = 0;
   while (lo < size)
   {
      size_t mid = lo + (size - lo) / 2;
      int    cmp = strcasecmp(list->list[mid].key, key);
      if (!cmp)
         return &list->list[mid];
      if (cmp < 0)
         lo = mid + 1;
      else
         size = mid;
   }
   return NULL;
}

/* Mode 4: the keys the last sync held back in the local manifest at
 * the server's hash they were held at, so the diff takes them as
 * deleted here: deleted on the server where it still has that copy, a
 * conflict where another device has changed it since. False when out
 * of memory. */
static bool task_cloud_sync_restore_held(task_cloud_sync_state_t *sync_state)
{
   cloud_manifest_t         *local   = sync_state->local_manifest;
   const struct string_list *held    = sync_state->held_before;
   const struct tcs_root    *dirlist = sync_state->dirlist;
   /* sorted on key up to here: a binary search for each key */
   size_t                    sorted  = local->size;
   size_t                    i;

   for (i = 0; i < held->size; i++)
   {
      const char *key  = held->elems[i].data;
      const char *hash = (const char*)held->elems[i].userdata;
      int         root = task_cloud_sync_key_root(dirlist, key);
      /* a folder this sync leaves out, or walked elsewhere, keeps no
       * record */
      if (     string_is_empty(hash) || root < 0
            || (dirlist[root].flags & CS_ROOT_CHANGED)
            || !task_cloud_sync_key_in_scope(sync_state, key))
         continue;
      if (task_cloud_sync_find_key(local, sorted, key))
         continue;
      if (!cloud_manifest_append(local, NULL, key, hash))
         return false;
   }
   cloud_manifest_sort(local);
   return true;
}

/* What the roots file says of the files in a folder left alone stays,
 * while the server has them: held ones wait for Resolve Kept Files. */
static void task_cloud_sync_keep_unread_notes(
      task_cloud_sync_state_t *sync_state)
{
   const struct string_list *held     = sync_state->held_before;
   const struct string_list *unlisted = sync_state->unlisted_before;
   const cloud_manifest_t   *server   = sync_state->server_manifest;
   size_t                    i;

   for (i = 0; held && server && i < held->size; i++)
   {
      const char              *key  = held->elems[i].data;
      int                      root = task_cloud_sync_key_root(
            sync_state->dirlist, key);
      const struct cloud_file *row;
      if (     root < 0
            || (sync_state->dirlist[root].flags & CS_ROOT_CHANGED)
            || !task_cloud_sync_key_unread(sync_state, key)
            || !(row = task_cloud_sync_find_key(server, server->size, key))
            || string_is_empty(CS_FILE_HASH(row)))
         continue;
      sync_state->held_count++;
      sync_state->held_left++;
      task_cloud_sync_note_key(sync_state, &sync_state->held, key,
            (const char*)held->elems[i].userdata);
   }
   for (i = 0; unlisted && i < unlisted->size; i++)
      if (task_cloud_sync_key_unread(sync_state, unlisted->elems[i].data))
         task_cloud_sync_note_key(sync_state, &sync_state->unlisted,
               unlisted->elems[i].data,
               (const char*)unlisted->elems[i].userdata);
}

/* The roots task_cloud_sync_check_emptied() left alone: Keep Local
 * deletes from one only once the player was asked about it. */
static void task_cloud_sync_note_emptied(task_cloud_sync_state_t *sync_state)
{
   const struct tcs_root *root;
   char                   key[32];
   for (root = sync_state->dirlist; root->name; root++)
   {
      snprintf(key, sizeof(key), "%s/", root->name);
      if (task_cloud_sync_key_unread(sync_state, key))
         task_cloud_sync_note_key(sync_state, &sync_state->emptied,
               root->name, NULL);
   }
}

/* Whether a file missing here under @root is held on the server */
static bool task_cloud_sync_key_held(
      const task_cloud_sync_state_t *sync_state, int root, const char *key)
{
   const struct string_list *dirs = sync_state->held_dirs;
   size_t                    i;
   if (root < 0)
      return false;
   if (sync_state->dirlist[root].flags & CS_ROOT_HELD)
      return true;
   for (i = 0; dirs && i < dirs->size; i++)
      if (!strncasecmp(key, dirs->elems[i].data, strlen(dirs->elems[i].data)))
         return true;
   return false;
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
      if (     !(sync_state->current_manifest        = (cloud_manifest_t *)calloc(1, sizeof(cloud_manifest_t)))
            || !(sync_state->updated_server_manifest = (cloud_manifest_t *)calloc(1, sizeof(cloud_manifest_t)))
            || !(sync_state->updated_local_manifest  = (cloud_manifest_t *)calloc(1, sizeof(cloud_manifest_t)))
            || !(sync_state->unread                  = (cloud_manifest_t *)calloc(1, sizeof(cloud_manifest_t)))
            || !(sync_state->walk_bufs               = (char*)malloc(4 * PATH_MAX_LENGTH))
            || !task_cloud_sync_find_shadowed(sync_state))
      {
         task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
         return;
      }
      sync_state->walk_root_idx = 0;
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
   /* the held files after it: they are no part of what the last sync
    * left here */
   if (     !task_cloud_sync_check_emptied(sync_state)
         || (     sync_state->conflict_resolution == 4
               && sync_state->held_before && sync_state->local_manifest
               && !task_cloud_sync_restore_held(sync_state)))
   {
      sync_state->failures = true;
      task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_END);
      return;
   }
   sync_state->server_out_of_scope =
      task_cloud_sync_count_out_of_scope(sync_state);
   task_cloud_sync_mark_held_roots(sync_state);
   task_cloud_sync_mark_held_dirs(sync_state);
   task_cloud_sync_keep_unread_notes(sync_state);
   task_cloud_sync_note_emptied(sync_state);
   task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_DIFF);
   RARCH_LOG(CSPFX "Created in-memory manifest of current disk state with %u files.\n", (unsigned)sync_state->current_manifest->size);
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

#if defined(TCS_LOCK_FREE)
static void task_cloud_sync_add_to_updated_manifest(task_cloud_sync_state_t *sync_state, const char *key, const char *hash, bool server)
{
   void *head;
   tcs_manifest_add_t *add = (tcs_manifest_add_t*)malloc(sizeof(*add));

   if (add)
   {
      add->key  = key  ? strdup(key)  : NULL;
      add->hash = hash ? strdup(hash) : NULL;
      if ((key && !add->key) || (hash && !add->hash))
      {
         free(add->key);
         free(add->hash);
         free(add);
         add = NULL;
      }
   }
   if (!add)
   {
      /* The entry is lost: the manifests no longer say what was done */
      sync_state->failures = true;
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
         row->key  = add->key;
         row->hash = add->hash;
      }
      else
      {
         sync_state->failures = true;
         free(add->key);
         free(add->hash);
      }
      free(add);
      add = next;
   }
}
#else
static void task_cloud_sync_add_to_updated_manifest(task_cloud_sync_state_t *sync_state, const char *key, const char *hash, bool server)
{
   cloud_manifest_t *list;
#ifdef HAVE_THREADS
   slock_lock(tcs_manifest_lock);
#endif
   list = server ? sync_state->updated_server_manifest : sync_state->updated_local_manifest;
   if (!cloud_manifest_append(list, NULL, key, hash))
      sync_state->failures = true;
#ifdef HAVE_THREADS
   slock_unlock(tcs_manifest_lock);
#endif
}

#define task_cloud_sync_fold_manifest_adds(sync_state) ((void)0)
#endif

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
   static const char hex[] = "0123456789abcdef";
   unsigned char     digest[16];
   unsigned          i;
   MD5_Final(digest, md5);
   for (i = 0; i < 16; i++)
   {
      hash[i * 2]     = hex[digest[i] >> 4];
      hash[i * 2 + 1] = hex[digest[i] & 15];
   }
   hash[32] = '\0';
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

/* The diff's current file hashed inside @b, so a large one is spread
 * over several runs of the handler instead of holding up one - the
 * frame loop's, with Threaded Tasks off. True once the diff step can
 * run: the hash is in ->hash, or there is no current file, or it
 * could not be opened or read and the step that needs it will find that
 * out itself. False when the budget ran out first. */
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
   if (item->hash)
      return true;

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

/* Where this sync's backups go: under the synced save folder's
 * backups/cloud-sync, which no sync walks; without one (false), under
 * <core assets>/cloud_backups. */
static bool task_cloud_sync_backup_root(task_cloud_sync_state_t *sync_state,
      char *s, size_t len)
{
   size_t      i;
   const char *saves = NULL;

   for (i = 0; sync_state->dirlist && sync_state->dirlist[i].name; i++)
      if (string_is_equal(sync_state->dirlist[i].name, "saves"))
         saves = sync_state->dirlist[i].path;

   if (string_is_empty(saves))
   {
      fill_pathname_join_special(s, sync_state->dir_core_assets,
            "cloud_backups", len);
      return false;
   }
   fill_pathname_join_special(s, saves,
         SAVE_BACKUPS_DIR "/" SAVE_BACKUPS_CORE_CLOUD_SYNC, len);
   return true;
}

/* Says once a sync that old backups of @path due to go stayed */
static void task_cloud_sync_unpruned(task_cloud_sync_state_t *sync_state,
      const char *path)
{
   if (sync_state->unpruned)
      return;
   sync_state->unpruned = true;
   RARCH_WARN(CSPFX "Could not delete old backups of \"%s\".\n", path);
}

#if defined(TCS_MOVE_WORKER)
static void task_cloud_sync_prune_push(task_cloud_sync_state_t *sync_state,
      const char *path, struct string_list *due);
#endif

/* @key's local file went to the backups: a state's slot is empty */
static void task_cloud_sync_moved_away(const char *key)
{
   if (string_starts_with_case_insensitive(key, "states/"))
      runloop_savestate_files_changed();
}

/* don't pass a server/local row to this, only current has ->path set */
/* Anything but MADE leaves the caller holding a file it must not
 * replace or remove: a sync promises a local copy of anything it
 * displaces, and without the backup there is nothing to fall back
 * on. With a move worker, COPY_OWED: the file is still in
 * place and its copy is owed at *@owed (the caller frees it). */
static enum save_backup_result task_cloud_sync_backup_file(
      task_cloud_sync_state_t *sync_state, struct cloud_file *file,
      enum save_backup_reason reason, char **owed)
{
   enum save_backup_result result = SAVE_BACKUP_FAILED;
   bool unpruned  = false;
#if defined(TCS_MOVE_WORKER)
   struct string_list *due = NULL;
#endif
   /* one heap block for the two paths: the task runs on small stacks */
   char *new_dir  = (char*)malloc(DIR_MAX_LENGTH + PATH_MAX_LENGTH);
   char *new_path = new_dir + DIR_MAX_LENGTH;

   *owed = NULL;
   if (!new_dir)
      return SAVE_BACKUP_FAILED;

   task_cloud_sync_backup_root(sync_state, new_dir, DIR_MAX_LENGTH);
   fill_pathname_join_special(new_path, new_dir, CS_FILE_KEY(file),
         PATH_MAX_LENGTH);
   pathname_conform_slashes_to_os(new_path);
   fill_pathname_basedir(new_dir, new_path, DIR_MAX_LENGTH);

#if defined(TCS_MOVE_WORKER)
   result = save_backups_move_begin(new_dir, file->path,
         SAVE_BACKUPS_CORE_CLOUD_SYNC, reason, new_path, PATH_MAX_LENGTH,
         &due, &unpruned, NULL);
   if (due)
      task_cloud_sync_prune_push(sync_state, file->path, due);
   if (     result == SAVE_BACKUP_COPY_OWED
         && !(*owed = strdup(new_path)))
      result = SAVE_BACKUP_FAILED;
#else
   result = save_backups_move_to(new_dir, file->path,
         SAVE_BACKUPS_CORE_CLOUD_SYNC, reason, &unpruned);
#endif
   if (unpruned)
      task_cloud_sync_unpruned(sync_state, file->path);
   if (result == SAVE_BACKUP_MADE)
      task_cloud_sync_moved_away(CS_FILE_KEY(file));
   else if (result != SAVE_BACKUP_COPY_OWED)
      RARCH_ERR(CSPFX "Could not back \"%s\" up to \"%s\".\n",
            file->path, new_dir);

   free(new_dir);
   return result;
}

/**
 * task_cloud_sync_carry_manifests_forward:
 * @sync_state       : sync state
 * @key              : portable manifest key for the file
 * @server_hash      : hash the server manifest holds for @key
 *
 * Records what both manifests already hold for @key, for the cases where
 * this sync leaves the local file exactly as it found it. The server side
 * keeps the hash the server reported and the local side keeps the hash the
 * last sync recorded, so the next sync sees the same difference between the
 * two and acts on it rather than treating the skipped work as done.
 **/
static void task_cloud_sync_carry_manifests_forward(
      task_cloud_sync_state_t *sync_state,
      const char *key,
      const char *server_hash)
{
   size_t idx;

   task_cloud_sync_add_to_updated_manifest(sync_state, key, server_hash, true);

   if (cloud_manifest_search(sync_state->local_manifest, key, &idx))
      task_cloud_sync_add_to_updated_manifest(sync_state, key,
            CS_FILE_HASH(&sync_state->local_manifest->list[idx]), false);
}

/* The local manifest keeps what the last sync left in it for @key. */
static void task_cloud_sync_keep_local_record(
      task_cloud_sync_state_t *sync_state, const char *key)
{
   size_t idx;

   if (cloud_manifest_search(sync_state->local_manifest, key, &idx))
      task_cloud_sync_add_to_updated_manifest(sync_state, key,
            CS_FILE_HASH(&sync_state->local_manifest->list[idx]), false);
}

/* @key and the server's @hash of it onto @list, for the roots file */
static void task_cloud_sync_note_key(task_cloud_sync_state_t *sync_state,
      struct string_list **list, const char *key, const char *hash)
{
   union string_list_elem_attr attr;

   attr.i = 0;
   if (!*list)
      *list = string_list_new();
   if (!*list || !string_list_append(*list, key, attr))
      sync_state->failures = true;
   else
      (*list)->elems[(*list)->size - 1].userdata = hash ? strdup(hash) : NULL;
}

/* @key is sent, and the server listed @listed for it. One entry for
 * each key, kept until the key is sent again: another device's long
 * sync can put its older manifest over several of ours. */
static void task_cloud_sync_note_sent(task_cloud_sync_state_t *sync_state,
      const char *key, const char *listed)
{
   int at = string_list_find_elem(sync_state->sent, key);

   if (!at)
      task_cloud_sync_note_key(sync_state, &sync_state->sent, key, listed);
   else
   {
      struct string_list_elem *elem = &sync_state->sent->elems[at - 1];
      free(elem->userdata);
      elem->userdata = listed ? strdup(listed) : NULL;
   }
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
   if (!content_savefile_is_live(local_path))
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
   /* the last sync left the file here */
   bool                     had_file;
} task_cloud_sync_fetch_state_t;

/* A download is written here first and moved into place only once it
 * is whole, so a transfer that fails part-way leaves the local file as
 * it was, and a file a core took meanwhile is never replaced. The walk
 * skips names ending in it. */
#define CS_FETCHING_SUFFIX ".rafetching"

/* What a fetch that never completed left beside its file. Kept while
 * the file the last sync left here is gone: it may be in the backups
 * already, and the leftover keeps the next sync from taking it for
 * deleted here. */
static void task_cloud_sync_fetch_discard(
      task_cloud_sync_fetch_state_t *fetch_state)
{
   if (!fetch_state->had_file || path_is_valid(fetch_state->local))
      filestream_delete(fetch_state->fetching);
}

/* Moves @tmp, a whole download, into place. False when it did not
 * land. */
static bool task_cloud_sync_fetch_place(
      task_cloud_sync_fetch_state_t *fetch_state, const char *key,
      const char *tmp)
{
   task_cloud_sync_state_t *sync_state = fetch_state->sync_state;
   if (filestream_rename(tmp, fetch_state->local) != 0)
   {
      RARCH_WARN(CSPFX "Could not move the download of \"%s\" into place.\n", key);
      task_cloud_sync_fetch_discard(fetch_state);
      /* Backed up and so gone, it must not look deleted by the player */
      if (path_is_valid(fetch_state->local))
         task_cloud_sync_keep_records(sync_state, key);
      else
         task_cloud_sync_add_to_updated_manifest(sync_state, key,
               CS_FILE_HASH(fetch_state->server_file), true);
      sync_state->failures = true;
      return false;
   }
   /* the state limit's check across a save (command.c) */
   if (string_starts_with_case_insensitive(key, "states/"))
      content_state_fetched();
   return true;
}

enum tcs_commit
{
   TCS_COMMIT_LEFT = 0,
   TCS_COMMIT_PLACED,
   /* waits for its backup's copy, which then finishes the fetch */
   TCS_COMMIT_OWED
};

#if defined(TCS_MOVE_WORKER)
static bool task_cloud_sync_move_push(task_cloud_sync_state_t *sync_state,
      task_cloud_sync_fetch_state_t *fetch_state,
      struct cloud_file *server_file, const char *key, const char *path,
      const char *to, const char *fetching, const char *hash);
#endif

/* Whether a download, of hash @hash, may only be ahead of the server
 * manifest, which lists @listed: a sync sends its manifest last. This
 * device's own file, listed as before it was sent, is recorded and the
 * manifest mended: an older one went over ours. Any other listed hash
 * may be another device's change: both records stay once, for the next
 * sync to fetch again. */
static bool task_cloud_sync_fetch_ahead(task_cloud_sync_state_t *sync_state,
      const char *key, const char *hash, const char *listed)
{
   size_t idx;
   int    at = string_list_find_elem(sync_state->unlisted_before, key);

   if (at && string_is_equal(listed, (const char*)
            sync_state->unlisted_before->elems[at - 1].userdata))
      return false;
   at = string_list_find_elem(sync_state->sent, key);
   if (     at
         && string_is_equal(listed, (const char*)
            sync_state->sent->elems[at - 1].userdata)
         && cloud_manifest_search(sync_state->current_manifest, key, &idx)
         && string_is_equal(hash,
            CS_FILE_HASH(&sync_state->current_manifest->list[idx])))
   {
      task_cloud_sync_add_to_updated_manifest(sync_state, key, hash, true);
      task_cloud_sync_add_to_updated_manifest(sync_state, key, hash, false);
      sync_state->need_manifest_uploaded = true;
      return true;
   }
   task_cloud_sync_note_key(sync_state, &sync_state->unlisted, key, listed);
   task_cloud_sync_carry_manifests_forward(sync_state, key, listed);
   return true;
}

/* Moves a whole download, of hash @hash, into place. A core that has
 * taken the file since the fetch began keeps it, and the download goes,
 * as at the start of the fetch. LEFT when the download did not land. */
static enum tcs_commit task_cloud_sync_fetch_commit(
      task_cloud_sync_fetch_state_t *fetch_state, const char *key,
      const char *hash)
{
   task_cloud_sync_state_t *sync_state = fetch_state->sync_state;
   const char *server_hash = CS_FILE_HASH(fetch_state->server_file);
   const char *tmp         = fetch_state->fetching;

   if (content_savefile_is_live(fetch_state->local))
   {
      RARCH_LOG(CSPFX "Deferring \"%s\", the running core took it during the fetch.\n", key);
      task_cloud_sync_fetch_discard(fetch_state);
      task_cloud_sync_carry_manifests_forward(sync_state, key, server_hash);
      return TCS_COMMIT_LEFT;
   }
   /* A body the server manifest does not list, twice in a row, or an
    * empty one over a save, leaves the local copy: a conflict, recorded
    * as any other. Keep Server takes the first, never the second. */
   if (path_is_valid(fetch_state->local))
   {
      bool emptied = path_get_size(tmp) == 0
            && path_get_size(fetch_state->local) > 0;
      if (     emptied
            || (   !string_is_equal(hash, server_hash)
                && sync_state->conflict_resolution != 2))
      {
         RARCH_WARN(CSPFX "Not replacing \"%s\": the download is %s.\n",
               key, emptied ? "empty" : "not what the server manifest lists");
         filestream_delete(tmp);
         if (     emptied
               || !task_cloud_sync_fetch_ahead(sync_state, key, hash,
                     server_hash))
         {
            task_cloud_sync_add_to_updated_manifest(sync_state, key,
                  server_hash, true);
            sync_state->conflicts = true;
         }
         return TCS_COMMIT_LEFT;
      }
   }
   if (path_is_valid(fetch_state->local))
   {
      struct cloud_file local_file = {0};
      enum save_backup_result made;
      char *owed      = NULL;
      local_file.key  = (char*)key;
      local_file.path = fetch_state->local;
      made = task_cloud_sync_backup_file(sync_state, &local_file,
            SAVE_BACKUP_REPLACED, &owed);
#if defined(TCS_MOVE_WORKER)
      if (made == SAVE_BACKUP_COPY_OWED)
      {
         bool queued = task_cloud_sync_move_push(sync_state, fetch_state,
               fetch_state->server_file, key, fetch_state->local, owed,
               tmp, hash);
         free(owed);
         if (queued)
            return TCS_COMMIT_OWED;
      }
#else
      (void)hash;
#endif
      if (made != SAVE_BACKUP_MADE)
      {
         filestream_delete(tmp);
         task_cloud_sync_carry_manifests_forward(sync_state, key, server_hash);
         sync_state->failures = true;
         return TCS_COMMIT_LEFT;
      }
   }
   return task_cloud_sync_fetch_place(fetch_state, key, tmp)
      ? TCS_COMMIT_PLACED : TCS_COMMIT_LEFT;
}

/* What a complete download leaves in the manifests. A body the server
 * manifest does not list corrects it only under Keep Server: placed
 * where there was no copy, it must not replace the listed copy on
 * every other device, nor count as this device's own next time. */
static void task_cloud_sync_fetched(task_cloud_sync_state_t *sync_state,
      struct cloud_file *server_file, const char *path, const char *hash)
{
   const char *listed  = CS_FILE_HASH(server_file);
   bool        correct = sync_state->conflict_resolution == 2
         && !string_is_equal(hash, listed);
   RARCH_LOG(CSPFX "Successfully fetched \"%s\".\n", path);
   task_cloud_sync_add_to_updated_manifest(sync_state, path, hash, false);
   task_cloud_sync_add_to_updated_manifest(sync_state, path,
         correct ? hash : listed, true);
   if (correct)
      sync_state->need_manifest_uploaded = true;
   else if (!string_is_equal(hash, listed))
      task_cloud_sync_note_key(sync_state, &sync_state->unlisted, path,
            listed);
   sync_state->downloads++;
}

/* A file's name ends in this while the atomic writer writes it. */
#define CS_TEMP_SUFFIX ".tmp"

#if defined(TCS_MOVE_WORKER)
enum
{
   TCS_MOVE_QUEUED = 0,
   TCS_MOVE_RUNNING,
   TCS_MOVE_DONE,
   TCS_MOVE_ABANDONED
};

/* A backup's copy across drives, or the delete of copies a rename's
 * retention left (due), on a detached thread. The task thread fills it
 * before the thread starts; the thread then reads only path, to,
 * fetching, due and ident and writes only ok, unpruned and copy_due,
 * and its exchange of state hands it back.
 * A copy nobody polls for (ABANDONED) is the thread's to dispose of.
 * Everything else is the task thread's. */
typedef struct tcs_move
{
   struct tcs_move               *next;
   retro_atomic_int_t             state;
   bool                           ok;
   bool                           unpruned;
   unsigned                       lifetime;
   unsigned                       writes;
   int64_t                        size;
   int64_t                        mtime;
   char                          *path;
   char                          *to;
   char                          *key;
   /* A fetch's download, placed once the file is moved; NULL for the
    * server's deletion */
   char                          *fetching;
   struct string_list            *due;
   /* the copies the copy's retention left, deleted once it is kept */
   struct string_list            *copy_due;
   task_cloud_sync_fetch_state_t *fetch_state;
   struct cloud_file              *server_file;
   /* the sync's task, woken once the thread is done */
   uint32_t                       ident;
   char                           hash[33];
} tcs_move_t;

/* Copies in flight stay under both; a bigger copy runs alone. */
#define TCS_MOVE_MAX     4
#define TCS_MOVE_BUDGET  (16 * 1024 * 1024)

/* The copy, then retention for the copies it joins, on the copy's
 * thread, its deletes left for once the copy is kept; or a prune's
 * deletes */
static void task_cloud_sync_move_copy(tcs_move_t *mv)
{
   char *dir;
   if (mv->due)
   {
      size_t i;
      for (i = 0; i < mv->due->size; i++)
         if (filestream_delete(mv->due->elems[i].data) != 0)
            mv->unpruned = true;
         else
            save_backups_changed();
      return;
   }
   if (!(mv->ok = save_backups_copy_synced(mv->path, mv->to)))
      return;
   if (!(dir = (char*)malloc(DIR_MAX_LENGTH)))
   {
      mv->unpruned = true;
      return;
   }
   fill_pathname_basedir(dir, mv->to, DIR_MAX_LENGTH);
   mv->unpruned = !save_backups_retain_made(dir, mv->path,
         SAVE_BACKUPS_CORE_CLOUD_SYNC,
         mv->fetching ? SAVE_BACKUP_REPLACED : SAVE_BACKUP_DELETED, mv->to,
         &mv->copy_due);
   free(dir);
}

static void task_cloud_sync_move_free(tcs_move_t *mv)
{
   string_list_free(mv->due);
   string_list_free(mv->copy_due);
   free(mv);
}

static void task_cloud_sync_move_worker(void *data)
{
   tcs_move_t *mv = (tcs_move_t*)data;
   uint32_t ident;
   task_cloud_sync_move_copy(mv);
   /* read first: once DONE, the task thread may free @mv */
   ident = mv->ident;
   if (retro_atomic_exchange_int(&mv->state, TCS_MOVE_DONE)
         != TCS_MOVE_ABANDONED)
      task_queue_wake(ident);
   else
   {
      /* its sync is gone: nobody else can say so */
      if (mv->unpruned)
         RARCH_WARN(CSPFX "Could not delete old backups of \"%s\".\n",
               mv->path);
      /* nobody deletes the original now */
      if (mv->ok)
      {
         filestream_delete(mv->to);
         save_backups_changed();
      }
      task_cloud_sync_move_free(mv);
   }
}

static void task_cloud_sync_move_start(tcs_move_t *mv)
{
   sthread_t *thread;
   retro_atomic_store_release_int(&mv->state, TCS_MOVE_RUNNING);
   if ((thread = sthread_create(task_cloud_sync_move_worker, mv)))
   {
      sthread_detach(thread);
      return;
   }
   task_cloud_sync_move_copy(mv);
   retro_atomic_store_release_int(&mv->state, TCS_MOVE_DONE);
   task_queue_wake(mv->ident);
}

/* Starts queued copies in order while the budget allows. */
static void task_cloud_sync_moves_start(task_cloud_sync_state_t *sync_state)
{
   tcs_move_t *mv;
   unsigned    running = 0;
   int64_t     bytes   = 0;

   for (mv = sync_state->moves; mv; mv = mv->next)
   {
      if (retro_atomic_load_acquire_int(&mv->state) == TCS_MOVE_QUEUED)
      {
         if (     running
               && (   running + 1 >= TCS_MOVE_MAX
                   || bytes + mv->size >= TCS_MOVE_BUDGET))
            return;
         task_cloud_sync_move_start(mv);
      }
      running++;
      bytes += mv->size;
   }
}

/* Queues the copy of @path to @to that its backup owes; until it is
 * done the key is in flight (`waiting`). A fetch's own unit carries
 * over. */
static bool task_cloud_sync_move_push(task_cloud_sync_state_t *sync_state,
      task_cloud_sync_fetch_state_t *fetch_state,
      struct cloud_file *server_file, const char *key, const char *path,
      const char *to, const char *fetching, const char *hash)
{
   tcs_move_t **tail;
   RFILE *reserve;
   size_t path_len     = strlen(path) + 1;
   size_t to_len       = strlen(to) + 1;
   size_t key_len      = strlen(key) + 1;
   size_t fetching_len = fetching ? strlen(fetching) + 1 : 0;
   tcs_move_t *mv      = (tcs_move_t*)calloc(1,
         sizeof(*mv) + path_len + to_len + key_len + fetching_len);

   /* The copy's temporary holds its name until the copy runs: a cut
    * name may be another file's too */
   if (!mv || !(reserve = filestream_open_atomic(to)))
   {
      free(mv);
      return false;
   }
   filestream_close(reserve);
   mv->path = (char*)(mv + 1);
   memcpy(mv->path, path, path_len);
   mv->to   = mv->path + path_len;
   memcpy(mv->to, to, to_len);
   mv->key  = mv->to + to_len;
   memcpy(mv->key, key, key_len);
   if (fetching)
   {
      mv->fetching = mv->key + key_len;
      memcpy(mv->fetching, fetching, fetching_len);
   }
   if (hash)
      strlcpy(mv->hash, hash, sizeof(mv->hash));
   mv->fetch_state = fetch_state;
   mv->server_file = server_file;
   mv->ident       = sync_state->ident;
   mv->lifetime    = content_savefile_lifetime();
   mv->writes      = content_save_writes();
   if ((mv->size = path_get_size(path)) < 0)
      mv->size = TCS_MOVE_BUDGET;
   if (!path_get_mtime(path, &mv->mtime))
      mv->mtime = 0;
   retro_atomic_int_init(&mv->state, TCS_MOVE_QUEUED);

   for (tail = &sync_state->moves; *tail; tail = &(*tail)->next);
   *tail = mv;
   if (!fetch_state)
      task_cloud_sync_waiting_inc(sync_state);
   task_cloud_sync_moves_start(sync_state);
   return true;
}

/* Queues the delete of @due, old copies of @path. Not in `waiting`: a
 * sync never waits for it, and one released first drops it, as the
 * next copy's retention deletes them too. */
static void task_cloud_sync_prune_push(task_cloud_sync_state_t *sync_state,
      const char *path, struct string_list *due)
{
   tcs_move_t **tail;
   size_t path_len = strlen(path) + 1;
   tcs_move_t *mv  = (tcs_move_t*)calloc(1, sizeof(*mv) + path_len);
   if (!mv)
   {
      string_list_free(due);
      task_cloud_sync_unpruned(sync_state, path);
      return;
   }
   mv->path  = (char*)(mv + 1);
   memcpy(mv->path, path, path_len);
   mv->due   = due;
   mv->ident = sync_state->ident;
   retro_atomic_int_init(&mv->state, TCS_MOVE_QUEUED);
   for (tail = &sync_state->moves; *tail; tail = &(*tail)->next);
   *tail = mv;
   task_cloud_sync_moves_start(sync_state);
}

/* The file may have been written after the copy read it: by content
 * loaded or closed meanwhile, by a save or state write of the frontend
 * (one still in flight may land yet), or by the core itself, which only
 * its size and mtime tell. */
static bool task_cloud_sync_move_touched(const tcs_move_t *mv)
{
   int64_t mtime = 0;
   if (     content_savefile_is_live(mv->path)
         || content_savefile_lifetime() != mv->lifetime
         || content_save_writes()       != mv->writes
         || content_save_state_in_progress(NULL)
         || path_get_size(mv->path)     != mv->size)
      return true;
   if (!path_get_mtime(mv->path, &mtime))
      mtime = 0;
   return mtime != mv->mtime;
}

/* The original goes once its copy is on the disk. A file written during
 * the copy stays, and the copy goes, for the next sync to see; the copy
 * of a file gone meanwhile stays. */
static void task_cloud_sync_move_finish(task_cloud_sync_state_t *sync_state,
      tcs_move_t *mv)
{
   task_cloud_sync_fetch_state_t *fetch_state = mv->fetch_state;
   const char *server_hash = CS_FILE_HASH(mv->server_file);

   if (mv->unpruned)
      task_cloud_sync_unpruned(sync_state, mv->path);
   if (mv->due)
   {
      task_cloud_sync_move_free(mv);
      return;
   }
   if (task_cloud_sync_move_touched(mv))
   {
      RARCH_LOG(CSPFX "Deferring \"%s\", it may have been written during its backup.\n",
            mv->key);
      if (mv->ok && path_is_valid(mv->path))
      {
         filestream_delete(mv->to);
         save_backups_changed();
      }
      if (mv->fetching)
         filestream_delete(mv->fetching);
      task_cloud_sync_carry_manifests_forward(sync_state, mv->key,
            server_hash);
   }
   else if (!mv->ok || !save_backups_move_finish(mv->path, mv->to))
   {
      RARCH_ERR(CSPFX "Could not back \"%s\" up to \"%s\".\n",
            mv->path, mv->to);
      if (mv->fetching)
         filestream_delete(mv->fetching);
      else
         RARCH_ERR(CSPFX "Keeping \"%s\", the local file could not be removed.\n",
               mv->key);
      task_cloud_sync_carry_manifests_forward(sync_state, mv->key,
            server_hash);
      sync_state->failures = true;
   }
   else
   {
      task_cloud_sync_moved_away(mv->key);
      if (mv->copy_due)
      {
         task_cloud_sync_prune_push(sync_state, mv->path, mv->copy_due);
         mv->copy_due = NULL;
      }
      if (!fetch_state)
      {
         task_cloud_sync_add_to_updated_manifest(sync_state, mv->key,
               NULL, true);
         task_cloud_sync_add_to_updated_manifest(sync_state, mv->key,
               server_hash, false);
      }
      else if (task_cloud_sync_fetch_place(fetch_state, mv->key,
               mv->fetching))
         task_cloud_sync_fetched(sync_state, fetch_state->server_file,
               mv->key, mv->hash);
   }

   free(fetch_state);
   task_cloud_sync_move_free(mv);
   task_cloud_sync_waiting_dec(sync_state);
}

/* Finishes the copies that are done and starts what the budget then
 * allows. Never waits. */
static void task_cloud_sync_moves_run(task_cloud_sync_state_t *sync_state)
{
   tcs_move_t **link = &sync_state->moves;
   while (*link)
   {
      tcs_move_t *mv = *link;
      if (retro_atomic_load_acquire_int(&mv->state) != TCS_MOVE_DONE)
      {
         link = &mv->next;
         continue;
      }
      *link = mv->next;
      task_cloud_sync_move_finish(sync_state, mv);
   }
   task_cloud_sync_moves_start(sync_state);
}

/* A sync released with copies in flight: each copy is undone and its
 * original kept, by whichever side lets go of it last. */
static void task_cloud_sync_moves_abandon(task_cloud_sync_state_t *sync_state)
{
   while (sync_state->moves)
   {
      tcs_move_t *mv    = sync_state->moves;
      sync_state->moves = mv->next;
      if (mv->fetching)
         filestream_delete(mv->fetching);
      free(mv->fetch_state);
      switch (retro_atomic_exchange_int(&mv->state, TCS_MOVE_ABANDONED))
      {
         case TCS_MOVE_RUNNING:
            break;
         case TCS_MOVE_DONE:
            if (mv->unpruned)
               task_cloud_sync_unpruned(sync_state, mv->path);
            if (mv->ok)
            {
               filestream_delete(mv->to);
               save_backups_changed();
            }
            task_cloud_sync_move_free(mv);
            break;
         default:
            /* never started: its temporary only held the name */
            if (mv->to)
               filestream_finish_atomic(mv->to, false);
            task_cloud_sync_move_free(mv);
            break;
      }
   }
}
#endif

/* One entry of the sweep: the next name in the deepest open directory,
 * which deletes a copy's temporary file or opens a subdirectory, or the
 * end of that directory. A directory that can't be read is left. */
static void task_cloud_sync_sweep_step(task_cloud_sync_state_t *sync_state)
{
   struct tcs_walk_dir    *top  = &sync_state->walk[sync_state->walk_depth - 1];
   char                   *path = CS_WALK_PATH(sync_state);
   struct save_backup_name parsed;
   char                    name[256];
   const char             *base;
   size_t                  _len;

   if (!retro_readdir(top->dir))
   {
      retro_closedir(top->dir);
      sync_state->walk_depth--;
      return;
   }
   base = retro_dirent_get_name(top->dir);
   if (     (base[0] == '.' || base[0] == '$')
         && (base[1] == '\0' || (base[1] == '.' && base[2] == '\0')))
      return;

   _len = top->len;
   if (_len && path[_len - 1] != '/' && path[_len - 1] != '\\')
      path[_len++] = '/';
   _len += strlcpy(path + _len, base, PATH_MAX_LENGTH - _len);
   if (_len >= PATH_MAX_LENGTH)
      return;
   if (retro_dirent_is_dir(top->dir, NULL))
   {
      task_cloud_sync_walk_push(sync_state, _len);
      return;
   }

   _len = strlen(base);
   if (     _len <= STRLEN_CONST(CS_TEMP_SUFFIX)
         || !string_is_equal(base + _len - STRLEN_CONST(CS_TEMP_SUFFIX),
               CS_TEMP_SUFFIX))
      return;
   _len -= STRLEN_CONST(CS_TEMP_SUFFIX);
   if (_len >= sizeof(name))
      return;
   memcpy(name, base, _len);
   name[_len] = '\0';
   if (     save_backups_parse(name, &parsed)
         && parsed.core_len == STRLEN_CONST(SAVE_BACKUPS_CORE_CLOUD_SYNC)
         && !strncmp(name + parsed.core_off, SAVE_BACKUPS_CORE_CLOUD_SYNC,
               parsed.core_len))
      filestream_delete(path);
}

/* The folder the sweep walks @i-th, in @s: the synced save folder's
 * backups/cloud-sync, then <core assets>/cloud_backups. False for none. */
static bool task_cloud_sync_sweep_root(task_cloud_sync_state_t *sync_state,
      unsigned i, char *s, size_t len)
{
   if (!i)
      return task_cloud_sync_backup_root(sync_state, s, len);
   if (string_is_empty(sync_state->dir_core_assets))
      return false;
   fill_pathname_join_special(s, sync_state->dir_core_assets,
         "cloud_backups", len);
   return true;
}

/* Deletes the temporary files of backup copies that never finished, as
 * the atomic writer names them, in backups/cloud-sync and in
 * <core assets>/cloud_backups, as many entries per run as @b allows.
 * Only at the first sync of a process: each is from a process that
 * ended mid-copy, and none of this one's copies can be in flight before
 * that sync's diff. False until it is through. */
static bool task_cloud_sync_sweep_temps(task_cloud_sync_state_t *sync_state,
      nbio_budget_t *b)
{
   static unsigned swept = 0;

   while (swept < 2)
   {
      if (     !sync_state->walk_bufs
            && (sync_state->walk_bufs = (char*)malloc(4 * PATH_MAX_LENGTH))
            && task_cloud_sync_sweep_root(sync_state, swept,
                  CS_WALK_PATH(sync_state), PATH_MAX_LENGTH))
         task_cloud_sync_walk_push(sync_state,
               strlen(CS_WALK_PATH(sync_state)));
      while (sync_state->walk_depth && task_nbio_slice_within_budget(b, 0, 0))
         task_cloud_sync_sweep_step(sync_state);
      if (sync_state->walk_depth)
         return false;
      task_cloud_sync_walk_free(sync_state);
      swept++;
   }
   return true;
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

/* Hashes the downloads handed over, inside @b, finishing each fetch
 * once its file is hashed. */
static void task_cloud_sync_fetched_run(task_cloud_sync_state_t *sync_state,
      nbio_budget_t *b)
{
   task_cloud_sync_fetched_take(sync_state);
   while (sync_state->fetched)
   {
      task_cloud_sync_fetch_state_t *rec = sync_state->fetched;
      const char                    *key = CS_FILE_KEY(rec->server_file);
      enum tcs_commit                commit;
      char                           hash[33];

      if (!sync_state->hash_fetched.file)
      {
         task_cloud_sync_fetched_lend(rec);
         if (     !sync_state->hash_buf
               && !(sync_state->hash_buf = (uint8_t*)malloc(CS_HASH_CHUNK)))
            hash[0] = '\0';
         else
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
      if (!hash[0])
      {
         RARCH_WARN(CSPFX "Could not read the download of \"%s\" back.\n", key);
         task_cloud_sync_fetch_discard(rec);
         task_cloud_sync_keep_records(sync_state, key);
         sync_state->failures = true;
         commit = TCS_COMMIT_LEFT;
      }
      else
         commit = task_cloud_sync_fetch_commit(rec, key, hash);
      if (commit == TCS_COMMIT_PLACED)
         task_cloud_sync_fetched(sync_state, rec->server_file, key, hash);
      sync_state->fetched = rec->next;
      /* an owed copy holds rec now and frees it */
      if (commit != TCS_COMMIT_OWED)
      {
         free(rec);
         task_cloud_sync_waiting_dec(sync_state);
      }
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
   else if (success)
   {
      /* The drivers report success with no file only when the server
       * does not have it.  Keeping it in the server manifest would fail
       * the same fetch on every sync, so drop it there; the local copy
       * and its record stay, so the next sync uploads it only if it
       * changed here. */
      RARCH_WARN(CSPFX "\"%s\" is in the server manifest but missing on the server, removing it from the manifest.\n", path);
      task_cloud_sync_keep_local_record(sync_state, path);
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
      task_cloud_sync_fetch_discard(fetch_state);
      task_cloud_sync_keep_records(sync_state, path);
      sync_state->failures = true;
   }

   task_cloud_sync_waiting_dec(sync_state);

   free(fetch_state);
}

static void task_cloud_sync_fetch_server_file(task_cloud_sync_state_t *sync_state)
{
   size_t                         i, idx, cap, _len;
   const char                    *dir         = NULL;
   struct tcs_root            *dirlist     = sync_state->dirlist;
   struct cloud_file              *server_file = &sync_state->server_manifest->list[sync_state->server_idx];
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
    * downloaded we have an opportunity to check that the hash matches and,
    * under Keep Server only, update the server manifest to correct the issue
    * (see task_cloud_sync_fetch_commit() and task_cloud_sync_fetched()). to
    * do this the server manifest cannot be updated early; only on error or
    * after the download is successful. on error just add to the updated
    * manifest without marking need_manifest_uplaod. */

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

   /* Both paths in the state's own block, built in place */
   cap = strlen(dir) + strlen(path) + 2;
   if (!(fetch_state = (task_cloud_sync_fetch_state_t*)malloc(
               sizeof(*fetch_state) + 2 * cap + STRLEN_CONST(CS_FETCHING_SUFFIX))))
   {
      RARCH_WARN(CSPFX "Wanted to fetch %s but failed to malloc.\n", key);
      task_cloud_sync_keep_records(sync_state, key);
      sync_state->failures = true;
      return;
   }
   fetch_state->sync_state  = sync_state;
   fetch_state->server_file = server_file;
   fetch_state->local       = (char*)(fetch_state + 1);
   fetch_state->fetching    = fetch_state->local + cap;
   _len = fill_pathname_join_special(fetch_state->local, dir, path, cap);
   pathname_conform_slashes_to_os(fetch_state->local);

   if (task_cloud_sync_defer_live_savefile(sync_state, key,
            fetch_state->local, CS_FILE_HASH(server_file)))
   {
      free(fetch_state);
      return;
   }

   fill_pathname_basedir(fetch_state->fetching, fetch_state->local, cap);
   path_mkdir(fetch_state->fetching);
   memcpy(fetch_state->fetching, fetch_state->local, _len);
   memcpy(fetch_state->fetching + _len, CS_FETCHING_SUFFIX,
         sizeof(CS_FETCHING_SUFFIX));
   fetch_state->had_file    =
            cloud_manifest_search(sync_state->local_manifest, key, &idx)
         && !string_is_empty(
            CS_FILE_HASH(&sync_state->local_manifest->list[idx]));
   if (     _len + STRLEN_CONST(CS_FETCHING_SUFFIX) < PATH_MAX_LENGTH
         && cloud_sync_read(key, fetch_state->fetching,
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

/* @deleted: we no longer have the file, and the current one is another */
static void task_cloud_sync_resolve_conflict(
      task_cloud_sync_state_t *sync_state, bool deleted)
{
   struct cloud_file *server_file = &sync_state->server_manifest->list[sync_state->server_idx];

   if (sync_state->conflict_resolution == 1)
   {
      /* Keep local: upload local file to server */
      RARCH_LOG(CSPFX "Conflict on %s, keeping local.\n", CS_FILE_KEY(server_file));
      if (deleted)
         task_cloud_sync_delete_server_file(sync_state);
      else
         task_cloud_sync_upload_current_file(sync_state);
   }
   else if (sync_state->conflict_resolution == 2)
   {
      /* Keep server: download server file, or take its delete */
      RARCH_LOG(CSPFX "Conflict on %s, keeping server.\n", CS_FILE_KEY(server_file));
      if (!string_is_empty(CS_FILE_HASH(server_file)))
         task_cloud_sync_fetch_server_file(sync_state);
      else if (task_cloud_sync_delete_current_file(sync_state))
      {
         task_cloud_sync_add_to_updated_manifest(sync_state,
               CS_FILE_KEY(server_file), NULL, true);
         task_cloud_sync_add_to_updated_manifest(sync_state,
               CS_FILE_KEY(server_file), CS_FILE_HASH(server_file), false);
      }
   }
   else
   {
      /* Default: ignore the conflict, keep file out of local manifest */
      RARCH_WARN(CSPFX "Conflicting change of %s.\n", CS_FILE_KEY(server_file));
      task_cloud_sync_add_to_updated_manifest(sync_state, CS_FILE_KEY(server_file), CS_FILE_HASH(server_file), true);
      /* no need to mark need_manifest_uploaded, nothing changed */
      sync_state->conflicts = true;
   }
}

static void task_cloud_sync_upload_cb(void *user_data, const char *path, bool success, RFILE *file)
{
   task_cloud_sync_state_t *sync_state = (task_cloud_sync_state_t *)user_data;
   size_t                   idx;

   if (file)
      filestream_close(file);

   if (!sync_state)
      return;

   if (success)
   {
      /* need to update server manifest as well */
      if (cloud_manifest_search(sync_state->current_manifest, path, &idx))
      {
         struct cloud_file *current_file = &sync_state->current_manifest->list[idx];
         task_cloud_sync_add_to_updated_manifest(sync_state, path, CS_FILE_HASH(current_file), true);
         task_cloud_sync_add_to_updated_manifest(sync_state, path, CS_FILE_HASH(current_file), false);
         sync_state->need_manifest_uploaded = true;
      }
      RARCH_LOG(CSPFX "Uploading \"%s\" succeeded.\n", path);
      sync_state->uploads++;
   }
   else
   {
      task_cloud_sync_keep_records(sync_state, path);
      RARCH_WARN(CSPFX "Uploading \"%s\" failed.\n", path);
      sync_state->failures = true;
   }

   task_cloud_sync_waiting_dec(sync_state);
}

/**
 * task_cloud_sync_upload_current_file:
 * @sync_state 	: pointer to the current sync task
 *
 * Uploads the current file to the cloud. The current file is defined
 * as whatever file is indicated by the current manifest (that is, the
 * local, actually true manifest) combined with whatever the iteration
 * variable indicates (the one specific to the current manifest)
 */
static void task_cloud_sync_upload_current_file(task_cloud_sync_state_t *sync_state)
{
   struct cloud_file *item     = &sync_state->current_manifest->list[sync_state->current_idx];
   const char       *path     = CS_FILE_KEY(item);
   const char       *filename = item->path;
   RFILE            *file;
   size_t            idx;

   if (task_cloud_sync_should_ignore_file(path))
   {
      RARCH_LOG(CSPFX "Ignoring \"%s\", not uploading.\n", path);
      return;
   }

   file = filestream_open(filename,
         RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);
   if (file && !item->hash)
      item->hash = task_cloud_sync_md5_rfile(file);
   if (!file || !item->hash)
   {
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
   if (cloud_manifest_search(sync_state->server_manifest, path, &idx))
      task_cloud_sync_note_sent(sync_state, path,
            CS_FILE_HASH(&sync_state->server_manifest->list[idx]));

   filestream_seek(file, 0, SEEK_SET);
   task_cloud_sync_waiting_inc(sync_state);
   if (!cloud_sync_update(path, file, task_cloud_sync_upload_cb, sync_state))
   {
      task_cloud_sync_keep_records(sync_state, path);
      filestream_close(file);
      task_cloud_sync_waiting_dec(sync_state);
      sync_state->failures = true;
      RARCH_WARN(CSPFX "Uploading \"%s\" failed.\n", path);
   }
}

/* Returns false when the local file was left in place, in which case the
 * caller must not record the delete as sync'd, or when its backup's copy
 * records it once done. */
static bool task_cloud_sync_delete_current_file(task_cloud_sync_state_t *sync_state)
{
   enum save_backup_result made;
   char *owed                     = NULL;
   struct cloud_file *item        = &sync_state->current_manifest->list[sync_state->current_idx];
   struct cloud_file *server_file = &sync_state->server_manifest->list[sync_state->server_idx];

   if (task_cloud_sync_defer_live_savefile(sync_state, CS_FILE_KEY(item),
            item->path, CS_FILE_HASH(server_file)))
      return false;

   RARCH_WARN(CSPFX "Server has deleted \"%s\", so shall we.\n", CS_FILE_KEY(item));

   made = task_cloud_sync_backup_file(sync_state, item, SAVE_BACKUP_DELETED,
         &owed);
#if defined(TCS_MOVE_WORKER)
   if (made == SAVE_BACKUP_COPY_OWED)
   {
      bool queued = task_cloud_sync_move_push(sync_state, NULL,
            server_file, CS_FILE_KEY(server_file), item->path, owed,
            NULL, NULL);
      free(owed);
      if (queued)
         return false;
   }
#endif

   if (made != SAVE_BACKUP_MADE)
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
      task_cloud_sync_add_to_updated_manifest(sync_state, CS_FILE_KEY(current_file), CS_FILE_HASH(current_file), true);
      task_cloud_sync_add_to_updated_manifest(sync_state, CS_FILE_KEY(current_file), CS_FILE_HASH(current_file), false);
      /* No need to mark need_manifest_uploaded, nothing changed */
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

   if (server_changed && current_changed)
      task_cloud_sync_resolve_conflict(sync_state, false);
   else if (current_changed)
      task_cloud_sync_upload_current_file(sync_state);
   else if (!string_is_empty(CS_FILE_HASH(server_file)))
      task_cloud_sync_fetch_server_file(sync_state);
   else if (task_cloud_sync_delete_current_file(sync_state))
   {
      task_cloud_sync_add_to_updated_manifest(sync_state, CS_FILE_KEY(server_file), NULL, true);
      task_cloud_sync_add_to_updated_manifest(sync_state, CS_FILE_KEY(server_file), CS_FILE_HASH(server_file), false);
   }
}

static void task_cloud_sync_delete_cb(void *user_data, const char *path, bool success, RFILE *file)
{
   task_cloud_sync_state_t *sync_state = (task_cloud_sync_state_t *)user_data;

   if (!sync_state)
      return;

   if (!success)
   {
      task_cloud_sync_keep_records(sync_state, path);
      RARCH_WARN(CSPFX "Deleting \"%s\" failed.\n", path);
      sync_state->failures = true;
      task_cloud_sync_waiting_dec(sync_state);
      return;
   }

   RARCH_LOG(CSPFX "Deleting \"%s\" succeeded.\n", path);
   /* need to update server manifest. we don't set the hash as that indicates a
    * deleted file. need to update the local manifest to indicate we sync'd that
    * it is deleted */
   task_cloud_sync_add_to_updated_manifest(sync_state, path, NULL, true);
   task_cloud_sync_add_to_updated_manifest(sync_state, path, NULL, false);
   sync_state->need_manifest_uploaded = true;
   task_cloud_sync_waiting_dec(sync_state);
}

static void task_cloud_sync_delete_server_file(task_cloud_sync_state_t *sync_state)
{
   struct cloud_file *server_file = &sync_state->server_manifest->list[sync_state->server_idx];
   const char       *key = CS_FILE_KEY(server_file);

   if (task_cloud_sync_should_ignore_file(key))
   {
      RARCH_LOG(CSPFX "Ignoring \"%s\", instead of removing from server.\n", key);
      task_cloud_sync_keep_records(sync_state, key);
      return;
   }

   RARCH_LOG(CSPFX "Deleting \"%s\".\n", key);

   task_cloud_sync_waiting_inc(sync_state);
   if (!cloud_sync_free(key, task_cloud_sync_delete_cb, sync_state))
   {
      task_cloud_sync_keep_records(sync_state, key);
      /* we don't mark need_manifest_uploaded here, nothing has changed */
      sync_state->failures = true;
      task_cloud_sync_waiting_dec(sync_state);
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

/* Kept on the server and left out of the local manifest, so the next
 * sync fetches it back. */
static void task_cloud_sync_hold_delete(task_cloud_sync_state_t *sync_state)
{
   struct cloud_file *server_file = &sync_state->server_manifest->list[sync_state->server_idx];

   task_cloud_sync_add_to_updated_manifest(sync_state,
         CS_FILE_KEY(server_file), CS_FILE_HASH(server_file), true);
   sync_state->held_count++;
   task_cloud_sync_note_key(sync_state, &sync_state->held,
         CS_FILE_KEY(server_file), CS_FILE_HASH(server_file));
}

/* Whether @current_file differs from what the last sync left here
 * (@local_file). Unchanged, its record stays for the next sync. */
static bool task_cloud_sync_changed_here(task_cloud_sync_state_t *sync_state,
      struct cloud_file *current_file, struct cloud_file *local_file)
{
   const char *key = CS_FILE_KEY(current_file);

   if (!current_file->hash)
   {
      RFILE *file = filestream_open(current_file->path,
            RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);
      if (file)
      {
         current_file->hash = task_cloud_sync_md5_rfile(file);
         filestream_close(file);
      }
      if (!current_file->hash)
      {
         task_cloud_sync_keep_records(sync_state, key);
         RARCH_WARN(CSPFX "Could not hash \"%s\".\n", current_file->path);
         sync_state->failures = true;
         return false;
      }
   }
   if (!string_is_equal(CS_FILE_HASH(current_file), CS_FILE_HASH(local_file)))
      return true;
   RARCH_LOG(CSPFX "\"%s\" is not on the server and has not changed here, not uploading.\n", key);
   task_cloud_sync_add_to_updated_manifest(sync_state, key,
         CS_FILE_HASH(local_file), false);
   sync_state->unsent_count++;
   return false;
}

/* @key's file under @root into @s. False when it has none. */
static bool task_cloud_sync_root_path(
      const task_cloud_sync_state_t *sync_state, int root, const char *key,
      char *s, size_t len)
{
   const char *path = cloud_sync_manifest_key_path(key);

   if (root < 0 || !path)
      return false;
   fill_pathname_join_special(s,
         sync_state->dirlist[root].path,
         path, len);
   pathname_conform_slashes_to_os(s);
   return true;
}

/* A download of @key cut off before it was moved in, its local copy
 * maybe already in the backups: not a delete here. */
static bool task_cloud_sync_fetch_left(
      const task_cloud_sync_state_t *sync_state, int root, const char *key)
{
   char   local[PATH_MAX_LENGTH];
   size_t _len;
   if (!task_cloud_sync_root_path(sync_state, root, key,
            local, sizeof(local)))
      return false;
   _len = strlen(local);
   return    strlcpy(local + _len, CS_FETCHING_SUFFIX, sizeof(local) - _len)
               < sizeof(local) - _len
          && path_is_valid(local);
}

/* Whether @key's file is here after all. A save renames a state aside
 * and back, and the walk can land in between: the file is back by now,
 * still held (save_backups_held()), or in a writer's temp. */
static bool task_cloud_sync_still_here(
      const task_cloud_sync_state_t *sync_state, int root, const char *key)
{
   /* A state task's, the RAM state's, and for an ".auto" alone the
    * synchronous auto save's: "G.state.auto.tmp" is not slot 0's */
   static const char *const temps[] = { ".tmp", ".ram.tmp", ".auto.tmp" };
   char        local[PATH_MAX_LENGTH];
   size_t      _len;
   size_t      i, n;

   if (!task_cloud_sync_root_path(sync_state, root, key,
            local, sizeof(local)))
      return false;
   if (path_is_valid(local) || save_backups_held(local))
      return true;
   _len = strlen(local);
   n    = string_ends_with(local, ".auto") ? 3 : 2;
   for (i = 0; i < n; i++)
      if (     strlcpy(local + _len, temps[i], sizeof(local) - _len)
                  < sizeof(local) - _len
            && path_is_valid(local))
         return true;
   return false;
}

static void task_cloud_sync_held_notice(task_cloud_sync_state_t *sync_state)
{
   char msg[128];
   snprintf(msg, sizeof(msg), msg_hash_to_str(MSG_CLOUD_SYNC_DELETIONS_HELD),
         sync_state->held_count - sync_state->held_left);
   RARCH_WARN(CSPFX "%s\n", msg);
   runloop_msg_queue_push(msg, strlen(msg), 1, 180, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
}

static void task_cloud_sync_unsent_notice(task_cloud_sync_state_t *sync_state)
{
   char msg[192];
   snprintf(msg, sizeof(msg), msg_hash_to_str(MSG_CLOUD_SYNC_UNCHANGED_NOT_SENT),
         sync_state->unsent_count);
   RARCH_WARN(CSPFX "%s\n", msg);
   runloop_msg_queue_push(msg, strlen(msg), 1, 180, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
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
      if (sync_state->held_count > sync_state->held_left)
         task_cloud_sync_held_notice(sync_state);
      if (sync_state->unsent_count)
         task_cloud_sync_unsent_notice(sync_state);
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
         {
            /* not over a file the walk missed: a conflict next time */
            if (task_cloud_sync_still_here(sync_state,
                     task_cloud_sync_key_root(sync_state->dirlist,
                        CS_FILE_KEY(server_file)),
                     CS_FILE_KEY(server_file)))
               task_cloud_sync_carry_manifests_forward(sync_state,
                     CS_FILE_KEY(server_file), CS_FILE_HASH(server_file));
            else
               task_cloud_sync_fetch_server_file(sync_state);
         }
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
            int root = task_cloud_sync_key_root(sync_state->dirlist,
                  CS_FILE_KEY(server_file));
            if (string_is_empty(CS_FILE_HASH(local_file)))
            {
               /* previously saw the delete, now it's resurrected; not
                * over a file the walk missed: a conflict next time */
               if (task_cloud_sync_still_here(sync_state, root,
                        CS_FILE_KEY(server_file)))
                  task_cloud_sync_carry_manifests_forward(sync_state,
                        CS_FILE_KEY(server_file), CS_FILE_HASH(server_file));
               else
                  task_cloud_sync_fetch_server_file(sync_state);
            }
            else if (   string_is_equal(CS_FILE_HASH(server_file), CS_FILE_HASH(local_file))
                     || sync_state->conflict_resolution == 1)
            {
               /* server didn't change, or Keep Local keeps the
                * delete: delete from the server, not over a cut fetch */
               if (     task_cloud_sync_still_here(sync_state, root,
                           CS_FILE_KEY(server_file))
                     || task_cloud_sync_fetch_left(sync_state, root,
                           CS_FILE_KEY(server_file)))
                  task_cloud_sync_carry_manifests_forward(sync_state,
                        CS_FILE_KEY(server_file), CS_FILE_HASH(server_file));
               else if (task_cloud_sync_key_held(sync_state, root,
                        CS_FILE_KEY(server_file)))
                  task_cloud_sync_hold_delete(sync_state);
               else
                  task_cloud_sync_delete_server_file(sync_state);
            }
            else if (task_cloud_sync_fetch_left(sync_state, root,
                        CS_FILE_KEY(server_file)))
               /* not deleted: its fetch was cut off, finish it */
               task_cloud_sync_fetch_server_file(sync_state);
            else
            {
               /* the server changed and local deleted, that's a conflict;
                * unresolved, the local manifest keeps it too, so the
                * next sync meets it again */
               if (sync_state->conflict_resolution != 2)
                  task_cloud_sync_add_to_updated_manifest(sync_state,
                        CS_FILE_KEY(local_file), CS_FILE_HASH(local_file), false);
               task_cloud_sync_resolve_conflict(sync_state, true);
            }
         }
         else
         {
            /* already deleted, oh well */
            task_cloud_sync_add_to_updated_manifest(sync_state, CS_FILE_KEY(server_file), NULL, true);
            task_cloud_sync_add_to_updated_manifest(sync_state, CS_FILE_KEY(server_file), NULL, false);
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
       * as a missing file on the server. A copy unchanged since the last
       * sync may be older than the one the server lost: only Upload
       * Local sends it. */
      current_local_key_cmp = cloud_manifest_compare(current_file, local_file);
      if (current_local_key_cmp < 0)
      {
         task_cloud_sync_upload_current_file(sync_state);
         sync_state->current_idx++;
      }
      else if (current_local_key_cmp == 0)
      {
         if (     sync_state->conflict_resolution == 3
               || task_cloud_sync_changed_here(sync_state,
                     current_file, local_file))
            task_cloud_sync_upload_current_file(sync_state);
         sync_state->current_idx++;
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

      rjsonwriter_add_spaces(writer, 4);
      rjsonwriter_add_string(writer, "hash");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_add_string(writer, CS_FILE_HASH(item));
      rjsonwriter_raw(writer, "\n", 1);

      rjsonwriter_add_spaces(writer, 2);
      rjsonwriter_raw(writer, "}", 1);
   }

   rjsonwriter_raw(writer, "\n]\n", 3);

   /* rjsonwriter_free() performs the final flush, so its result is what
    * says whether the manifest was written completely.  Without it a
    * short write - a full disk, an I/O error - was reported as a
    * successful manifest, and the caller went on to upload it. */
   if (!rjsonwriter_free(writer))
   {
      RARCH_ERR(CSPFX "Failed to write \"%s\".\n", path);
      filestream_close(file);
      return NULL;
   }

   RARCH_LOG(CSPFX "Wrote \"%s\".\n", path);

   return file;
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
   /* both paths in one heap block: the task runs on small stacks */
   char  *manifest_path = (char*)malloc(2 * PATH_MAX_LENGTH);
   char  *tmp_path      = manifest_path + PATH_MAX_LENGTH;
   RFILE *file;

   if (!manifest_path)
   {
      sync_state->failures = true;
      return;
   }

   task_cloud_sync_manifest_filename(manifest_path, PATH_MAX_LENGTH, false,
         sync_state->dir_core_assets);

   /* Write the new manifest beside the old one and rename it into
    * place.  Written in place, a crash, full disk or power cut part
    * way through left an empty or truncated manifest.local, which the
    * next sync can only throw away (see
    * task_cloud_sync_read_local_manifest()).  With the rename, the old
    * manifest stays intact until the new one is complete, and keeping
    * the old one is the safe outcome described above. */
   if (strlcpy(tmp_path, manifest_path, PATH_MAX_LENGTH) >= PATH_MAX_LENGTH
         || strlcat(tmp_path, ".tmp", PATH_MAX_LENGTH) >= PATH_MAX_LENGTH)
   {
      RARCH_ERR(CSPFX "Local manifest path too long.\n");
      sync_state->failures = true;
      free(manifest_path);
      return;
   }

   if ((file = task_cloud_sync_write_updated_manifest(
               sync_state->updated_local_manifest, tmp_path)))
   {
      filestream_close(file);
      if (filestream_rename(tmp_path, manifest_path) == 0)
      {
         task_cloud_sync_write_roots(sync_state);
         free(manifest_path);
         return;
      }
      RARCH_ERR(CSPFX "Failed to replace \"%s\" with \"%s\".\n",
            manifest_path, tmp_path);
   }
   else
      RARCH_ERR(CSPFX "Failed to write local manifest to \"%s\".\n", tmp_path);

   filestream_delete(tmp_path);
   sync_state->failures = true;
   free(manifest_path);
}

static void task_cloud_sync_update_manifests(task_cloud_sync_state_t *sync_state)
{
   char   manifest_path[PATH_MAX_LENGTH];
   RFILE *file   = NULL;

   /* The diff is over and nothing is in flight: the manifests are
    * read from here on, so they take what was added to them. */
   task_cloud_sync_fold_manifest_adds(sync_state);

   if (sync_state->need_manifest_uploaded)
   {
      RARCH_LOG(CSPFX "Uploading updated manifest to server...\n");
      task_cloud_sync_manifest_filename(manifest_path, sizeof(manifest_path), true,
            sync_state->dir_core_assets);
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
      if (!cloud_sync_update(MANIFEST_FILENAME_SERVER, file, task_cloud_sync_update_manifest_cb, sync_state))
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

static void task_cloud_sync_end_handler(void *user_data, const char *path, bool success, RFILE *file)
{
   retro_task_t            *task       = (retro_task_t *)user_data;
   task_cloud_sync_state_t *sync_state = NULL;
   retro_time_t             end_time   = cpu_features_get_time_usec();

   if (!task)
      return;

   if ((sync_state = (task_cloud_sync_state_t *)task->state))
   {
      char title[128];
      if (sync_state->fatal_error)
      {
         strlcpy(title, sync_state->fatal_error, sizeof(title));
         task_set_error(task, strdup(sync_state->fatal_error));
      }
      else
      {
         size_t _len = strlcpy_lit(title, "Cloud Sync finished", sizeof(title));
         if (sync_state->failures || sync_state->conflicts)
            _len += strlcpy_lit(title + _len, " with ", sizeof(title) - _len);
         if (sync_state->failures)
            _len += strlcpy_lit(title + _len, "failures", sizeof(title) - _len);
         if (sync_state->failures && sync_state->conflicts)
            _len += strlcpy_lit(title + _len, " and ", sizeof(title) - _len);
         if (sync_state->conflicts)
            strlcpy_lit(title + _len, "conflicts", sizeof(title) - _len);
      }
      task_free_title(task);
      task_set_title(task, strdup(title));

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

   /* We can transfer more than one file at a time.  Both loads are
    * acquire: completion callbacks may transition `phase` and drop
    * `waiting` concurrently with this poll, and everything they
    * published beforehand is visible once the loads observe it. */
   if (task_cloud_sync_waiting_get(sync_state) >
         ((task_cloud_sync_phase_get(sync_state) == CLOUD_SYNC_PHASE_DIFF) ? 4 : 0))
   {
      /* Until a transfer or a copy is done; downloads left to hash keep
       * it going */
      if (!sync_state->fetched)
         task_queue_park(task, CS_PARK_USEC);
      return;
   }

   if (task_get_flags(task) & RETRO_TASK_FLG_FINISHED)
       goto task_finished;

   switch (task_cloud_sync_phase_get(sync_state))
   {
      case CLOUD_SYNC_PHASE_BEGIN:
         if (!task_cloud_sync_sweep_temps(sync_state, b))
            break;
         cloud_sync_wake_set(sync_state->ident);
         task_cloud_sync_waiting_set(sync_state, 1);
         if (!cloud_sync_begin(task_cloud_sync_begin_handler, task))
         {
            RARCH_WARN(CSPFX "Could not begin.\n");
            sync_state->failures = true;
            task_free_title(task);
            task_set_title(task, strdup("Cloud Sync failed"));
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
      case CLOUD_SYNC_PHASE_DIFF:
         {
            /* As many steps as the shared I/O window allows; a step
             * waits until its file is hashed, and no more than four
             * transfers are in flight. Each chunk and each step is one
             * unit of the window. */
            while (     task_cloud_sync_phase_get(sync_state) == CLOUD_SYNC_PHASE_DIFF
                     && task_cloud_sync_waiting_get(sync_state) <= 4
                     && task_cloud_sync_hash_current(sync_state, b)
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
#if defined(TCS_MOVE_WORKER)
   task_cloud_sync_moves_run(sync_state);
#endif
   task_cloud_sync_task_step(task, sync_state, &b);
   task_nbio_slice_close(&b);
}

/* Runs on the main thread before the state is released. A sync that
 * failed, or finished with failures or conflicts, reports its title -
 * the sync's own summary - as the error. */
/* A sync asked for while one ran, without a pusher waiting on it -
 * Sync Now, Resolve: Keep Local, Resolve: Keep Server, or a content
 * load's or close's sync: run once that one is through, with the
 * conflict resolution asked for last, a resolution winning over a
 * plain sync. -1: none. Turned away, the menu's choices did nothing
 * while an automatic sync ran. Frame thread only: every push and this
 * task's callback run there. */
static int tcs_followup_mode = -1;

/* Syncs set up that have not called back yet. A task finder cannot
 * answer this from inside another task's handler on the unthreaded
 * queue, where a content load runs. Frame thread only. */
static unsigned tcs_in_flight = 0;

/* task_cloud_sync_held(), known once read from the roots file or set by
 * a sync, and the server it counts on. Frame thread only. */
static unsigned tcs_held       = 0;
static bool     tcs_held_known = false;
static char     tcs_held_server[33];

static bool task_push_cloud_sync_with_mode(int conflict_resolution,
      retro_task_callback_t cb, void *cb_data);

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

   /* A sync that did not write its roots file leaves the last count */
   if (sync_state && sync_state->held_written)
   {
      tcs_held_known = true;
      if (     tcs_held != sync_state->held_count
            || !string_is_equal(tcs_held_server, sync_state->server_id))
      {
         tcs_held = sync_state->held_count;
         strlcpy(tcs_held_server, sync_state->server_id,
               sizeof(tcs_held_server));
#ifdef HAVE_MENU
         menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                      | MENU_ST_FLAG_PREVENT_POPULATE;
#endif
      }
   }

   if (tcs_in_flight)
      tcs_in_flight--;

   if (tcs_followup_mode >= 0)
   {
      int mode          = tcs_followup_mode;
      tcs_followup_mode = -1;
      task_push_cloud_sync_with_mode(mode, NULL, NULL);
   }

   /* Whatever the result: the content's saves load from what is here,
    * once no other sync can change it, the follow-up included. */
   if (!tcs_in_flight)
      runloop_save_load_release(SAVE_LOAD_HOLD_CLOUD_SYNC);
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

   if (sync_state->server_manifest)
      cloud_manifest_free(sync_state->server_manifest);
   if (sync_state->local_manifest)
      cloud_manifest_free(sync_state->local_manifest);
   if (sync_state->current_manifest)
      cloud_manifest_free(sync_state->current_manifest);
   if (sync_state->updated_server_manifest)
      cloud_manifest_free(sync_state->updated_server_manifest);
   if (sync_state->updated_local_manifest)
      cloud_manifest_free(sync_state->updated_local_manifest);
   if (sync_state->unread)
      cloud_manifest_free(sync_state->unread);
   free(sync_state->dirlist);
   string_list_free(sync_state->roots);
   string_list_free(sync_state->held);
   string_list_free(sync_state->held_dirs);
   string_list_free(sync_state->shadowed);
   string_list_free(sync_state->held_before);
   string_list_free(sync_state->unlisted);
   string_list_free(sync_state->unlisted_before);
   string_list_free(sync_state->emptied);
   string_list_free(sync_state->emptied_before);
   string_list_free(sync_state->sent);
   task_cloud_sync_walk_free(sync_state);
   if (sync_state->hash_cur.file)
      filestream_close(sync_state->hash_cur.file);
   task_cloud_sync_fetched_take(sync_state);
   while (sync_state->fetched)
   {
      task_cloud_sync_fetch_state_t *rec = sync_state->fetched;
      sync_state->fetched = rec->next;
      filestream_close(rec->file);
      task_cloud_sync_fetch_discard(rec);
      free(rec);
   }
#if defined(TCS_MOVE_WORKER)
   task_cloud_sync_moves_abandon(sync_state);
#endif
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
   tcs_in_flight++;
}

static bool task_cloud_sync_task_finder(retro_task_t *task, void *user_data)
{
   if (!task)
      return false;

   /* there can be only one; a finished one, waiting for its callback,
    * is no longer running and starts the follow-up from there */
   return     task->handler == task_cloud_sync_task_handler
          && !(task_get_flags(task) & RETRO_TASK_FLG_FINISHED);
}

#if defined(HAVE_SMBCLIENT) || defined(HAVE_NFSCLIENT)
/* @s into @md5 with its separators one way and none at either end,
 * as a driver joins it into its paths */
static void task_cloud_sync_id_path(MD5_CTX *md5, const char *s)
{
   size_t len;
   size_t i;
   while (*s == '/' || *s == '\\')
      s++;
   len = strlen(s);
   while (len && (s[len - 1] == '/' || s[len - 1] == '\\'))
      len--;
   for (i = 0; i < len; i++)
      MD5_Update(md5, (s[i] == '\\') ? "/" : s + i, 1);
   MD5_Update(md5, "", 1);
}
#endif

/* @url into @md5 as network/cloud_sync/webdav.c takes it: http:// when
 * it names no scheme, and no trailing slash */
static void task_cloud_sync_id_url(MD5_CTX *md5, const char *url)
{
   size_t len = strlen(url);
   if (!strstr(url, "://"))
      MD5_Update(md5, "http://", STRLEN_CONST("http://"));
   while (len && url[len - 1] == '/')
      len--;
   MD5_Update(md5, url, (unsigned long)len);
   MD5_Update(md5, "", 1);
}

/* The server and account the sync talks to, as its driver addresses
 * them, hashed into @s (33 bytes): another one's files are not what
 * the last sync left. A username names the account; passwords, keys
 * and tokens are left out, so a new key or a new sign-in is the same
 * server. Google Drive and iCloud keep no account id to tell another
 * account by: the driver alone. */
static void task_cloud_sync_server_id(char *s, const settings_t *settings)
{
   const char *drv = settings->arrays.cloud_sync_driver;
   MD5_CTX     md5;

   MD5_Init(&md5);
   MD5_Update(&md5, drv, (unsigned long)strlen(drv) + 1);
   if (string_is_equal(drv, "webdav"))
   {
      task_cloud_sync_id_url(&md5, settings->arrays.webdav_url);
      MD5_Update(&md5, settings->arrays.webdav_username,
            (unsigned long)strlen(settings->arrays.webdav_username) + 1);
   }
#ifdef HAVE_S3
   else if (string_is_equal(drv, "s3"))
      task_cloud_sync_id_url(&md5, settings->arrays.s3_url);
#endif
#ifdef HAVE_SMBCLIENT
   else if (string_is_equal(drv, "smb"))
   {
      task_cloud_sync_id_path(&md5, settings->arrays.smb_client_server_address);
      task_cloud_sync_id_path(&md5, settings->arrays.smb_client_share);
      task_cloud_sync_id_path(&md5, settings->arrays.smb_client_subdir);
      MD5_Update(&md5, settings->arrays.smb_client_username,
            (unsigned long)strlen(settings->arrays.smb_client_username) + 1);
   }
#endif
#ifdef HAVE_NFSCLIENT
   else if (string_is_equal(drv, "nfs"))
   {
      task_cloud_sync_id_path(&md5, settings->arrays.nfs_server);
      task_cloud_sync_id_path(&md5, settings->arrays.nfs_export);
      /* as network/cloud_sync/nfs.c picks it */
      task_cloud_sync_id_path(&md5,
            string_is_empty(settings->arrays.cloud_sync_nfs_subdir)
            ? settings->arrays.nfs_subdir
            : settings->arrays.cloud_sync_nfs_subdir);
   }
#endif
   task_cloud_sync_md5_hex(s, &md5);
}

/* Set while a main config save or state folder is missing (main thread) */
static bool tcs_paused = false;

void task_cloud_sync_set_paused(bool paused)
{
   tcs_paused = paused;
}

static bool task_push_cloud_sync_with_mode(int conflict_resolution,
      retro_task_callback_t cb, void *cb_data)
{
   char task_title[128];
   task_finder_data_t       find_data;
   task_cloud_sync_state_t *sync_state = NULL;
   retro_task_t            *task       = NULL;
   bool cloud_sync_enable              = config_get_ptr()->bools.cloud_sync_enable;

   if (!cloud_sync_enable)
      return false;

   if (tcs_paused)
   {
      RARCH_WARN(CSPFX "Paused: the save or state folder is missing.\n");
      return false;
   }

#if defined(HAVE_THREADS) && !defined(TCS_LOCK_FREE)
   if (!tcs_manifest_lock)
      tcs_manifest_lock = slock_new();
#endif

   find_data.func = task_cloud_sync_task_finder;
   if (task_queue_find(&find_data))
   {
      /* A pusher waiting on its own sync is told it was not run */
      if (cb)
      {
         RARCH_LOG(CSPFX "Already in progress.\n");
         return false;
      }
      if (conflict_resolution || tcs_followup_mode < 0)
         tcs_followup_mode = conflict_resolution;
      RARCH_LOG(CSPFX "In progress: another sync follows it.\n");
      return true;
   }

   sync_state = (task_cloud_sync_state_t *)calloc(1, sizeof(task_cloud_sync_state_t));
   if (!sync_state)
      return false;

   /* Keep this sync's settings across subsequent frames. */
   {
      settings_t *settings    = config_get_ptr();
      strlcpy(sync_state->dir_core_assets,
            settings->paths.directory_core_assets,
            sizeof(sync_state->dir_core_assets));
      task_cloud_sync_server_id(sync_state->server_id, settings);
      sync_state->dirlist     = task_cloud_sync_directory_map_new(settings);
   }
   cloud_sync_capture();
   if (!sync_state->dirlist)
   {
      free(sync_state);
      return false;
   }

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
   retro_atomic_int_init(&sync_state->phase, (int)CLOUD_SYNC_PHASE_BEGIN);

   task_cloud_sync_phase_set(sync_state, CLOUD_SYNC_PHASE_BEGIN);
   sync_state->start_time          = cpu_features_get_time_usec();
   sync_state->conflict_resolution = conflict_resolution;
   sync_state->cb                  = cb;
   sync_state->cb_data             = cb_data;

   strlcpy_lit(task_title, "Cloud Sync in progress", sizeof(task_title));

   task_cloud_sync_task_setup(task, sync_state, task_title);

   task_queue_push(task);
   return true;
}

bool task_cloud_sync_in_progress(void)
{
   return tcs_in_flight > 0;
}

unsigned task_cloud_sync_held(void)
{
   /* Before a sync of this process: as an earlier one left it */
   if (!tcs_held_known)
   {
      char                path[PATH_MAX_LENGTH];
      struct string_list *roots      = NULL;
      struct string_list *held       = NULL;
      struct string_list *unlisted   = NULL;
      bool                unreadable = false;
      tcs_held_known = true;
      if (     task_cloud_sync_read_roots(
                  config_get_ptr()->paths.directory_core_assets, &roots,
                  tcs_held_server, &held, &unlisted, NULL, NULL, &unreadable,
                  path, sizeof(path))
            && held)
         tcs_held = (unsigned)held->size;
      string_list_free(roots);
      string_list_free(held);
      string_list_free(unlisted);
   }
   /* Another server's: a sync drops them
    * (task_cloud_sync_read_local_manifest) */
   if (*tcs_held_server)
   {
      char server[33];
      task_cloud_sync_server_id(server, config_get_ptr());
      if (!string_is_equal(server, tcs_held_server))
         return 0;
   }
   return tcs_held;
}

bool task_push_cloud_sync(retro_task_callback_t cb, void *cb_data)
{
   return task_push_cloud_sync_with_mode(0, cb, cb_data);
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
   task_push_cloud_sync_with_mode(1, NULL, NULL);
}

void task_push_cloud_sync_resolve_keep_server(void)
{
   RARCH_LOG(CSPFX "Starting sync with conflict resolution: keep server.\n");
   task_push_cloud_sync_with_mode(2, NULL, NULL);
}

void task_push_cloud_sync_upload_all(void)
{
   RARCH_LOG(CSPFX "Starting sync uploading every file the server lost.\n");
   task_push_cloud_sync_with_mode(3, NULL, NULL);
}

void task_push_cloud_sync_delete_missing(void)
{
   RARCH_LOG(CSPFX "Starting sync deleting on the server every file missing here.\n");
   task_push_cloud_sync_with_mode(4, NULL, NULL);
}
