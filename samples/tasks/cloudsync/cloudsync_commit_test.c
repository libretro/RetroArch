/* The real cloud-sync task, queued with threaded tasks on and off.
 * Downloads arrive on another thread. Save ownership and file commits
 * must stay on the content thread. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <rthreads/rthreads.h>
#include <retro_timers.h>
#include <retro_atomic.h>
#include <queues/task_queue.h>

/* The sync's own allocations off the content thread */
static retro_atomic_int_t worker_allocs;
/* N: the sync's Nth allocation from here on fails, and 0 none */
static unsigned fail_alloc, fail_in_diff;
static bool alloc_fails(void)
{
   return fail_alloc && --fail_alloc == 0;
}
static void *test_malloc(size_t size)
{
   if (!task_is_on_main_thread())
      retro_atomic_inc_int(&worker_allocs);
   return alloc_fails() ? NULL : malloc(size);
}
static void *test_calloc(size_t n, size_t size)
{
   return alloc_fails() ? NULL : calloc(n, size);
}
static void *test_realloc(void *p, size_t size)
{
   return alloc_fails() ? NULL : realloc(p, size);
}
static char *test_strdup(const char *s)
{
   return alloc_fails() ? NULL : strdup(s);
}

/* Whether a rename into the backup directory fails as one across
 * volumes does, or out of a SAF tree on Android. */
static int across_volumes;
/* Whether a download cannot be moved into place */
static bool no_swap;
/* A share that does as it is asked and whose answer to that is lost, and
 * one that does not say what is there either */
static bool lost_answers, no_telling;
#include <streams/file_stream.h>
#include <file/file_path.h>
#include <string/stdstring.h>
/* A share that does not answer, by part of the paths on it: until it is
 * asked for a change, for which it is always waited, or for the next
 * @silent_for questions. It goes silent as the sync closes the file
 * @silent_after, once it has fetched one. From then on @unread_after cannot
 * be read. */
static const char *silent, *silent_part, *silent_after, *unread_after;
static unsigned silent_for;
/* One that moves the file, and from then on answers nothing and makes no
 * change, by part of the paths on it */
static const char *lost_rename;
static bool silent_to_all;
/* The part of the paths on a share */
static const char *on_share;
static bool unanswered(const char *path)
{
   if (!silent || !strstr(path, silent))
      return false;
   if (silent_for && !--silent_for)
      silent = NULL;
   return true;
}
static bool ask_for_change(const char *path)
{
   if (!unanswered(path))
      return true;
   if (silent_to_all)
      return false;
   silent = NULL;
   return true;
}
static bool test_is_valid(const char *path)
{
   return !unanswered(path) && path_is_valid(path);
}
static int64_t test_get_size(const char *path)
{
   return unanswered(path) ? -1 : path_get_size(path);
}
static bool test_get_mtime(const char *path, int64_t *mtime)
{
   return !unanswered(path) && path_get_mtime(path, mtime);
}
static bool test_is_share(const char *path)
{
   return on_share && strstr(path, on_share);
}
static int64_t test_read_file(const char *path, void **buf, int64_t *len)
{
   return unanswered(path) ? 0 : filestream_read_file(path, buf, len);
}
static int test_rename(const char *old_path, const char *new_path)
{
   if (!ask_for_change(old_path) || !ask_for_change(new_path))
      return -1;
   if (across_volumes && (strstr(new_path, "cloud_backups")
            || strstr(old_path, "cloud_backups")))
      return -1;
   if (no_swap && strstr(old_path, ".rafetching"))
      return -1;
   if (lost_rename && strstr(old_path, lost_rename))
   {
      silent        = lost_rename;
      lost_rename   = NULL;
      silent_to_all = true;
      filestream_rename(old_path, new_path);
      return -1;
   }
   return filestream_rename(old_path, new_path) != 0
      || (lost_answers && strstr(old_path, "save.srm")) ? -1 : 0;
}
static int test_delete(const char *path)
{
   if (!ask_for_change(path))
      return -1;
   return filestream_delete(path) != 0 || lost_answers ? -1 : 0;
}
static int test_presence(const char *path)
{
   return no_telling || unanswered(path) ? -1 : path_presence(path);
}

/* A directory that cannot be opened, a file that cannot be, and one that
 * fails as it is read. */
#include <retro_dirent.h>
static const char *no_dir, *no_file, *no_read;
/* One whose reads end early, without an error: after so many */
static int ends_after = -1;
static struct RDIR *test_opendir(const char *path, bool hidden)
{
   if (no_dir && strstr(path, no_dir))
      return NULL;
   return retro_opendir_include_hidden(path, hidden);
}
static RFILE *test_open(const char *path, unsigned mode, unsigned hints)
{
   if (mode == RETRO_VFS_FILE_ACCESS_READ && unanswered(path))
      return NULL;
   return no_file && strstr(path, no_file) ? NULL
      : filestream_open(path, mode, hints);
}
static bool unreadable(RFILE *f)
{
   const char *path = no_read ? filestream_get_path(f) : NULL;
   return path && strstr(path, no_read);
}
static int64_t test_view(RFILE *f, uint64_t len, const uint8_t **ptr)
{
   return unreadable(f) ? -1 : filestream_view(f, len, ptr);
}
static int64_t test_read(RFILE *f, void *s, int64_t len)
{
   if (ends_after >= 0 && !ends_after--)
      return 0;
   return unreadable(f) ? -1 : filestream_read(f, s, len);
}
/* A file that what is written to it does not fit, as its flush or only its
 * close finds */
static const char *no_flush, *no_close;
static unsigned fetches;
static int test_flush(RFILE *f)
{
   const char *path = filestream_get_path(f);
   return no_flush && path && strstr(path, no_flush) ? -1 : filestream_flush(f);
}
static int test_close(RFILE *f)
{
   const char *path = filestream_get_path(f);
   bool        fails = no_close && path && strstr(path, no_close);
   /* fetches is the main thread's: a worker closes files too */
   if (silent_after && fetches && path && string_ends_with(path, silent_after))
   {
      silent       = silent_part;
      silent_after = NULL;
      if (unread_after)
         no_read   = unread_after;
   }
   return filestream_close(f) != 0 || fails ? -1 : 0;
}

#include <compat/strl.h>
#include <compat/posix_string.h>
#undef strdup
#define malloc test_malloc
#define calloc test_calloc
#define realloc test_realloc
#define strdup test_strdup
#define retro_opendir_include_hidden test_opendir
#define filestream_open test_open
#define filestream_view test_view
#define filestream_read test_read
#define filestream_close test_close
#define filestream_flush test_flush
#define filestream_rename test_rename
#define filestream_delete test_delete
#define path_presence test_presence
#define filestream_read_file test_read_file
#define path_is_valid test_is_valid
#define path_get_size test_get_size
#define path_get_mtime test_get_mtime
#define path_presence_soon test_presence
#define path_is_share test_is_share
#ifndef HAVE_BSV_MOVIE
#define HAVE_BSV_MOVIE
#endif
/* For their settings */
#ifndef HAVE_S3
#define HAVE_S3
#endif
#ifndef HAVE_SMBCLIENT
#define HAVE_SMBCLIENT
#endif
#ifndef HAVE_NFSCLIENT
#define HAVE_NFSCLIENT
#endif
#include "../../../tasks/task_cloudsync.c"
#undef filestream_rename
#undef filestream_delete
#undef path_presence
#undef filestream_read_file
#undef path_is_valid
#undef path_get_size
#undef path_get_mtime
#undef path_presence_soon
#undef path_is_share
#undef malloc
#undef calloc
#undef realloc
#undef strdup
#undef retro_opendir_include_hidden
#undef filestream_open
#undef filestream_view
#undef filestream_read
#undef filestream_close
#undef filestream_flush
#define SAMPLE_FIXTURE_HOME
#include "../../sample_fixture.h"

static const char *directory = "cloudsync_commit_test_files";
static char local_path[128], fetching_path[160];
static retro_atomic_int_t off_main, ownership_checks;
static int live, retired, failures, expect_old, expect_failure, wait_checks;
static unsigned polls;
/* The downloads asked for and not yet answered */
static void *pending[8];
static unsigned pending_count;

#define CHECK(c) do { if (!(c)) { \
   fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

/* The last sync's title */
static char title[256];
const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   switch (msg)
   {
      case MSG_CLOUD_SYNC_FILES_MISSING:      return "gone: %s";
      case MSG_CLOUD_SYNC_FILES_MISSING_MORE: return "gone: %s +%u";
      default:                                return "";
   }
}
void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
/* How often a history was said to be without its server */
static unsigned serverless;
/* and what was said of a sync that was asked for and is not run */
static char not_run[160];
void RARCH_WARN(const char *fmt, ...)
{
   if (strstr(fmt, "did not record its server"))
      serverless++;
   if (strstr(fmt, "Not running"))
   {
      va_list ap;
      va_start(ap, fmt);
      vsnprintf(not_run, sizeof(not_run), fmt, ap);
      va_end(ap);
   }
}
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }
bool verbosity_is_enabled(void) { return false; }
/* NULL but for the lane that pushes real syncs */
static settings_t *pushed;
settings_t *config_get_ptr(void) { return pushed; }
/* The save directory, and whether the command line or an override set it */
static char *save_dir, *state_dir;
static bool save_dir_set, overridden;
char *dir_get_ptr(enum rarch_dir_type type)
{
   return type == RARCH_DIR_SAVEFILE ? save_dir
      : type == RARCH_DIR_SAVESTATE ? state_dir : NULL;
}
/* or is used while the drive of the one in the config is away */
static bool saves_away, states_away;
void config_dirs_away_get(bool *savefiles, bool *savestates)
{
   *savefiles  = saves_away;
   *savestates = states_away;
}
bool retroarch_override_setting_is_set(enum rarch_override_setting enum_idx,
      void *data)
{ (void)data; return save_dir_set && enum_idx == RARCH_OVERRIDE_SETTING_SAVE_PATH; }
/* RetroArch is closing */
static bool quitting;
uint32_t runloop_get_flags(void)
{
   return (overridden ? RUNLOOP_FLAG_OVERRIDES_ACTIVE : 0)
      | (quitting ? RUNLOOP_FLAG_SHUTDOWN_INITIATED : 0);
}
/* A save the running core has, besides */
static const char *live_path;
static const char *recorded_to;
bool movie_is_recorded_to(const char *path)
{
   return recorded_to && string_ends_with(path, recorded_to);
}
bool content_savefile_is_live(const char *path)
{
   retro_atomic_inc_int(&ownership_checks);
   if (!task_is_on_main_thread())
      retro_atomic_inc_int(&off_main);
   return (live && !strcmp(path, local_path))
      || (live_path && !strcmp(path, live_path));
}
void task_window_progress_cb(retro_task_t *task) { (void)task; }
/* Where "config" is, for the lane that syncs it */
static const char *config_dir;
size_t fill_pathname_application_special(char *s, size_t len,
      enum application_special_type type)
{ (void)type; return config_dir ? strlcpy(s, config_dir, len) : 0; }
/* The driver selected, and that and the address as a sync was queued */
static char selected[32], captured[32], captured_url[64];
void cloud_sync_find_driver(const char *drv, const char *prefix, bool verbose)
{ (void)prefix; (void)verbose; strlcpy(selected, drv, sizeof(selected)); }
void cloud_sync_capture(void)
{
   strlcpy(captured, selected, sizeof(captured));
   if (pushed)
      strlcpy(captured_url, pushed->arrays.webdav_url, sizeof(captured_url));
}
/* The syncs begun, and what the last was to do with a conflict */
static unsigned begins;
static int      begun_mode;
/* The answer to the next call to begin or to end waits for let_go() */
static bool     hold_begin, hold_end;
static cloud_sync_complete_handler_t held_cb;
static void    *held_ud;
static void let_go(void)
{
   cloud_sync_complete_handler_t cb = held_cb;
   held_cb = NULL;
   CHECK(cb != NULL);
   if (cb)
      cb(held_ud, NULL, true, NULL);
}
static bool answer_or_hold(bool *hold, cloud_sync_complete_handler_t cb, void *ud)
{
   if (!*hold)
      cb(ud, NULL, true, NULL);
   else
   {
      held_cb = cb;
      held_ud = ud;
      *hold   = false;
   }
   return true;
}
bool cloud_sync_begin(cloud_sync_complete_handler_t cb, void *ud)
{
   if (!pushed)
      return false;
   begins++;
   begun_mode = ((task_cloud_sync_state_t*)((retro_task_t*)ud)->state)->conflict_resolution;
   return answer_or_hold(&hold_begin, cb, ud);
}
bool cloud_sync_end(cloud_sync_complete_handler_t cb, void *ud)
{ return answer_or_hold(&hold_end, cb, ud); }
/* The server's manifest as the sync finds it before replacing it, JSON;
 * NULL: it does not answer */
static const char *manifest_again = "";
static unsigned manifest_reads, manifest_writes;
/* The next writes of it are refused, as when another device replaced it:
 * each time it becomes the next of these, the last one for good */
/* The downloads lying beside the saves when the manifest is written,
 * and the reads for a missing manifest that went there */
static unsigned beside_at_manifest, beside_reads;
static unsigned count_beside(void)
{
   char         path[160];
   struct RDIR *d;
   unsigned     n = 0;
   snprintf(path, sizeof(path), "%s/disk", directory);
   d = retro_opendir(path);
   while (d && retro_readdir(d))
      if (strstr(retro_dirent_get_name(d), ".rafetching"))
         n++;
   if (d)
      retro_closedir(d);
   return n;
}
static unsigned manifest_refusals;
static const char *manifest_then[4];
/* The version the server names for its manifest, and the one each write
 * of it was to replace */
static const char *manifest_tag;
static char manifest_asked[64];
static void asked_for(char *s, size_t len, const char *path,
      const cloud_sync_version_t *v)
{
   if (path)
   {
      strlcat(s, path, len);
      strlcat(s, "=", len);
   }
   strlcat(s, !v ? "?" : !v->known ? "any" : v->etag[0] ? v->etag : "none", len);
   strlcat(s, " ", len);
}
static void names(cloud_sync_version_t *v, const char *tag)
{
   v->known = tag != NULL;
   strlcpy(v->etag, tag ? tag : "", sizeof(v->etag));
}
bool cloud_sync_read(const char *path, const char *file,
      cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *ud)
{
  if (!strcmp(path, CLOUD_SYNC_SERVER_MANIFEST))
  {
     RFILE *f = NULL;
     manifest_reads++;
     names(version, manifest_again && *manifest_again ? manifest_tag : NULL);
     /* none there is known too */
     if (manifest_again && !*manifest_again)
        version->known = true;
     if (manifest_again && *manifest_again)
     {
        filestream_write_file(file, manifest_again, strlen(manifest_again));
        f = filestream_open(file, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
     }
     cb(ud, path, manifest_again != NULL, f);
     return true;
  }
  fetches++;
  if (pending_count == 8)
     return false;
  pending[pending_count++] = ud;
  return true; }
/* What the server is asked to store and delete, and how it answers */
enum { SERVER_AWAY = 0, SERVER_REFUSES, SERVER_OK };
static int server;
static char sent[256], deleted[256];
/* The journal as the last upload was asked for, where that is wanted */
static char noted[512];
static bool want_noted;
/* Called once the next upload was asked for */
static void (*on_upload)(void);
/* The version each upload of a save was to replace; the one the server
 * names for what it stored; and the save it refuses as not that version */
static char asked[256];
static const char *upload_tag, *refuse;
/* What is in its place from that refusal on, another device's */
struct stored;
static const struct stored *there, *there_then;
/* The MD5 its driver says a save was stored with, or none */
static const char *upload_md5;
/* How many deletes of it are refused */
static unsigned refusals;
/* The file each read said its caller has */
static char haves[256];
/* A sync that is short of memory: what it wrote is looked at instead */
static bool short_of_memory;
/* and one whose server manifest the next sync is to find */
static bool capture_manifest;
static void took_manifest(RFILE *file);
bool cloud_sync_update(const char *path, RFILE *file,
      cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *ud)
{
   if (server == SERVER_AWAY)
      return false;
   if (strcmp(path, CLOUD_SYNC_SERVER_MANIFEST))
   {
      if (want_noted)
      {
         char    journal[160];
         void   *buf = NULL;
         int64_t len = 0;
         snprintf(journal, sizeof(journal), "%s/" CS_JOURNAL_FILENAME, directory);
         CHECK(filestream_read_file(journal, &buf, &len));
         strlcpy(noted, buf ? (char*)buf : "", sizeof(noted));
         free(buf);
      }
      if (on_upload)
      {
         on_upload();
         on_upload = NULL;
      }
      strlcat(sent, path, sizeof(sent));
      strlcat(sent, " ", sizeof(sent));
      asked_for(asked, sizeof(asked), path, version);
      if (refuse && !strcmp(path, refuse))
      {
         if (there_then)
            there         = there_then;
         version->refused = true;
         cb(ud, path, false, file);
         return true;
      }
      names(version, server == SERVER_OK ? upload_tag : NULL);
      strlcpy(version->md5, upload_md5 && server == SERVER_OK ? upload_md5 : "", sizeof(version->md5));
   }
   else if (manifest_refusals)
   {
      unsigned i;
      manifest_refusals--;
      if (manifest_then[0])
         manifest_again = manifest_then[0];
      for (i = 0; i < 3 && manifest_then[i + 1]; i++)
         manifest_then[i] = manifest_then[i + 1];
      asked_for(manifest_asked, sizeof(manifest_asked), NULL, version);
      version->refused = true;
      cb(ud, path, false, file);
      return true;
   }
   else
   {
      asked_for(manifest_asked, sizeof(manifest_asked), NULL, version);
      manifest_writes++;
      if (short_of_memory || capture_manifest)
         took_manifest(file);
      beside_at_manifest = count_beside();
   }
   cb(ud, path, server == SERVER_OK, file);
   return true;
}
bool cloud_sync_free(const char *path, cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *ud)
{
   if (server == SERVER_AWAY)
      return false;
   strlcat(deleted, path, sizeof(deleted));
   strlcat(deleted, " ", sizeof(deleted));
   asked_for(asked, sizeof(asked), path, version);
   if (refuse && !strcmp(path, refuse) && refusals)
   {
      refusals--;
      version->refused = true;
      cb(ud, path, false, NULL);
      return true;
   }
   cb(ud, path, server == SERVER_OK, NULL);
   return true;
}
/* The server's list of its files, when it has one; "!" is a server that
 * fails to give it */
static const char *listing;
static unsigned lists;
/* asked for, and answered a few runs of the task later */
static cloud_sync_complete_handler_t list_cb;
static void *list_ud;
static char  list_file[256];
static unsigned list_wait;
/* Whether an upload finds what is in its place, and the setting it needs */
static bool finds, destructive;
bool cloud_sync_finds(void) { return finds; }
int cloud_sync_transfers(void) { return 5; }
bool cloud_sync_list(const char *file, cloud_sync_complete_handler_t cb, void *ud)
{
   if (!listing)
      return false;
   lists++;
   list_cb   = cb;
   list_ud   = ud;
   list_wait = 3;
   strlcpy(list_file, file, sizeof(list_file));
   return true;
}
static void answer_list(void)
{
   RFILE *f = NULL;
   cloud_sync_complete_handler_t cb = list_cb;
   if (!cb || --list_wait)
      return;
   list_cb = NULL;
   if (*listing && *listing != '!')
   {
      filestream_write_file(list_file, listing, strlen(listing));
      f = filestream_open(list_file, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   }
   cb(list_ud, NULL, *listing != '!', f);
}
void cloud_sync_poll(cloud_sync_poll_budget_t within, void *budget)
{ (void)within; (void)budget; polls++; }
void cloud_sync_wake_set(uint32_t ident) { (void)ident; }
static enum cloud_sync_server server_is;
enum cloud_sync_server cloud_sync_server_status(void) { return server_is; }
void task_nbio_slice_open(nbio_budget_t *b) { b->floor = 1; }
void task_nbio_slice_close(nbio_budget_t *b) { (void)b; }
bool task_nbio_slice_within_budget(void *ud, size_t avail, size_t len)
{ (void)ud; (void)avail; (void)len; return true; }

#define OLD_MD5 "149603e6c03516362a8da23f624db945" /* of "old" */

static void add(cloud_manifest_t *list, const char *path, const char *hash)
{
   size_t at = list->size;
   cloud_manifest_append(list, path, "saves/save.srm", NULL);
   list->list[at].hash = hash ? strdup(hash) : NULL;
}

static bool holds(const char *path, const char *text)
{
   char buf[16];
   RFILE *f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   int64_t n = f ? filestream_read(f, buf, sizeof(buf)) : -1;
   if (f)
      filestream_close(f);
   return n == (int64_t)strlen(text) && !memcmp(buf, text, strlen(text));
}

static void done(retro_task_t *task, void *data, void *ud, const char *error)
{
   task_cloud_sync_state_t *st = (task_cloud_sync_state_t*)task->state;
   size_t at;
   (void)data; (void)ud;
   CHECK(task_is_on_main_thread());
   CHECK((error != NULL) == expect_failure);
   task_cloud_sync_fold_manifest_adds(st);
   if (expect_old)
   {
      CHECK(cloud_manifest_search(st->updated_local_manifest, "saves/save.srm", &at));
      if (cloud_manifest_search(st->updated_local_manifest, "saves/save.srm", &at))
         CHECK(string_is_equal(CS_FILE_HASH(&st->updated_local_manifest->list[at]), OLD_MD5));
   }
   retired++;
}

static void complete_fetch(void *data)
{
   task_cloud_sync_fetch_state_t *fetch = (task_cloud_sync_fetch_state_t*)data;
   RFILE *f = filestream_open(fetching_path, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   CHECK(f != NULL);
   task_cloud_sync_fetch_cb(fetch, "saves/save.srm", true, f);
}

/* A save made after the diff looked: 1 over the one it saw, 2 where it saw
 * none */
static int save_since;

static void lane(bool threaded, bool deletion, bool owned, bool destructive)
{
   retro_task_t *task = task_init();
   task_cloud_sync_state_t *st = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
   unsigned i;
   char manifest[160], backup_dir[160];
   struct dir_listing *backups;
   struct tcs_root root = { "saves", NULL };
   retired = 0;
   live = 0;
   expect_old = owned || no_swap || save_since || no_telling;
   expect_failure = no_swap || silent || (save_since && !deletion) || no_telling;
   retro_atomic_store_relaxed_int(&off_main, 0);
   retro_atomic_store_relaxed_int(&ownership_checks, 0);
   CHECK(filestream_write_file(local_path, "old", 3));
   st->server_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->local_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->current_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->updated_server_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->updated_local_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->destructive = destructive;
   root.path = directory;
   st->dirlist = task_cloud_sync_copy_roots(&root, 1);
   strlcpy(st->dir_core_assets, directory, sizeof(st->dir_core_assets));
   add(st->server_manifest, NULL, deletion ? NULL : "new");
   add(st->local_manifest, NULL, OLD_MD5);
   add(st->current_manifest, local_path, OLD_MD5);
   st->start_date = (int64_t)time(NULL);
   if (save_since == 2)
   {
      /* None was there */
      cloud_manifest_free(st->current_manifest);
      st->current_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   }
   retro_atomic_int_init(&st->waiting, 0);
   retro_atomic_int_init(&st->phase, deletion ? CLOUD_SYNC_PHASE_DIFF : CLOUD_SYNC_PHASE_END);
   st->cb = done;
   task_cloud_sync_task_setup(task, st, "Cloud Sync");
   task_queue_init(threaded, NULL);
   if (!deletion)
   {
      sthread_t *worker;
      pending_count = 0;
      task_cloud_sync_fetch_server_file(st);
      CHECK(pending_count == 1);
      CHECK(holds(local_path, "old"));
      CHECK(filestream_write_file(fetching_path, "new", 3));
      retro_atomic_store_relaxed_int(&worker_allocs, 0);
      worker = sthread_create(complete_fetch, pending[0]);
      CHECK(worker != NULL);
      if (worker)
         sthread_join(worker);
      /* The download is handed over in the fetch's own state */
      CHECK(retro_atomic_load_relaxed_int(&worker_allocs) == 0);
      CHECK(holds(local_path, "old"));
   }
   /* A core takes the save after the transfer, before its commit. */
   live = owned;
   if (save_since)
   {
      CHECK(filestream_write_file(local_path, "own", 3));
      CHECK(path_set_mtime(local_path, st->start_date + (deletion ? 1 : 0)));
      if (deletion)
         retro_sleep(1100);
   }
   task_queue_push(task);
   for (i = 0; i < 2000 && !retired; i++)
   {
      task_queue_check();
      retro_sleep(1);
   }
   CHECK(retired == 1);
   CHECK(retro_atomic_load_relaxed_int(&off_main) == 0);
   CHECK(retro_atomic_load_relaxed_int(&ownership_checks) > 0);
   if (expect_old)
      CHECK(holds(local_path, save_since ? "own" : "old"));
   else if (!deletion)
      CHECK(holds(local_path, "new"));
   else
      CHECK(!path_is_valid(local_path));
   CHECK(!path_is_valid(fetching_path));
   snprintf(backup_dir, sizeof(backup_dir), "%s/cloud_backups/saves", directory);
   backups = dir_paths_new(backup_dir, NULL, false, false, true, true);
   if (!destructive && !expect_old)
   {
      CHECK(backups && backups->size == 1);
      if (backups && backups->size)
         CHECK(holds(backups->entries[0].name, "old"));
   }
   else
      CHECK(!backups || backups->size == 0);
   if (backups)
   {
      for (i = 0; i < backups->size; i++)
         filestream_delete(backups->entries[i].name);
      dir_listing_free(backups);
   }
   task_queue_deinit();
   filestream_delete(local_path);
   snprintf(manifest, sizeof(manifest), "%s/manifest.local", directory);
   filestream_delete(manifest);
}

/* The transfer the sync waits for lands at the third check. */
static bool sync_pending(void *data)
{
   if (++wait_checks == 3)
      task_cloud_sync_waiting_set((task_cloud_sync_state_t*)data, 0);
   return !retired;
}

/* --cloudsync: task_queue_wait() has to outlast the sync's own wait
 * for a transfer. */
static void wait_lane(bool threaded)
{
   retro_task_t *task = task_init();
   task_cloud_sync_state_t *st = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
   retired = wait_checks = expect_old = expect_failure = 0;
   retro_atomic_int_init(&st->waiting, 1);
   retro_atomic_int_init(&st->phase, CLOUD_SYNC_PHASE_END);
   st->cb = done;
   task_cloud_sync_task_setup(task, st, "Cloud Sync");
   task_queue_init(threaded, NULL);
   task_queue_push(task);
   task_queue_wait(sync_pending, st);
   CHECK(retired == 1);
   task_queue_deinit();
}

/* Threaded: a sync waiting on a transfer is parked, not run at every
 * check, until the transfer's end wakes it. */
static void park_lane(void)
{
   retro_task_t *task = task_init();
   task_cloud_sync_state_t *st = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
   unsigned i;
   retired = expect_old = expect_failure = 0;
   retro_atomic_int_init(&st->waiting, 1);
   retro_atomic_int_init(&st->phase, CLOUD_SYNC_PHASE_END);
   st->cb = done;
   task_cloud_sync_task_setup(task, st, "Cloud Sync");
   task_queue_init(true, NULL);
   task_queue_push(task);
   polls = 0;
   for (i = 0; i < 10; i++)
      task_queue_check();
   CHECK(polls == 1);
   task_cloud_sync_waiting_set(st, 0);
   for (i = 0; i < 100 && !retired; i++)
      task_queue_check();
   CHECK(retired == 1);
   task_queue_deinit();
}

/* ---- whole diffs: what is on disk against the two manifests ---- */

struct entry { const char *key, *hash, *version, *was; };

static struct entry want_server[24], want_local[24];
static bool want_failure;

/* What such a sync wrote */
static cloud_manifest_t *wrote_server, *wrote_local;
static unsigned fail_left;

static void check_manifest(const char *name, cloud_manifest_t *m,
      const struct entry *want)
{
   size_t i, n;
   for (n = 0; want[n].key; n++);
   cloud_manifest_sort(m);
   if (m->size != n)
   {
      fprintf(stderr, "FAIL %s: %u entries, not %u\n", name,
            (unsigned)m->size, (unsigned)n);
      failures++;
   }
   for (i = 0; i < m->size; i++)
      if (i >= n || strcmp(m->list[i].key, want[i].key)
            || strcmp(m->list[i].hash ? m->list[i].hash : "", want[i].hash)
            || strcmp(m->list[i].version ? m->list[i].version : "",
               want[i].version ? want[i].version : "")
            || (want[i].was && strcmp(m->list[i].was ? m->list[i].was : "", want[i].was)))
      {
         fprintf(stderr, "FAIL %s: has %s \"%s\" version %s was %s\n", name, m->list[i].key,
               m->list[i].hash ? m->list[i].hash : "",
               m->list[i].version ? m->list[i].version : "",
               m->list[i].was ? m->list[i].was : "(none)");
         failures++;
      }
}

static void took_manifest(RFILE *file)
{
   unsigned left = fail_alloc;
   fail_alloc    = 0;
   cloud_manifest_free(wrote_server);
   filestream_seek(file, 0, SEEK_SET);
   wrote_server  = task_cloud_sync_create_manifest(file, NULL);
   fail_alloc    = left;
}

/* Where a second root is, "thumbnails", which no run has elsewhere */
static const char *thumbs;
/* What it sends, deletes and fetches is all that is looked at */
static bool        effects_only;

static void diff_done(retro_task_t *task, void *data, void *ud, const char *error)
{
   task_cloud_sync_state_t *st = (task_cloud_sync_state_t*)task->state;
   (void)data;
   if (short_of_memory)
   {
      char   path[160];
      RFILE *f;
      fail_left  = fail_alloc;
      fail_alloc = 0;
      snprintf(path, sizeof(path), "%s/manifest.local", directory);
      if ((f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      {
         wrote_local = task_cloud_sync_create_manifest(f, NULL);
         filestream_close(f);
      }
      retired++;
      return;
   }
   if (!effects_only)
      CHECK((error != NULL) == want_failure);
   strlcpy(title, task->title ? task->title : "", sizeof(title));
   task_cloud_sync_fold_manifest_adds(st);
   if (st->updated_server_manifest && !effects_only)
   {
      task_cloud_sync_forget_root(st->updated_local_manifest, CS_RECORD, NULL);
      check_manifest((const char*)ud, st->updated_server_manifest, want_server);
      check_manifest((const char*)ud, st->updated_local_manifest, want_local);
   }
   retired++;
}

static cloud_manifest_t *manifest_of(const struct entry *e)
{
   cloud_manifest_t *m = (cloud_manifest_t*)calloc(1, sizeof(*m));
   for (; e->key; e++)
   {
      cloud_manifest_append_version(m, e->key, *e->hash ? e->hash : NULL, e->version);
      if (e->was)
         m->list[m->size - 1].was = strdup(e->was);
   }
   cloud_manifest_sort(m);
   return m;
}

/* MD5 of "one" and "two", which the files hold */
#define ONE "f97c5d29941bfb1b2fdab0874906ab82"
#define TWO "b8a9f715dbb64fd5c56e7783c6820a61"
#define NEW "22af645d1859cb5ca6da0c484f1f37ea"
/* and of nothing */
#define NONE "d41d8cd98f00b204e9800998ecf8427e"
#define OLD "00000000000000000000000000000000"

/* The files of a server that has lost its manifest: set, @on_server is
 * not used. A NULL text is a server that does not answer. */
/* @same: not sent to a reader that has it, which is told so */
/* @md5: what the driver says the file's is, having taken it as it came */
struct stored { const char *key, *text, *tag; bool same; const char *md5; };
static const struct stored *unlisted;
/* The same for a server with a manifest. What one that refused an upload
 * has in the file's place is @there. */
static const struct stored *served;
static bool resume_wrong;

/* a.srm is written to while its download is on the way */
static bool own_since;
static void put(const char *name, const char *text);

static void answer(task_cloud_sync_fetch_state_t *fetch)
{
   const char          *key  = CS_FILE_KEY(fetch->server_file);
   const struct stored *f    = fetch->upload ? there : unlisted ? unlisted : served;
   RFILE               *file = NULL;

   if (fetch->find && fetch->local)
      beside_reads++;
   strlcat(haves, key, sizeof(haves));
   strlcat(haves, "=", sizeof(haves));
   strlcat(haves, fetch->version.have, sizeof(haves));
   strlcat(haves, " ", sizeof(haves));
   while (f && f->key && strcmp(f->key, key))
      f++;
   if (f && f->key && f->same && fetch->version.have[0])
   {
      names(&fetch->version, f->tag);
      fetch->version.same = true;
      task_cloud_sync_fetch_cb(fetch, key, true, NULL);
      return;
   }
   if (!f || (f->key && !f->text))
   {
      task_cloud_sync_fetch_cb(fetch, key, false, NULL);
      return;
   }
   if (f->key)
   {
      const char *text = f->text;
      if (resume_wrong && fetch->version.keep)
      {
         resume_wrong = false;
         fetch->version.resumed = true;
         text = "bad";
      }
      if (own_since)
         put("a.srm", "own");
      CHECK(filestream_write_file(fetch->fetching, text, strlen(text)));
      file = filestream_open(fetch->fetching, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
      names(&fetch->version, f->tag);
      if (f->md5)
         strlcpy(fetch->version.md5, f->md5, sizeof(fetch->version.md5));
   }
   task_cloud_sync_fetch_cb(fetch, key, true, file);
}

/* What a sync that was cut off had sent */
static const struct entry *journaled;
/* Which directory is synced, and whether the local manifest is the one
 * the last sync wrote */
static const char *synced = "disk";
/* and which as "states", if any is */
static const char *states_in;
static bool        wrote;
static const char *server_id = "";

/* Syncs the files under directory/disk as "saves" */
/* What the local manifest says of every file's size and date */
static int64_t known_bytes, known_mtime;

/* Threads: 1 with what the worker hashed, 2 with files written since */
static int hashed_ahead;
/* When the last sync was */
static int64_t synced_at;
/* and when this one is, from now */
static int     begins_in;

static void diff(const char *name, const struct entry *on_server,
      const struct entry *on_local, int resolution)
{
   unsigned i;
   char root_path[640], states_path[160], manifest[640];
   static settings_t settings;
   retro_task_t *task      = task_init();
   task_cloud_sync_state_t *st = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
   snprintf(root_path, sizeof(root_path), "%s/%s", directory, synced);
   save_dir                = root_path;
   snprintf(states_path, sizeof(states_path), "%s/%s", directory,
         states_in ? states_in : "");
   state_dir               = states_path;
   settings.bools.cloud_sync_sync_save_files = true;
   settings.bools.cloud_sync_sync_save_states = states_in != NULL;
   settings.bools.cloud_sync_sync_configs    = config_dir != NULL;
   settings.bools.cloud_sync_sync_thumbs     = thumbs != NULL;
   snprintf(settings.paths.directory_thumbnails, sizeof(settings.paths.directory_thumbnails),
         "%s/%s", directory, thumbs ? thumbs : "");
   st->dirlist             = task_cloud_sync_directory_map_new(&settings);
   st->server_unlisted     = unlisted != NULL;
   if (!unlisted)
      st->server_manifest  = manifest_of(on_server);
   if (on_local)
   {
      st->local_manifest = manifest_of(on_local);
      for (i = 0; known_mtime && i < st->local_manifest->size; i++)
      {
         st->local_manifest->list[i].bytes = known_bytes;
         st->local_manifest->list[i].mtime = known_mtime;
      }
   }
   if (journaled)
   {
      st->journal          = manifest_of(journaled);
      st->journal_was      = st->journal->size;
   }
   st->conflict_resolution = resolution;
   /* The files were just written: with a worker, long before the sync, so
    * that what it hashed is used, or since it began */
   st->start_date          = (int64_t)time(NULL)
      + (hashed_ahead == 1 ? 60 : hashed_ahead == 2 ? -60 : 0) + begins_in;
   st->destructive         = destructive;
   st->local_date          = synced_at;
   strlcpy(st->dir_core_assets, directory, sizeof(st->dir_core_assets));
   strlcpy(st->server_id, server_id, sizeof(st->server_id));
   retro_atomic_int_init(&st->waiting, 0);
   retro_atomic_int_init(&st->phase, on_local
         ? CLOUD_SYNC_PHASE_BUILD_CURRENT_MANIFEST
         : CLOUD_SYNC_PHASE_READ_LOCAL_MANIFEST);
   st->cb                  = diff_done;
   st->cb_data             = (void*)name;
   retired                 = 0;
   live                    = 0;
   pending_count           = 0;
   fetches                 = 0;
   manifest_reads          = manifest_writes = 0;
   *sent = *deleted        = '\0';
   *asked = *manifest_asked = *haves = '\0';
   lists                   = 0;
   beside_at_manifest      = beside_reads = 0;
   task_cloud_sync_task_setup(task, st, "Cloud Sync");
   task_queue_init(hashed_ahead != 0, NULL);
   task_queue_push(task);
   fail_alloc              = fail_in_diff;
   for (i = 0; i < 2000 && !retired; i++)
   {
      task_queue_check();
      if (hashed_ahead)
         retro_sleep(1);
      answer_list();
      while (pending_count)
         answer((task_cloud_sync_fetch_state_t*)pending[--pending_count]);
   }
   CHECK(retired == 1);
   task_queue_deinit();
   snprintf(manifest, sizeof(manifest), "%s/manifest.local", directory);
   if (!wrote)
      filestream_delete(manifest);
   snprintf(manifest, sizeof(manifest), "%s/%s", directory, CLOUD_SYNC_SERVER_MANIFEST);
   filestream_delete(manifest);
}

static void put(const char *name, const char *text)
{
   char path[640], dir[640];
   snprintf(path, sizeof(path), "%s/%s/%s", directory, synced, name);
   fill_pathname_basedir(dir, path, sizeof(dir));
   path_mkdir(dir);
   if (text)
      CHECK(filestream_write_file(path, text, 3));
   else
      filestream_delete(path);
}

#define WANT(srv, loc, fails) do { \
   memset(want_server, 0, sizeof(want_server)); \
   memset(want_local, 0, sizeof(want_local)); \
   memcpy(want_server, srv, sizeof(srv)); \
   memcpy(want_local, loc, sizeof(loc)); \
   want_failure = fails; } while (0)

static void diff_lanes(void)
{
   static const struct entry both[] = {
      { "saves/a.srm", ONE }, { "saves/sub/b.srm", TWO }, { NULL, NULL } };
   static const struct entry a_new[] = {
      { "saves/a.srm", OLD }, { "saves/sub/b.srm", TWO }, { NULL, NULL } };
   static const struct entry with_long[] = {
      { "saves/a.srm1", OLD }, { "saves/sub/b.srm", TWO }, { NULL, NULL } };
   static const struct entry b_only[] = {
      { "saves/sub/b.srm", TWO }, { NULL, NULL } };
   static const struct entry b_gone[] = {
      { "saves/a.srm", ONE }, { "saves/sub/b.srm", "" }, { NULL, NULL } };
   static const struct entry b_old[] = {
      { "saves/a.srm", ONE }, { "saves/sub/b.srm", OLD }, { NULL, NULL } };
   int s;

   put("a.srm", "one");
   put("sub/b.srm", "two");
   server = SERVER_OK;

   WANT(both, both, false);
   diff("in step", both, both, 0);
   CHECK(!*sent && !*deleted);

   /* A directory that cannot be read has not lost its files */
   no_dir = "sub";
   WANT(both, both, true);
   diff("unread directory", both, both, 0);
   CHECK(!*sent && !*deleted);
   no_dir = NULL;

   /* A file that cannot be read is left as it is on both sides, and not
    * sent, nor recorded as deleted */
   for (s = 0; s < 2; s++)
   {
      no_file = s ? NULL : "a.srm";
      no_read = s ? "a.srm" : NULL;
      WANT(both, both, true);
      diff("unread file", both, both, 0);
      CHECK(!*sent && !*deleted);
      WANT(b_only, both, true);
      diff("unread file the server lacks", b_only, both, 0);
      CHECK(!*sent && !*deleted);
   }
   no_file = no_read = NULL;

   /* An upload or a delete that fails leaves the server's entry */
   for (server = SERVER_AWAY; server <= SERVER_REFUSES; server++)
   {
      WANT(a_new, a_new, true);
      diff("failed upload", a_new, a_new, 0);
      put("sub/b.srm", NULL);
      WANT(both, both, true);
      diff("failed delete", both, both, 0);
      put("sub/b.srm", "two");
   }
   server = SERVER_OK;

   /* A failed download of a file we have is one to download again */
   WANT(a_new, both, true);
   diff("failed download", a_new, both, 0);
   CHECK(!*sent && !*deleted);

   /* A longer name is another file's */
   put("a.srm1", "one");
   no_file = "a.srm";
   {
      static const struct entry want[] = { { "saves/a.srm", OLD },
         { "saves/a.srm1", OLD }, { "saves/sub/b.srm", TWO }, { NULL, NULL } };
      WANT(want, with_long, true);
      diff("longer name", want, with_long, 0);
   }
   no_file = NULL;
   put("a.srm1", NULL);

   /* Changed on the server and deleted here, the choice being ours: the
    * server's goes, and nothing else does or is sent */
   put("sub/b.srm", NULL);
   WANT(b_gone, b_gone, false);
   diff("keep local, deleted", b_old, both, 1);
   CHECK(!*sent && !strcmp(deleted, "saves/sub/b.srm "));
   put("a.srm", NULL);
   put("sub/b.srm", "two");
   {
      static const struct entry want[] = {
         { "saves/a.srm", "" }, { "saves/sub/b.srm", TWO }, { NULL, NULL } };
      WANT(want, want, false);
      diff("keep local, deleted, another next", a_new, both, 1);
      CHECK(!*sent && !strcmp(deleted, "saves/a.srm "));
   }
   put("sub/b.srm", NULL);
}

/* Two devices that sent the same save at the same time, to a server that
 * took both: the one whose file was replaced has to find out */
static void lineage_lanes(void)
{
   static const struct { const char *mine, *hash, *theirs; bool skipped; } t[] = {
      /* in the same place */
      { "5 aaaaaaaa", ONE, "5 aaaaaaaa bbbbbbbb", true },
      { "1 -",        ONE, "1 -",                 true },
      /* after it, and after another in its place */
      { "5 aaaaaaaa", ONE, "6 f97c5d29 aaaaaaaa", false },
      { "5 aaaaaaaa", ONE, "7 11111111 f97c5d29 aaaaaaaa", false },
      { "5 aaaaaaaa", ONE, "6 22222222 aaaaaaaa", true },
      { "5 aaaaaaaa", ONE, "7 11111111 22222222 aaaaaaaa -", true },
      { "5 -",        ONE, "7 - 22222222 - 33333333", true },
      { "5 -",        ONE, "7 - f97c5d29 - 33333333", false },
      /* all there was since there was none */
      { "9 aaaaaaaa", ONE, "1 -", true },
      { "9 aaaaaaaa", ONE, "3 22222222 11111111 -", true },
      { "9 aaaaaaaa", ONE, "3 22222222 f97c5d29 -", false },
      { "9 aaaaaaaa", ONE, "4 22222222 11111111 -", false },
      { "9 aaaaaaaa", ONE, "2 22222222 ?", false },
      { "1 ?", ONE, "2 22222222 ?", true },
      { "9 aaaaaaaa", ONE, "2 - 11111111", false },
      /* another count, begun after a build that keeps none */
      { "5 aaaaaaaa", ONE, "5 bbbbbbbb", false },
      { "5 aaaaaaaa", ONE, "1 aaaaaaaa", false },
      { "1 aaaaaaaa", ONE, "2 22222222 bbbbbbbb", false },
      /* too long ago to tell */
      { "1 a", ONE, "8 h g f e d c b a", true },
      { "1 a", ONE, "9 i h g f e d c b", false },
      { "1 a", ONE, "3 b", false },
      /* nothing kept, or nothing sensible */
      { NULL, ONE, "5 aaaaaaaa", false }, { "5 aaaaaaaa", ONE, NULL, false },
      { "", ONE, "", false },             { "0 a", ONE, "0 a", false },
      { "5", ONE, "5", false },           { "5 ", ONE, "5 ", false },
      { "5a", ONE, "5a", false },         { "-5 a", ONE, "-5 a", false },
      { "99999999999999999999 a", ONE, "99999999999999999999 a", false } };
   static const struct { const char *was, *old, *hash, *then; } u[] = {
      { NULL, NULL, ONE, "1 -" },         { NULL, "", ONE, "1 ?" },
      { NULL, OLD, ONE, "1 00000000" },   { "3 aa bb", OLD, ONE, "4 00000000 aa bb" },
      { "3 aa bb", OLD, "", "4 00000000 aa bb" }, { "3 aa bb", "", ONE, "4 - aa bb" },
      { "3 aa bb", ONE, ONE, "3 aa bb" }, { NULL, ONE, ONE, "" },
      { "8 h g f e d c b a", OLD, ONE, "9 00000000 h g f e d c b" },
      { "999999999 a", OLD, ONE, "1 00000000" },
      { "3 aa  bb", OLD, ONE, "4 00000000 aa" },
      { "3 aa bbbbbbbbb", OLD, ONE, "4 00000000 aa" },
      { "x", "\"<> ", ONE, "1 -" },       { "x", "ab cd", ONE, "1 ab" } };
   static const struct { const char *mine, *was, *hash; bool undone; } b[] = {
      { "5 00000000", "4 a b", OLD, true },  { "5 -", "4 a b", "", true },
      { "1 00000000", NULL, OLD, true },     { "1 -", NULL, "", false }, { "1 ?", NULL, "", false },
      { "5 00000000", NULL, OLD, false },    { "5 00000000", "4 a b", ONE, false },
      { "5 00000000", "6 a 00000000", OLD, false }, { "5 00000000", "3 a", OLD, false },
      { "5 00000000", "5 a", OLD, false },   { "5 0000", "4 a b", OLD, false },
      { NULL, "4 a b", OLD, false },         { NULL, NULL, OLD, false },
      { "0 00000000", NULL, OLD, false } };
   static const struct entry from[]    = { { "saves/a.srm", ONE, NULL, "" }, { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry lost_s[]  = { { "saves/a.srm", OLD, NULL, "3 cccccccc" }, { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry lost_l[]  = { { "saves/a.srm", ONE, NULL, "4 00000000" }, { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry mine[]    = { { "saves/a.srm", ONE, NULL, "5 aaaaaaaa" }, { NULL, NULL } };
   static const struct entry other[]   = { { "saves/a.srm", NEW, NULL, "5 aaaaaaaa bbbbbbbb" }, { NULL, NULL } };
   static const struct entry removed[] = { { "saves/a.srm", "", NULL, "5 aaaaaaaa bbbbbbbb" }, { NULL, NULL } };
   static const struct entry after[]   = { { "saves/a.srm", NEW, "\"n\"", "6 f97c5d29 aaaaaaaa" }, { NULL, NULL } };
   static const struct entry fetched[] = { { "saves/a.srm", NEW, NULL, "" }, { NULL, NULL } };
   static const struct entry was[]     = { { "saves/a.srm", OLD, NULL, "3 cccccccc" }, { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry sent_s[]  = { { "saves/a.srm", ONE, NULL, "4 00000000 cccccccc" }, { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry sent_l[]  = { { "saves/a.srm", ONE, NULL, "4 00000000" }, { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry gone_s[]  = { { "saves/a.srm", "", NULL, "4 00000000 cccccccc" }, { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry gone_l[]  = { { "saves/a.srm", "", NULL, "" }, { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry none[]    = { { NULL, NULL } };
   static const struct stored newer[]  = { { "saves/a.srm", "new", "\"n\"" }, { NULL } };
   char     file[160];
   unsigned i;

   snprintf(file, sizeof(file), "%s/disk/a.srm", directory);

   for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
      if (cloud_manifest_skipped(t[i].mine, t[i].hash, t[i].theirs) != t[i].skipped)
      {
         fprintf(stderr, "FAIL lineage %u\n", i);
         failures++;
      }
   for (i = 0; i < sizeof(b) / sizeof(b[0]); i++)
   {
      struct cloud_file row;
      memset(&row, 0, sizeof(row));
      row.was  = (char*)b[i].was;
      row.hash = (char*)b[i].hash;
      if (cloud_manifest_undone(b[i].mine, &row) != b[i].undone)
      {
         fprintf(stderr, "FAIL undone %u\n", i);
         failures++;
      }
   }
   for (i = 0; i < sizeof(u) / sizeof(u[0]); i++)
   {
      char              s[CLOUD_MANIFEST_WAS_SIZE];
      struct cloud_file row;
      memset(&row, 0, sizeof(row));
      row.was  = (char*)u[i].was;
      row.hash = (char*)u[i].old;
      cloud_manifest_succeed(s, i ? &row : NULL, u[i].hash);
      if (strcmp(s, u[i].then))
      {
         fprintf(stderr, "FAIL successor %u: %s\n", i, s);
         failures++;
      }
   }

   server = SERVER_OK;
   put("a.srm", "one");
   WANT(other, none, true);
   diff("skipped", other, mine, 0);
   CHECK(!*sent && !*deleted && !fetches && holds(file, "one"));
   WANT(removed, none, true);
   diff("skipped by a delete", removed, mine, 0);
   CHECK(!*sent && !*deleted && !fetches && holds(file, "one"));
   served = newer;
   WANT(after, fetched, false);
   diff("replaced", after, mine, 0);
   CHECK(!*sent && holds(file, "new"));
   served = NULL;
   put("a.srm", "one");
   put("b.srm", "two");
   WANT(sent_s, sent_l, false);
   diff("sent", was, was, 0);
   CHECK(!strcmp(sent, "saves/a.srm "));
   /* Sent by a sync that was cut off once the server's manifest said so */
   journaled = sent_l;
   WANT(sent_s, sent_l, false);
   diff("sent and cut off", sent_s, was, 0);
   CHECK(!*sent && !fetches);
   journaled = NULL;
   WANT(sent_s, from, false);
   diff("the same as another's", sent_s, was, 0);
   CHECK(!*sent && !fetches);
   /* The manifest that said so is gone: once more */
   WANT(sent_s, sent_l, false);
   diff("forgotten", lost_s, lost_l, 0);
   CHECK(!strcmp(sent, "saves/a.srm ") && !fetches && holds(file, "one"));
   /* and as long as it is there, it is known for this device's */
   WANT(sent_s, sent_l, false);
   diff("in step", sent_s, sent_l, 0);
   CHECK(!*sent);
   put("a.srm", NULL);
   WANT(gone_s, gone_l, false);
   diff("removed", was, was, 0);
   CHECK(!strcmp(deleted, "saves/a.srm "));
   put("b.srm", NULL);
   {
      char                path[160];
      struct dir_listing *backups;
      snprintf(path, sizeof(path), "%s/cloud_backups/saves", directory);
      backups = dir_paths_new(path, NULL, false, false, true, true);
      CHECK(backups && backups->size == 1 && holds(backups->entries[0].name, "one"));
      if (backups && backups->size)
         filestream_delete(backups->entries[0].name);
      dir_listing_free(backups);
   }
}

/* A card that is not mounted: the directory is there and empty, or holds
 * what was saved since */
static void emptied_lanes(void)
{
   static const struct entry five[] = {
      { "saves/a.srm", ONE }, { "saves/b.srm", ONE }, { "saves/c.srm", ONE },
      { "saves/d.srm", ONE }, { "saves/e.srm", ONE }, { NULL, NULL } };
   static const struct entry five_gone[] = {
      { "saves/a.srm", "" }, { "saves/b.srm", "" }, { "saves/c.srm", "" },
      { "saves/d.srm", "" }, { "saves/e.srm", "" }, { NULL, NULL } };
   static const struct entry four[] = {
      { "saves/a.srm", ONE }, { "saves/b.srm", ONE }, { "saves/c.srm", ONE },
      { "saves/d.srm", ONE }, { NULL, NULL } };
   static const struct entry none[] = { { NULL, NULL } };
   static const struct entry two_left[] = {
      { "saves/a.srm", ONE }, { "saves/b.srm", ONE }, { "saves/c.srm", "" },
      { "saves/d.srm", "" }, { "saves/e.srm", "" }, { NULL, NULL } };
   static const struct entry asides[] = {
      { "saves/a.srm", ONE }, { "saves/a.srm.2.prev", ONE },
      { "saves/a.srm.3.prev", ONE }, { "saves/a.srm.4.prev", ONE },
      { "saves/a.srm.prev", ONE }, { NULL, NULL } };
   server = SERVER_OK;

   WANT(five, five, true);
   diff("emptied", five, five, 0);
   CHECK(!*sent && !*deleted && !fetches);

   /* one of them begun anew, and a new one */
   put("a.srm", "two");
   put("new.srm", "two");
   wrote = true;
   diff("emptied, a new save", five, five, 0);
   wrote = false;
   CHECK(!*sent && !*deleted && !fetches);
   put("a.srm", NULL);
   put("new.srm", NULL);

   /* The player says they are deleted, or that they are not */
   WANT(five_gone, five_gone, false);
   diff("emptied, keep local", five, NULL, 1);
   CHECK(!*sent && !fetches && strstr(deleted, "saves/e.srm"));
   WANT(five, none, true);
   diff("emptied, keep server", five, five, 2);
   CHECK(!*sent && !*deleted && fetches == 5);

   /* Nothing is asked where the server has nothing to lose */
   WANT(five_gone, five_gone, false);
   diff("emptied, gone there too", five_gone, five, 0);
   CHECK(!*sent && !*deleted);

   /* and more than a quarter left is a player tidying up */
   put("a.srm", "one");
   put("b.srm", "one");
   WANT(two_left, two_left, false);
   diff("two left of five", five, five, 0);
   CHECK(!*sent && !strcmp(deleted, "saves/c.srm saves/d.srm saves/e.srm "));
   put("b.srm", NULL);
   WANT(five, five, true);
   diff("one left of five", five, five, 0);
   CHECK(!*sent && !*deleted);
   WANT(four, four, true);
   diff("one left of four", four, four, 0);
   CHECK(!*sent && !*deleted);

   /* Names synced before they were ignored have not gone */
   WANT(asides, asides, false);
   diff("ignored names", asides, asides, 0);
   CHECK(!*sent && !*deleted && !fetches);
   put("a.srm", NULL);
}

/* One that is mounted at a directory in there, and that is not either */
static void emptied_folder_lanes(void)
{
   static const struct entry five[] = {
      { "saves/a.srm", ONE }, { "saves/b.srm", ONE }, { "saves/c.srm", ONE },
      { "saves/sub/d.srm", ONE }, { "saves/sub/e.srm", ONE }, { NULL, NULL } };
   static const struct entry sub_gone[] = {
      { "saves/a.srm", ONE }, { "saves/b.srm", ONE }, { "saves/c.srm", ONE },
      { "saves/sub/d.srm", "" }, { "saves/sub/e.srm", "" }, { NULL, NULL } };
   static const struct entry all_gone[] = {
      { "saves/a.srm", "" }, { "saves/b.srm", "" }, { "saves/c.srm", "" },
      { "saves/sub/d.srm", "" }, { "saves/sub/e.srm", "" }, { NULL, NULL } };
   static const struct entry three[] = {
      { "saves/a.srm", ONE }, { "saves/b.srm", ONE }, { "saves/c.srm", ONE },
      { NULL, NULL } };
   char    sub[160];
   int64_t now = (int64_t)time(NULL);
   server      = SERVER_OK;
   put("a.srm", "one");
   put("b.srm", "one");
   put("c.srm", "one");
   put("sub/d.srm", "one");
   put("sub/d.srm", NULL);

   /* Empty since before the last sync, which had files there */
   synced_at = now + 60;
   WANT(five, five, true);
   wrote = true;
   begins_in = 60;
   diff("emptied folder", five, five, 0);
   begins_in = 0;
   wrote = false;
   CHECK(!*sent && !*deleted && !fetches);
   WANT(sub_gone, sub_gone, false);
   diff("emptied folder, keep local", five, NULL, 1);
   CHECK(!*sent && !fetches
         && !strcmp(deleted, "saves/sub/d.srm saves/sub/e.srm "));
   WANT(five, three, true);
   diff("emptied folder, keep server", five, five, 2);
   CHECK(!*sent && !*deleted && fetches == 2);
   /* Deleted there too, which is for when it is back */
   WANT(sub_gone, five, false);
   diff("emptied folder, gone there too", sub_gone, five, 0);
   CHECK(!*sent && !*deleted);
   put("sub/d.srm", "one");
   put("sub/e.srm", "one");
   WANT(sub_gone, sub_gone, false);
   destructive = true;
   diff("emptied folder, back", sub_gone, five, 0);
   destructive = false;
   CHECK(!*sent && !*deleted);
   snprintf(sub, sizeof(sub), "%s/disk/sub", directory);
   CHECK(!filestream_delete(sub) || !remove(sub));
   /* another lane's */
   snprintf(sub, sizeof(sub), "%s/disk/gone", directory);
   if (path_is_directory(sub))
      CHECK(!filestream_delete(sub) || !remove(sub));
   put("a.srm", NULL);
   put("b.srm", NULL);
   put("c.srm", NULL);
   synced_at = now + 120;
   WANT(all_gone, five, false);
   diff("emptied root, gone there too", all_gone, five, 0);
   CHECK(!*sent && !*deleted);
   put("a.srm", "one");
   put("b.srm", "one");
   put("c.srm", "one");
   put("sub/d.srm", "one");
   put("sub/d.srm", NULL);
   WANT(sub_gone, sub_gone, false);

   /* and since after it */
   synced_at = now - 60;
   diff("folder whose files were deleted", five, five, 0);
   CHECK(!*sent && !strcmp(deleted, "saves/sub/d.srm saves/sub/e.srm "));

   synced_at = 0;
   put("a.srm", NULL);
   put("b.srm", NULL);
   put("c.srm", NULL);
}

/* One directory of a root lost, and most of a root */
static void lost_lanes(void)
{
   static const struct entry all[]  = {
      { "saves/a.srm", ONE }, { "saves/b.srm", TWO }, { "saves/c.srm", ONE },
      { "saves/snes/x.srm", ONE }, { "saves/snes/y.srm", ONE },
      { "saves/snes/Z/z.srm", ONE }, { "saves/t.srm", ONE }, { NULL, NULL } };
   static const struct entry kept[] = {
      { "saves/a.srm", ONE }, { "saves/b.srm", TWO }, { "saves/c.srm", ONE },
      { "saves/t.srm", ONE }, { NULL, NULL } };
   static const struct entry gone[] = {
      { "saves/a.srm", ONE }, { "saves/b.srm", TWO }, { "saves/c.srm", ONE },
      { "saves/snes/x.srm", "" }, { "saves/snes/y.srm", "" },
      { "saves/snes/Z/z.srm", "" }, { "saves/t.srm", ONE }, { NULL, NULL } };
   static const struct entry a_new[] = {
      { "saves/a.srm", NEW }, { "saves/b.srm", TWO }, { "saves/c.srm", ONE },
      { "saves/snes/x.srm", ONE }, { "saves/snes/y.srm", ONE },
      { "saves/snes/Z/z.srm", ONE }, { "saves/t.srm", ONE }, { NULL, NULL } };
   struct entry many[24], many_gone[24];
   char         names[23][24];
   unsigned     i;

   server = SERVER_OK;
   put("a.srm", "one");
   put("b.srm", "two");
   put("c.srm", "one");
   put("t.srm", "one");

   /* What it had stays on the server, and the rest syncs */
   put("a.srm", "new");
   WANT(a_new, a_new, true);
   diff("lost directory", all, all, 0);
   CHECK(!strcmp(sent, "saves/a.srm ") && !*deleted && !fetches);
   CHECK(!strcmp(title, "gone: saves/snes"));
   put("a.srm", "one");
   /* nor is a save begun in it since sent */
   put("snes/w.srm", "new");
   WANT(all, all, true);
   diff("lost directory, a new save", all, all, 0);
   CHECK(!*sent && !*deleted && !fetches);
   put("snes/w.srm", NULL);
   /* Keep Local deletes it once the player was told, not before */
   wrote = true;
   WANT(all, all, true);
   diff("lost directory, keep local, not told", all, all, 1);
   CHECK(!*sent && !*deleted && !strcmp(title, "gone: saves/snes"));
   wrote = false;
   WANT(gone, gone, false);
   diff("lost directory, keep local", all, NULL, 1);
   CHECK(!*sent && strstr(deleted, "saves/snes/Z/z.srm"));
   CHECK(!strcmp(title, "Cloud Sync finished"));
   WANT(all, kept, true);
   diff("lost directory, keep server", all, all, 2);
   CHECK(!*sent && !*deleted && fetches == 3);

   /* Two left of it, and only one under it lost */
   put("snes/x.srm", "one");
   put("snes/y.srm", "one");
   {
      static const struct entry z_gone[] = {
         { "saves/a.srm", ONE }, { "saves/b.srm", TWO }, { "saves/c.srm", ONE },
         { "saves/snes/x.srm", ONE }, { "saves/snes/y.srm", ONE },
         { "saves/snes/Z/z.srm", "" }, { "saves/t.srm", ONE }, { NULL, NULL } };
      WANT(z_gone, z_gone, false);
      diff("one file deleted", all, all, 0);
      CHECK(!strcmp(deleted, "saves/snes/Z/z.srm "));
   }
   put("snes/x.srm", NULL);
   put("snes/y.srm", NULL);

   /* A second one lost after the player was told of the first */
   {
      static const struct entry was[]  = {
         { "saves/a.srm", ONE }, { "saves/b.srm", TWO }, { "saves/c.srm", ONE },
         { "saves/gb/x.srm", ONE }, { "saves/gb/y.srm", ONE },
         { "saves/gb/z.srm", ONE }, { "saves/snes/x.srm", ONE },
         { "saves/snes/y.srm", ONE }, { "saves/snes/z.srm", ONE },
         { "saves/t.srm", ONE }, { NULL, NULL } };
      static const struct entry snes[] = {
         { "saves/a.srm", ONE }, { "saves/b.srm", TWO }, { "saves/c.srm", ONE },
         { "saves/gb/x.srm", ONE }, { "saves/gb/y.srm", ONE },
         { "saves/gb/z.srm", ONE }, { "saves/snes/x.srm", "" },
         { "saves/snes/y.srm", "" }, { "saves/snes/z.srm", "" },
         { "saves/t.srm", ONE }, { NULL, NULL } };
      put("gb/x.srm", "one");
      put("gb/y.srm", "one");
      put("gb/z.srm", "one");
      wrote = true;
      WANT(was, was, true);
      diff("two directories, the first", was, was, 0);
      put("gb/x.srm", NULL);
      put("gb/y.srm", NULL);
      put("gb/z.srm", NULL);
      WANT(snes, snes, true);
      diff("two directories, keep local", was, NULL, 1);
      CHECK(!*sent && strstr(deleted, "saves/snes/x.srm") && !strstr(deleted, "gb"));
      CHECK(!strcmp(title, "gone: saves/gb"));
      wrote = false;
      WANT(snes, snes, true);
      diff("two directories, no choice", snes, NULL, 0);
      CHECK(!*sent && !*deleted);
   }

   /* The title counts what is held: a directory with all in it once */
   {
      static const struct entry three[] = {
         { "saves/a.srm", ONE }, { "saves/b.srm", TWO }, { "saves/c.srm", ONE },
         { "saves/gb/x.srm", ONE }, { "saves/gb/y.srm", ONE },
         { "saves/gb/z.srm", ONE }, { "saves/nes/x.srm", ONE },
         { "saves/nes/y.srm", ONE }, { "saves/nes/z.srm", ONE },
         { "saves/snes/x.srm", ONE }, { "saves/snes/Z/1.srm", ONE },
         { "saves/snes/Z/2.srm", ONE }, { "saves/snes/Z/3.srm", ONE },
         { "saves/t.srm", ONE }, { NULL, NULL } };
      static const struct entry two[] = {
         { "saves/a.srm", ONE }, { "saves/b.srm", TWO }, { "saves/c.srm", ONE },
         { "saves/gb/x.srm", ONE }, { "saves/gb/y.srm", ONE },
         { "saves/gb/z.srm", ONE }, { "saves/snes/x.srm", ONE },
         { "saves/snes/Z/1.srm", ONE }, { "saves/snes/Z/2.srm", ONE },
         { "saves/snes/Z/3.srm", ONE }, { "saves/t.srm", ONE }, { NULL, NULL } };
      WANT(three, three, true);
      diff("three directories", three, three, 0);
      CHECK(!*sent && !*deleted && !strcmp(title, "gone: saves/gb +2"));
      WANT(two, two, true);
      diff("two directories", two, two, 0);
      CHECK(!*sent && !*deleted && !strcmp(title, "gone: saves/gb +1"));
   }
   /* and a long name leaves room for the rest of it */
#define LONG "saves/Nintendo - Super Nintendo Entertainment System/"
   {
      static const struct entry two[] = {
         { "saves/a.srm", ONE }, { "saves/b.srm", TWO }, { "saves/c.srm", ONE },
         { LONG "x.srm", ONE }, { LONG "y.srm", ONE }, { LONG "z.srm", ONE },
         { "saves/snes/x.srm", ONE }, { "saves/snes/y.srm", ONE },
         { "saves/snes/z.srm", ONE }, { "saves/t.srm", ONE }, { NULL, NULL } };
      static const struct entry one[] = {
         { "saves/a.srm", ONE }, { "saves/b.srm", TWO }, { "saves/c.srm", ONE },
         { LONG "x.srm", ONE }, { LONG "y.srm", ONE }, { LONG "z.srm", ONE },
         { "saves/t.srm", ONE }, { NULL, NULL } };
      WANT(two, two, true);
      diff("two directories, a long name", two, two, 0);
      CHECK(!strcmp(title, "gone: Nintendo - Super Nin +1"));
      WANT(one, one, true);
      diff("a directory with a long name", one, one, 0);
      CHECK(!strcmp(title, "gone: Nintendo - Super Nintendo Entertai"));
   }
#undef LONG
   /* which is a matter of characters, not of bytes. The "n" sorts it: Windows
    * has the others before all letters. */
#define KANA "saves/n\343\202\262\343\202\262\343\202\262\343\202\262" \
      "\343\202\262\343\202\262\343\202\262\343\202\262\343\202\262" \
      "\343\202\262\343\202\262\343\202\262"
   {
      static const struct entry one[] = {
         { "saves/a.srm", ONE }, { "saves/b.srm", TWO }, { "saves/c.srm", ONE },
         { KANA "/x.srm", ONE }, { KANA "/y.srm", ONE }, { KANA "/z.srm", ONE },
         { "saves/t.srm", ONE }, { NULL, NULL } };
      WANT(one, one, true);
      diff("a directory with a name of many bytes", one, one, 0);
      CHECK(!strcmp(title, "gone: " KANA));
   }
#undef KANA

   /* A directory of names synced before they were ignored is not lost */
   {
      static const struct entry asides[] = {
         { "saves/a.srm", ONE }, { "saves/b.srm", TWO }, { "saves/c.srm", ONE },
         { "saves/snes/x.srm.2.prev", ONE }, { "saves/snes/x.srm.3.prev", ONE },
         { "saves/snes/x.srm.prev", ONE }, { "saves/t.srm", ONE }, { NULL, NULL } };
      WANT(asides, asides, false);
      diff("a directory of ignored names", asides, asides, 0);
      CHECK(!*sent && !*deleted && !fetches);
   }

   /* The files of one save slot, deleted in the game: more than a quarter
    * is left, and with less it cannot be told from a loss */
   {
      static const struct entry was[]  = {
         { "saves/a.srm", ONE }, { "saves/PSP/SAVEDATA/A/1", ONE },
         { "saves/PSP/SAVEDATA/A/2", ONE }, { "saves/PSP/SAVEDATA/A/3", ONE },
         { "saves/PSP/SAVEDATA/B/1", ONE }, { "saves/PSP/SAVEDATA/B/2", ONE },
         { NULL, NULL } };
      static const struct entry slot[] = {
         { "saves/a.srm", ONE }, { "saves/PSP/SAVEDATA/A/1", "" },
         { "saves/PSP/SAVEDATA/A/2", "" }, { "saves/PSP/SAVEDATA/A/3", "" },
         { "saves/PSP/SAVEDATA/B/1", ONE }, { "saves/PSP/SAVEDATA/B/2", ONE },
         { NULL, NULL } };
      static const struct entry four[] = {
         { "saves/a.srm", ONE }, { "saves/b.srm", TWO }, { "saves/PSP/SAVEDATA/A/1", ONE },
         { "saves/PSP/SAVEDATA/A/2", ONE }, { "saves/PSP/SAVEDATA/A/3", ONE },
         { "saves/PSP/SAVEDATA/B/1", ONE }, { NULL, NULL } };
      put("c.srm", NULL);
      put("t.srm", NULL);
      put("PSP/SAVEDATA/B/1", "one");
      WANT(four, four, true);
      diff("a quarter left", four, four, 0);
      CHECK(!*sent && !*deleted && !strcmp(title, "gone: saves/PSP"));
      put("b.srm", NULL);
      put("PSP/SAVEDATA/B/2", "one");
      WANT(slot, slot, false);
      diff("a slot deleted", was, was, 0);
      CHECK(!*sent && strstr(deleted, "saves/PSP/SAVEDATA/A/3"));
      put("PSP/SAVEDATA/B/1", NULL);
      put("PSP/SAVEDATA/B/2", NULL);
      put("a.srm", NULL);
   }

   /* A directory lost, and one game in it begun anew before any sync: the
    * others come back with Keep Server, and that one is a conflict */
   {
#define TOP { "saves/a.srm", ONE }, { "saves/b.srm", TWO }, { "saves/c.srm", ONE }
      static const struct entry was[]  = { TOP, { "saves/snes/w.srm", ONE },
         { "saves/snes/x.srm", ONE }, { "saves/snes/y.srm", ONE },
         { "saves/snes/z.srm", ONE }, { NULL, NULL } };
      static const struct entry no_w[] = { TOP, { "saves/snes/x.srm", ONE },
         { "saves/snes/y.srm", ONE }, { "saves/snes/z.srm", ONE }, { NULL, NULL } };
#undef TOP
      static const struct stored ones[] = { { "saves/snes/x.srm", "one" },
         { "saves/snes/y.srm", "one" }, { "saves/snes/z.srm", "one" }, { NULL, NULL } };
      put("a.srm", "one");
      put("b.srm", "two");
      put("c.srm", "one");
      put("snes/w.srm", "new");
      WANT(was, was, true);
      diff("lost directory, one begun anew", was, was, 0);
      CHECK(!*sent && !*deleted && !fetches && !strcmp(title, "gone: saves/snes"));
      served = ones;
      WANT(was, no_w, true);
      diff("lost directory, one begun anew, keep server", was, was, 2);
      CHECK(!*sent && !*deleted && fetches == 3
            && !strcmp(title, "Cloud Sync finished with conflicts"));
      served = NULL;
      put("a.srm", NULL);
      put("b.srm", NULL);
      put("c.srm", NULL);
      put("snes/w.srm", NULL);
      put("snes/x.srm", NULL);
      put("snes/y.srm", NULL);
      put("snes/z.srm", NULL);
   }

   /* Of 21 files in directories of two, 11 gone and then 10 */
   memset(many, 0, sizeof(many));
   for (i = 0; i < 21; i++)
   {
      snprintf(names[i], sizeof(names[i]), "saves/%c/%c.srm", 'a' + i / 2, 'a' + i);
      many[i].key  = names[i];
      many[i].hash = ONE;
      put(names[i] + STRLEN_CONST("saves/"), i < 11 ? NULL : "one");
   }
   WANT(many, many, true);
   diff("most of a root", many, many, 0);
   CHECK(!*sent && !*deleted);
   put("f/k.srm", "one");
   memcpy(many_gone, many, sizeof(many));
   for (i = 0; i < 10; i++)
      many_gone[i].hash = "";
   WANT(many_gone, many_gone, false);
   diff("not most of a root", many, many, 0);
   CHECK(!*sent && strstr(deleted, "saves/e/j.srm"));
   for (i = 0; i < 21; i++)
      put(names[i] + STRLEN_CONST("saves/"), NULL);
}

static void date_manifest(int64_t date)
{
   char path[160];
   snprintf(path, sizeof(path), "%s/manifest.local", directory);
   CHECK(path_set_mtime(path, date));
}

static cloud_manifest_t *recorded(void)
{
   char              path[160];
   RFILE            *f;
   cloud_manifest_t *m    = NULL;
   snprintf(path, sizeof(path), "%s/manifest.local", directory);
   if ((f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE)))
   {
      m = task_cloud_sync_create_manifest(f, NULL);
      filestream_close(f);
   }
   return m;
}

static unsigned recorded_held(void)
{
   unsigned          i, n = 0;
   cloud_manifest_t *m    = recorded();
   for (i = 0; m && i < m->size; i++)
      if (string_starts_with(m->list[i].key, CS_RECORD_HELD))
         n++;
   cloud_manifest_free(m);
   return n;
}

/* A drive that was mounted at a directory with too few files for
 * lost_lanes(), and at one that has enough */
static void mounted_lanes(void)
{
#define TOP { "saves/a.srm", ONE }, { "saves/b.srm", ONE }, { "saves/c.srm", ONE }
   static const struct entry had[3][6]  = {
      { TOP, { "saves/sub/d.srm", ONE }, { "saves/sub/e.srm", ONE }, { NULL, NULL } },
      { TOP, { "saves/x/y/z/d.srm", ONE }, { "saves/x/y/z/e.srm", ONE }, { NULL, NULL } },
      { TOP, { "saves/one/d.srm", ONE }, { NULL, NULL } } };
   static const struct entry gone[3][6] = {
      { TOP, { "saves/sub/d.srm", "" }, { "saves/sub/e.srm", "" }, { NULL, NULL } },
      { TOP, { "saves/x/y/z/d.srm", "" }, { "saves/x/y/z/e.srm", "" }, { NULL, NULL } },
      { TOP, { "saves/one/d.srm", "" }, { NULL, NULL } } };
   static const struct entry top[]      = { TOP, { NULL, NULL } };
   static const struct entry snes[]     = { TOP, { "saves/snes/x.srm", ONE },
      { "saves/snes/y.srm", ONE }, { "saves/snes/z.srm", ONE }, { NULL, NULL } };
   static const struct entry in_snes[]  = { TOP, { "saves/snes/x.srm", ONE },
      { "saves/snes/y.srm", ONE }, { "saves/snes/Z/z.srm", ONE }, { NULL, NULL } };
#undef TOP
   static const struct stored ones[]    = {
      { "saves/one/d.srm", "one" },
      { "saves/sub/d.srm", "one" }, { "saves/sub/e.srm", "one" },
      { "saves/x/y/z/d.srm", "one" }, { "saves/x/y/z/e.srm", "one" }, { NULL, NULL } };
   static const char *files[]  = { "sub/d.srm", "x/y/z/d.srm", "one/d.srm" };
   static const char *titles[] = {
      "gone: saves/sub", "gone: saves/x/y/z", "gone: saves/one" };
   static const char *lost[]   = { "saves/sub/d.srm saves/sub/e.srm ",
      "saves/x/y/z/d.srm saves/x/y/z/e.srm ", "saves/one/d.srm " };
   int64_t  later = (int64_t)time(NULL) + 60;
   unsigned i;

   server = SERVER_OK;
   put("a.srm", "one");
   put("b.srm", "one");
   put("c.srm", "one");
   wrote  = true;
   /* All is older than the syncs, so that without a record of what was held
    * it is found anew */
   begins_in = 60;
   for (i = 0; i < 3; i++)
   {
      put(files[i], "one");
      put(files[i], NULL);

      /* Not deleted for a choice that was made before this was told of */
      synced_at = later;
      WANT(had[i], had[i], true);
      diff("mounted, keep local, not told", had[i], had[i], 1);
      CHECK(!*sent && !*deleted && !fetches && !strcmp(title, titles[i]));
      /* nor is the directory let go for what is begun in it since */
      if (i < 2)
      {
         put(files[i], "new");
         diff("mounted, one begun anew", had[i], NULL, 0);
         CHECK(!*sent && !*deleted && !fetches && !strcmp(title, titles[i]));
         put(files[i], NULL);
      }
      WANT(gone[i], gone[i], false);
      diff("mounted, keep local", had[i], NULL, 1);
      CHECK(!*sent && !fetches && !strcmp(deleted, lost[i]));
      CHECK(!strcmp(title, "Cloud Sync finished") && !recorded_held());

      /* What the server has lost too is not for any choice */
      synced_at = later;
      WANT(gone[i], had[i], false);
      diff("mounted, gone there too, keep local", gone[i], had[i], 1);
      CHECK(!*sent && !*deleted && !fetches);
      CHECK(!strcmp(title, "Cloud Sync finished") && !recorded_held());

      synced_at = later;
      WANT(had[i], had[i], true);
      diff("mounted", had[i], had[i], 0);
      CHECK(!*sent && !*deleted && !fetches && !strcmp(title, titles[i]));
      served = ones;
      WANT(had[i], had[i], false);
      diff("mounted, keep server", had[i], NULL, 2);
      CHECK(!*sent && !*deleted && fetches == (i < 2 ? 2 : 1));
      CHECK(!strcmp(title, "Cloud Sync finished") && !recorded_held());
      served = NULL;
      put("one/d.srm", NULL);
      put("sub/d.srm", NULL);
      put("sub/e.srm", NULL);
      put("x/y/z/d.srm", NULL);
      put("x/y/z/e.srm", NULL);
   }

   /* The only one begun anew is a conflict, and not sent */
   synced_at = later;
   WANT(had[2], had[2], true);
   diff("mounted, one file", had[2], had[2], 0);
   put("one/d.srm", "new");
   WANT(had[2], top, true);
   diff("mounted, one file begun anew", had[2], NULL, 0);
   CHECK(!*sent && !*deleted && !fetches
         && !strcmp(title, "Cloud Sync finished with conflicts"));
   put("one/d.srm", NULL);

   /* Lost by the count as well: held, and told of, once */
   put("snes/x.srm", "one");
   put("snes/x.srm", NULL);
   synced_at = later;
   WANT(snes, snes, true);
   diff("mounted, and lost", snes, snes, 0);
   CHECK(!*sent && !*deleted && !fetches && !strcmp(title, "gone: saves/snes"));
   CHECK(recorded_held() == 1);
   put("snes/Z/z.srm", "one");
   put("snes/Z/z.srm", NULL);
   WANT(in_snes, in_snes, true);
   diff("mounted in one that is lost", in_snes, in_snes, 0);
   CHECK(!*sent && !*deleted && !fetches && !strcmp(title, "gone: saves/snes"));
   CHECK(recorded_held() == 1);

   begins_in = 0;
   synced_at = 0;
   wrote     = false;
   {
      char path[160];
      snprintf(path, sizeof(path), "%s/manifest.local", directory);
      filestream_delete(path);
   }
   put("a.srm", NULL);
   put("b.srm", NULL);
   put("c.srm", NULL);
}

/* Directories whose names differ only in case, where those are two: one that
 * is empty says nothing of the other's files */
static void cased_lanes(void)
{
   static const struct entry had[]  = {
      { "saves/a.srm", ONE }, { "saves/gb/x.srm", ONE },
      { "saves/gb/y.srm", ONE }, { "saves/gb/z.srm", ONE }, { NULL, NULL } };
   static const struct entry gone[] = {
      { "saves/a.srm", ONE }, { "saves/gb/x.srm", ONE },
      { "saves/gb/y.srm", ONE }, { "saves/gb/z.srm", "" }, { NULL, NULL } };
   static const struct entry both[] = {
      { "saves/a.srm", ONE }, { "saves/GB/b.srm", ONE },
      { "saves/gb/x.srm", ONE }, { "saves/gb/y.srm", ONE }, { NULL, NULL } };
   char path[160];

   server = SERVER_OK;
   put("a.srm", "one");
   put("GB/b.srm", "one");
   snprintf(path, sizeof(path), "%s/disk/gb/b.srm", directory);
   if (!path_is_valid(path))
   {
      put("GB/b.srm", NULL);
      put("gb/x.srm", "one");
      put("gb/y.srm", "one");
      synced_at = (int64_t)time(NULL) + 60;
      WANT(gone, gone, false);
      diff("another case, one deleted", had, had, 0);
      CHECK(!*sent && !fetches && !strcmp(deleted, "saves/gb/z.srm "));
      WANT(both, both, true);
      diff("another case, its own lost", both, both, 0);
      CHECK(!*sent && !*deleted && !fetches && !strcmp(title, "gone: saves/GB"));
      synced_at = 0;
      put("gb/x.srm", NULL);
      put("gb/y.srm", NULL);
   }
   put("GB/b.srm", NULL);
   put("a.srm", NULL);
}

/* The manifest after a sync by a build that does not know the records: it
 * keeps what it has of a row, but for a date that is past that sync. With
 * @was the roots have that for a date, and no mark. */
static void synced_by_another(int64_t was)
{
   char              path[160];
   unsigned          i;
   RFILE            *f;
   cloud_manifest_t *m    = recorded();
   int64_t           last = (int64_t)time(NULL) - CS_STAT_AGE;
   CHECK(m != NULL);
   for (i = 0; m && i < m->size; i++)
   {
      struct cloud_file *row = &m->list[i];
      if (was && string_starts_with(row->key, CS_RECORD_ROOT))
      {
         row->bytes = 0;
         row->mtime = was;
      }
      if (row->mtime > last)
         row->mtime = 0;
   }
   snprintf(path, sizeof(path), "%s/manifest.local", directory);
   f = m ? task_cloud_sync_write_updated_manifest(m, path) : NULL;
   CHECK(f && filestream_close(f) == 0);
   cloud_manifest_free(m);
}

/* The last sync of a directory is the one that walked it, and not what wrote
 * the manifest since */
static void dated_lanes(void)
{
   static const struct entry both[] = {
      { "saves/a.srm", ONE }, { "saves/sub/d.srm", ONE }, { NULL, NULL } };
   static const struct entry gone[] = {
      { "saves/a.srm", ONE }, { "saves/sub/d.srm", "" }, { NULL, NULL } };
   int64_t later = (int64_t)time(NULL) + 60;
   unsigned i;

   server = SERVER_OK;
   put("a.srm", "one");
   wrote  = true;
   /* Deleted since, and then 0: a sync was cut off once it had recorded
    * what is held, 1: the directory was another one for a game */
   for (i = 0; i < 2; i++)
   {
      put("sub/d.srm", "one");
      WANT(both, both, false);
      diff("dated, before", both, both, 0);
      put("sub/d.srm", NULL);
      if (i)
      {
         synced     = "other";
         overridden = true;
         diff("dated, elsewhere", both, NULL, 0);
         CHECK(!*sent && !*deleted && !fetches);
         overridden = false;
         synced     = "disk";
      }
      date_manifest(later);
      WANT(gone, gone, false);
      diff(i ? "dated, left out since" : "dated, cut off since", both, NULL, 0);
      CHECK(!*sent && !fetches && !strcmp(deleted, "saves/sub/d.srm "));
   }

   /* Empty before it was synced, whatever the manifest's own date */
   put("sub/d.srm", "one");
   begins_in = 60;
   WANT(both, both, false);
   diff("dated, a drive", both, both, 0);
   begins_in = 0;
   put("sub/d.srm", NULL);
   synced     = "other";
   overridden = true;
   diff("dated, a drive, elsewhere", both, NULL, 0);
   overridden = false;
   synced     = "disk";
   date_manifest(later - 3600);
   WANT(both, both, true);
   diff("dated, a drive that is gone", both, NULL, 0);
   CHECK(!*sent && !*deleted && !fetches && !strcmp(title, "gone: saves/sub"));

   /* Another build's sync since is the last one */
   for (i = 0; i < 2; i++)
   {
      put("sub/d.srm", "one");
      begins_in = -3600;
      WANT(both, both, false);
      diff("dated, before another build", both, both, 0);
      begins_in = 0;
      put("sub/d.srm", NULL);
      synced_by_another(i ? later - 3600 : 0);
      date_manifest(later);
      WANT(both, both, true);
      diff(i ? "dated, without the mark" : "dated, by another build since",
            both, NULL, 0);
      CHECK(!*sent && !*deleted && !fetches && !strcmp(title, "gone: saves/sub"));
   }

   wrote = false;
   {
      char path[160];
      snprintf(path, sizeof(path), "%s/manifest.local", directory);
      filestream_delete(path);
   }
   put("a.srm", NULL);
}

/* What is held stays held until all of it is back, or the player chooses */
static void held_lanes(void)
{
#define TOP(h) { "saves/a.srm", h }, { "saves/b.srm", ONE }, \
      { "saves/c.srm", ONE }, { "saves/d.srm", ONE }
#define SNES(w, x, y, z) { "saves/snes/w.srm", w }, { "saves/snes/x.srm", x }, \
      { "saves/snes/y.srm", y }, { "saves/snes/Z/z.srm", z }
   static const struct entry was[]      = {
      TOP(ONE), SNES(ONE, ONE, ONE, ONE), { NULL, NULL } };
   static const struct entry no_x[]     = { TOP(ONE), { "saves/snes/w.srm", ONE },
      { "saves/snes/y.srm", ONE }, { "saves/snes/Z/z.srm", ONE }, { NULL, NULL } };
   static const struct entry x_new[]    = {
      TOP(ONE), SNES(ONE, NEW, ONE, ONE), { NULL, NULL } };
   static const struct entry x_z_gone[] = {
      TOP(ONE), SNES(ONE, NEW, ONE, ""), { NULL, NULL } };
   static const struct entry x_only[]   = {
      TOP(ONE), SNES("", NEW, "", ""), { NULL, NULL } };
   static const struct entry a_new[]    = {
      TOP(NEW), SNES(ONE, ONE, ONE, ONE), { NULL, NULL } };
   static const struct entry a_w[]      = {
      TOP(NEW), { "saves/snes/w.srm", ONE }, { NULL, NULL } };
   static const struct entry five[]     = {
      TOP(ONE), { "saves/e.srm", ONE }, { NULL, NULL } };
   static const struct stored w_only[]  = {
      { "saves/snes/w.srm", "one" }, { "saves/snes/x.srm", NULL },
      { "saves/snes/y.srm", NULL }, { "saves/snes/Z/z.srm", NULL }, { NULL, NULL } };
   static const struct stored lost[]    = { { NULL, NULL } };
   static const struct stored ones[]    = {
      { "saves/a.srm", "one" }, { "saves/b.srm", "one" }, { "saves/c.srm", "one" },
      { "saves/d.srm", "one" }, { "saves/e.srm", "one" }, { NULL, NULL } };
   static const struct entry a_only[]   = { { "saves/a.srm", NEW }, { NULL, NULL } };
   static const struct entry five_new[] = {
      TOP(NEW), { "saves/e.srm", ONE }, { NULL, NULL } };
   static const struct entry no_a[]     = {
      { "saves/b.srm", ONE }, { "saves/c.srm", ONE }, { "saves/d.srm", ONE },
      { "saves/e.srm", ONE }, { NULL, NULL } };
#undef SNES
#undef TOP
   const char *top_names[] = { "a.srm", "b.srm", "c.srm", "d.srm" };
   const int64_t date = 1700000000;
   unsigned    i;
#define HELD(dir) CHECK(!*sent && !*deleted && !fetches && !strcmp(title, "gone: " dir))

   server = SERVER_OK;
   for (i = 0; i < 4; i++)
   {
      char path[160];
      put(top_names[i], "one");
      snprintf(path, sizeof(path), "%s/%s/%s", directory, synced, top_names[i]);
      CHECK(path_set_mtime(path, date));
   }
   wrote = true;
   WANT(was, was, true);
   known_bytes = 3;
   known_mtime = date;
   diff("held", was, was, 0);
   known_bytes = known_mtime = 0;
   HELD("saves/snes");
   {
      char path[160];
      RFILE *f;
      cloud_manifest_t *saved;
      const struct cloud_file *present, *held;
      snprintf(path, sizeof(path), "%s/manifest.local", directory);
      f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
      CHECK(f != NULL);
      if (f)
      {
         saved = task_cloud_sync_create_manifest(f, NULL);
         filestream_close(f);
         present = task_cloud_sync_same_name(saved, "saves/a.srm");
         held = task_cloud_sync_same_name(saved, "saves/snes/x.srm");
         CHECK(present && present->bytes == 3 && present->mtime == date);
         CHECK(held && held->bytes == 3 && held->mtime == date);
         cloud_manifest_free(saved);
      }
   }

   /* One game played since, then all files back but one, then a directory
    * that cannot be read, in it and it itself */
   put("snes/x.srm", "new");
   diff("held, one begun anew", was, NULL, 0);
   HELD("saves/snes");
   put("snes/w.srm", "one");
   put("snes/y.srm", "one");
   diff("held, one still missing", was, NULL, 0);
   HELD("saves/snes");
   put("snes/Z/z.srm", "one");
   no_dir = "snes/Z";
   diff("held, some not read", was, NULL, 0);
   HELD("saves/snes");
   put("snes/Z/z.srm", NULL);
   no_dir = "snes";
   diff("held, not read", was, NULL, 0);
   HELD("saves/snes");
   no_dir = NULL;
   diff("held, read again", was, NULL, 0);
   HELD("saves/snes");
   /* All back: over, for good, and the one begun anew is a conflict */
   put("snes/Z/z.srm", "one");
   WANT(was, no_x, true);
   diff("held, all back", was, NULL, 0);
   CHECK(!*sent && !*deleted && !fetches);
   CHECK(!strcmp(title, "Cloud Sync finished with conflicts"));
   WANT(x_new, x_new, false);
   /* not in the future: what is deleted next is deleted since */
   begins_in = hashed_ahead ? -60 : 0;
   diff("held, all back, keep local", was, NULL, 1);
   begins_in = 0;
   CHECK(!strcmp(sent, "saves/snes/x.srm ") && !*deleted);
   put("snes/Z/z.srm", NULL);
   WANT(x_z_gone, x_z_gone, false);
   diff("held, over", x_new, NULL, 0);
   CHECK(!*sent && !strcmp(deleted, "saves/snes/Z/z.srm "));

   /* The player's word ends it too */
   put("snes/w.srm", NULL);
   put("snes/x.srm", NULL);
   put("snes/y.srm", NULL);
   WANT(was, was, true);
   diff("held again", was, was, 0);
   HELD("saves/snes");
   put("snes/x.srm", "new");
   WANT(x_only, x_only, false);
   diff("held, keep local", was, NULL, 1);
   CHECK(!strcmp(sent, "saves/snes/x.srm ") && strstr(deleted, "saves/snes/Z/z.srm"));
   diff("held, answered", x_only, NULL, 0);
   CHECK(!*sent && !*deleted && !strcmp(title, "Cloud Sync finished"));

   /* A sync that could not finish has told nobody, and leaves word of what
    * it found */
   put("snes/x.srm", NULL);
   put("a.srm", "new");
   manifest_again = NULL;
   WANT(a_new, a_new, true);
   diff("held, cut short", was, was, 0);
   put("snes/x.srm", "new");
   diff("held, cut short twice", was, NULL, 0);
   CHECK(!strcmp(sent, "saves/a.srm ") && !*deleted);
   manifest_again = "";
   diff("held, keep local after that", was, NULL, 1);
   CHECK(!strcmp(sent, "saves/a.srm ") && !*deleted);
   CHECK(!strcmp(title, "gone: saves/snes"));
   /* also the one that was to bring the files back */
   put("snes/x.srm", NULL);
   served         = w_only;
   manifest_again = NULL;
   WANT(a_new, a_w, true);
   diff("held, keep server cut short", was, was, 2);
   CHECK(!*deleted && fetches == 4);
   served         = NULL;
   manifest_again = "";
   WANT(a_new, a_new, true);
   diff("held, some brought back", was, NULL, 0);
   CHECK(!strcmp(sent, "saves/a.srm ") && !*deleted);
   put("snes/w.srm", NULL);
   put("a.srm", "one");

   /* A root: none left, and then two of five begun anew */
   for (i = 0; i < 4; i++)
      put(top_names[i], NULL);
   put("a.srm", "new");
   /* Keep Local asks a server that has no manifest which of them it has */
   unlisted = ones;
   WANT(five, five, true);
   diff("held root, no manifest", NULL, five, 1);
   CHECK(!*sent && !*deleted && fetches == 5 && !strcmp(title, "gone: saves"));
   {
      static const struct entry a_left[] = {
         { "saves/a.srm", NEW }, { "saves/b.srm", "" }, { "saves/c.srm", "" },
         { "saves/d.srm", "" }, { "saves/e.srm", "" }, { NULL, NULL } };
      static const struct stored two_a[] = {
         { "saves/a.srm", "two" }, { NULL, NULL } };
      /* and deletes them once the player has been told */
      WANT(a_left, a_left, false);
      diff("held root, no manifest, keep local", NULL, NULL, 1);
      CHECK(!strcmp(sent, "saves/a.srm ")
            && !strcmp(deleted, "saves/b.srm saves/c.srm saves/d.srm saves/e.srm ")
            && fetches == 5 && !strcmp(title, "Cloud Sync finished"));
      /* or settles a conflict when the server too has lost the others */
      unlisted = two_a;
      WANT(a_only, a_only, false);
      diff("held root, gone on the server too, keep local", NULL, five, 1);
      CHECK(!strcmp(sent, "saves/a.srm ") && !*deleted && fetches == 5
            && !strcmp(title, "Cloud Sync finished"));
   }
   /* and has nothing to hold where that is none */
   unlisted = lost;
   WANT(a_only, a_only, false);
   diff("held root, nothing on the server", NULL, five, 1);
   CHECK(!strcmp(sent, "saves/a.srm ") && !*deleted
         && !strcmp(title, "Cloud Sync finished"));
   unlisted = NULL;
   put("a.srm", NULL);
   WANT(five, five, true);
   diff("held root", five, five, 0);
   HELD("saves");
   put("a.srm", "new");
   put("b.srm", "new");
   diff("held root, two begun anew", five, NULL, 0);
   HELD("saves");
   for (i = 0; i < 4; i++)
      put(top_names[i], "one");
   put("e.srm", "one");
   WANT(five, five, false);
   wrote = false;
   diff("held root, all back", five, NULL, 0);
   CHECK(!*sent && !*deleted && !strcmp(title, "Cloud Sync finished"));

   /* What a sync that got no answer sent before the loss is not this
    * device's own to replace with a save begun after it, then or later */
   put("a.srm", "new");
   server = SERVER_REFUSES;
   wrote  = true;
   WANT(five, five, true);
   diff("held, no answer", five, five, 0);
   server = SERVER_OK;
   for (i = 0; i < 4; i++)
      put(top_names[i], NULL);
   put("e.srm", NULL);
   WANT(five_new, five, true);
   diff("held, sent before", five_new, NULL, 0);
   HELD("saves");
   for (i = 0; i < 4; i++)
      put(top_names[i], i ? "one" : "two");
   put("e.srm", "one");
   for (i = 0; i < 2; i++)
   {
      wrote = !i;
      WANT(five_new, no_a, true);
      diff("held, sent before, all back", five_new, NULL, 0);
      CHECK(!*sent && !*deleted && !fetches);
   }
   for (i = 0; i < 4; i++)
      put(top_names[i], NULL);
   put("e.srm", NULL);
#undef HELD
}

/* Directories that lost files only the journal knows of: a sync has sent
 * them, and was cut off before it wrote the local manifest */
static void noted_lanes(void)
{
#define TOP { "saves/a.srm", ONE }, { "saves/b.srm", ONE }
#define XY { "saves/snes/x.srm", ONE }, { "saves/snes/y.srm", ONE }
   static const struct entry none[]    = { { NULL, NULL } };
   static const struct entry top[]     = { TOP, { NULL, NULL } };
   static const struct entry top_w[]   = {
      TOP, { "saves/snes/w.srm", ONE }, { NULL, NULL } };
   static const struct entry all[]     = {
      TOP, { "saves/snes/w.srm", ONE }, XY, { NULL, NULL } };
   static const struct entry a_new[]   = { { "saves/a.srm", NEW },
      { "saves/b.srm", ONE }, { "saves/snes/w.srm", ONE }, XY, { NULL, NULL } };
   static const struct entry no_w[]    = { TOP, XY, { NULL, NULL } };
   static const struct entry no_a[]    = { { "saves/b.srm", ONE },
      { "saves/snes/w.srm", ONE }, XY, { NULL, NULL } };
   static const struct entry cores[]   = {
      { "saves/gb/p.srm", ONE }, { "saves/gba/q.srm", ONE },
      { "saves/md/r.srm", ONE }, { "saves/snes/w.srm", ONE }, { NULL, NULL } };
   static const struct entry no_p[]    = { { "saves/gba/q.srm", ONE },
      { "saves/md/r.srm", ONE }, { "saves/snes/w.srm", ONE }, { NULL, NULL } };
#undef XY
#undef TOP
   static const struct stored empty[]  = { { NULL, NULL } };
   static const struct stored ones[]   = {
      { "saves/a.srm", "one" }, { "saves/b.srm", "one" },
      { "saves/gb/p.srm", "one" }, { "saves/gba/q.srm", "one" },
      { "saves/md/r.srm", "one" }, { "saves/snes/w.srm", "one" },
      { "saves/snes/x.srm", "one" }, { "saves/snes/y.srm", "one" }, { NULL, NULL } };
   static const char *saves[]          = {
      "a.srm", "b.srm", "snes/w.srm", "snes/x.srm", "snes/y.srm" };
   static const char *core_saves[]     = {
      "gb/p.srm", "gba/q.srm", "md/r.srm", "snes/w.srm" };
   /* Of the first sync's files, those from @from to @to are lost and one is
    * begun anew */
   static const struct {
      const char *name, **files;
      const struct entry *server, *local;
      const char *anew, *sent;
      unsigned count, from, to;
   } lanes[] = {
      { "noted, one directory lost", saves, all, no_w, "snes/w.srm", "", 5, 2, 5 },
      { "noted, all lost", saves, all, no_a, "a.srm", "", 5, 0, 5 },
      { "noted, all lost, one in each directory", core_saves, cores, no_p,
         "gb/p.srm", "", 4, 0, 4 },
      /* One deleted says nothing of a save played in another directory */
      { "noted, one deleted, another played", saves, a_new, a_new, "a.srm",
         "saves/a.srm ", 5, 3, 4 } };
   unsigned i, n;

   for (n = 0; n < sizeof(lanes) / sizeof(lanes[0]); n++)
   {
      for (i = 0; i < lanes[n].count; i++)
         put(lanes[n].files[i], "one");
      unlisted = empty;
      server   = SERVER_REFUSES;
      WANT(none, none, true);
      diff("noted, first sync cut off", NULL, none, 0);
      server   = SERVER_OK;
      unlisted = ones;
      for (i = lanes[n].from; i < lanes[n].to; i++)
         put(lanes[n].files[i], NULL);
      put(lanes[n].anew, "new");
      memset(want_server, 0, sizeof(want_server));
      memset(want_local, 0, sizeof(want_local));
      for (i = 0; lanes[n].server[i].key; i++)
         want_server[i] = lanes[n].server[i];
      for (i = 0; lanes[n].local[i].key; i++)
         want_local[i]  = lanes[n].local[i];
      want_failure = !*lanes[n].sent;
      diff(lanes[n].name, NULL, NULL, 0);
      CHECK(!strcmp(sent, lanes[n].sent) && !*deleted);
      unlisted = NULL;
      for (i = 0; i < lanes[n].count; i++)
         put(lanes[n].files[i], NULL);
   }

   /* A directory that is new on a synced device */
   for (i = 0; i < 5; i++)
      put(saves[i], "one");
   server = SERVER_REFUSES;
   wrote  = true;
   WANT(top, top, true);
   diff("noted, new directory cut off", top, top, 0);
   server = SERVER_OK;
   wrote  = false;
   for (i = 3; i < 5; i++)
      put(saves[i], NULL);
   put("snes/w.srm", "new");
   refuse = "saves/snes/w.srm";
   there  = ones;
   WANT(top_w, top, true);
   diff("noted, new directory lost", top, NULL, 0);
   CHECK(!strcmp(sent, "saves/snes/w.srm ") && !*deleted);
   refuse = NULL;
   there  = NULL;
   for (i = 0; i < 5; i++)
      put(saves[i], NULL);
}

/* Deletes the backups made so far, and says how many there were */
static unsigned drop_backups(void)
{
   char                dir[160];
   unsigned            i, n = 0;
   struct dir_listing *backups;
   snprintf(dir, sizeof(dir), "%s/cloud_backups/saves", directory);
   backups = dir_paths_new(dir, NULL, false, false, true, true);
   for (i = 0; backups && i < backups->size; i++, n++)
      filestream_delete(backups->entries[i].name);
   dir_listing_free(backups);
   return n;
}

/* What another device deletes while a directory is held is deleted here once
 * it is back, and not sent again: also after a choice, and where there was
 * none to make any more */
static void followed_lanes(void)
{
#define TOP { "saves/a.srm", ONE }, { "saves/b.srm", ONE }, { "saves/c.srm", ONE }
#define USB(w, y, was) { "saves/usb/w.srm", w }, { "saves/usb/x.srm", w }, \
      { "saves/usb/y.srm", y, NULL, was }, { "saves/usb/z.srm", y, NULL, was }, { NULL, NULL }
   static const struct entry had[]       = { TOP, USB(ONE, ONE, NULL) };
   static const struct entry some[]      = { TOP, USB(ONE, "", NULL) };
   static const struct entry some_lost[] = { TOP, USB(ONE, "", ONE) };
   static const struct entry none[]      = { TOP, USB("", "", NULL) };
   static const struct entry none_lost[] = { TOP, USB("", "", ONE) };
#undef USB
#undef TOP
   static const struct stored ones[]     = {
      { "saves/usb/w.srm", "one" }, { "saves/usb/x.srm", "one" }, { NULL, NULL } };
   static const char *names[] = { "usb/w.srm", "usb/x.srm", "usb/y.srm", "usb/z.srm" };
   char     path[160];
   unsigned i, k;

   server = SERVER_OK;
   put("a.srm", "one");
   put("b.srm", "one");
   put("c.srm", "one");
   /* Held for how many are gone, as the directory is not empty */
   put("usb/w.tmp", "one");
   wrote = destructive = true;
   for (i = 0; i < 4; i++)
   {
      int before = failures;
      WANT(had, had, true);
      diff("followed, held", had, had, 0);
      CHECK(!*sent && !*deleted && !strcmp(title, "gone: saves/usb"));
      served = ones;
      if (i == 0)
         WANT(some, had, true);
      else if (i == 1)
         WANT(none, none_lost, false);
      else if (i == 2)
         WANT(some, some_lost, false);
      else
         WANT(none, none_lost, false);
      diff("followed, deleted there", i == 3 ? none : some, NULL, i == 3 ? 0 : (int)i);
      CHECK(!*sent && !strcmp(deleted, i == 1 ? "saves/usb/w.srm saves/usb/x.srm " : ""));
      CHECK(recorded_held() == !i);
      diff("followed, again", i % 2 ? none : some, NULL, 0);
      CHECK(!*sent && !*deleted);
      /* What Keep Local deleted there is new again, and no matter here */
      for (k = i == 1 ? 2 : 0; k < 4; k++)
         put(names[k], "one");
      if (i % 2)
         WANT(none, none, false);
      else
         WANT(some, some, false);
      diff("followed, back", i % 2 ? none : some, NULL, 0);
      CHECK(!*sent && !*deleted);
      for (k = 0; k < 4; k++)
      {
         snprintf(path, sizeof(path), "%s/disk/%s", directory, names[k]);
         CHECK(path_is_valid(path) == (!(i % 2) && k < 2));
         put(names[k], NULL);
      }
      if (failures != before)
         fprintf(stderr, "  in \"followed\", %u\n", i);
   }
   served = NULL;
   wrote  = destructive = false;
   snprintf(path, sizeof(path), "%s/manifest.local", directory);
   filestream_delete(path);
   put("usb/w.tmp", NULL);
   put("a.srm", NULL);
   put("b.srm", NULL);
   put("c.srm", NULL);
}

/* What a choice does with files that are back in a held directory: nobody
 * was told of a conflict in those */
static void unheld_lanes(void)
{
#define FILES(a, x) { "saves/a.srm", a }, { "saves/b.srm", ONE }, \
      { "saves/snes/x.srm", x }, YZ
#define YZ { "saves/snes/y.srm", ONE }, { "saves/snes/z.srm", ONE }
   static const struct entry was[]   = { FILES(ONE, ONE), { NULL, NULL } };
   static const struct entry a_new[] = { FILES(NEW, ONE), { NULL, NULL } };
   static const struct entry x_two[] = { FILES(ONE, TWO), { NULL, NULL } };
   static const struct entry x_new[] = { FILES(ONE, NEW), { NULL, NULL } };
   static const struct entry no_x[]  = { { "saves/a.srm", ONE },
      { "saves/b.srm", ONE }, YZ, { NULL, NULL } };
   static const struct entry a_no_x[] = { { "saves/a.srm", NEW },
      { "saves/b.srm", ONE }, YZ, { NULL, NULL } };
#undef YZ
#undef FILES
   static const struct stored ones[] = { { "saves/snes/x.srm", "one" },
      { "saves/snes/y.srm", "one" }, { "saves/snes/z.srm", "one" }, { NULL, NULL } };
   static const struct stored twos[] = { { "saves/snes/x.srm", "two" }, { NULL, NULL } };
   int i;
#define SNES(x, y, z) do { put("snes/x.srm", x); put("snes/y.srm", y); \
      put("snes/z.srm", z); } while (0)
#define LOST(name) do { SNES(NULL, NULL, NULL); WANT(was, was, true); \
      diff(name, was, was, 0); CHECK(!strcmp(title, "gone: saves/snes")); } while (0)
#define CONFLICT(n) CHECK(!*deleted && fetches == (n) \
      && !strcmp(title, "Cloud Sync finished with conflicts"))

   server = SERVER_OK;
   put("a.srm", "one");
   put("b.srm", "one");
   wrote  = true;
   served = ones;

   /* Keep Server brings back the missing one, and the next one is for the
    * other */
   LOST("unheld");
   SNES("new", "one", NULL);
   WANT(was, no_x, true);
   diff("unheld, keep server", was, NULL, 2);
   CONFLICT(1);
   CHECK(!*sent);
   WANT(was, was, false);
   diff("unheld, keep server again", was, NULL, 2);
   CHECK(!*sent && !*deleted && fetches == 1);

   LOST("unheld, all back");
   SNES("new", "one", "one");
   WANT(was, no_x, true);
   diff("unheld, all back, keep server", was, NULL, 2);
   CONFLICT(0);
   CHECK(!*sent);

   /* Keep Local was told of the directory */
   LOST("unheld, all back again");
   SNES("new", "one", "one");
   WANT(x_new, x_new, false);
   diff("unheld, all back, keep local", was, NULL, 1);
   CHECK(!strcmp(sent, "saves/snes/x.srm ") && !*deleted && !fetches);

   /* One that only another device changed is that device's, whatever the
    * choice */
   served = twos;
   for (i = 0; i < 3; i++)
   {
      LOST("unheld, changed there");
      SNES("one", "one", "one");
      WANT(x_two, x_two, false);
      diff("unheld, changed there, all back", x_two, NULL, i);
      CHECK(!*sent && !*deleted && fetches == 1);
   }

   /* nor for a hold that no sync had told of */
   SNES(NULL, NULL, NULL);
   put("a.srm", "new");
   manifest_again = NULL;
   WANT(a_new, a_new, true);
   diff("unheld, cut short", was, was, 0);
   SNES("new", "one", "one");
   manifest_again = "";
   WANT(a_new, a_no_x, true);
   wrote = false;
   diff("unheld, not told, keep local", was, NULL, 1);
   CONFLICT(0);
   CHECK(!strcmp(sent, "saves/a.srm "));

   SNES(NULL, NULL, NULL);
   put("a.srm", NULL);
   put("b.srm", NULL);
   served = NULL;
   /* What the downloads replaced */
   CHECK(drop_backups() == 4);
#undef CONFLICT
#undef LOST
#undef SNES
}

static void note_title(retro_task_t *task, const char *msg, unsigned prio,
      unsigned duration, bool flush)
{
   (void)prio; (void)duration; (void)flush;
   if (task->title && msg)
      strlcpy(title, task->title, sizeof(title));
}

/* Keep Local pressed for a.srm, a conflict, while the sync runs that finds
 * a directory lost: it is for what the player knew of */
static void choice_lane(void)
{
#define ROW(k, h) "{\"path\":\"saves/" k "\",\"hash\":\"" h "\"}"
#define ROWS(h) "[" ROW("a.srm", h) "," ROW("b.srm", ONE) "," \
      ROW("c.srm", ONE) "," ROW("snes/x.srm", ONE) "," ROW("snes/y.srm", ONE) "," ROW("snes/z.srm", ONE) "]"
   static const char *names[]   = { "a.srm", "b.srm", "snes/x.srm",
      "snes/y.srm", "snes/z.srm", "c.srm" };
   char     root_path[160], manifest[160];
   unsigned i, step;

   server          = SERVER_OK;
   manifest_again  = ROWS(ONE);
   pushed          = (settings_t*)calloc(1, sizeof(*pushed));
   CHECK(pushed != NULL);
   if (!pushed)
      return;
   pushed->bools.cloud_sync_enable          = true;
   pushed->bools.cloud_sync_sync_save_files = true;
   strlcpy(pushed->paths.directory_core_assets, directory,
         sizeof(pushed->paths.directory_core_assets));
   snprintf(root_path, sizeof(root_path), "%s/disk", directory);
   save_dir = root_path;
   for (i = 0; i < 6; i++)
      put(names[i], i ? "one" : "new");

   task_queue_init(false, note_title);
   for (step = 0; step < 3; step++)
   {
      *sent = *deleted = *title = '\0';
      if (step == 1)
         for (i = 2; i < 5; i++)
            put(names[i], NULL);
      if (step < 2)
         CHECK(task_push_cloud_sync(NULL, NULL));
      if (step)
         task_push_cloud_sync_resolve_keep_local();
      begins = 0;
      for (i = 0; i < 1000; i++)
         task_queue_check();
      CHECK(begins == (step == 1 ? 2 : 1) && begun_mode == (step ? 1 : 0));
      if (step == 0)
         CHECK(!*sent && !*deleted && !strcmp(title, "Cloud Sync finished with conflicts"));
      if (step == 1)
         CHECK(!strcmp(sent, "saves/a.srm ") && !*deleted && !strcmp(title, "gone: saves/snes"));
      manifest_again = step ? ROWS(NEW) : ROWS(ONE);
      /* and pressed again once told */
      if (step == 2)
         CHECK(strstr(deleted, "saves/snes/x.srm ") && !strcmp(title, "Cloud Sync finished"));
   }

   /* The files are back, one begun anew, and Keep Server is pressed twice:
    * that one was no conflict yet at either */
   for (step = 0; step < 3; step++)
   {
      for (i = 2; i < 5; i++)
         put(names[i], step == 1 ? NULL : step == 2 && i == 2 ? "new" : "one");
      if (step < 2)
         CHECK(task_push_cloud_sync(NULL, NULL));
      for (i = 0; step == 2 && i < 2; i++)
         task_push_cloud_sync_resolve_keep_server();
      for (i = 0; i < 1000; i++)
         task_queue_check();
      CHECK(!pending_count && !strcmp(title, step == 0 ? "Cloud Sync finished"
            : step == 1 ? "gone: saves/snes" : "Cloud Sync finished with conflicts"));
   }
   task_queue_deinit();

   for (i = 0; i < 6; i++)
      put(names[i], NULL);
   snprintf(manifest, sizeof(manifest), "%s/manifest.local", directory);
   filestream_delete(manifest);
   snprintf(manifest, sizeof(manifest), "%s/%s", directory, CLOUD_SYNC_SERVER_MANIFEST);
   filestream_delete(manifest);
   free(pushed);
   pushed         = NULL;
   manifest_again = "";
#undef ROWS
#undef ROW
}

/* Server A, or with @other the one that is not A in just this */
enum { BY_URL, BY_ACCOUNT, BY_DRIVER, BY_BUCKET, BY_DOMAIN, BY_PORT, SERVER_PAIRS };
static void go_to(int by, bool other)
{
   settings_t *s = pushed;
   strlcpy(s->arrays.webdav_url, by == BY_URL && other ? "http://b/dav" : "http://a/dav",
         sizeof(s->arrays.webdav_url));
   strlcpy(s->arrays.webdav_username, by == BY_ACCOUNT && other ? "bob" : "ann",
         sizeof(s->arrays.webdav_username));
   strlcpy(s->arrays.s3_url, by == BY_BUCKET && other ? "https://b.example" : "https://a.example",
         sizeof(s->arrays.s3_url));
   strlcpy(s->arrays.smb_client_workgroup, by == BY_DOMAIN && other ? "B" : "A",
         sizeof(s->arrays.smb_client_workgroup));
   s->uints.nfs_port = by == BY_PORT && other ? 2050 : 2049;
   strlcpy(s->arrays.cloud_sync_driver, by == BY_BUCKET || (by == BY_DRIVER && other)
         ? "s3" : by == BY_DOMAIN ? "smb" : by == BY_PORT ? "nfs" : "webdav",
         sizeof(s->arrays.cloud_sync_driver));
}

static bool any_task(retro_task_t *task, void *data)
{ (void)task; (void)data; return true; }

/* Until every sync is through */
static void settle(void)
{
   task_finder_data_t find;
   unsigned           i;
   find.func     = any_task;
   find.userdata = NULL;
   for (i = 0; i < 5000 && task_queue_find(&find); i++)
   {
      task_queue_check();
      while (pending_count)
         answer((task_cloud_sync_fetch_state_t*)pending[--pending_count]);
      if (task_queue_is_threaded())
         retro_sleep(1);
   }
   CHECK(!task_queue_find(&find));
}

static void none_so_far(void)
{
   *sent  = *deleted = *title = '\0';
   begins = fetches  = manifest_reads = manifest_writes = 0;
}

static unsigned told;
static bool     told_failed;
static void on_told(retro_task_t *task, void *data, void *ud, const char *error)
{
   (void)task; (void)data; (void)ud;
   told++;
   told_failed = error != NULL;
}

#define ROW(k, h) "{\"path\":\"saves/" k "\",\"hash\":\"" h "\"}"
#define ROWS "[" ROW("a.srm", ONE) "," ROW("b.srm", ONE) "," \
      ROW("c.srm", ONE) "," ROW("d.srm", ONE) "]"
static const struct stored four_files[] = { { "saves/a.srm", "one" },
   { "saves/b.srm", "one" }, { "saves/c.srm", "one" }, { "saves/d.srm", "one" }, { NULL } };
static char pushed_root[2][160], pushed_manifest[160];
static void put_saves(const char *where, const char *d, const char *e);

static bool real_syncs(bool threaded)
{
   static const char *const names[] = { "disk", "disk2" };
   unsigned i;
   if (!(pushed = (settings_t*)calloc(1, sizeof(*pushed))))
   {
      CHECK(pushed != NULL);
      return false;
   }
   server         = SERVER_OK;
   manifest_again = ROWS;
   served         = four_files;
   pushed->bools.cloud_sync_enable          = true;
   pushed->bools.cloud_sync_sync_save_files = true;
   strlcpy(pushed->paths.directory_core_assets, directory,
         sizeof(pushed->paths.directory_core_assets));
   for (i = 0; i < 2; i++)
      snprintf(pushed_root[i], sizeof(pushed_root[i]), "%s/%s", directory, names[i]);
   snprintf(pushed_manifest, sizeof(pushed_manifest), "%s/manifest.local", directory);
   save_dir = pushed_root[0];
   task_queue_init(threaded, note_title);
   return true;
}

static void real_syncs_done(void)
{
   char path[160];
   task_queue_deinit();
   put_saves("disk2", NULL, NULL);
   put_saves("disk", NULL, NULL);
   put("a.srm", NULL);
   put("b.srm", NULL);
   put("c.srm", NULL);
   synced = "disk2";
   put("a.srm", NULL);
   put("b.srm", NULL);
   put("c.srm", NULL);
   synced = "disk";
   filestream_delete(pushed_manifest);
   snprintf(path, sizeof(path), "%s/%s", directory, CLOUD_SYNC_SERVER_MANIFEST);
   filestream_delete(path);
   drop_backups();
   free(pushed);
   pushed         = NULL;
   save_dir       = NULL;
   served         = NULL;
   manifest_again = "";
}

/* The server is changed between Sync Now and the sync's begin. Its history
 * is the first server's, with a save that was deleted here since. */
static void queued_lanes(bool threaded)
{
   int by;
   if (!real_syncs(threaded))
      return;
   for (by = 0; by < SERVER_PAIRS; by++)
   {
      void   *was = NULL, *now = NULL;
      int64_t was_len = 0, now_len = 0;

      filestream_delete(pushed_manifest);
      put_saves("disk", "one", NULL);
      go_to(by, false);
      none_so_far();
      CHECK(task_push_cloud_sync(NULL, NULL));
      settle();
      CHECK(!*sent && !*deleted && !fetches);
      CHECK(filestream_read_file(pushed_manifest, &was, &was_len));
      put("d.srm", NULL);

      none_so_far();
      told = 0;
      CHECK(task_push_cloud_sync(on_told, NULL));
      go_to(by, true);
      settle();
      CHECK(!begins && !manifest_reads && !manifest_writes);
      CHECK(!*deleted);
      CHECK(!*sent && !fetches);
      CHECK(told == 1 && told_failed);
      CHECK(!strcmp(title, "Cloud Sync cancelled: the server was changed"));
      CHECK(     filestream_read_file(pushed_manifest, &now, &now_len)
            && now_len == was_len && !memcmp(now, was, (size_t)was_len));
      free(was);
      free(now);

      /* Changed and changed back, it is the one the sync is for */
      go_to(by, false);
      none_so_far();
      CHECK(task_push_cloud_sync(on_told, NULL));
      go_to(by, true);
      go_to(by, false);
      settle();
      CHECK(begins == 1 && told == 2 && !told_failed);
      CHECK(!*sent && !fetches && !strcmp(deleted, "saves/d.srm "));

      /* The next sync goes to the other, for the first time */
      go_to(by, true);
      none_so_far();
      CHECK(task_push_cloud_sync(on_told, NULL));
      settle();
      CHECK(begins == 1 && told == 3 && !told_failed);
      CHECK(!*sent && !*deleted && fetches == 1);

      /* Sync Now with the first again, before a sync with this one has
       * begun: that one is dropped, and does not take it along */
      put("d.srm", NULL);
      none_so_far();
      CHECK(task_push_cloud_sync(on_told, NULL));
      go_to(by, false);
      CHECK(task_push_cloud_sync(NULL, NULL));
      settle();
      CHECK(begins == 1 && told == 4 && told_failed);
      CHECK(!*sent && !*deleted && fetches == 1);
   }
   real_syncs_done();
}

/* The driver of a sync is that of the settings, which a game's overrides
 * can have changed without selecting it */
static void selected_lane(void)
{
   if (!real_syncs(false))
      return;
   go_to(BY_DRIVER, false);
   cloud_sync_find_driver("s3", NULL, false);
   CHECK(task_push_cloud_sync(NULL, NULL));
   CHECK(!strcmp(captured, "webdav") && !strcmp(captured_url, "http://a/dav"));
   settle();
   real_syncs_done();
}

/* What is asked for while a sync with server A runs, and what happens
 * before that one is through */
static void pending_lanes(bool threaded)
{
   enum { PLAIN = 0, LOCAL = 1, REMOTE = 2 };
   enum { NOTHING = 0, SERVER_AFTER = 1, SERVER_BEFORE = 2, SERVER_BACK = 4,
      DIR_AFTER = 8, DIR_BEFORE = 16, RESET = 32, CANCEL = 64, QUIT = 128,
      THEN_PLAIN = 256, ENDED = 512 };
   /* @runs: the syncs that begin after the first, and how the last does */
   static const struct { int asked, what; unsigned runs; int mode; } t[] = {
      { LOCAL,  NOTHING, 1, LOCAL },
      { REMOTE, NOTHING, 1, REMOTE },
      { LOCAL,  THEN_PLAIN, 1, LOCAL },
      { REMOTE, THEN_PLAIN, 1, REMOTE },
      { LOCAL,  SERVER_BACK, 1, LOCAL },
      { REMOTE, SERVER_BACK, 1, REMOTE },
      { LOCAL,  SERVER_AFTER, 0, 0 },
      { REMOTE, SERVER_AFTER, 0, 0 },
      { LOCAL,  SERVER_BEFORE, 0, 0 },
      { REMOTE, SERVER_BEFORE, 0, 0 },
      { LOCAL,  DIR_AFTER, 0, 0 },
      { REMOTE, DIR_AFTER, 0, 0 },
      { LOCAL,  DIR_BEFORE, 0, 0 },
      { REMOTE, DIR_BEFORE, 0, 0 },
      { LOCAL,  RESET, 0, 0 },
      { REMOTE, RESET, 0, 0 },
      { LOCAL,  CANCEL, 0, 0 },
      { REMOTE, CANCEL, 0, 0 },
      { LOCAL,  QUIT, 0, 0 },
      { REMOTE, QUIT, 0, 0 },
      /* The next sync is there already, and has a hold of its own */
      { LOCAL,  ENDED, 1, PLAIN },
      { REMOTE, ENDED, 1, PLAIN },
      /* No choice is made for the server that is there now */
      { LOCAL,  SERVER_AFTER | THEN_PLAIN, 1, PLAIN },
      { REMOTE, SERVER_BEFORE | THEN_PLAIN, 1, PLAIN },
      { LOCAL,  DIR_AFTER | THEN_PLAIN, 1, PLAIN },
      { PLAIN,  NOTHING, 1, PLAIN },
      { PLAIN,  SERVER_BEFORE, 1, PLAIN },
      { PLAIN,  SERVER_AFTER, 0, 0 },
      /* A save just closed is still sent on the way out */
      { PLAIN,  RESET, 1, PLAIN },
      { PLAIN,  QUIT, 1, PLAIN } };
   unsigned i;

   if (!real_syncs(threaded))
      return;
   for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
   {
      int          what   = t[i].what;
      unsigned     before = failures, k;
      const char  *sends, *has;

      /* a.srm is a conflict in either directory, and nothing else is */
      filestream_delete(pushed_manifest);
      put_saves("disk2", "one", NULL);
      put("a.srm", "two");
      put_saves("disk", "one", NULL);
      put("a.srm", "new");
      save_dir = pushed_root[0];
      quitting = false;
      *not_run = '\0';
      go_to(BY_URL, false);
      none_so_far();
      if (what & ENDED)
         hold_end   = true;
      else
         hold_begin = true;
      CHECK(task_push_cloud_sync(NULL, NULL));
      for (k = 0; k < 2000 && !held_cb; k++)
      {
         task_queue_check();
         if (threaded)
            retro_sleep(1);
      }

      if (what & SERVER_BEFORE)
         go_to(BY_URL, true);
      if (what & DIR_BEFORE)
         save_dir = pushed_root[1];
      if (t[i].asked == LOCAL)
         task_push_cloud_sync_resolve_keep_local();
      else if (t[i].asked == REMOTE)
         task_push_cloud_sync_resolve_keep_server();
      else
         CHECK(task_push_cloud_sync(NULL, NULL));
      if (what & (SERVER_AFTER | SERVER_BACK))
         go_to(BY_URL, true);
      if (what & SERVER_BACK)
         go_to(BY_URL, false);
      if (what & DIR_AFTER)
         save_dir = pushed_root[1];
      if (what & THEN_PLAIN)
         CHECK(task_push_cloud_sync(NULL, NULL));
      if (what & RESET)
         task_queue_reset();
      if (what & CANCEL)
         task_queue_cancel_task(held_ud);
      quitting = (what & QUIT) != 0;
      let_go();
      if (what & ENDED)
         CHECK(task_push_cloud_sync(NULL, NULL));
      settle();

      CHECK(begins == 1 + t[i].runs && begun_mode == t[i].mode);
      /* A sync that is dropped says why, and that is so */
      {
         const char *why = t[i].runs && !(what & ENDED) ? NULL
            : what & QUIT ? "RetroArch is closing"
            : what & (RESET | CANCEL) ? "that one was cancelled"
            : what & ENDED ? "another has begun since"
            : t[i].asked ? "the server or a directory was changed since"
            : "the server was changed since";
         /* Asked for with the other server there already: turned away at once */
         if (t[i].asked && (what & (SERVER_BEFORE | DIR_BEFORE)))
            why = NULL;
         CHECK(why ? strstr(not_run, why) != NULL : !*not_run);
      }
      has   = t[i].mode == REMOTE ? "one" : "new";
      sends = t[i].mode == LOCAL ? "saves/a.srm " : "";
      CHECK(!strcmp(sent, sends) && !*deleted && fetches == (t[i].mode == REMOTE ? 1u : 0u));
      {
         char path[320];
         snprintf(path, sizeof(path), "%s/a.srm", pushed_root[0]);
         CHECK(holds(path, has));
         snprintf(path, sizeof(path), "%s/a.srm", pushed_root[1]);
         CHECK(holds(path, "two"));
      }
      /* and nothing of it is left for the next */
      quitting = false;
      go_to(BY_URL, false);
      save_dir = pushed_root[0];
      none_so_far();
      CHECK(task_push_cloud_sync(NULL, NULL));
      settle();
      CHECK(begins == 1 && !begun_mode);
      drop_backups();
      if (failures != before)
         fprintf(stderr, "FAIL pending lane %u: asked %d, then %d%s\n", i,
               t[i].asked, what, threaded ? ", threaded" : "");
   }
   real_syncs_done();
}
#undef ROWS
#undef ROW

/* Another directory than at the last sync, with an older copy of one file
 * and without the other */
static void moved_lanes(void)
{
   static const struct entry both[]    = {
      { "saves/a.srm", ONE }, { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry b_only[]  = {
      { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry unknown[] = { { "saves/a.srm", ONE },
      { "saves/b.srm", TWO }, { "sync-root/states", ONE }, { NULL, NULL } };
   static const struct stored files[]  = {
      { "saves/a.srm", "one" }, { "saves/b.srm", "two" }, { NULL, NULL } };
   char one[33], other[33];
   int i;

   server = SERVER_OK;
   served = files;
   put("a.srm", "one");
   put("b.srm", "two");
   wrote  = true;
   WANT(both, both, false);
   diff("moved, before", both, both, 0);

   synced = "other";
   put("a.srm", "new");
   WANT(both, b_only, true);
   diff("moved", both, NULL, 0);
   CHECK(!*sent && !*deleted && fetches == 1);
   /* and synced from there as any from then on */
   put("a.srm", "one");
   {
      static const struct entry b_gone[] = {
         { "saves/a.srm", ONE }, { "saves/b.srm", "" }, { NULL, NULL } };
      WANT(both, both, false);
      diff("moved, settled", both, NULL, 0);
      CHECK(!*sent && !fetches);
      put("b.srm", NULL);
      WANT(b_gone, b_gone, false);
      wrote = false;
      diff("moved, a delete there", both, NULL, 0);
      CHECK(!strcmp(deleted, "saves/b.srm "));
   }

   /* Nobody recorded where this one was */
   put("a.srm", "new");
   WANT(both, b_only, true);
   diff("moved, not known from where", both, unknown, 0);
   CHECK(!*sent && !*deleted && fetches == 1);
   /* An older version's manifest: as it was synced then */
   put("a.srm", "one");
   put("b.srm", "two");
   WANT(both, both, false);
   diff("moved, no record", both, both, 0);

   /* A sync that got no answer, and left no manifest either, has noted what
    * it sent: this device's own from the same directory, and from another
    * no more than any file there */
   for (i = 0; i < 2; i++)
   {
      static const struct entry a_new[] = {
         { "saves/a.srm", NEW }, { "saves/b.srm", TWO }, { NULL, NULL } };
      static const struct entry a_two[] = {
         { "saves/a.srm", TWO }, { "saves/b.srm", TWO }, { NULL, NULL } };
      synced = "disk";
      put("a.srm", "new");
      put("b.srm", "two");
      server = SERVER_REFUSES;
      WANT(both, both, true);
      diff("moved, no answer", both, both, 0);
      server = SERVER_OK;
      if (i)
         synced = "other";
      put("a.srm", "two");
      if (i)
         WANT(a_new, b_only, true);
      else
         WANT(a_two, a_two, false);
      diff(i ? "moved, its notes" : "moved, notes of the same", a_new, NULL, 0);
      CHECK(!strcmp(sent, i ? "" : "saves/a.srm ") && !*deleted && !fetches);
   }
   /* Written anew with an older note and cut off at the first directory: no
    * note is left that does not say where it is from */
   synced = "disk";
   put("a.srm", "new");
   server = SERVER_REFUSES;
   wrote  = true;
   WANT(both, both, true);
   diff("moved, one note", both, both, 0);
   put("b.srm", "new");
   wrote      = false;
   want_noted = true;
   diff("moved, two notes", both, NULL, 0);
   want_noted = false;
   server     = SERVER_OK;
   {
      static const struct entry a_new[] = {
         { "saves/a.srm", NEW }, { "saves/b.srm", TWO }, { NULL, NULL } };
      char  path[160];
      char *cut = strstr(noted, " " CS_RECORD);
      CHECK(cut && strstr(noted, " saves/a.srm\n") && strstr(noted, " saves/b.srm\n"));
      while (cut && cut > noted && cut[-1] != '\n')
         cut--;
      snprintf(path, sizeof(path), "%s/" CS_JOURNAL_FILENAME, directory);
      filestream_delete(path);
      if (cut && cut > noted)
         CHECK(filestream_write_file(path, noted, cut - noted));
      synced = "other";
      put("a.srm", "two");
      put("b.srm", "two");
      WANT(a_new, b_only, true);
      diff("moved, notes cut off", a_new, NULL, 0);
      CHECK(!*sent && !*deleted && !fetches);
   }
   put("a.srm", NULL);
   put("b.srm", NULL);
   synced = "disk";
   put("a.srm", NULL);
   put("b.srm", NULL);
   /* Nor was the new directory ever held */
   wrote = true;
   WANT(both, both, true);
   diff("moved, held before", both, both, 0);
   CHECK(!strcmp(title, "gone: saves"));
   synced = "other";
   put("a.srm", "new");
   wrote = false;
   WANT(both, both, false);
   diff("moved, held", both, NULL, 2);
   CHECK(!*sent && !*deleted && fetches == 2 && drop_backups() == 1);
   put("a.srm", NULL);
   put("b.srm", NULL);
   synced = "disk";
   served = NULL;

   task_cloud_sync_dir_id(one, "/x/saves");
   task_cloud_sync_dir_id(other, "/x/saves/");
   CHECK(!strcmp(one, other));
   task_cloud_sync_dir_id(other, "/x/save");
   CHECK(strcmp(one, other));
}

/* A directory of this run or of this game only is left out */
static void temporary_lanes(void)
{
   static const struct entry both[]  = {
      { "saves/a.srm", ONE }, { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry a_new[] = {
      { "saves/a.srm", NEW }, { "saves/b.srm", TWO }, { NULL, NULL } };
   int i;

   server = SERVER_OK;
   put("a.srm", "one");
   put("b.srm", "two");
   wrote  = true;
   WANT(both, both, false);
   diff("temporary, before", both, both, 0);

   synced = "other";
   put("c.srm", "new");
   for (i = 0; i < 2; i++)
   {
      save_dir_set = !i;
      overridden   = i;
      WANT(both, both, false);
      diff(i ? "temporary, an override" : "temporary, the command line",
            both, NULL, 0);
      CHECK(!*sent && !*deleted && !fetches);
   }
   put("c.srm", NULL);

   /* The other one is where it was; a flag alone leaves nothing out */
   synced = "disk";
   put("a.srm", "new");
   WANT(a_new, a_new, false);
   diff("temporary, the same directory", both, NULL, 0);
   CHECK(!strcmp(sent, "saves/a.srm ") && !*deleted && !fetches);
   overridden = false;
   wrote      = false;
   WANT(a_new, a_new, false);
   diff("temporary, after", a_new, NULL, 0);
   CHECK(!*sent && !*deleted && !fetches);
   put("a.srm", NULL);
   put("b.srm", NULL);

   /* An older version's manifest does not say that it is another: what is
    * not there is no delete */
   synced       = "other";
   save_dir_set = true;
   put("a.srm", "one");
   {
      static const struct entry a_only[] = { { "saves/a.srm", ONE }, { NULL, NULL } };
      static const struct entry held[]   = { { "saves/a.srm", ONE },
         { "saves/b.srm", TWO }, { "sync-held/saves/", "new" }, { NULL, NULL } };
      static const struct stored files[] = {
         { "saves/a.srm", "one" }, { "saves/b.srm", "two" }, { NULL, NULL } };
      WANT(both, a_only, true);
      diff("temporary, no record", both, both, 0);
      CHECK(!*sent && !*deleted && fetches == 1);
      served = files;
      put("a.srm", "new");
      WANT(both, both, false);
      diff("temporary, held", both, held, 2);
      CHECK(!*sent && !*deleted && fetches == 2 && drop_backups() == 1);
      served = NULL;
      put("b.srm", NULL);
   }
   put("a.srm", NULL);

   /* Where the player keeps them is known still after another server, and
    * from a first sync that was cut off */
   {
      static const struct entry none[] = { { NULL, NULL } };
      struct entry cut_off[2];
      char         id[33], path[160];

      synced       = "disk";
      save_dir_set = false;
      put("a.srm", "one");
      put("b.srm", "two");
      wrote        = true;
      server_id    = "1";
      WANT(both, both, false);
      diff("temporary, one server", both, both, 0);
      synced       = "other";
      save_dir_set = true;
      server_id    = "2";
      WANT(both, none, false);
      for (i = 0; i < 2; i++)
      {
         wrote = !i;
         diff(i ? "temporary, another server since" : "temporary, another server",
               both, NULL, 0);
         CHECK(!*sent && !*deleted && !fetches);
      }
      /* or where a sync with another was cut off since */
      memset(cut_off, 0, sizeof(cut_off));
      cut_off[0].key  = "sync-server";
      cut_off[0].hash = "2";
      synced       = "disk";
      save_dir_set = false;
      server_id    = "1";
      wrote        = true;
      WANT(both, both, false);
      diff("temporary, one server again", both, both, 0);
      synced       = "other";
      save_dir_set = true;
      journaled    = cut_off;
      wrote        = false;
      WANT(both, none, false);
      diff("temporary, another server cut off", both, NULL, 0);
      CHECK(!*sent && !*deleted && !fetches);
      journaled    = NULL;
      server_id    = "";

      snprintf(path, sizeof(path), "%s/disk", directory);
      task_cloud_sync_dir_id(id, path);
      memset(cut_off, 0, sizeof(cut_off));
      cut_off[0].key  = "sync-root/saves";
      cut_off[0].hash = id;
      journaled       = cut_off;
      for (i = 0; i < 2; i++)
      {
         wrote     = !i;
         diff(i ? "temporary, cut off before, again" : "temporary, cut off before",
               both, NULL, 0);
         CHECK(!*sent && !*deleted && !fetches);
         journaled = NULL;
      }
      synced = "disk";
      put("a.srm", NULL);
      put("b.srm", NULL);
   }
   save_dir_set = false;
   synced       = "disk";
}

static void leave_manifest(const struct entry *manifest)
{
   char path[160];
   snprintf(path, sizeof(path), "%s/manifest.local", directory);
   filestream_delete(path);
   if (manifest)
   {
      task_cloud_sync_state_t *st = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
      cloud_manifest_t        *m  = manifest_of(manifest);
      strlcpy(st->dir_core_assets, directory, sizeof(st->dir_core_assets));
      CHECK(task_cloud_sync_write_local_manifest(st, m));
      cloud_manifest_free(m);
      free(st);
   }
}

static void put_in(const char *dir, const char *name, const char *text)
{
   const char *was = synced;
   synced          = dir;
   put(name, text);
   synced          = was;
}

/* A directory that is used while the drive of another is away is left out,
 * with any choice, and the other goes on from where it was */
static void away_lanes(void)
{
   static const struct entry had[]   = {
      { "saves/a.srm", ONE },    { "saves/b.srm", TWO },
      { "states/a.state", ONE }, { "states/b.state", TWO }, { NULL, NULL } };
   static const struct entry newer[] = {
      { "saves/a.srm", ONE },    { "saves/b.srm", NEW },
      { "states/a.state", ONE }, { "states/b.state", NEW }, { NULL, NULL } };
   static const struct entry a_gone[] = {
      { "saves/a.srm", "" },     { "saves/b.srm", NEW },
      { "states/a.state", "" },  { "states/b.state", NEW }, { NULL, NULL } };
   static const struct stored files[] = {
      { "saves/b.srm", "new" },  { "states/b.state", "new" }, { NULL, NULL } };
   char played[2][160];
   int  which, mode;

   snprintf(played[0], sizeof(played[0]), "%s/other/a.srm", directory);
   snprintf(played[1], sizeof(played[1]), "%s/states_other/a.state", directory);
   server      = SERVER_OK;
   destructive = true;
   for (which = 1; which < 4; which++)
   {
      int before = failures;
      put_in("disk", "a.srm", "one");
      put_in("disk", "b.srm", "two");
      put_in("states", "a.state", "one");
      put_in("states", "b.state", "two");
      synced      = "disk";
      states_in   = "states";
      wrote       = true;
      WANT(had, had, false);
      diff("away, before", had, had, 0);
      CHECK(!*sent && !*deleted && !fetches);

      /* Played there, while another device has sent newer ones */
      put_in("other", "a.srm", "new");
      put_in("states_other", "a.state", "new");
      saves_away  = (which & 1) != 0;
      states_away = (which & 2) != 0;
      synced      = saves_away  ? "other"        : "disk";
      states_in   = states_away ? "states_other" : "states";
      served      = files;
      for (mode = 0; mode < 3; mode++)
      {
         WANT(newer, had, false);
         if (!saves_away)
            want_local[1].hash = NEW;
         if (!states_away)
            want_local[3].hash = NEW;
         diff("away", newer, NULL, mode);
         CHECK(!*sent && !*deleted && fetches == (unsigned)(!mode && which != 3));
         CHECK(!strcmp(title, "Cloud Sync finished"));
      }

      saves_away  = states_away = false;
      synced      = "disk";
      states_in   = "states";
      WANT(newer, newer, false);
      diff("away, back", newer, NULL, 0);
      CHECK(!*sent && !*deleted && fetches == (which == 3 ? 2u : 1u));
      CHECK(!strcmp(title, "Cloud Sync finished"));
      CHECK(holds(played[0], "new") && holds(played[1], "new"));
      /* What is deleted since was here */
      put_in("disk", "a.srm", NULL);
      put_in("states", "a.state", NULL);
      WANT(a_gone, a_gone, false);
      diff("away, back, a delete", newer, NULL, 0);
      CHECK(!*sent && !fetches && !strcmp(deleted, "saves/a.srm states/a.state "));
      if (failures != before)
         fprintf(stderr, "  with %s away\n", which == 1 ? "the saves"
               : which == 2 ? "the states" : "both");
   }
   states_in = NULL;
   put_in("states", "b.state", NULL);
   put_in("states_other", "a.state", NULL);

   /* The drive was pulled first, which is told of: a choice is not for what
    * is left out */
   {
      static const struct entry all[] = { { "saves/a.srm", ONE },
         { "saves/b.srm", TWO }, { "saves/c.srm", ONE }, { NULL, NULL } };
      put("a.srm", "one");
      put("b.srm", "two");
      put("c.srm", "one");
      WANT(all, all, false);
      diff("pulled, before", all, all, 0);
      put("a.srm", NULL);
      put("b.srm", NULL);
      put("c.srm", NULL);
      WANT(all, all, true);
      diff("pulled", all, NULL, 0);
      CHECK(!*sent && !*deleted && !fetches && !strcmp(title, "gone: saves"));
      saves_away = true;
      synced     = "other";
      for (mode = 2; mode >= 0; mode--)
      {
         WANT(all, all, false);
         diff("pulled, then away", all, NULL, mode);
         CHECK(!*sent && !*deleted && !fetches);
         CHECK(!strcmp(title, "Cloud Sync finished"));
      }
      saves_away = false;
      synced     = "disk";
      put("a.srm", "one");
      put("b.srm", "two");
      put("c.srm", "one");
      WANT(all, all, false);
      diff("pulled, back", all, NULL, 0);
      CHECK(!*sent && !*deleted && !fetches && !recorded_held());
      CHECK(!strcmp(title, "Cloud Sync finished"));
   }
   put_in("other", "a.srm", NULL);
   put("a.srm", NULL);
   put("b.srm", NULL);
   put("c.srm", NULL);
   served      = NULL;
   destructive = wrote = false;
   leave_manifest(NULL);
}

static void leave_files(const struct entry *manifest, const char *journal)
{
   char path[160];
   leave_manifest(manifest);
   snprintf(path, sizeof(path), "%s/" CS_JOURNAL_FILENAME, directory);
   filestream_delete(path);
   if (journal)
      CHECK(filestream_write_file(path, journal, strlen(journal)));
}

/* a.srm, b.srm and c.srm in @where, and d.srm and e.srm or not */
static void put_saves(const char *where, const char *d, const char *e)
{
   synced = where;
   put("a.srm", "one");
   put("b.srm", "one");
   put("c.srm", "one");
   put("d.srm", d);
   put("e.srm", e);
}

/* A sync that is cut off having noted what it sent, e.srm, with the
 * manifest as it was, and the next ones, with the saves elsewhere for one
 * or the other. Each with a history of before there were records, with one
 * of now and with none; and with the saves alone or beside another root. */
static void cut_off_lanes(void)
{
   enum { UNTAGGED, TAGGED, NO_HISTORY };
   static const struct entry server_has[] = { { "saves/a.srm", ONE },
      { "saves/b.srm", ONE }, { "saves/c.srm", ONE }, { "saves/d.srm", ONE },
      { "thumbnails/t.png", ONE }, { "thumbnails/u.png", ONE }, { NULL, NULL } };
   static const struct entry t_gone[]     = { { "saves/a.srm", ONE },
      { "saves/b.srm", ONE }, { "saves/c.srm", ONE }, { "saves/d.srm", ONE },
      { "thumbnails/t.png", "" }, { "thumbnails/u.png", ONE }, { NULL, NULL } };
   static const struct stored files[]     = { { "saves/a.srm", "one" },
      { "saves/b.srm", "one" }, { "saves/c.srm", "one" },
      { "saves/d.srm", "one" }, { "thumbnails/t.png", "one" },
      { "thumbnails/u.png", "one" }, { NULL, NULL } };
   static const char *const with[]        = { "untagged", "tagged", "none" };
   task_cloud_sync_state_t *st;
   struct entry known[10], on_server[7];
   char         disk[33], pics[33], path[160], name[96];
   int          history, both;

   snprintf(path, sizeof(path), "%s/disk", directory);
   task_cloud_sync_dir_id(disk, path);
   snprintf(path, sizeof(path), "%s/pics", directory);
   task_cloud_sync_dir_id(pics, path);
   server_id    = ONE;
   effects_only = true;
   wrote        = true;
   for (both = 0; both < 2; both++)
      for (history = UNTAGGED; history <= NO_HISTORY; history++)
      {
         const struct entry *left = history == NO_HISTORY ? NULL : known;
         int n = both ? 6 : 4;
         thumbs = both ? "pics" : NULL;
         memset(known, 0, sizeof(known));
         memset(on_server, 0, sizeof(on_server));
         memcpy(known, server_has, n * sizeof(*known));
         memcpy(on_server, server_has, n * sizeof(*known));
         if (history == TAGGED)
         {
            known[n].key    = "sync-server";
            known[n++].hash = ONE;
            known[n].key    = "sync-root/saves";
            known[n++].hash = disk;
            known[n].key    = "sync-root/thumbnails";
            known[n].hash   = pics;
         }
#define NAME(what) (snprintf(name, sizeof(name), "%s: %s, %s", what, with[history], \
         both ? "two roots" : "one root"), name)

         /* Where the player keeps them, then elsewhere: left out, the other
          * root as ever */
         leave_files(left, NULL);
         synced = "pics";
         put("t.png", "one");
         put("u.png", "one");
         put_saves("disk", "one", "new");
         save_dir_set = false;
         served       = files;
         server       = SERVER_REFUSES;
         diff(NAME("cut off, then elsewhere, before"), on_server, NULL, 0);
         CHECK(!strcmp(sent, "saves/e.srm ") && !*deleted && !fetches);
         leave_manifest(left);
         put("e.srm", NULL);
         server       = SERVER_OK;
         synced       = "pics";
         put("t.png", NULL);
         put_saves("other", NULL, NULL);
         save_dir_set = true;
         diff(NAME("cut off, then elsewhere"), on_server, NULL, 0);
         CHECK(!*sent && !strcmp(deleted, both && history != NO_HISTORY
                  ? "thumbnails/t.png " : ""));
         CHECK(fetches == (unsigned)(both && history == NO_HISTORY));
         synced       = "other";
         if (both && history != NO_HISTORY)
            on_server[4] = t_gone[4];
         diff(NAME("cut off, then elsewhere again"), on_server, NULL, 0);
         CHECK(!*sent && !*deleted && !fetches);
         /* One the player deletes is, where the history says it is of there.
          * One of before there were records cannot any more: the sync that
          * left the saves out recorded its server, and they could be of any
          * directory, so the save comes back. */
         put_saves("disk", NULL, NULL);
         save_dir_set = false;
         diff(NAME("cut off, then elsewhere, a delete"), on_server, NULL, 0);
         if (history == TAGGED)
            CHECK(!*sent && !strcmp(deleted, "saves/d.srm ") && !fetches);
         else
            CHECK(!*sent && !*deleted && fetches == 1);

         /* Elsewhere, and there again */
         memcpy(on_server, server_has, (both ? 6 : 4) * sizeof(*known));
         leave_files(left, NULL);
         synced = "pics";
         put("t.png", "one");
         put_saves("disk", "one", NULL);
         put_saves("other", NULL, "new");
         save_dir_set = true;
         served       = NULL;
         server       = SERVER_REFUSES;
         diff(NAME("elsewhere, cut off"), on_server, NULL, 0);
         CHECK(!strcmp(sent, history == TAGGED ? "" : "saves/e.srm ") && !*deleted);
         leave_manifest(left);
         put("e.srm", NULL);
         server       = SERVER_OK;
         served       = files;
         /* and in a third place between */
         if (both)
         {
            put_saves("third", NULL, NULL);
            diff(NAME("elsewhere, cut off, then a third"), on_server, NULL, 0);
            CHECK(!*sent && !*deleted && !fetches);
            put_saves("third", NULL, NULL);
            synced    = "other";
         }
         diff(NAME("elsewhere, cut off, again"), on_server, NULL, 0);
         CHECK(!*sent && !*deleted && fetches == (unsigned)(history != TAGGED));

         /* Elsewhere, then where the player keeps them, with one deleted */
         leave_files(left, NULL);
         put_saves("other", NULL, "new");
         served       = NULL;
         server       = SERVER_REFUSES;
         diff(NAME("elsewhere, cut off, before"), on_server, NULL, 0);
         CHECK(!*deleted);
         leave_manifest(left);
         put("e.srm", NULL);
         server       = SERVER_OK;
         served       = files;
         put_saves("disk", NULL, NULL);
         save_dir_set = false;
         diff(NAME("elsewhere, cut off, then a delete"), on_server, NULL, 0);
         CHECK(!*sent && !strcmp(deleted, history == NO_HISTORY ? "" : "saves/d.srm "));
         CHECK(fetches == (unsigned)(history == NO_HISTORY));

         /* Where the player keeps them, elsewhere, and moved for good to
          * where one is missing and one is another */
         leave_files(left, NULL);
         put_saves("disk", "one", "new");
         server       = SERVER_REFUSES;
         diff(NAME("cut off, before a move"), on_server, NULL, 0);
         CHECK(!strcmp(sent, "saves/e.srm ") && !*deleted && !fetches);
         leave_manifest(left);
         server       = SERVER_OK;
         synced       = "other";
         save_dir_set = true;
         diff(NAME("cut off, elsewhere, before a move"), on_server, NULL, 0);
         CHECK(!*sent && !*deleted && !fetches);
         put_saves("moved", NULL, NULL);
         put("a.srm", "two");
         save_dir_set = false;
         diff(NAME("cut off, elsewhere, moved"), on_server, NULL, 0);
         CHECK(!*sent && !*deleted && fetches == 1);

         /* Nothing cut off nor elsewhere: a delete is one */
         leave_files(left, NULL);
         put_saves("disk", NULL, NULL);
         diff(NAME("a delete"), on_server, NULL, 0);
         CHECK(!*sent && !strcmp(deleted, history == NO_HISTORY ? "" : "saves/d.srm "));
         CHECK(fetches == (unsigned)(history == NO_HISTORY));
      }

   /* Where they are kept is known after two syncs that were cut off: with
    * another server, and with this one again */
   memset(known, 0, sizeof(known));
   memcpy(known, server_has, 6 * sizeof(*known));
   known[6].key  = "sync-server";
   known[6].hash = ONE;
   known[7].key  = "sync-root/saves";
   known[7].hash = disk;
   known[8].key  = "sync-root/thumbnails";
   known[8].hash = pics;
   thumbs        = "pics";
   leave_files(known, TWO " sync-server\n");
   st            = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
   strlcpy(st->dir_core_assets, directory, sizeof(st->dir_core_assets));
   strlcpy(st->server_id, ONE, sizeof(st->server_id));
   retro_atomic_int_init(&st->phase, CLOUD_SYNC_PHASE_READ_LOCAL_MANIFEST);
   task_cloud_sync_read_local_manifest(st);
   cloud_manifest_free(st->local_manifest);
   cloud_manifest_free(st->journal);
   free(st);
   snprintf(path, sizeof(path), "%s/" CS_JOURNAL_FILENAME, directory);
   filestream_delete(path);
   CHECK(filestream_write_file(path, ONE " sync-server\n", 45));
   synced        = "pics";
   put("t.png", "one");
   put("v.png", "new");
   put_saves("other", NULL, NULL);
   save_dir_set  = true;
   serverless    = 0;
   diff("cut off twice, elsewhere", server_has, NULL, 0);
   CHECK(!strcmp(sent, "thumbnails/v.png ") && !*deleted && !fetches);
   /* That is of the sync cut off, not of one that recorded none */
   CHECK(!serverless);
#undef NAME

   leave_files(NULL, NULL);
   put_saves("disk", NULL, NULL);
   for (both = 0; both < 4; both++)
   {
      synced = both == 0 ? "disk" : both == 1 ? "other" : both == 2 ? "third" : "moved";
      put("a.srm", NULL);
      put("b.srm", NULL);
      put("c.srm", NULL);
      put("d.srm", NULL);
   }
   synced       = "pics";
   put("t.png", NULL);
   put("u.png", NULL);
   put("v.png", NULL);
   synced       = "disk";
   thumbs       = NULL;
   served       = NULL;
   server       = SERVER_OK;
   server_id    = "";
   save_dir_set = false;
   effects_only = false;
   wrote        = false;
}

/* The notes of a directory that cannot be told are of none */
static void untold_lane(void)
{
   static char              longest[DIR_MAX_LENGTH];
   struct tcs_root          roots[2];
   task_cloud_sync_state_t *st = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
   int i;
   memset(longest, 'a', sizeof(longest) - 1);
   memset(roots, 0, sizeof(roots));
   roots[0].name = "saves";
   roots[0].path = longest;
   leave_files(NULL, NULL);
   for (i = 0; i < 3; i++)
   {
      strlcpy(st->dir_core_assets, directory, sizeof(st->dir_core_assets));
      strlcpy(st->server_id, ONE, sizeof(st->server_id));
      st->dirlist = roots;
      if (i)
      {
         /* read back for another directory, and for this one */
         roots[0].path = i == 1 ? directory : longest;
         task_cloud_sync_journal_read(st);
         CHECK(task_cloud_sync_journal_has(st, "saves/a.srm", NEW));
         task_cloud_sync_check_moved(st, st->journal);
         CHECK(!task_cloud_sync_journal_has(st, "saves/a.srm", NEW));
      }
      else
      {
         st->journal = (cloud_manifest_t*)calloc(1, sizeof(*st->journal));
         CHECK(task_cloud_sync_record_roots(st, st->journal));
         task_cloud_sync_journal_add(st, "saves/a.srm", NEW);
         filestream_close(st->journal_file);
      }
      cloud_manifest_free(st->journal);
      memset(st, 0, sizeof(*st));
   }
   free(st);
   leave_files(NULL, NULL);
}

static void id_of(char *s, const char *data, size_t len)
{
   MD5_CTX md5;
   MD5_Init(&md5);
   MD5_Update(&md5, data, (unsigned long)len);
   task_cloud_sync_md5_hex(s, &md5);
}

/* Two directories, one in the user's directory and one beside it whose
 * name begins with that one's: both were recorded as "~/saves" once */
static void same_name_lanes(void)
{
   static const struct entry four[]   = { { "saves/a.srm", ONE },
      { "saves/b.srm", ONE }, { "saves/c.srm", ONE }, { "saves/d.srm", ONE },
      { NULL, NULL } };
   static const struct entry d_gone[] = { { "saves/a.srm", ONE },
      { "saves/b.srm", ONE }, { "saves/c.srm", ONE }, { "saves/d.srm", "" },
      { NULL, NULL } };
   static const struct entry a_new[]  = { { "saves/a.srm", NEW },
      { "saves/b.srm", ONE }, { "saves/c.srm", ONE }, { "saves/d.srm", ONE },
      { NULL, NULL } };
   static const struct entry not_a[]  = { { "saves/b.srm", ONE },
      { "saves/c.srm", ONE }, { "saves/d.srm", ONE }, { NULL, NULL } };
   static const struct stored files[] = { { "saves/a.srm", "one" },
      { "saves/b.srm", "one" }, { "saves/c.srm", "one" },
      { "saves/d.srm", "one" }, { NULL, NULL } };
   static const char *const names[]   = { "a.srm", "b.srm", "c.srm", "d.srm" };
   static const char *const dirs[]    = {
      "ann" PATH_DEFAULT_SLASH() "saves", "annsaves" };
   const char  *relative = directory;
   const char  *home     = getenv("HOME");
   char         was_home[1024], base[512], path[640], old[33];
   struct entry known[6], notes[3];
   int          i, k, temporary;

   strlcpy(was_home, home ? home : "", sizeof(was_home));
   /* not beside this program: what is there is told by that */
   CHECK(sample_fixture_make(base, sizeof(base), "cs_commit"));
   directory = base;
   snprintf(path, sizeof(path), "%s/ann", base);
   sample_fixture_set_home(path);
   id_of(old, "~" PATH_DEFAULT_SLASH() "saves",
         STRLEN_CONST("~" PATH_DEFAULT_SLASH() "saves"));

   server = SERVER_OK;
   served = files;
   for (i = 0; i < 2; i++)
   {
      synced = dirs[i];
      for (k = 0; k < 4; k++)
         put(names[k], "one");
      wrote  = true;
      WANT(four, four, false);
      diff("same name, before", four, four, 0);

      synced = dirs[!i];
      for (k = 0; k < 4; k++)
         put(names[k], k < 3 ? "one" : NULL);
      save_dir_set = true;
      diff("same name, for now", four, NULL, 0);
      CHECK(!*sent && !*deleted && !fetches);
      save_dir_set = false;
      diff("same name, moved", four, NULL, 0);
      CHECK(!*sent && !*deleted && fetches == 1);
      /* and one deleted there from then on is */
      put("d.srm", NULL);
      wrote  = false;
      WANT(d_gone, d_gone, false);
      diff("same name, a delete", four, NULL, 0);
      CHECK(!*sent && !strcmp(deleted, "saves/d.srm ") && !fetches);
   }

   /* Recorded by a build that took the one for the other: it says nothing
    * of either */
   memset(known, 0, sizeof(known));
   memset(notes, 0, sizeof(notes));
   memcpy(known, four, 4 * sizeof(*four));
   known[4].key  = notes[1].key  = "sync-root/saves";
   known[4].hash = notes[1].hash = old;
   notes[0]      = a_new[0];
   for (i = 0; i < 2; i++)
   {
      synced = dirs[i];
      for (temporary = 0; temporary < 2; temporary++)
      {
         put("a.srm", "one");
         put("d.srm", NULL);
         save_dir_set = temporary;
         WANT(four, four, false);
         diff("same name, an old record", four, known, 0);
         CHECK(!*sent && !*deleted && fetches == 1);
      }
      save_dir_set = false;
      put("a.srm", "two");
      journaled = notes;
      WANT(a_new, not_a, true);
      diff("same name, an old record of notes", a_new, NULL, 0);
      CHECK(!*sent && !*deleted && !fetches);
      journaled = NULL;
   }
   for (i = 0; i < 2; i++)
   {
      synced = dirs[i];
      for (k = 0; k < 4; k++)
         put(names[k], NULL);
   }
   synced    = "disk";
   served    = NULL;
   directory = relative;
   sample_fixture_remove(base);

   {
      char id[33], again[33];
      sample_fixture_set_home("/home/ann");
      task_cloud_sync_dir_id(id, "/home/ann/saves");
      CHECK(strcmp(id, old));
      task_cloud_sync_dir_id(again, "/home/annsaves");
      CHECK(strcmp(id, again) && strcmp(again, old));
      sample_fixture_set_home("/home/ann/");
      task_cloud_sync_dir_id(again, "/home/ann/saves/");
      CHECK(!strcmp(id, again));
      /* All of the user's directory elsewhere */
      sample_fixture_set_home("/home/bob");
      task_cloud_sync_dir_id(again, "/home/bob/saves");
      CHECK(!strcmp(id, again));
      task_cloud_sync_dir_id(id, "/home/bob");
      task_cloud_sync_dir_id(again, "/home/bob/");
      CHECK(!strcmp(id, again));

      /* What a record could only be of one directory by is as it was */
      task_cloud_sync_dir_id(id, "/x/saves");
      id_of(again, "/x/saves", STRLEN_CONST("/x/saves"));
      CHECK(!strcmp(id, again));
      fill_pathname_application_dir(path, sizeof(path));
      strlcat(path, "x/saves", sizeof(path));
      task_cloud_sync_dir_id(id, path);
      id_of(again, ":" PATH_DEFAULT_SLASH() "x/saves",
            STRLEN_CONST(":" PATH_DEFAULT_SLASH() "x/saves"));
      CHECK(!strcmp(id, again));

      /* One named from the current directory is another in each */
      strlcpy(path, "saves", sizeof(path));
      CHECK(path_resolve_realpath(path, sizeof(path), false) != NULL);
      task_cloud_sync_dir_id(id, "saves");
      task_cloud_sync_dir_id(again, path);
      CHECK(!strcmp(id, again));
      id_of(again, "saves", STRLEN_CONST("saves"));
      CHECK(strcmp(id, again));
      /* and one that is too long for that is not told */
      {
         static char longest[DIR_MAX_LENGTH];
         memset(longest, 'a', sizeof(longest) - 1);
         task_cloud_sync_dir_id(id, longest);
         CHECK(!strcmp(id, CS_DIR_UNTOLD));
      }
   }
   sample_fixture_set_home(was_home);
}

/* Another server, with another copy of one file */
static void other_server_lanes(void)
{
   static const struct entry both[]   = {
      { "saves/a.srm", ONE }, { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry other[]  = {
      { "saves/a.srm", NEW }, { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry b_only[] = {
      { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry none[]   = { { NULL, NULL } };
   settings_t *settings = (settings_t*)calloc(1, sizeof(*settings));
   char id[33], again[33];
   int i;

   server = SERVER_OK;
   put("a.srm", "one");
   put("b.srm", "two");
   wrote     = true;
   server_id = "1";
   WANT(both, both, false);
   diff("other server, before", both, both, 0);
   /* The first to be named is the one it was */
   diff("other server, the same", both, NULL, 0);
   server_id = "2";
   WANT(other, b_only, true);
   diff("other server", other, NULL, 0);
   CHECK(!fetches && !*sent && !*deleted);
   /* With the choice made, it is the one synced with */
   WANT(both, both, false);
   diff("other server, keep local", other, NULL, 1);
   CHECK(!strcmp(sent, "saves/a.srm "));
   wrote     = false;
   diff("other server, settled", both, NULL, 0);
   CHECK(!fetches && !*sent && !*deleted);

   /* What a sync that got no answer sent to the one is not this device's
    * own on the other */
   for (i = 1; i < 3; i++)
   {
      static const struct entry a_two[] = {
         { "saves/a.srm", TWO }, { "saves/b.srm", TWO }, { NULL, NULL } };
      server_id = ONE;
      put("a.srm", "new");
      server = SERVER_REFUSES;
      WANT(both, both, true);
      diff("other server, no answer", both, both, 0);
      server = SERVER_OK;
      put("a.srm", "two");
      if (i > 1)
      {
         server_id = TWO;
         WANT(other, b_only, true);
      }
      else
         WANT(a_two, a_two, false);
      diff(i > 1 ? "other server, the notes" : "other server, notes of the same",
            other, NULL, 0);
      CHECK(!strcmp(sent, i > 1 ? "" : "saves/a.srm ") && !*deleted && !fetches);
   }
   /* What a sync with another that was cut off has put here is no change
    * since the last one with this, then or later */
   {
      char    path[160];
      void   *buf = NULL;
      int64_t len = 0;
      snprintf(path, sizeof(path), "%s/manifest.local", directory);
      server_id = ONE;
      put("a.srm", "one");
      wrote     = true;
      WANT(both, both, false);
      diff("other server, back before", both, both, 0);
      CHECK(filestream_read_file(path, &buf, &len));
      server_id = TWO;
      put("b.srm", "new");
      server    = SERVER_REFUSES;
      WANT(both, both, true);
      diff("other server, cut off", both, both, 0);
      CHECK(filestream_write_file(path, buf, len));
      free(buf);
      server_id = ONE;
      put("a.srm", "new");
      put("b.srm", "one");
      WANT(both, none, true);
      diff("other server, back", both, NULL, 0);
      CHECK(!*sent && !*deleted && !fetches);
      server    = SERVER_OK;
      wrote     = false;
      diff("other server, back again", both, NULL, 0);
      CHECK(!*sent && !*deleted && !fetches);
   }
   server_id = "";
   put("a.srm", NULL);
   put("b.srm", NULL);

   strlcpy(settings->arrays.cloud_sync_driver, "webdav", sizeof(settings->arrays.cloud_sync_driver));
   strlcpy(settings->arrays.webdav_url, "http://h/a", sizeof(settings->arrays.webdav_url));
   strlcpy(settings->arrays.webdav_username, "u", sizeof(settings->arrays.webdav_username));
   task_cloud_sync_server_id(id, settings);
   strlcpy(settings->arrays.webdav_url, "http://h/a/", sizeof(settings->arrays.webdav_url));
   strlcpy(settings->arrays.webdav_password, "p", sizeof(settings->arrays.webdav_password));
   task_cloud_sync_server_id(again, settings);
   CHECK(!strcmp(id, again));
   strlcpy(settings->arrays.webdav_username, "v", sizeof(settings->arrays.webdav_username));
   task_cloud_sync_server_id(again, settings);
   CHECK(strcmp(id, again));
   strlcpy(settings->arrays.webdav_username, "u", sizeof(settings->arrays.webdav_username));
   strlcpy(settings->arrays.webdav_url, "http://h/b", sizeof(settings->arrays.webdav_url));
   task_cloud_sync_server_id(again, settings);
   CHECK(strcmp(id, again));
   free(settings);
}

/* As the parts of a server's address were hashed at first: without the
 * domain, or the service's version and ports */
static void old_server_id(char *s, const char *driver, const char *address,
      const char *share, const char *subdir, const char *user)
{
   char   buf[256];
   size_t len = 0;
   const char *parts[5];
   int    i;
   parts[0] = driver;
   parts[1] = address;
   parts[2] = share;
   parts[3] = subdir;
   parts[4] = user;
   for (i = 0; i < 5; i++)
      if (parts[i])
      {
         strlcpy(buf + len, parts[i], sizeof(buf) - len);
         len += strlen(parts[i]) + 1;
      }
   id_of(s, buf, len);
}

#define SET(field, value) strlcpy(settings->arrays.field, value, sizeof(settings->arrays.field))

/* What makes two servers of the settings, and what does not */
static void server_id_lanes(void)
{
   static const struct entry four[]   = { { "saves/a.srm", ONE },
      { "saves/b.srm", ONE }, { "saves/c.srm", ONE }, { "saves/d.srm", ONE },
      { NULL, NULL } };
   static const struct entry d_gone[] = { { "saves/a.srm", ONE },
      { "saves/b.srm", ONE }, { "saves/c.srm", ONE }, { "saves/d.srm", "" },
      { NULL, NULL } };
   static const struct entry a_new[]  = { { "saves/a.srm", NEW },
      { "saves/b.srm", ONE }, { "saves/c.srm", ONE }, { "saves/d.srm", ONE },
      { NULL, NULL } };
   static const struct entry not_a[]  = { { "saves/b.srm", ONE },
      { "saves/c.srm", ONE }, { "saves/d.srm", ONE }, { NULL, NULL } };
   static const struct stored files[] = { { "saves/a.srm", "one" },
      { "saves/b.srm", "one" }, { "saves/c.srm", "one" },
      { "saves/d.srm", "one" }, { NULL, NULL } };
   static const char *const names[]   = { "a.srm", "b.srm", "c.srm", "d.srm" };
   settings_t  *settings = (settings_t*)calloc(1, sizeof(*settings));
   struct entry known[7], notes[4];
   char         id[33], again[33], old[33], root[33], path[160];
   int          k;

   CHECK(settings != NULL);
   if (!settings)
      return;

   /* An account's name is taken as it is */
   SET(cloud_sync_driver, "webdav");
   SET(webdav_url, "http://h/a");
   SET(webdav_username, "corp/u");
   task_cloud_sync_server_id(id, settings);
   SET(webdav_username, "corp\\u");
   task_cloud_sync_server_id(again, settings);
   CHECK(strcmp(id, again));
   SET(webdav_username, "/u");
   task_cloud_sync_server_id(id, settings);
   SET(webdav_username, "u");
   task_cloud_sync_server_id(again, settings);
   CHECK(strcmp(id, again));
   old_server_id(old, "webdav", "http://h/a", NULL, NULL, "u");
   CHECK(strcmp(old, again));
   /* and a backslash is no slash in an address */
   SET(webdav_url, "http://h/a/b");
   task_cloud_sync_server_id(id, settings);
   SET(webdav_url, "http://h/a\\b");
   task_cloud_sync_server_id(again, settings);
   CHECK(strcmp(id, again));

   /* There is no more to this one: it is as it was */
   SET(cloud_sync_driver, "s3");
   SET(s3_url, "https://h/bucket/");
   task_cloud_sync_server_id(id, settings);
   old_server_id(old, "s3", "https://h/bucket", NULL, NULL, NULL);
   CHECK(!strcmp(id, old));

   SET(cloud_sync_driver, "nfs");
   SET(nfs_server, "h");
   SET(nfs_export, "/srv/a");
   SET(nfs_subdir, "sub");
   settings->uints.nfs_version    = 3;
   task_cloud_sync_server_id(id, settings);
   old_server_id(old, "nfs", "h", "srv/a", "sub", NULL);
   CHECK(strcmp(id, old));
   settings->uints.nfs_port       = 2050;
   task_cloud_sync_server_id(again, settings);
   CHECK(strcmp(id, again));
   settings->uints.nfs_port       = 0;
   settings->uints.nfs_mount_port = 2050;
   task_cloud_sync_server_id(again, settings);
   CHECK(strcmp(id, again));
   settings->uints.nfs_mount_port = 0;
   /* Any that is not 4 is 3 */
   settings->uints.nfs_version    = 0;
   task_cloud_sync_server_id(again, settings);
   CHECK(!strcmp(id, again));
   settings->uints.nfs_version    = 4;
   task_cloud_sync_server_id(again, settings);
   CHECK(strcmp(id, again));
   /* which has a port of its own, and no mount service */
   settings->uints.nfs_port       = 2049;
   settings->uints.nfs_mount_port = 2050;
   task_cloud_sync_server_id(id, settings);
   CHECK(!strcmp(id, again));
   settings->uints.nfs_port       = 2050;
   task_cloud_sync_server_id(again, settings);
   CHECK(strcmp(id, again));
   SET(nfs_export, "/srv\\a");
   settings->uints.nfs_port       = 2049;
   task_cloud_sync_server_id(again, settings);
   CHECK(strcmp(id, again));

   SET(cloud_sync_driver, "smb");
   SET(smb_client_server_address, "h");
   SET(smb_client_share, "s");
   SET(smb_client_subdir, "sub");
   SET(smb_client_username, "u");
   SET(smb_client_workgroup, "HOME");
   old_server_id(old, "smb", "h", "s", "sub", "u");
   task_cloud_sync_server_id(again, settings);
   SET(smb_client_password, "p");
   task_cloud_sync_server_id(id, settings);
   CHECK(!strcmp(id, again));
   SET(smb_client_username, "u/");
   task_cloud_sync_server_id(again, settings);
   CHECK(strcmp(id, again));
   SET(smb_client_username, "u");
   SET(smb_client_workgroup, "WORK");
   task_cloud_sync_server_id(again, settings);
   CHECK(strcmp(id, again) && strcmp(id, old) && strcmp(again, old));

   /* The same user of two domains, and a file that only one has here */
   server    = SERVER_OK;
   served    = files;
   for (k = 0; k < 4; k++)
      put(names[k], "one");
   wrote     = true;
   server_id = id;
   WANT(four, four, false);
   diff("another domain, before", four, four, 0);
   put("d.srm", NULL);
   server_id = again;
   diff("another domain", four, NULL, 0);
   CHECK(!*sent && !*deleted && fetches == 1);
   put("d.srm", NULL);
   wrote     = false;
   WANT(d_gone, d_gone, false);
   diff("another domain, a delete", four, NULL, 0);
   CHECK(!*sent && !strcmp(deleted, "saves/d.srm ") && !fetches);

   /* Recorded without the domain, or by a build that knew directories and
    * no servers */
   snprintf(path, sizeof(path), "%s/disk", directory);
   task_cloud_sync_dir_id(root, path);
   memset(known, 0, sizeof(known));
   memset(notes, 0, sizeof(notes));
   memcpy(known, four, 4 * sizeof(*four));
   known[4].key  = notes[1].key  = "sync-root/saves";
   known[4].hash = notes[1].hash = root;
   known[5].hash = notes[2].hash = old;
   notes[0]      = a_new[0];
   for (k = 0; k < 2; k++)
   {
      known[5].key = notes[2].key = k ? NULL : "sync-server";
      put("a.srm", "one");
      put("d.srm", NULL);
      WANT(four, four, false);
      diff(k ? "no domain, no server" : "no domain", four, known, 0);
      CHECK(!*sent && !*deleted && fetches == 1);
      put("a.srm", "two");
      journaled = notes;
      WANT(a_new, not_a, true);
      diff(k ? "no domain, no server, the notes" : "no domain, the notes",
            a_new, NULL, 0);
      CHECK(!*sent && !*deleted && !fetches);
      journaled = NULL;
   }
   /* An older version's says nothing of either, and counts */
   put("a.srm", "one");
   put("d.srm", NULL);
   WANT(d_gone, d_gone, false);
   diff("no domain, no record", four, four, 0);
   CHECK(!*sent && !strcmp(deleted, "saves/d.srm ") && !fetches);

   server_id = "";
   served    = NULL;
   for (k = 0; k < 4; k++)
      put(names[k], NULL);
   free(settings);
}
#undef SET

/* A file the last sync had is not in the server's manifest: another device
 * made that without it, and what the server has is looked at */
static void look_lanes(void)
{
   static const struct entry b_only[]   = { { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry both[]     = {
      { "saves/a.srm", ONE }, { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry theirs[]   = {
      { "saves/a.srm", NEW }, { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct stored none[]    = { { NULL, NULL } };
   static const struct stored one_a[]   = { { "saves/a.srm", "one" }, { NULL, NULL } };
   static const struct stored new_a[]   = { { "saves/a.srm", "new" }, { NULL, NULL } };
   static const struct stored silent[]  = { { "saves/a.srm", NULL }, { NULL, NULL } };
   static const struct stored two_a[]   = { { "saves/a.srm", "two" }, { NULL, NULL } };
   static const struct entry abc[]      = {
      { "saves/a.srm", "900150983cd24fb0d6963f7d28e17f72" },
      { "saves/b.srm", TWO }, { NULL, NULL } };

   server = SERVER_OK;
   put("a.srm", "one");
   put("b.srm", "two");

   there = new_a;
   WANT(theirs, both, false);
   diff("look, a newer one", b_only, both, 0);
   CHECK(!*sent && fetches == 1);
   /* A conflict only if this device changed its own too */
   put("a.srm", "two");
   WANT(theirs, both, true);
   diff("look, another's", b_only, both, 0);
   CHECK(!*sent && fetches == 1);
   put("a.srm", "one");
   there = one_a;
   WANT(both, both, false);
   diff("look, the same", b_only, both, 0);
   CHECK(!*sent && fetches == 1);
   there = none;
   diff("look, none", b_only, both, 0);
   CHECK(!strcmp(sent, "saves/a.srm ") && !strcmp(asked, "saves/a.srm=none ") && fetches == 1);
   there = silent;
   WANT(b_only, both, true);
   diff("look, no answer", b_only, both, 0);
   CHECK(!*sent && fetches == 1);
   /* Not asked where the player chose, nor for a file that is new */
   there = new_a;
   WANT(both, both, false);
   diff("look, keep local", b_only, both, 1);
   CHECK(!strcmp(sent, "saves/a.srm ") && !fetches);
   diff("look, a new file", b_only, b_only, 0);
   CHECK(!strcmp(sent, "saves/a.srm ") && !fetches);
   /* The server goes away after the look */
   there  = none;
   server = SERVER_AWAY;
   WANT(b_only, both, true);
   diff("look, not sent", b_only, both, 0);
   CHECK(!*sent && fetches == 1);

   /* What was sent after a look and got no answer is noted, so that the next
    * look knows it for this device's own: twice, played on in between */
   wrote  = true;
   server = SERVER_REFUSES;
   put("a.srm", "new");
   diff("look, sent without an answer", b_only, both, 0);
   CHECK(!strcmp(sent, "saves/a.srm ") && fetches == 1);
   put("a.srm", "two");
   there  = new_a;
   diff("look, sent again without an answer", b_only, NULL, 0);
   CHECK(!strcmp(sent, "saves/a.srm ") && fetches == 1);
   put("a.srm", "abc");
   there  = two_a;
   server = SERVER_OK;
   wrote  = false;
   WANT(abc, abc, false);
   diff("look, its own", b_only, NULL, 0);
   CHECK(!strcmp(sent, "saves/a.srm ") && fetches == 1);
   there  = NULL;
   put("a.srm", NULL);
   put("b.srm", NULL);
}

/* An empty file on the server, whatever its manifest says of it */
static void empty_lanes(void)
{
   static const struct entry one[]    = { { "saves/a.srm", ONE }, { NULL, NULL } };
   static const struct entry two[]    = { { "saves/a.srm", TWO }, { NULL, NULL } };
   static const struct entry news[]   = { { "saves/a.srm", NEW }, { NULL, NULL } };
   static const struct entry empty[]  = { { "saves/a.srm", NONE }, { NULL, NULL } };
   static const struct entry none[]   = { { NULL, NULL } };
   static const struct stored files[] = { { "saves/a.srm", "" }, { NULL, NULL } };
   static const struct stored whole[] = { { "saves/a.srm", "new" }, { NULL, NULL } };
   char path[160];
   int  i;

   snprintf(path, sizeof(path), "%s/disk/a.srm", directory);
   server = SERVER_OK;
   drop_backups();
   for (i = 0; i < 2; i++)
   {
      const struct entry *on_server = i ? empty : two;
      served = files;
      put("a.srm", "one");
      WANT(one, one, true);
      memcpy(want_server, on_server, sizeof(two));
      diff("empty, changed there", on_server, one, 0);
      CHECK(fetches == 1 && holds(path, "one"));
      WANT(one, one, false);
      diff("empty, keep local", on_server, one, 1);
      CHECK(!strcmp(sent, "saves/a.srm ") && holds(path, "one"));
      /* Only what the manifest too says is empty is taken as that */
      if (i)
      {
         WANT(empty, empty, false);
         diff("empty, keep server", empty, one, 2);
         CHECK(holds(path, "") && drop_backups() == 1);
         put("a.srm", "one");
      }
      else
      {
         WANT(two, one, true);
         diff("empty by mistake, keep server", two, one, 2);
         CHECK(holds(path, "one") && !drop_backups());
      }
      /* Another device's whole one ends it */
      served = whole;
      WANT(news, news, false);
      diff("empty, then whole", news, one, 0);
      CHECK(holds(path, "new") && drop_backups() == 1);
   }
   /* A wrong resumed copy is retried whole once, but the empty answer
    * still must not replace the local save. */
   put("a.srm", "one");
   served = files;
   server_id = "server-a";
   resume_wrong = true;
   WANT(two, one, true);
   diff("wrong partial, then empty", two, one, 2);
   CHECK(!resume_wrong && fetches == 2 && holds(path, "one")
         && !drop_backups() && !count_beside());
   resume_wrong = false;
   server_id = "";

   /* There is nothing to lose where there is no file */
   served = files;
   put("a.srm", NULL);
   WANT(empty, empty, false);
   diff("empty, not here", empty, none, 0);
   CHECK(holds(path, ""));
   put("a.srm", NULL);
   served = NULL;
}

/* The sync after the one before, by the manifests that one wrote */
static void next_sync(const char *name, int resolution)
{
   static struct entry on_server[sizeof(want_server) / sizeof(want_server[0])];
   size_t i, n = wrote_server ? wrote_server->size : 0;
   /* and one to end the list */
   if (!wrote_server || n >= sizeof(on_server) / sizeof(on_server[0]))
   {
      fprintf(stderr, "FAIL %s: %s\n", name, wrote_server
            ? "more rows than next_sync() can carry" : "no manifest to go on from");
      failures++;
      return;
   }
   memset(on_server, 0, sizeof(on_server));
   for (i = 0; i < n; i++)
   {
      const struct cloud_file *row = &wrote_server->list[i];
      on_server[i].key     = row->key;
      on_server[i].hash    = row->hash ? row->hash : "";
      on_server[i].version = row->version;
      on_server[i].was     = row->was;
   }
   unlisted = NULL;
   diff(name, on_server, NULL, resolution);
}

/* Nothing of an earlier lane, whether it went well or not */
static void afresh(void)
{
   static const char *const names[] = { "a.srm", "b.srm", "c.srm", "d.srm",
      "snes/p.srm", "snes/q.srm", "snes/r.srm", "snes/s.srm", "snes/t.srm",
      "snes/u.srm", "snes/v.srm", "snes/w.srm", "snes/x.srm", "snes/y.srm",
      "snes/z.srm" };
   char   path[160];
   size_t i;
   for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
      put(names[i], NULL);
   snprintf(path, sizeof(path), "%s/manifest.local", directory);
   filestream_delete(path);
   snprintf(path, sizeof(path), "%s/" CS_JOURNAL_FILENAME, directory);
   filestream_delete(path);
   drop_backups();
   cloud_manifest_free(wrote_server);
   wrote_server     = NULL;
   server           = SERVER_OK;
   manifest_again   = "";
   capture_manifest = wrote = finds = destructive = false;
   unlisted         = served = there = there_then = NULL;
   listing          = refuse = NULL;
   refusals         = 0;
}

static void put_empty(const char *name)
{
   char path[160];
   put(name, "one");
   snprintf(path, sizeof(path), "%s/disk/%s", directory, name);
   CHECK(filestream_write_file(path, "", 0));
}

/* An empty file that only a look at the server found is no word on what the
 * save is: not for this device, nor for the next sync or another device */
static const struct entry no_rows[]       = { { NULL, NULL } };
static const struct entry a_one[]         = { { "saves/a.srm", ONE }, { NULL, NULL } };
static const struct entry a_two[]         = { { "saves/a.srm", TWO }, { NULL, NULL } };
static const struct entry a_empty[]       = { { "saves/a.srm", NONE }, { NULL, NULL } };
static const struct stored a_file_empty[] = { { "saves/a.srm", "" }, { NULL, NULL } };
static bool no_fetching_left(void);

/* A good save here, that was synced before or was not, with backups and
 * without, and with Keep Server in the next sync or in this one */
static void found_empty_lanes(void)
{
   char path[160];
   int  i;
   snprintf(path, sizeof(path), "%s/disk/a.srm", directory);
   for (i = 0; i < 8; i++)
   {
      const struct entry *had = i & 1 ? no_rows : a_one;
      afresh();
      capture_manifest = true;
      destructive = (i & 2) != 0;
      wrote       = true;
      put("a.srm", "one");
      unlisted    = a_file_empty;
      there       = a_file_empty;
      refuse      = "saves/a.srm";
      WANT(no_rows, no_rows, true);
      want_local[0] = had[0];
      diff("only found empty", NULL, had, i & 4 ? 2 : 0);
      CHECK(holds(path, "one") && !*sent && !*deleted && strstr(title, "conflicts"));
      CHECK(manifest_writes == 1 && no_fetching_left() && !count_beside());
      next_sync("only found empty, then keep server", 2);
      CHECK(holds(path, "one") && !*deleted && strstr(title, "conflicts"));
      next_sync("only found empty, then nothing chosen", 0);
      CHECK(holds(path, "one") && !*deleted && strstr(title, "conflicts"));
      CHECK(!drop_backups() && !count_beside());
      /* This device's ends it */
      refuse      = NULL;
      WANT(a_one, a_one, false);
      next_sync("only found empty, then keep local", 1);
      CHECK(!strcmp(sent, "saves/a.srm ") && holds(path, "one"));
   }
   afresh();
}

/* Not here: not put there, where the next sync would send it as this
 * device's. Deleted here, the choice of it fails and says so. */
static void found_empty_not_here_lanes(void)
{
   static const struct entry b_only[] = { { "saves/b.srm", ONE }, { NULL, NULL } };
   static const struct entry both[]   = { { "saves/a.srm", ONE },
      { "saves/b.srm", ONE }, { NULL, NULL } };
   static const struct stored b_too[] = { { "saves/a.srm", "" },
      { "saves/b.srm", "one" }, { NULL, NULL } };
   char path[160];
   snprintf(path, sizeof(path), "%s/disk/a.srm", directory);

   afresh();
   unlisted = a_file_empty;
   listing  = "saves/a.srm\t\"a5\"\n";
   WANT(no_rows, no_rows, false);
   diff("only found empty, not here", NULL, no_rows, 0);
   CHECK(!path_is_valid(path) && fetches == 1 && !*sent && !*deleted && !count_beside());
   afresh();
   unlisted = a_file_empty;
   WANT(no_rows, no_rows, true);
   diff("only found empty, all gone here, keep server", NULL, a_one, 2);
   CHECK(!path_is_valid(path) && !*sent && !*deleted && strstr(title, "failures"));
   afresh();
   put("b.srm", "one");
   unlisted = b_too;
   WANT(b_only, both, true);
   diff("only found empty, deleted here, keep server", NULL, both, 2);
   CHECK(!path_is_valid(path) && !*sent && !*deleted && strstr(title, "failures"));
   afresh();
}

/* Empty on both sides: settled, and still not said for others */
static void both_empty_lanes(void)
{
   static const struct stored bare[] = { { NULL, NULL } };
   int i;
   for (i = 0; i < 2; i++)
   {
      afresh();
      put_empty("a.srm");
      capture_manifest = true;
      wrote    = true;
      unlisted = a_file_empty;
      listing  = i ? "saves/a.srm\t\"a5\"\t" NONE "\n" : NULL;
      WANT(no_rows, a_empty, false);
      diff("only found empty, as here", NULL, i ? a_empty : no_rows, 0);
      CHECK(!*sent && !*deleted && fetches == (i ? 0u : 1u));
      listing  = NULL;
      there    = a_file_empty;
      next_sync("only found empty, as here, next", 0);
      CHECK(!*sent && !*deleted && fetches == 1 && !manifest_writes);
   }
   /* One of this device's own is */
   afresh();
   put_empty("a.srm");
   unlisted = bare;
   WANT(a_empty, a_empty, false);
   diff("empty here, none there", NULL, no_rows, 0);
   CHECK(!strcmp(sent, "saves/a.srm ") && manifest_writes == 1);
   afresh();
}

/* and then a game is saved: that is this device's change alone, sent over
 * the very file that was read. Settled without the server's manifest or
 * with one that has no such save, and sent with either. */
static void both_empty_then_saved_lanes(void)
{
   static const struct stored tagged[] = { { "saves/a.srm", "", "\"e1\"" }, { NULL, NULL } };
   static const struct stored theirs[] = { { "saves/a.srm", "two", "\"t2\"" }, { NULL, NULL } };
   static const struct stored ours[]   = { { "saves/a.srm", "one" }, { NULL, NULL } };
   static const struct entry a_theirs[] = { { "saves/a.srm", TWO, "\"t2\"" }, { NULL, NULL } };
   char path[160];
   int  i;
   snprintf(path, sizeof(path), "%s/disk/a.srm", directory);
   for (i = 0; i < 32; i++)
   {
      /* A server that names no version has none to compare */
      const struct stored *empty = i & 2 ? tagged : a_file_empty;
      const char          *over  = i & 2 ? "saves/a.srm=\"e1\" " : "saves/a.srm=any ";
      afresh();
      put_empty("a.srm");
      capture_manifest = wrote = true;
      there    = served = empty;
      WANT(no_rows, a_empty, false);
      if (i & 1)
         diff("both empty, not listed", no_rows, a_empty, 0);
      else
      {
         unlisted = empty;
         diff("both empty, no manifest", NULL, no_rows, 0);
      }
      CHECK(!*sent && !*deleted && !strstr(title, "conflicts"));
      put("a.srm", "one");
      unlisted = i & 4 ? empty : NULL;

      if (i < 8 || i >= 24)
      {
         WANT(a_one, a_one, false);
         diff("both empty, then saved", no_rows, NULL, i < 8 ? 0 : 2);
         CHECK(!strcmp(sent, "saves/a.srm ") && !*deleted && !strcmp(asked, over));
         CHECK(fetches == 1 && holds(path, "one") && !strstr(title, "conflicts"));
         there    = served = ours;
         next_sync("both empty, then saved, next", 0);
         CHECK(!*sent && !*deleted && !fetches && !manifest_writes);
         continue;
      }
      refuse      = "saves/a.srm";
      if (i < 16)
      {
         /* Another device's whole one, there since it was read */
         there_then = theirs;
         WANT(a_theirs, a_empty, true);
         diff("both empty, then saved here and there", no_rows, NULL, 0);
         CHECK(!strcmp(sent, "saves/a.srm ") && !strcmp(asked, over));
         CHECK(!*deleted && holds(path, "one") && strstr(title, "conflicts"));
         refuse   = NULL;
         there    = served = theirs;
         WANT(a_theirs, no_rows, true);
         next_sync("both empty, then saved here and there, next", 0);
         CHECK(!*sent && !*deleted && holds(path, "one") && strstr(title, "conflicts"));
      }
      else
      {
         /* A server that refuses it each time is not asked for ever */
         WANT(no_rows, a_empty, true);
         diff("both empty, then saved, refused", no_rows, NULL, 0);
         CHECK(strlen(sent) <= 2 * strlen("saves/a.srm ") && fetches <= 3);
         CHECK(!*deleted && holds(path, "one") && strstr(title, "conflicts"));
      }
   }
   afresh();
}

/* Found by the upload, not looked for, and for others to say */
static void found_empty_otherwise_lanes(void)
{
   static const struct entry state[]  = { { "saves/a.srm", ONE },
      { "states/x.state", ONE }, { NULL, NULL } };
   static const struct stored x_too[] = { { "saves/a.srm", "one" },
      { "states/x.state", "" }, { NULL, NULL } };
   char path[160];
   snprintf(path, sizeof(path), "%s/disk/a.srm", directory);

   afresh();
   put("a.srm", "one");
   unlisted = a_file_empty;
   finds    = true;
   refuse   = "saves/a.srm";
   there    = a_file_empty;
   WANT(no_rows, no_rows, true);
   diff("only found empty by the upload", NULL, no_rows, 0);
   CHECK(!strcmp(sent, "saves/a.srm ") && fetches == 1 && holds(path, "one")
         && strstr(title, "conflicts"));

   /* A root this sync does not cover */
   afresh();
   put("a.srm", "one");
   unlisted = x_too;
   WANT(a_one, state, false);
   diff("only found empty, a root not synced", NULL, state, 0);

   /* Another device's manifest, there since: its word stands */
   afresh();
   put("a.srm", "one");
   unlisted       = a_file_empty;
   manifest_again = "[{\"path\":\"saves/a.srm\",\"hash\":\"" NONE "\"}]";
   WANT(a_empty, a_one, true);
   diff("only found empty, then listed so", NULL, a_one, 0);
   manifest_again = "[{\"path\":\"saves/a.srm\",\"hash\":\"" TWO "\"}]";
   WANT(a_two, a_one, true);
   diff("only found empty, then a whole one listed", NULL, a_one, 0);
   CHECK(holds(path, "one") && !*sent && !*deleted);
   afresh();
}

/* Not the file the manifest has: that stays, for the others and for a
 * later sync to ask for. Not here, there is none to be had. */
static void empty_by_mistake_lanes(void)
{
   char path[160];
   snprintf(path, sizeof(path), "%s/disk/a.srm", directory);
   afresh();
   served = a_file_empty;
   WANT(a_two, no_rows, true);
   diff("empty by mistake, not here", a_two, no_rows, 0);
   CHECK(!path_is_valid(path) && !manifest_writes && strstr(title, "failures"));
   afresh();
   served = a_file_empty;
   put_empty("a.srm");
   WANT(a_two, a_empty, false);
   diff("empty by mistake, as here", a_two, a_empty, 0);
   CHECK(holds(path, "") && !manifest_writes && !drop_backups() && !count_beside());
   afresh();
}

/* A look, or a refused upload or delete, finds it */
static void refused_empty_lanes(void)
{
   static const struct entry had[] = { { "saves/a.srm", TWO },
      { "saves/b.srm", ONE }, { NULL, NULL } };
   char path[160];
   int  i;
   snprintf(path, sizeof(path), "%s/disk/a.srm", directory);

   afresh();
   put_empty("a.srm");
   refuse = "saves/a.srm";
   there  = a_file_empty;
   WANT(a_two, a_empty, false);
   diff("refused, both empty", a_two, a_two, 1);
   CHECK(!strcmp(sent, "saves/a.srm ") && !manifest_writes);
   /* Not sent but where the player has chosen it */
   served = a_file_empty;
   diff("both empty", a_two, a_two, 0);
   CHECK(!*sent && fetches == 1 && !manifest_writes);
   for (i = 0; i < 3; i += 2)
   {
      afresh();
      put("a.srm", "one");
      refuse = "saves/a.srm";
      there  = a_file_empty;
      WANT(a_two, a_two, true);
      diff("refused, empty there", a_two, a_two, i);
      CHECK(holds(path, "one") && !manifest_writes && strstr(title, "conflicts"));
      WANT(no_rows, a_one, true);
      diff("look, empty there", no_rows, a_one, i);
      CHECK(!*sent && fetches == 1 && holds(path, "one") && !manifest_writes
            && strstr(title, "conflicts"));
   }
   afresh();
   put("b.srm", "one");
   refuse   = "saves/a.srm";
   there    = a_file_empty;
   refusals = 9;
   WANT(had, had, true);
   diff("delete refused, empty there", had, had, 0);
   CHECK(!strcmp(deleted, "saves/a.srm ") && !manifest_writes && strstr(title, "conflicts"));
   afresh();
}

/* A save that a power loss left empty or as zeros does not take the place
 * of a good one on the server that its manifest does not have, nor is it a
 * conflict with that. */
static void ruined_lanes(void)
{
#define B_TWO { "saves/b.srm", TWO }, { NULL, NULL }
   static const struct entry b_only[]  = { B_TWO };
   static const struct entry both[]    = { { "saves/a.srm", ONE }, B_TWO };
   static const struct entry theirs[]  = { { "saves/a.srm", NEW }, B_TWO };
   static const struct entry gone[]    = { { "saves/a.srm", "" }, B_TWO };
   static const struct entry ruins[][3] = {
      { { "saves/a.srm", "693e9af84d3dfcc71e640e005bdc5e2e" }, B_TWO },
      { { "saves/a.srm", NONE }, B_TWO } };
#undef B_TWO
   static const struct entry had[]     = { { "saves/a.srm", ONE },
      { "saves/c.srm", ONE }, { "saves/d.srm", ONE }, { "saves/e.srm", ONE },
      { NULL, NULL } };
   static const struct stored none[]   = { { NULL, NULL } };
   static const struct stored one_a[]  = { { "saves/a.srm", "one" }, { NULL, NULL } };
   static const struct stored new_a[]  = { { "saves/a.srm", "new" }, { NULL, NULL } };
   char path[160];
   int  empty;
   snprintf(path, sizeof(path), "%s/disk/a.srm", directory);
   for (empty = 0; empty < 2; empty++)
   {
      afresh();
      put("b.srm", "two");
      if (empty)
         put_empty("a.srm");
      else
         put("a.srm", "\0\0\0");

      /* Sent whole by a sync that was cut off, as a new one or after a
       * delete */
      there     = one_a;
      journaled = a_one;
      WANT(both, b_only, false);
      diff("ruined, sent before", b_only, b_only, 0);
      CHECK(!*sent && fetches == 1);
      WANT(both, gone, false);
      diff("ruined, sent before, anew", gone, gone, 0);
      CHECK(!*sent && fetches == 1);
      /* The choice is the player's */
      WANT(ruins[empty], ruins[empty], false);
      diff("ruined, keep local", b_only, b_only, 1);
      CHECK(!strcmp(sent, "saves/a.srm ") && !fetches);
      journaled = NULL;
      WANT(both, both, false);
      diff("ruined, one the manifest has forgotten", b_only, both, 0);
      CHECK(!*sent && fetches == 1);

      /* None there, and one that another device sends just then */
      there      = none;
      WANT(ruins[empty], ruins[empty], false);
      diff("ruined, none there", b_only, b_only, 0);
      CHECK(!strcmp(sent, "saves/a.srm ") && !strcmp(asked, "saves/a.srm=none "));
      refuse     = "saves/a.srm";
      there_then = new_a;
      WANT(theirs, b_only, false);
      diff("ruined, another's just then", b_only, b_only, 0);
      CHECK(!strcmp(sent, "saves/a.srm "));
      refuse     = NULL;
      there      = there_then = NULL;

      /* Alone in a directory that has lost the others: left alone as they
       * are */
      put("b.srm", NULL);
      served     = one_a;
      WANT(had, had, true);
      diff("ruined, in a lost directory", had, had, 0);
      CHECK(!*sent && !*deleted && !fetches && !drop_backups());

      /* Synced as for the first time: the server's, and a backup */
      put("b.srm", "two");
      WANT(both, both, false);
      diff("ruined, without a record", both, b_only, 0);
      CHECK(!*sent && holds(path, "one") && drop_backups() == 1);
   }
   afresh();
}

/* A file that cannot be read is not one that a power loss has ruined */
static void not_ruined_lane(void)
{
   static char zeros[1024];
   char path[160], key[] = "saves/a.srm";
   int  i;
   struct cloud_file        item = {0};
   task_cloud_sync_state_t *st   = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
   snprintf(path, sizeof(path), "%s/disk/a.srm", directory);
   afresh();
   put("a.srm", "one");
   item.key  = key;
   item.path = path;
   CHECK(!task_cloud_sync_is_ruined(st, &item));
   ends_after = 0;
   CHECK(!task_cloud_sync_is_ruined(st, &item));
   zeros[sizeof(zeros) - 1] = 1;
   for (i = 0; i < 2; i++)
   {
      CHECK(filestream_write_file(path, zeros, sizeof(zeros)));
      CHECK(task_cloud_sync_is_ruined(st, &item) == (i == 1));
      ends_after = 1;
      CHECK(!task_cloud_sync_is_ruined(st, &item));
      no_read    = "disk/a.srm";
      CHECK(!task_cloud_sync_is_ruined(st, &item));
      no_read    = NULL;
      no_file    = "disk/a.srm";
      CHECK(!task_cloud_sync_is_ruined(st, &item));
      no_file    = NULL;
      zeros[sizeof(zeros) - 1] = 0;
   }
   CHECK(filestream_write_file(path, "", 0));
   CHECK(task_cloud_sync_is_ruined(st, &item));
   CHECK(ends_after < 0);
   free(st->hash_buf);
   free(st);
   afresh();
}

/* A save that is left out of the server's manifest for it has gone with its
 * directory all the same, which the server's others must not pay for */
#define TOP_FOUR { "saves/a.srm", ONE }, { "saves/b.srm", ONE }, \
      { "saves/c.srm", ONE }, { "saves/d.srm", ONE }
#define SNES_YZ(h) { "saves/snes/y.srm", h }, { "saves/snes/z.srm", h }
#define PUT_TOP() do { put("a.srm", "one"); put("b.srm", "one"); \
      put("c.srm", "one"); put("d.srm", "one"); } while (0)
#define PUT_XYZ(x, y, z) do { put("snes/x.srm", x); put("snes/y.srm", y); \
      put("snes/z.srm", z); } while (0)
static void lost_with_unlisted_lanes(void)
{
   static const struct entry three[]      = { TOP_FOUR, { "saves/snes/x.srm", ONE },
      SNES_YZ(ONE), { NULL, NULL } };
   static const struct entry three_less[] = { TOP_FOUR, SNES_YZ(ONE), { NULL, NULL } };
   static const struct entry three_gone[] = { TOP_FOUR, SNES_YZ(""), { NULL, NULL } };
   static const struct stored has[]       = { { "saves/a.srm", "one" },
      { "saves/b.srm", "one" }, { "saves/c.srm", "one" }, { "saves/d.srm", "one" },
      { "saves/snes/x.srm", "" }, { "saves/snes/y.srm", "one" },
      { "saves/snes/z.srm", "one" }, { NULL, NULL } };
#define SNES_PV { "saves/snes/p.srm", ONE }, { "saves/snes/q.srm", ONE }, \
      { "saves/snes/r.srm", ONE }, { "saves/snes/s.srm", ONE }, \
      { "saves/snes/t.srm", ONE }, { "saves/snes/u.srm", ONE }, { "saves/snes/v.srm", ONE }
   static const struct entry eight[]      = { TOP_FOUR, SNES_PV,
      { "saves/snes/w.srm", ONE }, { NULL, NULL } };
   static const struct entry eight_less[] = { TOP_FOUR, SNES_PV, { NULL, NULL } };
#undef SNES_PV
   int i;

   for (i = 0; i < 4; i++)
   {
      afresh();
      capture_manifest = wrote = true;
      PUT_TOP();
      PUT_XYZ("one", "one", "one");
      unlisted = has;
      WANT(three_less, three, true);
      diff("one of three found empty", NULL, three, 0);
      CHECK(!*sent && !*deleted && strstr(title, "conflicts"));
      served   = there = has;
      PUT_XYZ(NULL, NULL, NULL);
      next_sync("one of three found empty, all lost", 0);
      CHECK(!*sent && !*deleted && !fetches && !strcmp(title, "gone: saves/snes"));
      next_sync("one of three found empty, all lost, next", 0);
      CHECK(!*sent && !*deleted && !fetches && !strcmp(title, "gone: saves/snes"));
      if (i == 0)
      {
         /* Back: only what it was before is left of it */
         PUT_XYZ("one", "one", "one");
         next_sync("one of three found empty, all back", 0);
         CHECK(!*sent && !*deleted && strstr(title, "conflicts"));
      }
      else if (i == 1)
      {
         effects_only = true;
         next_sync("one of three found empty, all lost, keep server", 2);
         CHECK(!*sent && !*deleted && fetches == 3 && strstr(title, "failures"));
         next_sync("one of three found empty, keep server, next", 0);
         CHECK(!*sent && !*deleted && !fetches && !strcmp(title, "Cloud Sync finished"));
         effects_only = false;
      }
      else if (i == 2)
      {
         WANT(three_gone, three_gone, false);
         next_sync("one of three found empty, all lost, keep local", 1);
         CHECK(!*sent && !fetches
               && !strcmp(deleted, "saves/snes/y.srm saves/snes/z.srm "));
         next_sync("one of three found empty, keep local, next", 0);
         CHECK(!*sent && !*deleted && !fetches && !strcmp(title, "Cloud Sync finished"));
      }
   }

   /* and a quarter left of eight, one of the lost ones left out */
   afresh();
   PUT_TOP();
   put("snes/p.srm", "one");
   put("snes/q.srm", "one");
   WANT(eight_less, eight, true);
   diff("two left of eight, one not listed", eight_less, eight, 0);
   CHECK(!*sent && !*deleted && !fetches && !strcmp(title, "gone: saves/snes"));
   afresh();
}

/* What says nothing of a loss */
static void not_lost_with_unlisted_lanes(void)
{
   static const struct entry three[]      = { TOP_FOUR, { "saves/snes/x.srm", ONE },
      SNES_YZ(ONE), { NULL, NULL } };
   static const struct entry three_less[] = { TOP_FOUR, SNES_YZ(ONE), { NULL, NULL } };
   static const struct entry x_deleted[]  = { TOP_FOUR, { "saves/snes/x.srm", "" },
      SNES_YZ(ONE), { NULL, NULL } };
   static const struct entry five[]       = { TOP_FOUR, { "saves/snes/v.srm", ONE },
      { "saves/snes/w.srm", ONE }, { "saves/snes/x.srm", ONE }, SNES_YZ(ONE), { NULL, NULL } };
   static const struct entry x_yz[]       = { TOP_FOUR, { "saves/snes/x.srm", ONE },
      SNES_YZ(ONE), { NULL, NULL } };
   static const struct stored has[]       = { { "saves/a.srm", "one" },
      { "saves/b.srm", "one" }, { "saves/c.srm", "one" }, { "saves/d.srm", "one" },
      { "saves/snes/v.srm", "" }, { "saves/snes/w.srm", "" },
      { "saves/snes/x.srm", "" }, { NULL, NULL } };
   static const struct stored no_x[]      = { { "saves/a.srm", "one" },
      { "saves/b.srm", "one" }, { "saves/c.srm", "one" }, { "saves/d.srm", "one" },
      { "saves/snes/y.srm", "one" }, { "saves/snes/z.srm", "one" }, { NULL, NULL } };

   /* One or two deleted here are deleted there, which others here and not
    * listed are nothing to */
   effects_only = true;
   afresh();
   PUT_TOP();
   there = served = has;
   PUT_XYZ("one", NULL, "one");
   diff("one deleted, one not listed", three_less, three, 0);
   CHECK(!*sent && !strcmp(deleted, "saves/snes/y.srm "));
   PUT_XYZ("one", NULL, NULL);
   diff("two deleted, one not listed", three_less, three, 0);
   CHECK(!*sent && !strcmp(deleted, "saves/snes/y.srm saves/snes/z.srm "));

   /* One the manifest has as deleted is no loss */
   PUT_XYZ(NULL, NULL, NULL);
   diff("two deleted, one deleted there", x_deleted, three, 0);
   CHECK(!*sent && !strcmp(deleted, "saves/snes/y.srm saves/snes/z.srm "));

   /* nor one the server was looked through for */
   unlisted = no_x;
   diff("two deleted, one not found", NULL, three, 0);
   CHECK(!*sent && !strcmp(deleted, "saves/snes/y.srm saves/snes/z.srm "));

   /* and one that is here but not listed does not count for the others */
   unlisted = NULL;
   put("snes/v.srm", "one");
   put("snes/w.srm", "one");
   diff("three lost, two here not listed", x_yz, five, 0);
   CHECK(!*sent && !*deleted && !strcmp(title, "gone: saves/snes"));
   effects_only = false;
   afresh();
}

/* The next sync, by what the ones before left there */
static void go_on(const char *name, int resolution)
{
   if (wrote_server)
      next_sync(name, resolution);
   else
      diff(name, no_rows, NULL, resolution);
}

/* The server's manifest was lost, and made again by a device that has none
 * of these */
static const struct entry four[]       = { TOP_FOUR, { NULL, NULL } };
static const struct stored four_ones[] = { { "saves/a.srm", "one" },
   { "saves/b.srm", "one" }, { "saves/c.srm", "one" }, { "saves/d.srm", "one" },
   { NULL, NULL } };
static void lose_unlisted(const struct entry *on_server, const struct entry *had)
{
   afresh();
   capture_manifest = wrote = effects_only = true;
   served           = there = four_ones;
   diff("unlisted, lost", on_server, had, 0);
   CHECK(!*sent && !*deleted && !fetches && !strcmp(title, "gone: saves"));
}

/* A save begun anew after such a loss is a conflict with the server's until
 * the player chooses, whatever ended the hold and however often it syncs */
static void begun_anew_unlisted_lanes(void)
{
   enum { KEEP_SERVER = 1, CUT = 2, CUT_NEXT = 4, NO_ANSWER = 8 };
   static const struct stored no_word[] = { { "saves/a.srm", NULL },
      { "saves/b.srm", "one" }, { "saves/c.srm", "one" }, { "saves/d.srm", "one" },
      { NULL, NULL } };
   static const struct stored newer[]   = { { "saves/a.srm", "two" },
      { "saves/b.srm", "one" }, { "saves/c.srm", "one" }, { "saves/d.srm", "one" },
      { NULL, NULL } };
   char path[160];
   int  i, k;
   snprintf(path, sizeof(path), "%s/disk/a.srm", directory);
   for (i = 0; i < 16; i++)
   {
      unsigned before = failures;
      lose_unlisted(no_rows, four);
      put("a.srm", "new");
      if (!(i & KEEP_SERVER))
      {
         put("b.srm", "one");
         put("c.srm", "one");
         put("d.srm", "one");
      }
      if (i & CUT)
         manifest_again = NULL;
      if (i & NO_ANSWER)
         there          = no_word;
      diff("begun anew, unlisted", no_rows, NULL, i & KEEP_SERVER ? 2 : 0);
      CHECK(!*sent && !*deleted && holds(path, "new"));
      there             = four_ones;
      for (k = 0; k < 4; k++)
      {
         manifest_again = k == 0 && (i & CUT_NEXT) ? NULL : "";
         go_on("begun anew, unlisted, next", 0);
         CHECK(!strstr(sent, "saves/a.srm") && !*deleted && holds(path, "new"));
         CHECK(strcmp(title, "Cloud Sync finished") != 0);
      }
      go_on("begun anew, unlisted, keep local", 1);
      CHECK(strstr(sent, "saves/a.srm ") && holds(path, "new"));
      if (failures != before)
         fprintf(stderr, "FAIL begun anew, unlisted: lane %d\n", i);
   }

   /* One that is back as it was is none: another device's newer one is
    * downloaded */
   lose_unlisted(no_rows, four);
   PUT_TOP();
   there  = newer;
   diff("back as it was, unlisted", no_rows, NULL, 0);
   CHECK(!*sent && !*deleted && !strcmp(title, "Cloud Sync finished"));
   served = newer;
   go_on("back as it was, unlisted, next", 0);
   CHECK(!*sent && !*deleted && fetches == 1 && holds(path, "two"));
   effects_only = false;
   afresh();
}

/* Keep Server brings back what the server has of it, and lists it again */
static void keep_server_unlisted_lanes(void)
{
   static const struct entry b_one[]    = { { "saves/b.srm", ONE }, { NULL, NULL } };
   static const struct entry a_none[]   = { { "saves/a.srm", NONE },
      { "saves/b.srm", ONE }, { "saves/c.srm", ONE }, { "saves/d.srm", ONE }, { NULL, NULL } };
   static const struct stored files[][5] = {
#define BCD { "saves/b.srm", "one" }, { "saves/c.srm", "one" }, { "saves/d.srm", "one" }
      { BCD, { NULL, NULL } },
      { { "saves/a.srm", "" }, BCD, { NULL, NULL } },
      { { "saves/a.srm", NULL }, BCD, { NULL, NULL } },
      { { "saves/a.srm", "new" }, BCD, { NULL, NULL } } };
#undef BCD
   static const struct stored empties[] = { { "saves/a.srm", "" }, { "saves/b.srm", "" },
      { "saves/c.srm", "" }, { "saves/d.srm", "" }, { NULL, NULL } };
   static const struct stored bare[]    = { { NULL, NULL } };
   char path[160], path_d[160];
   int  i;
   snprintf(path, sizeof(path), "%s/disk/a.srm", directory);
   snprintf(path_d, sizeof(path_d), "%s/disk/d.srm", directory);

   for (i = 0; i < 2; i++)
   {
      const struct entry *lists = i ? b_one : no_rows;
      lose_unlisted(lists, four);
      effects_only = false;
      WANT(four, four, false);
      diff("unlisted, lost, keep server", lists, NULL, 2);
      CHECK(!*sent && !*deleted && fetches == 4 && manifest_writes == 1);
      CHECK(holds(path, "one") && holds(path_d, "one") && !strcmp(title, "Cloud Sync finished"));
      next_sync("unlisted, lost, keep server, next", 0);
      CHECK(!*sent && !*deleted && !fetches && !strcmp(title, "Cloud Sync finished"));
   }

   /* None there any more, or an empty one: said once, neither listed nor
    * asked for again. No answer: held until there is one. Another's: taken. */
   for (i = 0; i < 4; i++)
   {
      lose_unlisted(no_rows, four);
      served = files[i];
      diff("unlisted, lost, not all there, keep server", no_rows, NULL, 2);
      CHECK(!*sent && !*deleted && fetches == 4 && holds(path_d, "one"));
      CHECK(!strcmp(title, i < 3 ? "Cloud Sync finished with failures" : "Cloud Sync finished"));
      CHECK(i < 3 ? !path_is_valid(path) : holds(path, "new"));
      CHECK(wrote_server && (cloud_manifest_find(wrote_server, "saves/a.srm") != NULL) == (i == 3));
      go_on("unlisted, lost, not all there, next", 0);
      CHECK(!*sent && !*deleted && !fetches);
      CHECK(!strcmp(title, i == 2 ? "gone: saves" : "Cloud Sync finished"));
      served = four_ones;
      go_on("unlisted, lost, not all there, keep server again", 2);
      CHECK(!*sent && !*deleted && fetches == (i == 2 ? 1u : 0u));
      CHECK(!strcmp(title, "Cloud Sync finished"));
      if (i == 2)
         CHECK(holds(path, "one"));
   }
   for (i = 0; i < 4; i++)
   {
      lose_unlisted(no_rows, four);
      served      = i & 1 ? empties : bare;
      destructive = (i & 2) != 0;
      diff("unlisted, lost, none there, keep server", no_rows, NULL, 2);
      CHECK(!*sent && !*deleted && fetches == 4 && !path_is_valid(path));
      CHECK(!strcmp(title, "Cloud Sync finished with failures"));
      go_on("unlisted, lost, none there, next", 0);
      CHECK(!*sent && !*deleted && !fetches && !strcmp(title, "Cloud Sync finished"));
      CHECK(!wrote_server || !wrote_server->size);
   }

   /* No save was lost of one that was empty here too */
   lose_unlisted(no_rows, a_none);
   served = files[1];
   diff("unlisted, lost, was empty, keep server", no_rows, NULL, 2);
   CHECK(!path_is_valid(path) && fetches == 4 && !strcmp(title, "Cloud Sync finished"));

   /* The running content's is left for later */
   lose_unlisted(no_rows, four);
   pathname_conform_slashes_to_os(path);
   live_path = path;
   diff("unlisted, lost, one in use, keep server", no_rows, NULL, 2);
   CHECK(fetches == 3 && !path_is_valid(path) && !*sent && !*deleted);
   live_path = NULL;
   go_on("unlisted, lost, one in use, next", 0);
   CHECK(!*deleted && !strcmp(title, "gone: saves"));
   go_on("unlisted, lost, one in use, keep server again", 2);
   CHECK(fetches == 1 && holds(path, "one") && !strcmp(title, "Cloud Sync finished"));
   effects_only = false;
   afresh();
}

/* The saves that are here count as that, listed or not: one or two deleted
 * are no loss, and hold up none of the others */
static void deleted_with_unlisted_lanes(void)
{
   static const struct entry ten[]    = { TOP_FOUR, { "saves/snes/p.srm", ONE },
      { "saves/snes/q.srm", ONE }, { "saves/snes/r.srm", ONE }, { "saves/snes/s.srm", ONE },
      { "saves/snes/t.srm", ONE }, { "saves/snes/u.srm", ONE }, { NULL, NULL } };
   static const struct entry a_b[]    = { { "saves/a.srm", ONE },
      { "saves/b.srm", ONE }, { NULL, NULL } };
   static const struct entry three[]  = { TOP_FOUR, { "saves/snes/x.srm", ONE },
      SNES_YZ(ONE), { NULL, NULL } };
   static const struct entry seven[]  = { TOP_FOUR, { "saves/snes/p.srm", ONE },
      { "saves/snes/q.srm", ONE }, { "saves/snes/r.srm", ONE },
      { "saves/snes/x.srm", ONE }, SNES_YZ(ONE), { NULL, NULL } };
   static const struct stored bare[]  = { { NULL, NULL } };
   static const struct stored has[]   = { { "saves/snes/x.srm", "one" },
      { "saves/snes/y.srm", "one" }, { "saves/snes/z.srm", "one" }, { NULL, NULL } };
   static const char *const snes[]    = { "snes/p.srm", "snes/q.srm", "snes/r.srm",
      "snes/s.srm", "snes/t.srm", "snes/u.srm" };
   char   path[160];
   size_t k;
   int    i;
   effects_only = true;
   for (i = 0; i < 4; i++)
   {
      unsigned before = failures;
      bool     listed = i & 1;
      afresh();
      capture_manifest = wrote = true;
      served = there = bare;
      for (k = 0; k < sizeof(snes) / sizeof(snes[0]); k++)
         put(snes[k], "one");
      if (i < 2)
         put("b.srm", "one");
      put("c.srm", "one");
      put("d.srm", "new");
      diff("deleted, others not listed", listed ? a_b : no_rows, ten, 0);
      CHECK(strstr(sent, "saves/d.srm ") && !strcmp(title, "Cloud Sync finished"));
      CHECK(!strcmp(deleted, !listed ? "" : i < 2 ? "saves/a.srm " : "saves/a.srm saves/b.srm "));
      next_sync("deleted, others not listed, next", 0);
      CHECK(!*sent && !*deleted && !strcmp(title, "Cloud Sync finished"));
      if (failures != before)
         fprintf(stderr, "FAIL deleted, others not listed: lane %d\n", i);
   }

   /* Three can be a loss, listed or not */
   for (i = 0; i < 2; i++)
   {
      afresh();
      for (k = 0; k < sizeof(snes) / sizeof(snes[0]); k++)
         put(snes[k], "one");
      put("d.srm", "one");
      diff("three gone, others not listed", i ? a_b : no_rows, ten, 0);
      CHECK(!*sent && !*deleted && !strcmp(title, "gone: saves"));
   }

   /* as the next sync deletes them once another device has listed them */
   afresh();
   capture_manifest = wrote = true;
   for (k = 0; k < 3; k++)
      put(snes[k], "one");
   diff("seven gone, none listed", no_rows, seven, 0);
   CHECK(!*sent && !*deleted && !strcmp(title, "gone: saves"));
   diff("seven gone, listed again", seven, NULL, 0);
   CHECK(!*sent && !*deleted && !strcmp(title, "gone: saves"));

   /* A directory that is back with none of it listed was held all the same */
   snprintf(path, sizeof(path), "%s/disk/snes/x.srm", directory);
   afresh();
   capture_manifest = wrote = true;
   served = there = has;
   PUT_TOP();
   diff("directory unlisted, lost", four, three, 0);
   CHECK(!*sent && !*deleted && !strcmp(title, "gone: saves/snes"));
   PUT_XYZ("new", "one", "one");
   for (i = 0; i < 3; i++)
   {
      if (i)
         next_sync("directory unlisted, back, next", 0);
      else
         diff("directory unlisted, back", four, NULL, 0);
      CHECK(!*sent && !*deleted && holds(path, "new"));
      CHECK(!strcmp(title, "Cloud Sync finished with conflicts"));
   }
   effects_only = false;
   afresh();
}

/* The manifest has a whole save, and what is in its place is empty: a new
 * one here does not end that by itself, had this device it as empty or not */
static void listed_whole_empty_there_lanes(void)
{
   char path[160];
   int  i;
   snprintf(path, sizeof(path), "%s/disk/a.srm", directory);
   for (i = 0; i < 8; i++)
   {
      const struct entry *had = i & 1 ? a_empty : no_rows;
      afresh();
      put("a.srm", "one");
      served = there = a_file_empty;
      finds  = (i & 4) != 0;
      wrote  = true;
      WANT(a_two, no_rows, true);
      if (i & 2)
         memcpy(want_local, had, sizeof(a_empty[0]));
      diff("listed whole, empty there, new here", a_two, had, i & 2 ? 2 : 0);
      CHECK(!*sent && !*deleted && !manifest_writes && holds(path, "one")
            && !strcmp(title, "Cloud Sync finished with conflicts"));
      memset(want_local, 0, sizeof(want_local));
      diff("listed whole, empty there, new here, next", a_two, NULL, 0);
      CHECK(!*sent && !*deleted && !manifest_writes && holds(path, "one")
            && !strcmp(title, "Cloud Sync finished with conflicts"));
      WANT(a_one, a_one, false);
      diff("listed whole, empty there, new here, keep local", a_two, NULL, 1);
      CHECK(!strcmp(sent, "saves/a.srm ") && holds(path, "one"));
   }
   afresh();
}
#undef TOP_FOUR
#undef SNES_YZ
#undef PUT_TOP
#undef PUT_XYZ

/* A server without a manifest is asked for the files themselves */
static void unlisted_lanes(void)
{
   static const struct entry none[]    = { { NULL, NULL } };
   static const struct entry both[]    = {
      { "saves/a.srm", ONE }, { "saves/sub/b.srm", TWO }, { NULL, NULL } };
   static const struct entry a_new[]   = {
      { "saves/a.srm", NEW }, { "saves/sub/b.srm", TWO }, { NULL, NULL } };
   static const struct entry b_only[]  = {
      { "saves/sub/b.srm", TWO }, { NULL, NULL } };
   static const struct entry with_c[]  = { { "saves/a.srm", ONE },
      { "saves/c.srm", OLD }, { "saves/sub/b.srm", TWO }, { NULL, NULL } };
   static const struct entry c_gone[]  = { { "saves/a.srm", ONE },
      { "saves/c.srm", "" }, { "saves/sub/b.srm", TWO }, { NULL, NULL } };
   static const struct stored empty[]  = { { NULL, NULL } };
   static const struct stored same_a[] = { { "saves/a.srm", "one" }, { NULL, NULL } };
   static const struct stored new_a[]  = { { "saves/a.srm", "new" }, { NULL, NULL } };
   static const struct stored has_c[]  = { { "saves/a.srm", "one" },
      { "saves/c.srm", "new" }, { "saves/sub/b.srm", "two" }, { NULL, NULL } };
   static const struct stored no_b[]   = { { "saves/a.srm", "new" },
      { "saves/sub/b.srm", NULL }, { NULL, NULL } };
   char path[160], left[200];
   unsigned i;
   struct dir_listing *backups;

   put("a.srm", "one");
   put("sub/b.srm", "two");
   server = SERVER_OK;

   unlisted = empty;
   WANT(both, both, false);
   diff("unlisted, empty", NULL, none, 0);
   CHECK(!strcmp(sent, "saves/a.srm saves/sub/b.srm ") && fetches == 2 && !*deleted);

   /* An upload that finds what is in its place is enough for what was
    * never synced, with backups on and no conflict to settle */
   finds = true;
   diff("unlisted, found by the upload", NULL, none, 0);
   CHECK(!strcmp(sent, "saves/a.srm saves/sub/b.srm ") && !fetches);
   diff("unlisted, synced before", NULL, both, 0);
   CHECK(!strcmp(sent, "saves/a.srm saves/sub/b.srm ") && fetches == 2);
   diff("unlisted, one synced before", NULL, b_only, 0);
   CHECK(!strcmp(sent, "saves/a.srm saves/sub/b.srm ") && fetches == 1);
   diff("unlisted, to settle", NULL, none, 2);
   CHECK(!strcmp(sent, "saves/a.srm saves/sub/b.srm ") && fetches == 2);
   destructive = true;
   diff("unlisted, no backups", NULL, none, 0);
   CHECK(!strcmp(sent, "saves/a.srm saves/sub/b.srm ") && fetches == 2);
   finds = destructive = false;

   unlisted = same_a;
   diff("unlisted, has one of ours", NULL, none, 0);
   CHECK(!strcmp(sent, "saves/sub/b.srm ") && !*deleted);

   /* Another device's save is a conflict, not something to replace */
   unlisted = new_a;
   WANT(a_new, b_only, true);
   diff("unlisted, another's save", NULL, none, 0);
   CHECK(!strcmp(sent, "saves/sub/b.srm ") && !*deleted);

   /* unless the player says so: then nothing is asked */
   WANT(both, both, false);
   diff("unlisted, keep local", NULL, none, 1);
   CHECK(!strcmp(sent, "saves/a.srm saves/sub/b.srm ") && !fetches);

   /* Ours is as last synced, theirs is newer: it is downloaded */
   WANT(a_new, a_new, false);
   diff("unlisted, a newer save", NULL, both, 0);
   snprintf(path, sizeof(path), "%s/disk/a.srm", directory);
   CHECK(!strcmp(sent, "saves/sub/b.srm ") && holds(path, "new"));
   put("a.srm", "one");

   /* One file it does not answer for stops the sync */
   unlisted = no_b;
   WANT(none, none, true);
   diff("unlisted, no answer", NULL, both, 0);
   CHECK(!*sent && !*deleted && holds(path, "one"));

   /* Synced before and not here: looked for all the same */
   unlisted = has_c;
   {
      static const struct entry want[] = { { "saves/a.srm", ONE },
         { "saves/c.srm", NEW }, { "saves/sub/b.srm", TWO }, { NULL, NULL } };
      /* that it was here is kept, or the next sync would bring it back */
      WANT(want, with_c, true);
      diff("unlisted, changed there and gone here", NULL, with_c, 0);
      CHECK(!*sent && !*deleted && fetches == 3);
   }

   /* What a sync that was cut off left goes, where no other writes to it */
   unlisted = NULL;
   {
      char fresh[180];
      put("a.srm", "one");
      put("gone/x.srm.rafetching", "par");
      put("a.srm.rafetching", "par");
      snprintf(fresh, sizeof(fresh), "%s/disk/a.srm.rafetching", directory);
      snprintf(path, sizeof(path), "%s/disk/gone/x.srm.rafetching", directory);
      CHECK(path_set_mtime(path, (int64_t)time(NULL) - 2 * 60 * 60));
      WANT(both, both, false);
      diff("a download cut off", both, both, 0);
      CHECK(!path_is_valid(path) && path_is_valid(fresh));
      CHECK(!*sent && !*deleted && !fetches);
      put("a.srm.rafetching", NULL);
   }

   /* A delete on one side. b.srm is there and unchanged throughout */
   {
      static const struct entry a_gone[] = { { "saves/a.srm", "" },
         { "saves/sub/b.srm", TWO }, { NULL, NULL } };
      static const struct entry c_new[]  = { { "saves/a.srm", ONE },
         { "saves/c.srm", NEW }, { "saves/sub/b.srm", TWO }, { NULL, NULL } };
      unsigned d;

      /* Followed, and still said for the devices that have yet to hear */
      snprintf(path, sizeof(path), "%s/disk/a.srm", directory);
      for (d = 0; d < 2; d++)
      {
         destructive = d != 0;
         put("a.srm", "one");
         WANT(a_gone, a_gone, false);
         diff("deleted there", a_gone, both, 0);
         CHECK(!*sent && !*deleted && !fetches && !path_is_valid(path));

         /* Changed here: the choices are to follow it, or to send it */
         put("a.srm", "one");
         WANT(a_gone, a_gone, false);
         diff("deleted there, changed here, keep server", a_gone, a_new, 2);
         CHECK(!*sent && !*deleted && !fetches && !path_is_valid(path));
         put("a.srm", "one");
         WANT(both, both, false);
         diff("deleted there, changed here, keep local", a_gone, a_new, 1);
         CHECK(!strcmp(sent, "saves/a.srm ") && !*deleted && path_is_valid(path));
      }
      destructive = false;

      /* Changed there and gone here is a conflict until there is a choice */
      WANT(c_new, with_c, true);
      diff("changed there, deleted here", c_new, with_c, 0);
      CHECK(!*sent && !*deleted && !fetches);
      WANT(c_gone, c_gone, false);
      diff("changed there, deleted here, keep local", c_new, with_c, 1);
      CHECK(!*sent && !strcmp(deleted, "saves/c.srm ") && !fetches);
      put("a.srm", "one");
   }

   /* What is known to be deleted stays so where the server has none */
   unlisted = same_a;
   WANT(c_gone, c_gone, false);
   diff("unlisted, a deleted file", NULL, c_gone, 0);
   CHECK(!strcmp(sent, "saves/sub/b.srm ") && !*deleted && fetches == 3);

   /* Another device has made it again: it is downloaded, not deleted */
   unlisted = has_c;
   {
      static const struct entry want[] = { { "saves/a.srm", ONE },
         { "saves/c.srm", NEW }, { "saves/sub/b.srm", TWO }, { NULL, NULL } };
      WANT(want, want, false);
      diff("unlisted, deleted here and made again", NULL, c_gone, 0);
      snprintf(path, sizeof(path), "%s/disk/c.srm", directory);
      CHECK(!*sent && !*deleted && holds(path, "new"));
      put("c.srm", NULL);
   }

   for (i = 0; i < 8; i++)
   {
      snprintf(left, sizeof(left), "%s/cloudsync-%u.rafetching", directory, i);
      CHECK(!path_is_valid(left));
   }
   /* What the download replaced, and the two deletes followed */
   snprintf(path, sizeof(path), "%s/cloud_backups/saves", directory);
   backups = dir_paths_new(path, NULL, false, false, true, true);
   CHECK(backups && backups->size == 3);
   for (i = 0; backups && i < backups->size; i++)
   {
      CHECK(holds(backups->entries[i].name, "one"));
      filestream_delete(backups->entries[i].name);
   }
   dir_listing_free(backups);
   unlisted = NULL;
   put("a.srm", NULL);
   put("sub/b.srm", NULL);
}

/* Another device replaces the manifest while this one syncs: a.srm and
 * b.srm are here, and a.srm changed since both were synced */
/* A first sync has rows in the order the uploads ended in: every one that
 * another device was first with is found, and the rest are as they were */
static void merge_lanes(void)
{
   static const struct entry now[]  = { { "saves/b.srm", NEW, NULL, "1 -" },
      { "saves/D.srm", NEW }, { "saves/a.srm", NEW }, { NULL, NULL } };
   static const struct entry ours[] = { { "saves/e.srm", ONE, "\"e\"", "1 -" },
      { "saves/d.srm", ONE }, { "saves/a.srm", ONE }, { "saves/c.srm", TWO, "\"c\"" },
      { "saves/b.srm", ONE }, { NULL, NULL } };
   static const struct entry srv[]  = { { "saves/a.srm", NEW, NULL, "" },
      { "saves/b.srm", NEW, NULL, "1 -" }, { "saves/c.srm", TWO, "\"c\"", "" },
      { "saves/D.srm", NEW, NULL, "" }, { "saves/e.srm", ONE, "\"e\"", "1 -" }, { NULL, NULL } };
   static const struct entry left[] = { { "saves/c.srm", TWO, "\"c\"" },
      { "saves/e.srm", ONE, "\"e\"" }, { NULL, NULL } };
   task_cloud_sync_state_t st;
   unsigned                i;

   memset(&st, 0, sizeof(st));
   st.server_now              = manifest_of(now);
   st.updated_server_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st.updated_local_manifest  = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   for (i = 0; ours[i].key; i++)
   {
      cloud_manifest_append_version(st.updated_server_manifest, ours[i].key, ours[i].hash, ours[i].version);
      if (ours[i].was)
         st.updated_server_manifest->list[i].was = strdup(ours[i].was);
      cloud_manifest_append_version(st.updated_local_manifest, ours[i].key, ours[i].hash, ours[i].version);
   }
   CHECK(task_cloud_sync_merge_manifest(&st) && st.conflicts);
   check_manifest("merged, the server's", st.updated_server_manifest, srv);
   check_manifest("merged, ours", st.updated_local_manifest, left);
   cloud_manifest_free(st.server_now);
   cloud_manifest_free(st.updated_server_manifest);
   cloud_manifest_free(st.updated_local_manifest);
}

/* A journal has more than one line for a file, in any order */
static void journal_lanes(void)
{
   static const struct entry lines[] = { { "saves/c.srm", ONE }, { "saves/a.srm", TWO },
      { "saves/B.srm", "-" }, { "saves/a.srm", ONE }, { "saves/a.srm", "-" }, { NULL, NULL } };
   task_cloud_sync_state_t st;
   memset(&st, 0, sizeof(st));
   CHECK(!task_cloud_sync_journal_has(&st, "saves/a.srm", ONE));
   st.journal     = manifest_of(lines);
   st.journal_was = st.journal->size;
   CHECK(task_cloud_sync_journal_has(&st, "saves/a.srm", ONE));
   CHECK(task_cloud_sync_journal_has(&st, "saves/A.srm", TWO));
   CHECK(task_cloud_sync_journal_has(&st, "saves/a.srm", NULL));
   CHECK(task_cloud_sync_journal_has(&st, "saves/b.srm", ""));
   CHECK(task_cloud_sync_journal_has(&st, "saves/c.srm", ONE));
   CHECK(!task_cloud_sync_journal_has(&st, "saves/c.srm", TWO));
   CHECK(!task_cloud_sync_journal_has(&st, "saves/a.srm", NEW));
   CHECK(!task_cloud_sync_journal_has(&st, "saves/a", ONE));
   CHECK(!task_cloud_sync_journal_has(&st, "saves/d.srm", ONE));
   CHECK(!task_cloud_sync_journal_has(&st, NULL, ONE));
   cloud_manifest_free(st.journal);
}

#ifndef _WIN32
#include <signal.h>
#include <sys/resource.h>

/* The journal is written over on a disk with no room: the one there stays */
static void journal_full_disk_lane(void)
{
   static const struct entry lines[] = { { "saves/a.srm", ONE },
      { "saves/b.srm", "-" }, { NULL, NULL } };
   static const struct entry none[]  = { { NULL, NULL } };
   static const char was[]  = ONE " saves/a.srm\n" TWO " saves/a.srm\n- saves/b.srm\n";
   static const char left[] = ONE " saves/a.srm\n- saves/b.srm\n";
   static task_cloud_sync_state_t st;
   struct rlimit limit, small;
   char *path;
   char *text  = NULL;
   int64_t len = 0;
   memset(&st, 0, sizeof(st));
   strlcpy(st.dir_core_assets, ".", sizeof(st.dir_core_assets));
   st.journal                = manifest_of(lines);
   st.updated_local_manifest = manifest_of(none);
   path                      = task_cloud_sync_journal_path(&st);
   CHECK(path && filestream_write_file(path, was, sizeof(was) - 1));

   signal(SIGXFSZ, SIG_IGN);
   getrlimit(RLIMIT_FSIZE, &limit);
   small          = limit;
   small.rlim_cur = 20;
   setrlimit(RLIMIT_FSIZE, &small);
   task_cloud_sync_journal_settle(&st);
   setrlimit(RLIMIT_FSIZE, &limit);
   CHECK(filestream_read_file(path, (void**)&text, &len)
         && len == (int64_t)sizeof(was) - 1 && !memcmp(text, was, (size_t)len));
   free(text);
   text = NULL;

   /* With room it has what is left */
   task_cloud_sync_journal_settle(&st);
   CHECK(filestream_read_file(path, (void**)&text, &len)
         && len == (int64_t)sizeof(left) - 1 && !memcmp(text, left, (size_t)len));
   free(text);

   /* and is gone once the manifest has it all */
   cloud_manifest_free(st.journal);
   st.journal = manifest_of(none);
   task_cloud_sync_journal_settle(&st);
   CHECK(!path_is_valid(path));
   free(path);
   cloud_manifest_free(st.journal);
   cloud_manifest_free(st.updated_local_manifest);
}

/* A file can have so many bytes, until there is room again */
static struct rlimit room;
static void room_again(void)
{
   setrlimit(RLIMIT_FSIZE, &room);
}

static void room_again_noted(void)
{
   room_again();
   want_noted = true;
}

static void room_for(size_t bytes)
{
   struct rlimit small;
   getrlimit(RLIMIT_FSIZE, &room);
   small          = room;
   small.rlim_cur = bytes;
   setrlimit(RLIMIT_FSIZE, &small);
}

/* The disk is full for some of a sync's notes, and the sync is cut off:
 * what the journal has is never without the server and directory it is of,
 * and nothing that was noted before is lost */
static void journal_no_room_lanes(void)
{
   static const char *const name[]    = { "room again, the same",
      "room again, another server", "room again, elsewhere" };
   static const struct entry server_has[] = {
      { "saves/a.srm", ONE }, { "saves/b.srm", NEW }, { NULL, NULL } };
   static const struct entry one[]    = {
      { "saves/a.srm", ONE }, { "saves/b.srm", ONE }, { NULL, NULL } };
   static const struct entry two[]    = {
      { "saves/a.srm", NEW }, { "saves/b.srm", ONE }, { NULL, NULL } };
   task_cloud_sync_state_t *st;
   struct entry known[5];
   char  disk[33], path[160], journal[160], text[256];
   int   i;

   snprintf(path, sizeof(path), "%s/disk", directory);
   task_cloud_sync_dir_id(disk, path);
   effects_only = true;
   wrote        = true;

   /* None for the first note, and room for the next */
   for (i = 0; i < 3; i++)
   {
      leave_files(NULL, NULL);
      server_id  = ONE;
      put("a.srm", "one");
      put("b.srm", "new");
      server     = SERVER_REFUSES;
      on_upload  = room_again_noted;
      room_for(0);
      diff("no room for a note", no_rows, NULL, 0);
      room_again();
      want_noted = false;
      CHECK(!strcmp(sent, "saves/a.srm saves/b.srm "));
      CHECK(strstr(noted, ONE " saves/a.srm\n") && strstr(noted, NEW " saves/b.srm\n"));

      leave_files(NULL, noted);
      server     = SERVER_OK;
      server_id  = i == 1 ? TWO : ONE;
      synced     = i == 2 ? "other" : "disk";
      put("a.srm", "one");
      put("b.srm", "two");
      diff(name[i], server_has, NULL, 0);
      CHECK(!strcmp(sent, i ? "" : "saves/b.srm ") && !*deleted && !fetches);
      put("a.srm", NULL);
      put("b.srm", NULL);
      synced     = "disk";
   }

   /* None at all, after a sync with another server that was cut off once it
    * had put a file here: that is still no change to this one's */
   memset(known, 0, sizeof(known));
   memcpy(known, one, 2 * sizeof(*known));
   known[2].key  = "sync-server";
   known[2].hash = ONE;
   known[3].key  = "sync-root/saves";
   known[3].hash = disk;
   snprintf(text, sizeof(text), TWO " sync-server\n%s sync-root/saves\n"
         NEW " saves/a.srm\n", disk);
   leave_files(known, text);
   put("a.srm", "new");
   put("b.srm", "one");
   put("c.srm", "one");
   server_id  = TWO;
   server     = SERVER_REFUSES;
   want_noted = true;
   room_for(0);
   diff("no room for any note", two, NULL, 0);
   room_again();
   want_noted = false;
   CHECK(!strcmp(sent, "saves/c.srm ") && !strcmp(noted, text));
   leave_files(known, noted);
   put("c.srm", NULL);
   server_id  = ONE;
   server     = SERVER_OK;
   diff("no room for any note, back", one, NULL, 0);
   CHECK(!*sent && !*deleted && !fetches);
   put("a.srm", NULL);
   put("b.srm", NULL);

   /* Room for half a line: the next note is not joined to it */
   leave_files(NULL, NULL);
   snprintf(journal, sizeof(journal), "%s/" CS_JOURNAL_FILENAME, directory);
   for (i = 0; i < 2; i++)
   {
      st = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
      strlcpy(st->dir_core_assets, directory, sizeof(st->dir_core_assets));
      if (i)
      {
         CHECK(task_cloud_sync_journal_read(st));
         CHECK(task_cloud_sync_journal_has(st, "saves/a.srm", ONE));
         CHECK(task_cloud_sync_journal_has(st, "saves/b.srm", TWO));
         CHECK(task_cloud_sync_journal_has(st, "saves/c.srm", NEW));
      }
      else
      {
         task_cloud_sync_journal_add(st, "saves/a.srm", ONE);
         room_for((size_t)path_get_size(journal) + 20);
         task_cloud_sync_journal_add(st, "saves/b.srm", TWO);
         room_again();
         task_cloud_sync_journal_add(st, "saves/c.srm", NEW);
         if (st->journal_file)
            filestream_close(st->journal_file);
      }
      cloud_manifest_free(st->journal);
      free(st);
   }

   leave_files(NULL, NULL);
   server_id    = "";
   effects_only = false;
   wrote        = false;
}
#endif

static void overlap_lanes(void)
{
#define ROW(k, h) "{\"path\":\"saves/" k "\",\"hash\":\"" h "\"}"
   static const struct entry before[] = {
      { "saves/a.srm", OLD }, { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry ours[]   = {
      { "saves/a.srm", ONE }, { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry b_new[]  = {
      { "saves/a.srm", ONE }, { "saves/b.srm", NEW }, { NULL, NULL } };
   static const struct entry b_gone[] = {
      { "saves/a.srm", ONE }, { "saves/b.srm", "" }, { NULL, NULL } };
   static const struct entry with_c[] = { { "saves/a.srm", ONE },
      { "saves/b.srm", TWO }, { "saves/c.srm", NEW }, { NULL, NULL } };
   static const struct entry a_new[]  = {
      { "saves/a.srm", NEW }, { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry b_only[] = {
      { "saves/b.srm", TWO }, { NULL, NULL } };

   put("a.srm", "one");
   put("b.srm", "two");
   server = SERVER_OK;

   manifest_again = "[" ROW("a.srm", OLD) "," ROW("b.srm", TWO) "]";
   WANT(ours, ours, false);
   diff("overlap, none", before, before, 0);
   CHECK(!strcmp(sent, "saves/a.srm ") && manifest_reads == 1 && manifest_writes == 1);

   /* Theirs is kept in the server's, and seen as a change next time */
   manifest_again = "[" ROW("b.srm", NEW) "," ROW("a.srm", OLD) "]";
   WANT(b_new, ours, false);
   diff("overlap, another file changed", before, before, 0);
   manifest_again = "[" ROW("a.srm", OLD) "," ROW("b.srm", "") "]";
   WANT(b_gone, ours, false);
   diff("overlap, another file deleted", before, before, 0);
   manifest_again = "[" ROW("a.srm", OLD) "," ROW("b.srm", TWO) "," ROW("c.srm", NEW) "]";
   WANT(with_c, ours, false);
   diff("overlap, a file added", before, before, 0);

   /* The same file: a conflict, unless it is the same change */
   manifest_again = "[" ROW("a.srm", NEW) "," ROW("b.srm", TWO) "]";
   WANT(a_new, b_only, true);
   diff("overlap, the same file", before, before, 0);
   CHECK(manifest_writes == 1);
   manifest_again = "[" ROW("a.srm", ONE) "," ROW("b.srm", TWO) "]";
   WANT(ours, ours, false);
   diff("overlap, the same change", before, before, 0);

   /* Changed there, deleted here */
   put("b.srm", NULL);
   manifest_again = "[" ROW("a.srm", OLD) "," ROW("b.srm", NEW) "]";
   {
      static const struct entry a_only[] = { { "saves/a.srm", ONE }, { NULL, NULL } };
      WANT(b_new, a_only, true);
      diff("overlap, deleted here", before, before, 0);
      CHECK(!strcmp(deleted, "saves/b.srm "));
   }
   put("b.srm", "two");

   /* Replaced by another device just before ours is written: the server
    * refuses, and theirs is merged in */
   manifest_again    = "[" ROW("a.srm", OLD) "," ROW("b.srm", TWO) "]";
   manifest_refusals = 1;
   manifest_then[0]  = "[" ROW("a.srm", OLD) "," ROW("b.srm", NEW) "]";
   WANT(b_new, ours, false);
   diff("refused, another file changed", before, before, 0);
   CHECK(manifest_reads == 2 && manifest_writes == 1);

   manifest_again    = "[" ROW("a.srm", OLD) "," ROW("b.srm", TWO) "]";
   manifest_refusals = 2;
   manifest_then[0]  = "[" ROW("a.srm", OLD) "," ROW("b.srm", NEW) "]";
   manifest_then[1]  = "[" ROW("a.srm", OLD) "," ROW("b.srm", NEW) "," ROW("c.srm", NEW) "]";
   {
      static const struct entry want[] = { { "saves/a.srm", ONE },
         { "saves/b.srm", NEW }, { "saves/c.srm", NEW }, { NULL, NULL } };
      WANT(want, ours, false);
      diff("refused twice", before, before, 0);
      CHECK(manifest_reads == 3 && manifest_writes == 1);
   }
   manifest_then[1]  = NULL;

   manifest_again    = "[" ROW("a.srm", OLD) "," ROW("b.srm", TWO) "]";
   manifest_refusals = 1;
   manifest_then[0]  = "[" ROW("a.srm", NEW) "," ROW("b.srm", TWO) "]";
   WANT(a_new, b_only, true);
   diff("refused, the same file", before, before, 0);
   CHECK(manifest_writes == 1);

   /* There was none, and now there is another device's */
   manifest_again    = "";
   manifest_refusals = 1;
   manifest_then[0]  = "[" ROW("c.srm", NEW) "]";
   {
      static const struct entry none[] = { { NULL, NULL } };
      static const struct entry want[] = { { "saves/a.srm", ONE },
         { "saves/b.srm", TWO }, { "saves/c.srm", NEW }, { NULL, NULL } };
      WANT(want, ours, false);
      diff("refused, the first manifest", none, none, 1);
      CHECK(manifest_writes == 1);
   }

   /* Refused with nothing changed, or every time: the sync fails */
   manifest_again    = "[" ROW("a.srm", OLD) "," ROW("b.srm", TWO) "]";
   manifest_refusals = 9;
   manifest_then[0]  = NULL;
   WANT(ours, ours, true);
   diff("refused for another reason", before, before, 0);
   CHECK(manifest_reads == 2 && !manifest_writes);
   manifest_refusals = 9;
   manifest_then[0]  = "[" ROW("a.srm", OLD) "," ROW("b.srm", NEW) "]";
   manifest_then[1]  = "[" ROW("a.srm", OLD) "," ROW("b.srm", TWO) "]";
   manifest_then[2]  = "[" ROW("a.srm", OLD) "," ROW("b.srm", NEW) "]";
   manifest_then[3]  = "[" ROW("a.srm", OLD) "," ROW("b.srm", TWO) "," ROW("c.srm", NEW) "]";
   WANT(b_new, ours, true);
   diff("refused every time", before, before, 0);
   CHECK(manifest_reads == 4 && !manifest_writes);
   manifest_refusals = 0;
   memset(manifest_then, 0, sizeof(manifest_then));
   manifest_again    = "[" ROW("a.srm", OLD) "," ROW("b.srm", TWO) "]";

   /* A manifest that cannot be read is not replaced */
   WANT(ours, ours, true);
   manifest_again = NULL;
   diff("overlap, no answer", before, before, 0);
   CHECK(!manifest_writes);
   manifest_again = "[{\"path\":\"saves/a";
   diff("overlap, half written", before, before, 0);
   CHECK(!manifest_writes);

   /* and nothing is read again when there is nothing to write */
   manifest_again = "";
   WANT(ours, ours, false);
   diff("overlap, nothing to write", ours, ours, 0);
   CHECK(!manifest_reads && !manifest_writes);
   put("a.srm", NULL);
   put("b.srm", NULL);
}

/* A directory that is not set is none to sync: "" with a slash is "/" */
/* No download is left behind in the directory the sync keeps its own in */
static bool no_fetching_left(void)
{
   struct RDIR *d = retro_opendir(directory);
   bool   ok = d != NULL;
   while (d && retro_readdir(d))
      if (strstr(retro_dirent_get_name(d), ".rafetching"))
         ok = false;
   if (d)
      retro_closedir(d);
   return ok;
}

/* A replay being recorded is not hashed, sent or taken for deleted: what
 * is known of it stays, on both sides, and the names it starts are synced */
static void recording_lane(void)
{
   static const struct entry rows[] = {
      { "saves/r.replay", ONE }, { "saves/r.replay1", ONE }, { NULL, NULL } };
   struct tcs_root          roots[2];
   nbio_budget_t            b;
   size_t                   at;
   task_cloud_sync_state_t *st = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));

   memset(roots, 0, sizeof(roots));
   memset(&b, 0, sizeof(b));
   roots[0].name               = "saves";
   roots[0].path               = directory;
   st->dirlist                 = roots;
   st->server_manifest         = manifest_of(rows);
   st->local_manifest          = manifest_of(rows);
   st->current_manifest        = manifest_of(rows);
   st->unread                  = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->updated_server_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->updated_local_manifest  = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   free(st->current_manifest->list[0].hash);
   st->current_manifest->list[0].hash = NULL;
   st->current_manifest->list[0].path = strdup("/s/r.replay");
   recorded_to                 = "/r.replay";

   CHECK(task_cloud_sync_hash_current(st, &b));
   CHECK(!st->current_manifest->list[0].hash && !st->hash_cur.file);
   CHECK(!task_cloud_sync_key_in_scope(st, "saves/r.replay"));
   CHECK(task_cloud_sync_key_in_scope(st, "saves/r.replay1"));
   task_cloud_sync_maybe_ignore(st);
   task_cloud_sync_fold_manifest_adds(st);
   CHECK(st->current_idx == 1 && st->local_idx == 1 && st->server_idx == 1);
   CHECK(st->updated_server_manifest->size == 1 && st->updated_local_manifest->size == 1);
   CHECK(cloud_manifest_search(st->updated_server_manifest, "saves/r.replay", &at)
         && !strcmp(st->updated_server_manifest->list[at].hash, ONE));

   /* begun once it was hashed */
   st->current_idx             = 0;
   cloud_manifest_free(st->updated_server_manifest);
   cloud_manifest_free(st->updated_local_manifest);
   st->updated_server_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->updated_local_manifest  = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   task_cloud_sync_upload_current_file(st);
   task_cloud_sync_fold_manifest_adds(st);
   CHECK(st->updated_server_manifest->size == 1 && st->updated_local_manifest->size == 1);
   CHECK(!st->failures && !task_cloud_sync_waiting_get(st));
   CHECK(task_cloud_sync_is_live("/s/r.replay") && !task_cloud_sync_is_live("/s/r.replay1"));
   recorded_to                 = NULL;
   CHECK(!task_cloud_sync_is_live("/s/r.replay"));

   cloud_manifest_free(st->server_manifest);
   cloud_manifest_free(st->local_manifest);
   cloud_manifest_free(st->current_manifest);
   cloud_manifest_free(st->unread);
   cloud_manifest_free(st->updated_server_manifest);
   cloud_manifest_free(st->updated_local_manifest);
   free(st);
}

/* A local manifest there is no room for does not take the place of the one
 * there is, nor is a server's sent */
static void full_disk_lanes(void)
{
   static const struct entry rows[] = { { "saves/a.srm", ONE }, { NULL, NULL } };
   static const char was[]          = "[{\"path\":\"saves/b.srm\",\"hash\":\"" TWO "\"}]";
   char                      path[160], tmp[168];
   unsigned                  i;

   snprintf(path, sizeof(path), "%s/manifest.local", directory);
   snprintf(tmp, sizeof(tmp), "%s.tmp", path);
   for (i = 0; i < 3; i++)
   {
      char                    *text = NULL;
      int64_t                  len  = 0;
      RFILE                   *f;
      task_cloud_sync_state_t *st   = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
      strlcpy(st->dir_core_assets, directory, sizeof(st->dir_core_assets));
      st->updated_local_manifest = manifest_of(rows);
      CHECK(filestream_write_file(path, was, strlen(was)));
      no_flush = i == 1 ? "manifest." : NULL;
      no_close = i == 2 ? "manifest." : NULL;
      task_cloud_sync_commit_local_manifest(st);
      CHECK(st->failures == (i > 0));
      CHECK(filestream_read_file(path, (void**)&text, &len) && text
            && (i ? !strcmp(text, was) : strstr(text, ONE) != NULL));
      CHECK(!path_is_valid(tmp));
      free(text);
      f = task_cloud_sync_write_updated_manifest(st->updated_local_manifest, tmp);
      CHECK((f != NULL) == (i != 1));
      no_flush = no_close = NULL;
      if (f)
         filestream_close(f);
      filestream_delete(tmp);
      filestream_delete(path);
      cloud_manifest_free(st->updated_local_manifest);
      free(st);
   }
}

/* The worker's hashes: each row's own, none for a file that it cannot read,
 * not taken for one written to since, and not waited for when it is gone
 * or was silent for long */
static void ahead_lane(void)
{
   static const struct entry rows[] = { { "saves/a", ONE }, { "saves/b", ONE },
      { "saves/c", ONE }, { NULL, NULL } };
   static const char *text[]   = { "one", NULL, "two" };
   char               path[160];
   unsigned           i;
   task_cloud_sync_state_t *st = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));

   st->current_manifest = manifest_of(rows);
   st->start_date       = (int64_t)time(NULL) + 60;
   for (i = 0; i < 3; i++)
   {
      struct cloud_file *row = &st->current_manifest->list[i];
      snprintf(path, sizeof(path), "%s/ahead%u", directory, i);
      if (text[i])
         CHECK(filestream_write_file(path, text[i], 3));
      row->path = strdup(path);
      free(row->hash);
      row->hash = NULL;
   }
   task_queue_init(false, NULL);
   task_cloud_sync_ahead_begin(st);
   CHECK(!st->ahead);
   task_queue_deinit();

   task_queue_init(true, NULL);
   task_cloud_sync_ahead_begin(st);
   CHECK(st->ahead != NULL);
   for (i = 0; st->ahead && i < 2000
         && !retro_atomic_load_acquire_int(&st->ahead->over); i++)
   {
      task_queue_check();
      retro_sleep(1);
   }
   CHECK(st->ahead && retro_atomic_load_acquire_int(&st->ahead->done) == 3);
   for (st->current_idx = 0; st->current_idx < 3; st->current_idx++)
      CHECK(task_cloud_sync_ahead_take(st, &st->current_manifest->list[st->current_idx]));
   CHECK(string_is_equal(st->current_manifest->list[0].hash, ONE));
   CHECK(!st->current_manifest->list[1].hash);
   CHECK(string_is_equal(st->current_manifest->list[2].hash, TWO));

   /* Written to since the sync began */
   free(st->current_manifest->list[2].hash);
   st->current_manifest->list[2].hash = NULL;
   st->current_idx = 2;
   st->start_date -= 120;
   CHECK(task_cloud_sync_ahead_take(st, &st->current_manifest->list[2]));
   CHECK(!st->current_manifest->list[2].hash);

   /* To come, silent, and gone */
   retro_atomic_store_release_int(&st->ahead->done, 2);
   retro_atomic_store_release_int(&st->ahead->over, 0);
   st->ahead_beat  = retro_atomic_load_acquire_int(&st->ahead->beat);
   st->ahead_time  = cpu_features_get_time_usec();
   CHECK(!task_cloud_sync_ahead_take(st, &st->current_manifest->list[2]));
   st->ahead_time -= CS_AHEAD_SILENT;
   st->ahead_beat--;
   CHECK(!task_cloud_sync_ahead_take(st, &st->current_manifest->list[2]));
   st->ahead_time -= CS_AHEAD_SILENT;
   CHECK(task_cloud_sync_ahead_take(st, &st->current_manifest->list[2]));
   retro_atomic_store_release_int(&st->ahead->stop, 0);
   st->ahead_time  = cpu_features_get_time_usec();
   retro_atomic_store_release_int(&st->ahead->over, 1);
   CHECK(task_cloud_sync_ahead_take(st, &st->current_manifest->list[2]));
   CHECK(!st->current_manifest->list[2].hash);

   task_queue_deinit();
   CHECK(retro_atomic_load_acquire_int(&st->ahead->refs) == 1);
   task_cloud_sync_ahead_release(st->ahead);
   for (i = 0; i < 3; i++)
   {
      snprintf(path, sizeof(path), "%s/ahead%u", directory, i);
      filestream_delete(path);
   }
   free(st);
}

/* A diff that sends @what */
static void diff_sent(const char *name, const struct entry *both, const char *what)
{
   static const struct entry after[] = {
      { "saves/a.srm", NEW }, { "saves/sub/b.srm", TWO }, { NULL, NULL } };
   WANT(after, after, false);
   diff(name, both, both, 0);
   CHECK(!strcmp(sent, what) && !*deleted && !fetches);
}

/* A file of the size and date it was last synced with is not read, and one
 * of any other is; what is noted of them */
static void stat_lane(void)
{
   static const struct entry both[]  = {
      { "saves/a.srm", ONE }, { "saves/sub/b.srm", TWO }, { NULL, NULL } };
   static const struct entry rows[]  = { { "saves/A.srm", ONE },
      { "saves/new.srm", ONE }, { "saves/other.srm", ONE },
      { "saves/same.srm", ONE }, { NULL, NULL } };
   static const char *stats[]        = { "3:1700000000", "0:1", "3:", ":3", "3",
      "", "3:17x", "-3:17", "3:-17", "3:1234567890123456789", "3:17:1" };
   static const int64_t want[][2]    = { { 3, 1700000000 }, { 0, 1 } };
   const int64_t date                = 1700000000;
   char path[160];
   unsigned i;
   struct cloud_file row;
   task_cloud_sync_state_t *st = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));

   for (i = 0; i < ARRAY_SIZE(stats); i++)
   {
      memset(&row, 0, sizeof(row));
      tcs_parse_stat(&row, stats[i]);
      CHECK(row.bytes == (i < 2 ? want[i][0] : 0) && row.mtime == (i < 2 ? want[i][1] : 0));
   }

   for (hashed_ahead = 0; hashed_ahead < 2; hashed_ahead++)
   {
      put("a.srm", "new");   /* not what it says: only a read would tell */
      put("sub/b.srm", "two");
      snprintf(path, sizeof(path), "%s/disk/a.srm", directory);
      CHECK(path_set_mtime(path, date));
      snprintf(path, sizeof(path), "%s/disk/sub/b.srm", directory);
      CHECK(path_set_mtime(path, date));
      known_bytes = 3;
      known_mtime = date;
      WANT(both, both, false);
      diff("known by size and date", both, both, 0);
      CHECK(!*sent && !*deleted && !fetches);
      known_mtime = date + 1;
      diff_sent("another date", both, "saves/a.srm ");
      known_mtime = date;
      known_bytes = 4;
      diff_sent("another size", both, "saves/a.srm ");
   }
   hashed_ahead = 0;
   known_mtime  = known_bytes = 0;

   /* Of the very name and hash, and older than the sync */
   st->start_date             = date;
   st->updated_local_manifest = manifest_of(rows);
   st->current_manifest       = manifest_of(rows);
   st->local_manifest         = manifest_of(rows);
   for (i = 0; i < 4; i++)
   {
      st->current_manifest->list[i].bytes = 3;
      st->current_manifest->list[i].mtime = date - 100;
   }
   st->current_manifest->list[0].key[6]   = 'a';
   st->current_manifest->list[1].mtime    = date - 1;
   st->current_manifest->list[2].hash[0] ^= 1;
   task_cloud_sync_note_stats(st);
   for (i = 0; i < 4; i++)
      CHECK((st->updated_local_manifest->list[i].mtime > 0) == (i == 3));
   CHECK(st->updated_local_manifest->list[3].bytes == 3);
   cloud_manifest_free(st->updated_local_manifest);
   cloud_manifest_free(st->current_manifest);
   cloud_manifest_free(st->local_manifest);
   free(st);
   put("a.srm", NULL);
   put("sub/b.srm", NULL);
}

/* Whichever allocation of a sync fails: what it writes of a file is what
 * was there, or what it has done, with the version of that; and nothing at
 * all rather than less */
static void memory_lanes(void)
{
   static const struct entry before[] = {
      { "saves/a.srm", OLD, "\"a1\"", "2 aaaaaaaa -" },
      { "saves/b.srm", TWO, "\"b1\"", "3 bbbbbbbb" },
      { "saves/c.srm", NEW, "\"c1\"", "1 -" },
      { "saves/d.srm", "", NULL, "2 dddddddd -" }, { NULL, NULL } };
   static const struct entry had[]    = {
      { "saves/a.srm", OLD, NULL, "2 aaaaaaaa" },
      { "saves/b.srm", TWO, NULL, "3 bbbbbbbb" },
      { "saves/c.srm", NEW, NULL, "1 -" },
      { "saves/d.srm", "" }, { NULL, NULL } };
   unsigned n, wrote = 0, wrote_not = 0;
   size_t   i;

   /* a is changed, b as it was, c deleted and e new */
   put("a.srm", "one");
   put("b.srm", "two");
   put("e.srm", "one");
   server          = SERVER_OK;
   upload_tag      = "\"new\"";
   short_of_memory = true;
   for (n = 0; n < 400; n++)
   {
      char     path[160];
      unsigned left;
      wrote_server = wrote_local = NULL;
      fail_in_diff = n;
      diff("short of memory", before, had, 0);
      left         = fail_left;
      fail_in_diff = 0;
      if (wrote_server)
      {
         wrote++;
         for (i = 0; before[i].key; i++)
         {
            const struct cloud_file *row = cloud_manifest_find(wrote_server, before[i].key);
            const char *hash = row && row->hash ? row->hash : "";
            bool        same = !strcmp(hash, before[i].hash);
            CHECK(row != NULL);
            CHECK(!row || (row->was && *row->was));
            CHECK(!row || !*hash || (row->version
                     && !strcmp(row->version, same ? before[i].version : "\"new\"")));
            if (!row || !row->was || (*hash && !row->version))
               fprintf(stderr, "allocation %u: %s\n", n, before[i].key);
         }
         if (strstr(sent, "e.srm"))
            CHECK(cloud_manifest_find(wrote_server, "saves/e.srm") != NULL);
         CHECK(wrote_local != NULL || n);
      }
      else
      {
         wrote_not++;
         /* and then neither */
         CHECK(!wrote_local);
      }
      for (i = 0; wrote_local && had[i].key; i++)
         CHECK(cloud_manifest_find(wrote_local, had[i].key) != NULL);
      cloud_manifest_free(wrote_server);
      cloud_manifest_free(wrote_local);
      snprintf(path, sizeof(path), "%s/cloudsync.journal", directory);
      filestream_delete(path);
      if (n && left)
         break;
   }
   CHECK(n > 40 && n < 400 && wrote > 5 && wrote_not > 5);
   printf("short of memory: %u allocations, manifests written %u times\n", n, wrote);
   short_of_memory = false;
   upload_tag      = NULL;
   wrote_server    = wrote_local = NULL;

   /* A local manifest that there is no memory to read is kept, and one that
    * is none is not */
   for (n = 0; n < 12; n++)
   {
      static const char good[] = "[{\"path\":\"saves/a.srm\",\"hash\":\"" ONE "\"},"
         "{\"path\":\"saves/b.srm\",\"hash\":\"" TWO "\"}]";
      task_cloud_sync_state_t *st = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
      const char *text            = n < 11 ? good : "[{\"path\":\"saves/a.srm\",";
      char        path[160];
      strlcpy(st->dir_core_assets, directory, sizeof(st->dir_core_assets));
      snprintf(path, sizeof(path), "%s/manifest.local", directory);
      CHECK(filestream_write_file(path, text, strlen(text)));
      fail_alloc = n < 11 ? n : 0;
      task_cloud_sync_read_local_manifest(st);
      fail_alloc = 0;
      CHECK(path_is_valid(path) == (n < 11));
      CHECK(n < 11 ? (st->local_manifest ? st->local_manifest->size == 2 && !st->fatal_error
               : st->fatal_error && st->failures
                 && task_cloud_sync_phase_get(st) == CLOUD_SYNC_PHASE_END)
            : !st->local_manifest && !st->fatal_error);
      CHECK((n > 0 && n < 7) == (n < 11 && !st->local_manifest));
      filestream_delete(path);
      cloud_manifest_free(st->local_manifest);
      free(st);
   }
   put("a.srm", NULL);
   put("b.srm", NULL);
   put("e.srm", NULL);
}

/* Each upload names the version it replaces, and a refused one is settled
 * by what the server has */
static void version_lanes(void)
{
#define ROWV(k, v, h) "{\"path\":\"saves/" k "\",\"etag\":\"\\\"" v "\\\"\",\"hash\":\"" h "\"}"
   static const struct entry before[]  = { { "saves/a.srm", OLD, "\"a1\"" },
      { "saves/b.srm", TWO, "\"b1\"" }, { NULL, NULL } };
   static const struct entry after[]   = { { "saves/a.srm", ONE, "\"a2\"" },
      { "saves/b.srm", TWO, "\"b1\"" }, { NULL, NULL } };
   static const struct entry plain[]   = { { "saves/a.srm", ONE },
      { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry untold[]  = { { "saves/a.srm", ONE },
      { "saves/b.srm", TWO, "\"b1\"" }, { NULL, NULL } };
   static const struct entry b_only[]  = { { "saves/b.srm", TWO, "\"b1\"" }, { NULL, NULL } };
   static const struct entry a_gone[]  = { { "saves/a.srm", "" },
      { "saves/b.srm", TWO, "\"b1\"" }, { NULL, NULL } };
   static const struct entry old_rows[] = { { "saves/a.srm", OLD },
      { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry theirs[]  = { { "saves/a.srm", NEW, "\"a9\"" },
      { "saves/b.srm", TWO, "\"b1\"" }, { NULL, NULL } };
   static const struct entry same[]    = { { "saves/a.srm", ONE, "\"a9\"" },
      { "saves/b.srm", TWO, "\"b1\"" }, { NULL, NULL } };
   static const struct entry b_new[]   = { { "saves/a.srm", ONE, "\"a1\"" },
      { "saves/b.srm", NEW, "\"b1\"" }, { NULL, NULL } };
   static const struct entry b_got[]   = { { "saves/a.srm", ONE, "\"a1\"" },
      { "saves/b.srm", NEW, "\"b7\"" }, { NULL, NULL } };
   static const struct entry b_local[] = { { "saves/a.srm", ONE },
      { "saves/b.srm", NEW }, { NULL, NULL } };
   static const struct stored new_a[]  = { { "saves/a.srm", "new", "\"a9\"" }, { NULL, NULL } };
   static const struct stored one_a[]  = { { "saves/a.srm", "one", "\"a9\"" }, { NULL, NULL } };
   static const struct stored no_a[]   = { { NULL, NULL } };
   static const struct stored dumb[]   = { { "saves/a.srm", NULL }, { NULL, NULL } };
   static const struct stored new_b[]  = { { "saves/b.srm", "new", "\"b7\"" }, { NULL, NULL } };
   const char *still = "[" ROWV("a.srm", "a1", OLD) "," ROWV("b.srm", "b1", TWO) "]";

   put("a.srm", "one");
   put("b.srm", "two");
   put("c.srm", NULL);
   put("sub/b.srm", NULL);
   server         = SERVER_OK;
   manifest_again = still;
   manifest_tag   = "\"m1\"";
   upload_tag     = "\"a2\"";

   /* The version the manifest has for the file; what the server names the
    * new one goes into the manifest, beside the one of a file left alone */
   WANT(after, plain, false);
   diff("version, replaced", before, old_rows, 0);
   CHECK(!strcmp(asked, "saves/a.srm=\"a1\" "));
   CHECK(!strcmp(manifest_asked, "\"m1\" "));
   /* As it is here, by the driver's word */
   upload_md5 = ONE;
   WANT(after, plain, false);
   diff("version, stored as it is here", before, old_rows, 0);
   /* and not: the save was written to while it was sent, or damaged. Both
    * manifests have what is there, so the next sync has a change to send
    * and no conflict to report */
   upload_md5 = NEW;
   {
      static const struct entry there[] = { { "saves/a.srm", NEW, "\"a2\"" },
         { "saves/b.srm", TWO, "\"b1\"" }, { NULL, NULL } };
      static const struct entry synced[] = { { "saves/a.srm", NEW },
         { "saves/b.srm", TWO }, { NULL, NULL } };
      WANT(there, synced, true);
      diff("stored as another", before, old_rows, 0);
      CHECK(!strcmp(sent, "saves/a.srm "));
      upload_md5     = ONE;
      manifest_again = "[" ROWV("a.srm", "a2", NEW) "," ROWV("b.srm", "b1", TWO) "]";
      WANT(after, plain, false);
      diff("stored as another, sent again", there, synced, 0);
      CHECK(!strcmp(asked, "saves/a.srm=\"a2\" ") && !strcmp(sent, "saves/a.srm "));
      manifest_again = still;
   }
   upload_md5 = NULL;
   /* None named: the file has none, not the one it had */
   upload_tag = NULL;
   WANT(untold, plain, false);
   diff("version, not named", before, old_rows, 0);
   upload_tag = "\"a2\"";
   /* A manifest without versions asks for nothing */
   manifest_again = "[" ROW("a.srm", OLD) "," ROW("b.srm", TWO) "]";
   {
      static const struct entry got[] = { { "saves/a.srm", ONE, "\"a2\"" },
         { "saves/b.srm", TWO }, { NULL, NULL } };
      WANT(got, plain, false);
      diff("version, none known", old_rows, old_rows, 0);
      CHECK(!strcmp(asked, "saves/a.srm=any "));
   }
   /* A file the manifest does not have, or has as deleted, must not be there */
   manifest_again = "[" ROWV("b.srm", "b1", TWO) "]";
   WANT(after, plain, false);
   diff("version, new file", b_only, b_only, 0);
   CHECK(!strcmp(asked, "saves/a.srm=none "));
   manifest_again = "[" ROW("a.srm", "") "," ROWV("b.srm", "b1", TWO) "]";
   diff("version, deleted file", a_gone, b_only, 1);
   CHECK(!strcmp(asked, "saves/a.srm=any "));
   diff("version, deleted file", a_gone, a_gone, 0);
   CHECK(!strcmp(asked, "saves/a.srm=none "));
   /* Keeping this device's files replaces whatever is there */
   manifest_again = "[" ROWV("a.srm", "a1", NEW) "," ROWV("b.srm", "b1", TWO) "]";
   {
      static const struct entry was[] = { { "saves/a.srm", NEW, "\"a1\"" },
         { "saves/b.srm", TWO, "\"b1\"" }, { NULL, NULL } };
      WANT(after, plain, false);
      diff("version, keep local", was, old_rows, 1);
      CHECK(!strcmp(asked, "saves/a.srm=any "));
   }

   /* Refused: another device's file is there. It stays, the manifest says
    * so, and ours keeps what we last had */
   manifest_again = still;
   refuse         = "saves/a.srm";
   there          = new_a;
   WANT(theirs, old_rows, true);
   diff("refused, another file", before, old_rows, 0);
   CHECK(!strcmp(asked, "saves/a.srm=\"a1\" ") && fetches == 1 && manifest_writes == 1);
   CHECK(no_fetching_left());
   {
      char path[160];
      snprintf(path, sizeof(path), "%s/disk/a.srm", directory);
      CHECK(holds(path, "one"));
   }
   /* Never synced here, it is a conflict too */
   manifest_again = "[" ROWV("b.srm", "b1", TWO) "]";
   {
      static const struct entry b_plain[] = { { "saves/b.srm", TWO }, { NULL, NULL } };
      WANT(theirs, b_plain, true);
      diff("refused, another file, new here", b_only, b_plain, 0);
   }
   CHECK(!strcmp(asked, "saves/a.srm=none "));
   /* The same file: nothing to do but write it down */
   manifest_again = still;
   there = one_a;
   WANT(same, plain, false);
   diff("refused, the same file", before, old_rows, 0);
   CHECK(fetches == 1 && manifest_writes == 1 && no_fetching_left());
   /* Gone: deleted there, changed here */
   there = no_a;
   WANT(a_gone, old_rows, true);
   diff("refused, gone", before, old_rows, 0);
   /* No answer: nothing is known, and nothing changes */
   there = dumb;
   WANT(before, old_rows, true);
   diff("refused, no answer", before, old_rows, 0);
   CHECK(!manifest_writes && no_fetching_left());
   pending_count = 8;
   diff("refused, not asked", before, old_rows, 0);
   CHECK(!manifest_writes);
   refuse = NULL;
   there  = NULL;

   /* A download has the version it was read at */
   manifest_again = "[" ROWV("a.srm", "a1", ONE) "," ROWV("b.srm", "b1", NEW) "]";
   served         = new_b;
   WANT(b_got, b_local, false);
   diff("version, downloaded", b_new, plain, 0);
   CHECK(fetches == 1 && !*sent && !manifest_writes);
   {
      /* The manifest had another hash than the file: it is written again,
       * with what was read */
      static const struct entry lied[] = { { "saves/a.srm", ONE, "\"a1\"" },
         { "saves/b.srm", OLD, "\"b1\"" }, { NULL, NULL } };
      manifest_again = "[" ROWV("a.srm", "a1", ONE) "," ROWV("b.srm", "b1", OLD) "]";
      put("b.srm", "two");
      WANT(b_got, b_local, false);
      diff("version, downloaded another", lied, plain, 0);
      CHECK(manifest_writes == 1);
   }
   served = NULL;
   put("b.srm", "two");

   /* A server without a manifest: the versions of the files found */
   {
      static const struct stored files[] = { { "saves/a.srm", "one", "\"a5\"" },
         { "saves/b.srm", "two", NULL }, { NULL, NULL } };
      static const struct entry found[]  = { { "saves/a.srm", ONE, "\"a5\"" },
         { "saves/b.srm", TWO }, { NULL, NULL } };
      unlisted       = files;
      manifest_again = "";
      WANT(found, plain, false);
      diff("version, found", NULL, plain, 0);
      CHECK(!*sent && !strcmp(manifest_asked, "none "));
      unlisted       = NULL;
   }

   /* Another device replaced the manifest: its version of a file both
    * have, and ours of the one we wrote */
   manifest_tag      = "\"m1\"";
   manifest_again    = still;
   manifest_refusals = 1;
   manifest_then[0]  = "[" ROWV("a.srm", "a1", OLD) "," ROWV("b.srm", "b2", TWO) "]";
   manifest_then[1]  = NULL;
   {
      static const struct entry got[] = { { "saves/a.srm", ONE, "\"a2\"" },
         { "saves/b.srm", TWO, "\"b2\"" }, { NULL, NULL } };
      WANT(got, plain, false);
      diff("version, manifest replaced", before, old_rows, 0);
      CHECK(manifest_writes == 1);
   }
   manifest_then[0] = NULL;
   manifest_tag     = NULL;

   /* As written: the version ahead of the hash, which is the last string
    * of a row for a build that reads any but the path as the hash; never
    * in a row without a hash, nor in this device's own manifest */
   {
      char               path[160];
      char              *text = NULL;
      int64_t            len  = 0;
      RFILE             *f;
      cloud_manifest_t  *m    = (cloud_manifest_t*)calloc(1, sizeof(*m));
      snprintf(path, sizeof(path), "%s/written.manifest", directory);
      CHECK(cloud_manifest_append_version(m, "saves/a.srm", ONE, "\"a\\1\""));
      CHECK(cloud_manifest_append_version(m, "saves/b.srm", NULL, "\"b1\""));
      CHECK(cloud_manifest_append_version(m, "saves/c.srm", TWO, ""));
      m->list[0].was = strdup("2 aaaaaaaa -");
      m->list[1].was = strdup("3 bbbbbbbb");
      f = task_cloud_sync_write_updated_manifest(m, path);
      CHECK(f != NULL);
      if (f)
         filestream_close(f);
      cloud_manifest_free(m);
      CHECK(filestream_read_file(path, (void**)&text, &len) && text);
      if (text)
      {
         const char *etag = strstr(text, "\"etag\"");
         const char *hash = strstr(text, "\"hash\"");
         CHECK(etag && hash && etag < hash && !strstr(etag + 1, "\"etag\""));
         {
            const char *line = strstr(text, "\"was\"");
            CHECK(line && line < hash);
            line = line ? strstr(line + 1, "\"was\"") : NULL;
            CHECK(line && (hash = strstr(line, "\"hash\"")) && strstr(line, "}") > hash);
         }
         free(text);
      }
      f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
      m = f ? task_cloud_sync_create_manifest(f, NULL) : NULL;
      if (f)
         filestream_close(f);
      CHECK(m && m->size == 3);
      if (m && m->size == 3)
      {
         CHECK(!strcmp(m->list[0].hash, ONE) && !strcmp(m->list[0].version, "\"a\\1\""));
         CHECK(string_is_empty(m->list[1].hash) && !m->list[1].version);
         CHECK(!strcmp(m->list[2].hash, TWO) && !m->list[2].version);
         CHECK(m->list[0].was && !strcmp(m->list[0].was, "2 aaaaaaaa -"));
         CHECK(m->list[1].was && !strcmp(m->list[1].was, "3 bbbbbbbb") && !m->list[2].was);
      }
      cloud_manifest_free(m);
      filestream_delete(path);
   }
   /* A row keeps the version the manifest had only for the same file */
   {
      static const struct entry was[] = { { "saves/a.srm", ONE, "\"a1\"" },
         { "saves/b.srm", TWO, "\"b1\"" }, { "saves/c.srm", "", "\"c1\"" }, { NULL, NULL } };
      static const struct entry now[] = { { "saves/a.srm", NEW },
         { "saves/b.srm", TWO }, { "saves/c.srm", "" }, { NULL, NULL } };
      task_cloud_sync_state_t st;
      memset(&st, 0, sizeof(st));
      st.server_manifest         = manifest_of(was);
      st.updated_server_manifest = manifest_of(now);
      task_cloud_sync_inherit_versions(&st);
      CHECK(!st.updated_server_manifest->list[0].version);
      CHECK(st.updated_server_manifest->list[1].version
            && !strcmp(st.updated_server_manifest->list[1].version, "\"b1\""));
      CHECK(!st.updated_server_manifest->list[2].version);
      cloud_manifest_free(st.server_manifest);
      cloud_manifest_free(st.updated_server_manifest);
   }
   put("a.srm", NULL);
   put("b.srm", NULL);
   {
      char                path[160];
      size_t              i;
      struct dir_listing *backups;
      snprintf(path, sizeof(path), "%s/cloud_backups/saves", directory);
      backups = dir_paths_new(path, NULL, false, false, true, true);
      CHECK(backups && backups->size == 2);
      for (i = 0; backups && i < backups->size; i++)
         filestream_delete(backups->entries[i].name);
      dir_listing_free(backups);
   }
#undef ROWV
}

/* A delete names the version it removes, and a refused one is settled by
 * what the server has; a server that can tell it has the file a reader
 * has sends none */
static void delete_lanes(void)
{
#define ROWV(k, v, h) "{\"path\":\"saves/" k "\",\"etag\":\"\\\"" v "\\\"\",\"hash\":\"" h "\"}"
   static const struct entry before[] = { { "saves/a.srm", ONE, "\"a1\"" },
      { "saves/b.srm", TWO, "\"b1\"" }, { NULL, NULL } };
   static const struct entry plain[]  = { { "saves/a.srm", ONE },
      { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry gone[]   = { { "saves/a.srm", ONE, "\"a1\"" },
      { "saves/b.srm", "" }, { NULL, NULL } };
   static const struct entry gone_l[] = { { "saves/a.srm", ONE },
      { "saves/b.srm", "" }, { NULL, NULL } };
   static const struct entry theirs[] = { { "saves/a.srm", ONE, "\"a1\"" },
      { "saves/b.srm", NEW, "\"b9\"" }, { NULL, NULL } };
   static const struct stored new_b[] = { { "saves/b.srm", "new", "\"b9\"" }, { NULL, NULL } };
   static const struct stored two_b[] = { { "saves/b.srm", "two", "\"b5\"" }, { NULL, NULL } };
   static const struct stored has_b[] = { { "saves/b.srm", "xxx", "\"b5\"", true }, { NULL, NULL } };
   static const struct stored no_b[]  = { { NULL, NULL } };
   static const struct stored dumb[]  = { { "saves/b.srm", NULL }, { NULL, NULL } };
   const char *still = "[" ROWV("a.srm", "a1", ONE) "," ROWV("b.srm", "b1", TWO) "]";

   put("a.srm", "one");
   put("b.srm", NULL);
   server         = SERVER_OK;
   manifest_again = still;

   WANT(gone, gone_l, false);
   diff("delete, of a version", before, plain, 0);
   CHECK(!strcmp(asked, "saves/b.srm=\"b1\" ") && !fetches);
   diff("delete, of any", plain, plain, 0);
   manifest_again = "[" ROW("a.srm", ONE) "," ROW("b.srm", TWO) "]";
   {
      static const struct entry want[] = { { "saves/a.srm", ONE },
         { "saves/b.srm", "" }, { NULL, NULL } };
      WANT(want, gone_l, false);
      diff("delete, none known", plain, plain, 0);
      CHECK(!strcmp(asked, "saves/b.srm=any "));
   }
   /* Keeping this device's deletes removes whatever is there */
   manifest_again = "[" ROWV("a.srm", "a1", ONE) "," ROWV("b.srm", "b1", NEW) "]";
   {
      static const struct entry was[] = { { "saves/a.srm", ONE, "\"a1\"" },
         { "saves/b.srm", NEW, "\"b1\"" }, { NULL, NULL } };
      WANT(gone, gone_l, false);
      diff("delete, keep local", was, plain, 1);
      CHECK(!strcmp(asked, "saves/b.srm=any "));
   }
   manifest_again = still;

   /* Refused: another device's file is there, and stays */
   refuse   = "saves/b.srm";
   refusals = 9;
   there    = new_b;
   WANT(theirs, plain, true);
   diff("delete refused, another file", before, plain, 0);
   CHECK(fetches == 1 && manifest_writes == 1 && no_fetching_left());
   CHECK(!strcmp(haves, "saves/b.srm=" TWO " "));
   /* Gone: as deleted as asked */
   there = no_b;
   WANT(gone, gone_l, false);
   diff("delete refused, gone", before, plain, 0);
   /* The file the manifest has, under another version: removed as that */
   there    = two_b;
   refusals = 1;
   WANT(gone, gone_l, false);
   diff("delete refused, the same file", before, plain, 0);
   CHECK(!strcmp(asked, "saves/b.srm=\"b1\" saves/b.srm=\"b5\" ") && fetches == 1
         && no_fetching_left());
   /* told so without the file being sent */
   there    = has_b;
   refusals = 1;
   diff("delete refused, the same file unsent", before, plain, 0);
   CHECK(!strcmp(asked, "saves/b.srm=\"b1\" saves/b.srm=\"b5\" ") && fetches == 1
         && no_fetching_left());
   /* once: refused again, it is left for the next sync */
   there    = two_b;
   refusals = 9;
   WANT(before, plain, true);
   diff("delete refused twice", before, plain, 0);
   CHECK(!strcmp(asked, "saves/b.srm=\"b1\" saves/b.srm=\"b5\" ") && fetches == 2
         && !manifest_writes && no_fetching_left());
   /* No answer: nothing is known, and nothing changes */
   there = dumb;
   diff("delete refused, no answer", before, plain, 0);
   CHECK(!manifest_writes);
   pending_count = 8;
   diff("delete refused, not asked", before, plain, 0);
   CHECK(!manifest_writes);
   refuse   = NULL;
   refusals = 0;
   there    = NULL;

   /* A refused upload is told the server has its file, unsent */
   put("b.srm", "two");
   put("a.srm", "new");
   {
      static const struct stored has_a[] = { { "saves/a.srm", "xxx", "\"a9\"", true }, { NULL, NULL } };
      static const struct entry same[]   = { { "saves/a.srm", NEW, "\"a9\"" },
         { "saves/b.srm", TWO, "\"b1\"" }, { NULL, NULL } };
      static const struct entry same_l[] = { { "saves/a.srm", NEW },
         { "saves/b.srm", TWO }, { NULL, NULL } };
      refuse = "saves/a.srm";
      there  = has_a;
      WANT(same, same_l, false);
      diff("refused, the same file unsent", before, plain, 0);
      CHECK(fetches == 1 && !strcmp(haves, "saves/a.srm=" NEW " ") && no_fetching_left());
      refuse = NULL;
      there  = NULL;
   }
   put("a.srm", "one");

   /* A server without a manifest is asked whether it has the files this
    * device last had, and sends only the others */
   {
      static const struct stored files[] = { { "saves/a.srm", "xxx", "\"a5\"", true },
         { "saves/b.srm", "new", "\"b5\"" }, { NULL, NULL } };
      static const struct entry found[]  = { { "saves/a.srm", ONE, "\"a5\"" },
         { "saves/b.srm", NEW, "\"b5\"" }, { NULL, NULL } };
      static const struct entry found_l[] = { { "saves/a.srm", ONE },
         { "saves/b.srm", NEW }, { NULL, NULL } };
      char path[160];
      unlisted       = files;
      manifest_again = "";
      WANT(found, found_l, false);
      diff("found, unsent", NULL, plain, 0);
      /* and the one it sent is the one the diff puts in place */
      CHECK(!strcmp(haves, "saves/b.srm=" TWO " saves/a.srm=" ONE " ") && fetches == 2);
      CHECK(!*sent && no_fetching_left());
      snprintf(path, sizeof(path), "%s/disk/b.srm", directory);
      CHECK(holds(path, "new"));
      /* Never synced here, there is nothing to name */
      {
         static const struct entry none[] = { { NULL, NULL } };
         static const struct stored two[] = { { "saves/a.srm", "one", NULL, true },
            { "saves/b.srm", "new", NULL, true }, { NULL, NULL } };
         static const struct entry all[]  = { { "saves/a.srm", ONE },
            { "saves/b.srm", NEW }, { NULL, NULL } };
         unlisted = two;
         WANT(all, all, false);
         diff("found, nothing had", NULL, none, 0);
         CHECK(!strcmp(haves, "saves/b.srm= saves/a.srm= "));
      }
      unlisted = NULL;
   }
   put("a.srm", NULL);
   put("b.srm", NULL);
   {
      char                path[160];
      size_t              i;
      struct dir_listing *backups;
      snprintf(path, sizeof(path), "%s/cloud_backups/saves", directory);
      backups = dir_paths_new(path, NULL, false, false, true, true);
      for (i = 0; backups && i < backups->size; i++)
         filestream_delete(backups->entries[i].name);
      dir_listing_free(backups);
   }
#undef ROWV
}

/* Nothing of a fetch is left beside the saves */
static bool no_fetching_beside(void)
{
   char         path[160];
   struct RDIR *d;
   bool         ok;
   snprintf(path, sizeof(path), "%s/disk", directory);
   ok = (d = retro_opendir(path)) != NULL;
   while (d && retro_readdir(d))
      if (strstr(retro_dirent_get_name(d), ".rafetching"))
         ok = false;
   if (d)
      retro_closedir(d);
   return ok && no_fetching_left();
}

/* A server without a manifest that can list its files is asked only for
 * those, each once */
static void list_lanes(void)
{
   static const struct stored files[] = { { "saves/a.srm", "one", "\"a5\"" },
      { "saves/b.srm", "two", "\"b5\"" }, { "saves/c.srm", "new", "\"c5\"" },
      { "other/x.bin", "xxx", NULL }, { "saves/t.tmp", "xxx", NULL },
      { "saves/../x.srm", "xxx", NULL }, { NULL, NULL } };
   static const struct entry none[]   = { { NULL, NULL } };
   static const struct entry ab[]     = { { "saves/a.srm", ONE }, { "saves/b.srm", TWO }, { NULL, NULL } };
   static const struct entry abc[]    = { { "saves/a.srm", ONE },
      { "saves/b.srm", TWO }, { "saves/c.srm", NEW }, { NULL, NULL } };
   static const struct entry abc_v[]  = { { "saves/a.srm", ONE, "\"a5\"" },
      { "saves/b.srm", TWO, "\"b5\"" }, { "saves/c.srm", NEW, "\"c5\"" }, { NULL, NULL } };
   char path[160];

   server         = SERVER_OK;
   manifest_again = "";
   unlisted       = files;
   upload_tag     = NULL;
   snprintf(path, sizeof(path), "%s/disk/c.srm", directory);

   /* A file this device never saw is found, read once and put in place */
   put("a.srm", "one");
   put("b.srm", "two");
   put("c.srm", NULL);
   listing = "saves/a.srm\t\"a5\"\nsaves/b.srm\t\"b5\"\nsaves/c.srm\t\"c5\"\n"
      "other/x.bin\t\nsaves/t.tmp\nmanifest.local\n";
   WANT(abc_v, abc, false);
   diff("listed, never seen", NULL, ab, 0);
   CHECK(lists == 1 && fetches == 3 && !*sent && holds(path, "new") && no_fetching_beside());
   CHECK(!strcmp(haves, "saves/c.srm= saves/b.srm=" TWO " saves/a.srm=" ONE " "));
   /* The server's word that it has the file this device last had is
    * taken: nothing is read */
   put("c.srm", NULL);
   listing = "saves/a.srm\t\"a5\"\t" ONE "\nsaves/b.srm\t\"b5\"\t" TWO "\nsaves/c.srm\t\"c5\"\t" NEW "\n";
   put("c.srm", "new");
   diff("listed, by its MD5", NULL, abc, 0);
   CHECK(lists == 1 && !fetches && !*sent && !*deleted);
   /* but not for another: that one is read, and then is here */
   put("c.srm", "two");
   {
      static const struct entry had[] = { { "saves/a.srm", ONE },
         { "saves/b.srm", TWO }, { "saves/c.srm", TWO }, { NULL, NULL } };
      diff("listed, another by its MD5", NULL, had, 0);
      CHECK(fetches == 1 && !strcmp(haves, "saves/c.srm=" TWO " ") && holds(path, "new")
            && no_fetching_beside());
   }
   /* What it does not list it does not have: not asked for, and sent */
   listing = "saves/a.srm\t\"a5\"\n";
   {
      static const struct entry got[] = { { "saves/a.srm", ONE, "\"a5\"" },
         { "saves/b.srm", TWO }, { "saves/c.srm", NEW }, { NULL, NULL } };
      WANT(got, abc, false);
      diff("listed, not all", NULL, abc, 0);
      CHECK(fetches == 1 && !strcmp(sent, "saves/b.srm saves/c.srm ")
            && !strcmp(asked, "saves/b.srm=none saves/c.srm=none "));
   }
   /* nor anything at all, of an empty one */
   listing = "";
   WANT(abc, abc, false);
   diff("listed, nothing", NULL, none, 0);
   CHECK(lists == 1 && !fetches && !strcmp(sent, "saves/a.srm saves/b.srm saves/c.srm "));
   /* A file deleted here that it does not list stays deleted, and one it
    * lists is back */
   {
      static const struct entry had[]  = { { "saves/a.srm", ONE },
         { "saves/b.srm", TWO }, { "saves/c.srm", "" }, { NULL, NULL } };
      static const struct entry gone[] = { { "saves/a.srm", ONE, "\"a5\"" },
         { "saves/b.srm", TWO, "\"b5\"" }, { "saves/c.srm", "" }, { NULL, NULL } };
      put("c.srm", NULL);
      listing = "saves/a.srm\t\"a5\"\t" ONE "\nsaves/b.srm\t\"b5\"\t" TWO "\n";
      {
         /* one that this sync does not cover it says nothing of */
         static const struct entry with[] = { { "saves/a.srm", ONE },
            { "saves/b.srm", TWO }, { "saves/c.srm", "" },
            { "states/x.state", "" }, { NULL, NULL } };
         WANT(gone, with, false);
         diff("listed, a root not synced", NULL, with, 0);
      }
      WANT(gone, had, false);
      diff("listed, deleted", NULL, had, 0);
      CHECK(!fetches && !*sent && !*deleted);
      /* with no version named, as good as any */
      listing = "saves/a.srm\t\"a5\"\t" ONE "\nsaves/b.srm\t\"b5\"\t" TWO "\nsaves/c.srm\n";
      WANT(abc_v, abc, false);
      diff("listed, back", NULL, had, 0);
      CHECK(fetches == 1 && holds(path, "new") && no_fetching_beside());
   }
   /* A copy of it here that was never synced: read to tell, and not kept */
   listing = "saves/a.srm\t\"a5\"\nsaves/b.srm\t\"b5\"\nsaves/c.srm\t\"c5\"\n";
   WANT(abc_v, abc, false);
   diff("listed, a copy here", NULL, none, 0);
   CHECK(fetches == 3 && !*sent && no_fetching_beside());
   CHECK(manifest_writes == 1 && !beside_at_manifest && beside_reads == 3);
   /* One the running core has is read elsewhere, and left to it */
   put("c.srm", NULL);
   {
      char live_c[160];
      snprintf(live_c, sizeof(live_c), "%s/disk/c.srm", directory);
      pathname_conform_slashes_to_os(live_c);
      live_path = live_c;
      WANT(abc_v, ab, false);
      diff("listed, a live save", NULL, ab, 0);
      CHECK(fetches == 3 && beside_reads == 2 && !path_is_valid(live_c)
            && no_fetching_beside());
      live_path = NULL;
   }
   put("c.srm", "new");
   /* Changed here and there: kept for a fetch that never comes, and gone
    * with the sync */
   put("c.srm", "one");
   {
      static const struct entry had[] = { { "saves/a.srm", ONE },
         { "saves/b.srm", TWO }, { "saves/c.srm", TWO }, { NULL, NULL } };
      WANT(abc_v, ab, true);
      diff("listed, a conflict", NULL, had, 0);
      CHECK(fetches == 3 && holds(path, "one") && no_fetching_beside());
   }
   put("c.srm", "new");
   /* A key that leaves its directory is read to no place of its own, and
    * goes nowhere */
   listing = "saves/a.srm\t\"a5\"\t" ONE "\nsaves/b.srm\t\"b5\"\t" TWO
      "\nsaves/c.srm\t\"c5\"\t" NEW "\nsaves/../x.srm\t\n";
   {
      static const struct entry got[] = { { "saves/../x.srm", "f561aaf6ef0bf14d4208bb46a4ccb3ad" },
         { "saves/a.srm", ONE, "\"a5\"" }, { "saves/b.srm", TWO, "\"b5\"" },
         { "saves/c.srm", NEW, "\"c5\"" }, { NULL, NULL } };
      char out[160];
      snprintf(out, sizeof(out), "%s/x.srm", directory);
      WANT(got, abc, true);
      diff("listed, a key that climbs", NULL, abc, 0);
      CHECK(fetches == 1 && !path_is_valid(out) && no_fetching_beside());
      snprintf(out, sizeof(out), "%s/x.srm.rafetching", directory);
      CHECK(!path_is_valid(out));
   }
   /* No list to be had: the files this device knows of are asked for */
   put("c.srm", NULL);
   listing = "!";
   {
      static const struct entry got[] = { { "saves/a.srm", ONE, "\"a5\"" },
         { "saves/b.srm", TWO, "\"b5\"" }, { NULL, NULL } };
      WANT(got, ab, false);
      diff("listed, not", NULL, ab, 0);
      CHECK(lists == 1 && fetches == 2 && !path_is_valid(path));
   }
   listing  = NULL;
   unlisted = NULL;

   /* A file its driver hashed as it came is not read back: the driver's
    * word is the hash, here one the file does not have */
   put("a.srm", "one");
   put("b.srm", "two");
   put("c.srm", NULL);
   {
      static const struct stored hashed[] = {
         { "saves/b.srm", "new", "\"b7\"", false, OLD },
         { "saves/c.srm", "new", "\"c7\"", false, OLD }, { NULL, NULL } };
      static const struct entry was[]  = { { "saves/a.srm", ONE, "\"a1\"" },
         { "saves/b.srm", NEW, "\"b1\"" }, { NULL, NULL } };
      static const struct entry got[]  = { { "saves/a.srm", ONE, "\"a1\"" },
         { "saves/b.srm", OLD, "\"b7\"" }, { NULL, NULL } };
      static const struct entry got_l[] = { { "saves/a.srm", ONE },
         { "saves/b.srm", OLD }, { NULL, NULL } };
      manifest_again = "[{\"path\":\"saves/a.srm\",\"etag\":\"\\\"a1\\\"\",\"hash\":\"" ONE "\"},"
         "{\"path\":\"saves/b.srm\",\"etag\":\"\\\"b1\\\"\",\"hash\":\"" NEW "\"}]";
      served = hashed;
      WANT(got, got_l, false);
      diff("hashed by its driver", was, ab, 0);
      snprintf(path, sizeof(path), "%s/disk/b.srm", directory);
      CHECK(fetches == 1 && holds(path, "new") && no_fetching_beside());
      served = NULL;
      /* the same of a file read to tell what a server without a manifest has */
      {
         static const struct entry found[]  = { { "saves/a.srm", ONE },
            { "saves/b.srm", NEW }, { "saves/c.srm", OLD, "\"c7\"" }, { NULL, NULL } };
         static const struct entry found_l[] = { { "saves/a.srm", ONE },
            { "saves/b.srm", NEW }, { "saves/c.srm", OLD }, { NULL, NULL } };
         static const struct entry had[]    = { { "saves/a.srm", ONE },
            { "saves/b.srm", NEW }, { NULL, NULL } };
         unlisted       = hashed;
         manifest_again = "";
         listing        = "saves/a.srm\t\t" ONE "\nsaves/b.srm\t\t" NEW "\nsaves/c.srm\t\"c0\"\n";
         WANT(found, found_l, false);
         diff("found, hashed by its driver", NULL, had, 0);
         snprintf(path, sizeof(path), "%s/disk/c.srm", directory);
         CHECK(fetches == 1 && holds(path, "new") && no_fetching_beside());
         listing  = NULL;
         unlisted = NULL;
      }
   }
   put("c.srm", NULL);
   put("a.srm", NULL);
   put("b.srm", NULL);
   {
      size_t              i;
      struct dir_listing *backups;
      snprintf(path, sizeof(path), "%s/cloud_backups/saves", directory);
      backups = dir_paths_new(path, NULL, false, false, true, true);
      for (i = 0; backups && i < backups->size; i++)
         filestream_delete(backups->entries[i].name);
      dir_listing_free(backups);
   }
}

/* A download is not put where a share does not say what there is, and an
 * answer that comes later is not one to that */
static void silent_fetch_lanes(void)
{
   static const struct entry a_new[]    = { { "saves/a.srm", NEW }, { NULL, NULL } };
   static const struct stored whole[]   = { { "saves/a.srm", "new" }, { NULL, NULL } };
   static const char *const after[]     = { ".rafetching", "a.srm" };
   static const struct
   {
      const char *name;
      const struct entry *on_server;
      const struct stored *file;
      int resolution;
      bool destructive;
      /* "one" was synced, "two" is a change, and "own" one since the fetch */
      const char *mine;
   } c[] = {
      { "silent share, written since",   a_new,   whole,        0, false, "own" },
      { "silent share, no backup",       a_new,   whole,        0, true,  "own" },
      { "silent share, empty by the manifest", a_empty, a_file_empty, 0, true, "one" }
   };
   char     path[160];
   unsigned i, k;
   snprintf(path, sizeof(path), "%s/disk/a.srm", directory);
   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
      for (k = 0; k < 2; k++)
      {
         int before   = failures;
         afresh();
         own_since    = !strcmp(c[i].mine, "own");
         put("a.srm", own_since ? "one" : c[i].mine);
         served       = c[i].file;
         destructive  = c[i].destructive;
         silent_part  = "disk";
         silent_after = after[k];
         /* Tried again by the next sync, as nothing was noted */
         WANT(a_one, a_one, true);
         memcpy(want_server, c[i].on_server, 2 * sizeof(*want_server));
         diff(c[i].name, c[i].on_server, a_one, c[i].resolution);
         own_since    = false;
         CHECK(fetches == 1 && !silent_after);
         silent       = silent_after = NULL;
         CHECK(holds(path, c[i].mine) && !drop_backups() && !count_beside());
         CHECK(!*sent && !strcmp(title, "Cloud Sync finished with failures"));
         if (failures != before)
            fprintf(stderr, "  in \"%s\", silent after %s\n", c[i].name, after[k]);
      }
   /* An answer that comes in time counts for all that is asked */
   afresh();
   put("a.srm", "one");
   served       = whole;
   destructive  = own_since = true;
   silent_part  = "disk";
   silent_after = ".rafetching";
   silent_for   = 1;
   WANT(a_new, a_one, true);
   diff("silent share, for a moment", a_new, a_one, 0);
   own_since    = false;
   CHECK(!silent && holds(path, "own") && !strcmp(title, "Cloud Sync finished with conflicts"));
   /* One that comes after two that did not says nothing of a change */
   afresh();
   put("a.srm", "one");
   served       = whole;
   destructive  = true;
   silent_part  = on_share = "disk";
   silent_after = ".rafetching";
   silent_for   = 2;
   WANT(a_new, a_one, true);
   diff("silent share, for two questions", a_new, a_one, 0);
   on_share     = NULL;
   CHECK(!silent && holds(path, "one") && !strcmp(title, "Cloud Sync finished with failures"));
   /* Nor does one that opens the save and fails as it is read */
   afresh();
   put("a.srm", "one");
   served       = whole;
   destructive  = true;
   on_share     = "disk";
   silent_part  = NULL;
   silent_after = ".rafetching";
   unread_after = "a.srm";
   WANT(a_new, a_one, true);
   diff("a share fails as the save is read", a_new, a_one, 0);
   CHECK(fetches == 1 && no_read);
   on_share     = no_read = unread_after = NULL;
   CHECK(holds(path, "one") && !*sent && !count_beside());
   CHECK(!strcmp(title, "Cloud Sync finished with failures"));
   afresh();
   put("a.srm", "two");
   served = whole;
   WANT(a_new, a_new, false);
   diff("the share answers", a_new, a_one, 2);
   CHECK(holds(path, "new") && drop_backups() == 1);
   afresh();
}

/* A save that was moved to the backups, where its share answers nothing from
 * then on: no record is left by which the next sync would delete the
 * server's */
static void lost_backup_lane(void)
{
   static const struct entry a_new[]  = { { "saves/a.srm", NEW }, { NULL, NULL } };
   static const struct stored whole[] = { { "saves/a.srm", "new" }, { NULL, NULL } };
   char path[160];
   snprintf(path, sizeof(path), "%s/disk/a.srm", directory);
   afresh();
   put("a.srm", "two");
   served        = whole;
   wrote         = capture_manifest = true;
   lost_rename   = "disk";
   WANT(a_new, no_rows, true);
   diff("moved to the backups, no answer", a_new, a_one, 2);
   CHECK(!lost_rename && !path_is_valid(path) && drop_backups() == 1);
   CHECK(!*sent && !*deleted);
   silent        = NULL;
   silent_to_all = false;
   WANT(a_new, a_new, false);
   diff("moved to the backups, keep local", a_new, NULL, 1);
   CHECK(!*sent && !*deleted && !count_beside() && holds(path, "new"));
   afresh();
}

/* A download is not whole where the last of it could not be written, by
 * its driver's hash or not */
static void unfinished_download_lane(void)
{
   static const struct entry a_new[]    = { { "saves/a.srm", NEW }, { NULL, NULL } };
   static const struct stored hashed[]  = {
      { "saves/a.srm", "ne", NULL, false, NEW }, { NULL, NULL } };
   char path[160];
   int  i;
   snprintf(path, sizeof(path), "%s/disk/a.srm", directory);
   for (i = 0; i < 2; i++)
   {
      afresh();
      put("a.srm", "one");
      served       = hashed;
      destructive  = i != 0;
      no_close     = ".rafetching";
      WANT(a_new, a_one, true);
      diff("a download that its close cut short", a_new, a_one, 0);
      no_close     = NULL;
      CHECK(holds(path, "one") && !drop_backups() && !count_beside());
   }
   afresh();
}

/* One question that had no answer about the place of a file that is new
 * here is no conflict */
static void silent_new_file_lane(void)
{
   static const struct entry a_new[]  = { { "saves/a.srm", NEW }, { NULL, NULL } };
   static const struct stored whole[] = { { "saves/a.srm", "new" }, { NULL, NULL } };
   char path[160];
   snprintf(path, sizeof(path), "%s/disk/a.srm", directory);
   afresh();
   served       = whole;
   silent_part  = "disk";
   silent_after = ".rafetching";
   silent_for   = 1;
   WANT(a_new, a_new, false);
   diff("silent share, a new file", a_new, no_rows, 0);
   CHECK(!silent && !silent_after && holds(path, "new"));
   afresh();
}

/* Where the last sync's manifest or the notes of one cut off cannot be
 * asked for, it is not the first, nor one with nothing noted */
static void silent_records_lanes(void)
{
   static const struct stored files[] = { { "saves/a.srm", "one" }, { NULL, NULL } };
   struct entry known[4];
   char         path[160], disk[33];
   int          notes;
   snprintf(path, sizeof(path), "%s/disk", directory);
   task_cloud_sync_dir_id(disk, path);
   memset(known, 0, sizeof(known));
   known[0]      = a_one[0];
   known[1].key  = "sync-server";
   known[1].hash = ONE;
   known[2].key  = "sync-root/saves";
   known[2].hash = disk;
   snprintf(path, sizeof(path), "%s/disk/a.srm", directory);
   for (notes = 0; notes < 2; notes++)
   {
      afresh();
      server_id    = ONE;
      served       = files;
      destructive  = wrote = true;
      effects_only = true;
      want_failure = true;
      /* A change since the last sync, or what one with another server left */
      put("a.srm", "two");
      leave_files(known, notes ? TWO " sync-server\n" : NULL);
      silent       = on_share = notes ? CS_JOURNAL_FILENAME : "manifest.local";
      diff("silent records", a_one, NULL, notes ? 0 : 2);
      silent       = on_share = NULL;
      CHECK(!*sent && !*deleted && !fetches && holds(path, "two"));
      CHECK(!strcmp(title, "Cannot read local manifest"));
      /* They are as they were */
      diff("records that are there again", a_one, NULL, 0);
      CHECK(!strcmp(sent, notes ? "" : "saves/a.srm ") && !fetches && holds(path, "two"));
      effects_only = false;
      server_id    = "";
   }
   afresh();
}

static void put_config(const char *name, const char *text)
{
   synced = "config";
   put(name, text);
   synced = "disk";
}

/* What was kept beside the config for a share is deleted once it is there.
 * The server's goes as well, and nothing is held; nor does what is still
 * kept hide that the rest is lost. */
static void kept_for_share_lane(void)
{
   static const struct entry sent_on[] = {
      { "config/a.opt", ONE },
      { "config/playlists_unsaved/1.lpl", ONE },
      { "config/playlists_unsaved/2.lpl", ONE },
      { "config/playlists_unsaved/3.lpl", ONE },
      { "config/RetroArch-recovery-0-1.srm", ONE },
      { "config/RetroArch-recovery-0-2.srm", ONE },
      { "config/RetroArch-recovery-0-3.srm", ONE },
      { "config/runtime_unsaved/1.lrtl", ONE },
      { "config/runtime_unsaved/2.lrtl", ONE },
      { "config/runtime_unsaved/3.lrtl", ONE },
      { "config/saves_unsaved/1.txt", ONE },
      { "config/saves_unsaved/2.txt", ONE },
      { "config/saves_unsaved/3.txt", ONE },
      { "config/states_unsaved/1.state", ONE },
      { "config/states_unsaved/1.state.txt", ONE },
      { "config/states_unsaved/2.state", ONE },
      { "config/states_unsaved/2.state.txt", ONE }, { NULL, NULL } };
   static const struct entry lost[] = {
      { "config/a.opt", ONE }, { "config/b.opt", ONE }, { "config/c.opt", ONE },
      { "config/states_unsaved/1.state", ONE },
      { "config/states_unsaved/1.state.txt", ONE }, { NULL, NULL } };
   struct entry gone[sizeof(sent_on) / sizeof(sent_on[0])];
   char         path[160];
   unsigned     i;

   afresh();
   snprintf(path, sizeof(path), "%s/config", directory);
   config_dir = path;
   memcpy(gone, sent_on, sizeof(gone));
   for (i = 1; gone[i].key; i++)
      gone[i].hash = "";
   put_config("a.opt", "one");
   WANT(gone, gone, false);
   diff("kept files, sent", sent_on, sent_on, 0);
   CHECK(!*sent && !fetches && strstr(deleted, "config/RetroArch-recovery-0-1.srm "));

   put_config("a.opt", NULL);
   put_config("states_unsaved/1.state", "one");
   put_config("states_unsaved/1.state.txt", "one");
   WANT(lost, lost, true);
   diff("kept files, the others lost", lost, lost, 0);
   CHECK(!*sent && !*deleted && !fetches);
   put_config("states_unsaved/1.state", NULL);
   put_config("states_unsaved/1.state.txt", NULL);
   config_dir = NULL;
   afresh();
}

static void empty_root_lane(void)
{
   struct tcs_root roots[2] = { { "saves", "" }, { "states", "x" } };
   struct tcs_root *map     = task_cloud_sync_copy_roots(roots, 2);
   CHECK(map && !strcmp(map[0].name, "states") && !map[1].name);
   free(map);
}

/* Backups of one file made one after the other are all kept, up to the
 * last name; then the file stays where it is. */
static void backup_names_lane(void)
{
   char                backup_dir[128];
   struct dir_listing *backups;
   struct cloud_file   file;
   unsigned            i, made = 0, seen = 0;

   memset(&file, 0, sizeof(file));
   file.path = local_path;
   file.key  = "saves/save.srm";
   for (i = 0; i < 6; i++)
   {
      char text[4];
      snprintf(text, sizeof(text), "%03u", i);
      CHECK(filestream_write_file(local_path, text, 3));
      made += task_cloud_sync_backup_file(&file, directory, NULL, NULL);
      CHECK(!path_is_valid(local_path));
   }
   CHECK(made == 6);
   snprintf(backup_dir, sizeof(backup_dir), "%s/cloud_backups/saves", directory);
   backups = dir_paths_new(backup_dir, NULL, false, false, true, true);
   CHECK(backups && backups->size == 6);
   for (i = 0; backups && i < backups->size; i++)
   {
      char     text[4];
      unsigned k;
      for (k = 0; k < 6; k++)
      {
         snprintf(text, sizeof(text), "%03u", k);
         if (holds(backups->entries[i].name, text))
            seen |= 1u << k;
      }
      filestream_delete(backups->entries[i].name);
   }
   CHECK(seen == 0x3f);
   dir_listing_free(backups);
}

/* A file deleted after it was backed up, where neither that nor what is
 * there now gets an answer: the backup is all there is of it */
static void lost_delete_lane(void)
{
   char                backup_dir[128];
   struct dir_listing *backups;
   struct cloud_file   file;
   memset(&file, 0, sizeof(file));
   file.path = local_path;
   file.key  = "saves/save.srm";
   CHECK(filestream_write_file(local_path, "old", 3));
   across_volumes = 1;
   lost_answers   = no_telling = true;
   CHECK(!task_cloud_sync_backup_file(&file, directory, NULL, NULL));
   across_volumes = 0;
   lost_answers   = no_telling = false;
   CHECK(!path_is_valid(local_path));
   snprintf(backup_dir, sizeof(backup_dir), "%s/cloud_backups/saves", directory);
   backups = dir_paths_new(backup_dir, NULL, false, false, true, true);
   CHECK(backups && backups->size == 1 && holds(backups->entries[0].name, "old"));
   if (backups && backups->size)
      filestream_delete(backups->entries[0].name);
   dir_listing_free(backups);
}

/* What the user reads at the end, or when it does not begin */
static void title_lanes(void)
{
   static const struct
   {
      int is, failures, conflicts;
      const char *fatal, *title;
   } c[] = {
      { CLOUD_SYNC_SERVER_OK,    0, 0, NULL, "Cloud Sync finished" },
      { CLOUD_SYNC_SERVER_OK,    1, 0, NULL, "Cloud Sync finished with failures" },
      { CLOUD_SYNC_SERVER_OK,    0, 1, NULL, "Cloud Sync finished with conflicts" },
      { CLOUD_SYNC_SERVER_OK,    1, 1, NULL, "Cloud Sync finished with failures and conflicts" },
      { CLOUD_SYNC_SERVER_WAITS, 1, 0, NULL, "Cloud Sync finished with failures" },
      { CLOUD_SYNC_SERVER_OK,    1, 0, "Why", "Why" },
      { CLOUD_SYNC_SERVER_LOST,  0, 0, NULL, "Cloud Sync finished" },
      { CLOUD_SYNC_SERVER_LOST,  1, 0, NULL, "Cloud Sync stopped: the server no longer answers" },
      { CLOUD_SYNC_SERVER_LOST,  1, 1, NULL, "Cloud Sync stopped: the server no longer answers, with conflicts" },
      { CLOUD_SYNC_SERVER_LOST,  1, 0, "Why", "Cloud Sync stopped: the server no longer answers" }
   };
   unsigned i;
   for (i = 0; i < sizeof(c) / sizeof(c[0]) + 2; i++)
   {
      bool                    begins = i >= sizeof(c) / sizeof(c[0]);
      const char             *want   = begins ? i & 1
         ? "Cloud Sync failed: the server cannot be reached"
         : "Cloud Sync failed" : c[i].title;
      retro_task_t            *task  = task_init();
      task_cloud_sync_state_t *st    = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
      CHECK(task && st);
      task->state = st;
      task->title = strdup("Cloud Sync in progress");
      if (begins)
      {
         server_is = i & 1 ? CLOUD_SYNC_SERVER_LOST : CLOUD_SYNC_SERVER_OK;
         task_cloud_sync_begin_handler(task, NULL, false, NULL);
      }
      else
      {
         server_is       = (enum cloud_sync_server)c[i].is;
         st->failures    = c[i].failures;
         st->conflicts   = c[i].conflicts;
         st->fatal_error = c[i].fatal;
         task_cloud_sync_end_handler(task, NULL, true, NULL);
      }
      if (strcmp(task->title, want))
         printf("title %u: \"%s\"\n", i, task->title);
      CHECK(!strcmp(task->title, want));
      task_free_title(task);
      free(task->error);
      free(st);
      free(task);
   }
   server_is = CLOUD_SYNC_SERVER_OK;
}

/* The folders that a run before this one left here: a root with some in it
 * is not empty */
static void drop_empty_dirs(void)
{
   size_t              i;
   struct dir_listing *in = dir_paths_new(directory, NULL, true, true, false, true);
   for (i = 0; in && i < in->size; i++)
      if (     path_is_directory(in->entries[i].name)
            && filestream_delete(in->entries[i].name) != 0)
         remove(in->entries[i].name);
   dir_listing_free(in);
}

int main(void)
{
   unsigned t;
   retro_atomic_int_init(&off_main, 0);
   retro_atomic_int_init(&ownership_checks, 0);
   retro_atomic_int_init(&worker_allocs, 0);
#if defined(HAVE_THREADS) && !defined(TCS_LOCK_FREE)
   tcs_manifest_lock = slock_new();
#endif
   CHECK(path_mkdir(directory));
   drop_empty_dirs();
   snprintf(local_path, sizeof(local_path), "%s/save.srm", directory);
   pathname_conform_slashes_to_os(local_path);
   snprintf(fetching_path, sizeof(fetching_path), "%s.rafetching", local_path);
   park_lane();
   for (t = 0; t < 2; t++)
   {
      wait_lane(t != 0);
      lane(t != 0, false, false, true);
      lane(t != 0, false, true, true);
      lane(t != 0, true, true, true);
      lane(t != 0, true, false, true);
      lane(t != 0, false, false, false);
      lane(t != 0, false, true, false);
      lane(t != 0, true, true, false);
      lane(t != 0, true, false, false);
      /* The save is where it was, and in no backup */
      for (save_since = 1; save_since < 3; save_since++)
      {
         lane(t != 0, false, false, false);
         lane(t != 0, false, false, true);
      }
      save_since = 1;
      lane(t != 0, true, false, false);
      lane(t != 0, true, false, true);
      /* nor where its share does not say when it was written to, whatever
       * it answers after that */
      on_share = "save.srm";
      for (silent_for = 0; silent_for < 2; silent_for++)
      {
         unsigned asked_for = silent_for;
         silent     = "save.srm";
         lane(t != 0, true, false, true);
         silent     = "save.srm";
         silent_for = asked_for;
         lane(t != 0, true, false, false);
         silent_for = asked_for;
      }
      silent     = on_share = NULL;
      silent_for = 0;
      save_since = 0;
      no_swap = true;
      lane(t != 0, false, false, false);
      lane(t != 0, false, false, true);
      across_volumes = 1;
      lane(t != 0, false, false, false);
      no_swap = false;
      lane(t != 0, false, false, false);
      lane(t != 0, true, false, false);
      across_volumes = 0;
      /* A change whose answer is lost was made all the same */
      lost_answers = true;
      for (across_volumes = 0; across_volumes < 2; across_volumes++)
      {
         lane(t != 0, false, false, false);
         lane(t != 0, true, false, false);
         no_swap = true;
         lane(t != 0, false, false, false);
         no_swap = false;
      }
      across_volumes = 0;
      lane(t != 0, false, false, true);
      lost_answers = false;
      /* What cannot be told to have a backup or none is not replaced */
      no_telling = true;
      lane(t != 0, false, false, false);
      no_telling = false;
   }
   lost_delete_lane();
   backup_names_lane();
   across_volumes = 1;
   backup_names_lane();
   across_volumes = 0;
   for (hashed_ahead = 0; hashed_ahead < 3; hashed_ahead++)
      diff_lanes();
   hashed_ahead = 0;
   ahead_lane();
   stat_lane();
   lineage_lanes();
   emptied_lanes();
   emptied_folder_lanes();
   lost_lanes();
   mounted_lanes();
   cased_lanes();
   dated_lanes();
   for (hashed_ahead = 0; hashed_ahead < 2; hashed_ahead++)
      held_lanes();
   hashed_ahead = 0;
   followed_lanes();
   noted_lanes();
   unheld_lanes();
   choice_lane();
   for (t = 0; t < 2; t++)
   {
      queued_lanes(t != 0);
      pending_lanes(t != 0);
   }
   selected_lane();
   moved_lanes();
   temporary_lanes();
   away_lanes();
   cut_off_lanes();
   untold_lane();
   same_name_lanes();
   other_server_lanes();
   server_id_lanes();
   empty_lanes();
   found_empty_lanes();
   found_empty_not_here_lanes();
   both_empty_lanes();
   both_empty_then_saved_lanes();
   found_empty_otherwise_lanes();
   empty_by_mistake_lanes();
   refused_empty_lanes();
   lost_with_unlisted_lanes();
   not_lost_with_unlisted_lanes();
   begun_anew_unlisted_lanes();
   keep_server_unlisted_lanes();
   deleted_with_unlisted_lanes();
   listed_whole_empty_there_lanes();
   look_lanes();
   ruined_lanes();
   not_ruined_lane();
   full_disk_lanes();
   recording_lane();
   memory_lanes();
   unlisted_lanes();
   overlap_lanes();
   merge_lanes();
   journal_lanes();
#ifndef _WIN32
   journal_full_disk_lane();
   journal_no_room_lanes();
#endif
   version_lanes();
   delete_lanes();
   list_lanes();
   silent_fetch_lanes();
   lost_backup_lane();
   unfinished_download_lane();
   silent_new_file_lane();
   silent_records_lanes();
   kept_for_share_lane();
   empty_root_lane();
   title_lanes();
   puts(failures ? "FAIL cloudsync_commit_test" : "PASS cloudsync_commit_test");
   return failures ? 1 : 0;
}
