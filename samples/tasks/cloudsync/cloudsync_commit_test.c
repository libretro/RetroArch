/* The real cloud-sync task, queued with threaded tasks on and off.
 * Downloads arrive on another thread. Save ownership and file commits
 * must stay on the content thread.
 * The walk leaves out the safety copies and recovery files. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <rthreads/rthreads.h>
#include <retro_timers.h>
#include <retro_atomic.h>
#include <queues/task_queue.h>
#include <vfs/vfs_implementation.h>
#include <vfs/vfs_implementation_file.h>

/* The sync's own allocations off the content thread */
static retro_atomic_int_t worker_allocs;
static void *test_malloc(size_t size)
{
   if (!task_is_on_main_thread())
      retro_atomic_inc_int(&worker_allocs);
   return malloc(size);
}

#include <streams/file_stream.h>
/* A directory that cannot be opened, a file that cannot be, and one that
 * fails as it is read. */
#include <retro_dirent.h>
static const char *no_dir, *no_file, *no_read;
static RFILE *no_read_file;
static struct RDIR *test_opendir(const char *path, bool hidden)
{
   if (no_dir && strstr(path, no_dir))
      return NULL;
   return retro_opendir_include_hidden(path, hidden);
}
static RFILE *test_open(const char *path, unsigned mode, unsigned hints)
{
   RFILE *f = no_file && strstr(path, no_file) ? NULL
      : filestream_open(path, mode, hints);
   if (f && no_read && strstr(path, no_read))
      no_read_file = f;
   return f;
}
static int64_t test_view(RFILE *f, uint64_t len, const uint8_t **ptr)
{
   return f == no_read_file ? -1 : filestream_view(f, len, ptr);
}
static int64_t test_read(RFILE *f, void *s, int64_t len)
{
   return f == no_read_file ? -1 : filestream_read(f, s, len);
}
static int test_close(RFILE *f)
{
   if (f == no_read_file)
      no_read_file = NULL;
   return filestream_close(f);
}

#define malloc test_malloc
#define retro_opendir_include_hidden test_opendir
#define filestream_open test_open
#define filestream_view test_view
#define filestream_read test_read
#define filestream_close test_close
#include "../../../tasks/task_cloudsync.c"
#undef malloc
#undef retro_opendir_include_hidden
#undef filestream_open
#undef filestream_view
#undef filestream_read
#undef filestream_close

static const char *directory = "cloudsync_commit_test_files";
static char local_path[128], fetching_path[160];
static retro_atomic_int_t off_main, ownership_checks;
static int live, retired, failures, expect_old, expect_failure, wait_checks;
static unsigned polls;
/* The downloads asked for and not yet answered */
static void *pending[8];
static unsigned pending_count, fetches;
/* 1: moving the save into its backups fails, as across drives;
 * 2: deleting it fails too; 3: the delete removes it but reports a
 * failure, as a network drive can */
static retro_atomic_int_t refuse_move, refused;
/* syncs of a backup, and how many came before the save was deleted */
static retro_atomic_int_t backup_syncs, syncs_at_delete;

#define CHECK(c) do { if (!(c)) { \
   fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }
bool verbosity_is_enabled(void) { return false; }
const char *msg_hash_to_str(enum msg_hash_enums msg) { (void)msg; return ""; }
void runloop_msg_queue_push(const char *msg, size_t len, unsigned prio,
      unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   (void)msg; (void)len; (void)prio; (void)duration; (void)flush;
   (void)title; (void)icon; (void)category;
}
settings_t *config_get_ptr(void) { return NULL; }
char *dir_get_ptr(enum rarch_dir_type type) { (void)type; return NULL; }
int __real_filestream_rename(const char *old_path, const char *new_path);
int __wrap_filestream_rename(const char *old_path, const char *new_path)
{
   if (     retro_atomic_load_relaxed_int(&refuse_move)
         && string_is_equal(old_path, local_path))
   {
      retro_atomic_inc_int(&refused);
      return -1;
   }
   return __real_filestream_rename(old_path, new_path);
}
int __real_filestream_delete(const char *path);
int __wrap_filestream_delete(const char *path)
{
   if (     string_is_equal(path, local_path)
         && retro_atomic_load_relaxed_int(&syncs_at_delete) < 0)
      retro_atomic_store_relaxed_int(&syncs_at_delete,
            retro_atomic_load_relaxed_int(&backup_syncs));
   if (     retro_atomic_load_relaxed_int(&refuse_move) >= 2
         && string_is_equal(path, local_path))
   {
      if (retro_atomic_load_relaxed_int(&refuse_move) == 3)
         __real_filestream_delete(path);
      return -1;
   }
   return __real_filestream_delete(path);
}
int __real_retro_vfs_file_sync_impl(libretro_vfs_implementation_file *stream);
int __wrap_retro_vfs_file_sync_impl(libretro_vfs_implementation_file *stream)
{
   if (     stream && stream->orig_path
         && strstr(stream->orig_path, SAVE_BACKUPS_CORE_CLOUD_SYNC))
      retro_atomic_inc_int(&backup_syncs);
   return __real_retro_vfs_file_sync_impl(stream);
}
bool content_savefile_is_live(const char *path)
{
   retro_atomic_inc_int(&ownership_checks);
   if (!task_is_on_main_thread())
      retro_atomic_inc_int(&off_main);
   return live && !strcmp(path, local_path);
}
void task_window_progress_cb(retro_task_t *task) { (void)task; }
size_t fill_pathname_application_special(char *s, size_t len,
      enum application_special_type type)
{ (void)s; (void)len; (void)type; return 0; }
void cloud_sync_find_driver(const char *drv, const char *prefix, bool verbose)
{ (void)drv; (void)prefix; (void)verbose; }
void cloud_sync_capture(void) { }
bool cloud_sync_begin(cloud_sync_complete_handler_t cb, void *ud)
{ (void)cb; (void)ud; return false; }
bool cloud_sync_end(cloud_sync_complete_handler_t cb, void *ud)
{ cb(ud, NULL, true, NULL); return true; }
bool cloud_sync_read(const char *path, const char *file,
      cloud_sync_complete_handler_t cb, void *ud)
{ (void)path; (void)file; (void)cb;
  fetches++;
  if (pending_count == 8)
     return false;
  pending[pending_count++] = ud;
  return true; }
/* What the server is asked to store and delete, and how it answers */
enum { SERVER_AWAY = 0, SERVER_REFUSES, SERVER_OK };
static int server;
static char sent[256], deleted[256];
bool cloud_sync_update(const char *path, RFILE *file,
      cloud_sync_complete_handler_t cb, void *ud)
{
   if (server == SERVER_AWAY)
      return false;
   if (strcmp(path, CLOUD_SYNC_SERVER_MANIFEST))
   {
      strlcat(sent, path, sizeof(sent));
      strlcat(sent, " ", sizeof(sent));
   }
   cb(ud, path, server == SERVER_OK, file);
   return true;
}
bool cloud_sync_free(const char *path, cloud_sync_complete_handler_t cb, void *ud)
{
   if (server == SERVER_AWAY)
      return false;
   strlcat(deleted, path, sizeof(deleted));
   strlcat(deleted, " ", sizeof(deleted));
   cb(ud, path, server == SERVER_OK, NULL);
   return true;
}
void cloud_sync_poll(cloud_sync_poll_budget_t within, void *budget)
{ (void)within; (void)budget; polls++; }
void cloud_sync_wake_set(uint32_t ident) { (void)ident; }
void task_nbio_slice_open(nbio_budget_t *b) { b->floor = 1; }
void task_nbio_slice_close(nbio_budget_t *b) { (void)b; }
bool task_nbio_slice_within_budget(void *ud, size_t avail, size_t len)
{ (void)ud; (void)avail; (void)len; return true; }

static void add(cloud_manifest_t *list, const char *path, const char *hash)
{
   size_t at = list->size;
   cloud_manifest_append(list, path, "saves/save.srm", NULL);
   list->list[at].hash = hash ? strdup(hash) : NULL;
}

static struct tcs_root *test_roots(const char *saves, const char *states)
{
   struct tcs_root roots[] = { { "saves", NULL }, { "states", NULL } };
   roots[0].path = saves;
   roots[1].path = states;
   return task_cloud_sync_copy_roots(roots, ARRAY_SIZE(roots));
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
         CHECK(string_is_equal(CS_FILE_HASH(&st->updated_local_manifest->list[at]), "old"));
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

static void lane(bool threaded, bool deletion, bool owned, bool destructive)
{
   retro_task_t *task = task_init();
   task_cloud_sync_state_t *st = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
   unsigned i;
   char manifest[160], backup_dir[160];
   struct dir_listing *backups;
   int mode = retro_atomic_load_relaxed_int(&refuse_move);
   /* a save that can't be deleted is kept, its copy undone */
   bool keep = mode == 2;
   retired = 0;
   live = 0;
   expect_old = owned || keep;
   expect_failure = keep;
   retro_atomic_store_relaxed_int(&off_main, 0);
   retro_atomic_store_relaxed_int(&ownership_checks, 0);
   retro_atomic_store_relaxed_int(&backup_syncs, 0);
   retro_atomic_store_relaxed_int(&syncs_at_delete, -1);
   CHECK(filestream_write_file(local_path, "old", 3));
   st->server_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->local_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->current_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->updated_server_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->updated_local_manifest = (cloud_manifest_t*)calloc(1, sizeof(cloud_manifest_t));
   st->destructive = destructive;
   st->dirlist = test_roots(directory, NULL);
   snprintf(st->dir_core_assets, sizeof(st->dir_core_assets), "%s/assets",
         directory);
   CHECK(path_mkdir(st->dir_core_assets));
   add(st->server_manifest, NULL, deletion ? NULL : "new");
   add(st->local_manifest, NULL, "old");
   add(st->current_manifest, local_path, "old");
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
   task_queue_push(task);
   for (i = 0; i < 2000 && !retired; i++)
   {
      task_queue_check();
      retro_sleep(1);
   }
   CHECK(retired == 1);
   CHECK(retro_atomic_load_relaxed_int(&off_main) == 0);
   CHECK(retro_atomic_load_relaxed_int(&ownership_checks) > 0);
   /* a rename is not synced; a copy is, before the save goes */
   if (!mode)
      CHECK(retro_atomic_load_relaxed_int(&backup_syncs) == 0);
   else
      CHECK(retro_atomic_load_relaxed_int(&syncs_at_delete) > 0);
   if (expect_old)
      CHECK(holds(local_path, "old"));
   else if (!deletion)
      CHECK(holds(local_path, "new"));
   else
      CHECK(!path_is_valid(local_path));
   CHECK(!path_is_valid(fetching_path));
   snprintf(backup_dir, sizeof(backup_dir), "%s/backups/cloud-sync/saves", directory);
   backups = dir_paths_new(backup_dir, NULL, false, false, true, true);
   if (!destructive && !expect_old)
   {
      CHECK(backups && backups->size == 1);
      if (backups && backups->size)
      {
         struct save_backup_name name;
         CHECK(holds(backups->entries[0].name, "old"));
         CHECK(save_backups_parse(path_basename(backups->entries[0].name), &name)
               && name.reason == (deletion
                  ? SAVE_BACKUP_DELETED : SAVE_BACKUP_REPLACED));
      }
   }
   else
      CHECK(!backups || backups->size == 0);
   snprintf(backup_dir, sizeof(backup_dir), "%s/assets/cloud_backups", directory);
   CHECK(!path_is_valid(backup_dir));
   if (backups)
   {
      /* left in place, copies would pile up over the mode's syncs */
      if (!keep)
         for (i = 0; i < backups->size; i++)
            filestream_delete(backups->entries[i].name);
      dir_listing_free(backups);
   }
   task_queue_deinit();
   filestream_delete(local_path);
   snprintf(manifest, sizeof(manifest), "%s/assets/manifest.local", directory);
   filestream_delete(manifest);
   snprintf(manifest, sizeof(manifest), "%s/assets/manifest.local.roots",
         directory);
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

/* Two backups of one key in one second are told apart by number; with
 * no synced save folder they go under the core assets' cloud_backups. */
static void backup_location_lane(void)
{
   task_cloud_sync_state_t *st = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
   struct cloud_file item = {0};
   struct dir_listing *list = NULL;
   struct save_backup_name a, b;
   char dir[256];
   unsigned i, tries;
   item.key  = (char*)"saves/Snes9x/save.srm";
   item.path = local_path;
   st->dirlist = test_roots(directory, NULL);
   snprintf(st->dir_core_assets, sizeof(st->dir_core_assets), "%s/assets",
         directory);
   snprintf(dir, sizeof(dir), "%s/backups/cloud-sync/saves/Snes9x", directory);
   for (tries = 0; tries < 3; tries++)
   {
      time_t start = time(NULL);
      for (i = 0; i < 2; i++)
      {
         CHECK(filestream_write_file(local_path, i ? "two" : "one", 3));
         CHECK(task_cloud_sync_backup_file(st, &item, SAVE_BACKUP_REPLACED));
         CHECK(!path_is_valid(local_path));
      }
      list = dir_paths_new(dir, NULL, false, false, false, false);
      if (time(NULL) == start)
         break;
      /* the clock turned between the two: again */
      for (i = 0; list && i < list->size; i++)
         filestream_delete(list->entries[i].name);
      dir_listing_free(list);
      list = NULL;
   }
   CHECK(list && list->size == 2);
   if (list && list->size == 2)
   {
      dir_paths_sort(list, true);
      CHECK(save_backups_parse(path_basename(list->entries[0].name), &a));
      CHECK(save_backups_parse(path_basename(list->entries[1].name), &b));
      CHECK(a.reason == SAVE_BACKUP_REPLACED && b.reason == SAVE_BACKUP_REPLACED);
      CHECK(!memcmp(a.time, b.time, sizeof(a.time)));
      CHECK(a.seq == 1 && b.seq == 2);
      CHECK(!strncmp(path_basename(list->entries[0].name) + a.core_off,
               "cloud-sync", a.core_len) && a.core_len == 10);
      CHECK(holds(list->entries[0].name, "one"));
      CHECK(holds(list->entries[1].name, "two"));
   }
   for (i = 0; list && i < list->size; i++)
      filestream_delete(list->entries[i].name);
   dir_listing_free(list);

   free(st->dirlist);
   st->dirlist = test_roots(NULL, NULL);
   CHECK(filestream_write_file(local_path, "three", 5));
   CHECK(task_cloud_sync_backup_file(st, &item, SAVE_BACKUP_DELETED));
   snprintf(dir, sizeof(dir), "%s/assets/cloud_backups/saves/Snes9x", directory);
   list = dir_paths_new(dir, NULL, false, false, false, false);
   CHECK(list && list->size == 1);
   if (list && list->size == 1)
   {
      CHECK(save_backups_parse(path_basename(list->entries[0].name), &a)
            && a.reason == SAVE_BACKUP_DELETED);
      CHECK(holds(list->entries[0].name, "three"));
      filestream_delete(list->entries[0].name);
   }
   dir_listing_free(list);
   path_rmdir(dir);
   snprintf(dir, sizeof(dir), "%s/assets/cloud_backups/saves", directory);
   path_rmdir(dir);
   snprintf(dir, sizeof(dir), "%s/assets/cloud_backups", directory);
   path_rmdir(dir);
   snprintf(dir, sizeof(dir), "%s/assets", directory);
   path_rmdir(dir);
   free(st->dirlist);
   free(st);
}

static const char *walk_files[] = {
   "saves/ok.srm",
   "saves/Snes9x/backups/y.srm",
   "saves/backups/x.srm",
   "states/Backups/s.state",
   "config/remaps/r.rmp",
   "config/recovery/z - 2026-11-03 10-00-00 - Snes9x - unsaved.srm"
};

/* The folders those make, deepest first */
static const char *walk_dirs[] = {
   "saves/Snes9x/backups",
   "saves/Snes9x",
   "saves/backups",
   "saves",
   "states/Backups",
   "states",
   "config/remaps",
   "config/recovery",
   "config"
};

static bool walk_listed(const task_cloud_sync_state_t *st, const char *key)
{
   size_t i;
   for (i = 0; i < st->current_manifest->size; i++)
      if (string_is_equal(st->current_manifest->list[i].key, key))
         return true;
   return false;
}

static void walk_lane(void)
{
   static const char *roots[] = { "saves", "states", "config" };
   retro_task_t *task = task_init();
   task_cloud_sync_state_t *st = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
   struct tcs_root map[3];
   char paths[3][256];
   char longest[STRLEN_CONST("saves/") + 247 + sizeof(".atm")];
   char path[256];
   unsigned i;
   for (i = 0; i < 3; i++)
   {
      snprintf(paths[i], sizeof(paths[i]), "%s/walk/%s", directory, roots[i]);
      map[i].name  = roots[i];
      map[i].path  = paths[i];
      map[i].flags = 0;
   }
   st->dirlist = task_cloud_sync_copy_roots(map, 3);
   for (i = 0; i < sizeof(walk_files) / sizeof(walk_files[0]); i++)
   {
      char dir[256];
      snprintf(path, sizeof(path), "%s/walk/%s", directory, walk_files[i]);
      fill_pathname_basedir(dir, path, sizeof(dir));
      CHECK(path_mkdir(dir));
      CHECK(filestream_write_file(path, "x", 1));
   }
   retro_atomic_int_init(&st->waiting, 0);
   retro_atomic_int_init(&st->phase, CLOUD_SYNC_PHASE_BUILD_CURRENT_MANIFEST);
   task_cloud_sync_task_setup(task, st, "Cloud Sync");
   for (i = 0; i < 1000
         && task_cloud_sync_phase_get(st) == CLOUD_SYNC_PHASE_BUILD_CURRENT_MANIFEST; i++)
      task_cloud_sync_task_handler(task);
   CHECK(task_cloud_sync_phase_get(st) == CLOUD_SYNC_PHASE_DIFF);
   CHECK(st->current_manifest && st->current_manifest->size == 3);
   if (st->current_manifest)
   {
      CHECK(walk_listed(st, "saves/ok.srm"));
      CHECK(walk_listed(st, "saves/Snes9x/backups/y.srm"));
      CHECK(walk_listed(st, "config/remaps/r.rmp"));
   }
   /* nor fetched, uploaded or deleted from the server */
   CHECK(task_cloud_sync_should_ignore_file("saves/backups/x.srm"));
   CHECK(task_cloud_sync_should_ignore_file("states/BACKUPS/s.state"));
   CHECK(task_cloud_sync_should_ignore_file("config/recovery/z.srm"));
   CHECK(!task_cloud_sync_should_ignore_file("saves/Snes9x/backups/y.srm"));
   CHECK(!task_cloud_sync_should_ignore_file("saves/backupsx/a.srm"));
   CHECK(!task_cloud_sync_should_ignore_file("system/backups/a.bin"));
   /* autosave's temporary where the save's name, here of 247 bytes, has
    * no room for ".auto.tmp"; else a save's own name */
   memset(longest, 'g', sizeof(longest));
   memcpy(longest, "saves/", STRLEN_CONST("saves/"));
   strlcpy(longest + STRLEN_CONST("saves/") + 247, ".atm",
         sizeof(longest) - STRLEN_CONST("saves/") - 247);
   CHECK(task_cloud_sync_should_ignore_file(longest));
#ifndef _WIN32
   memcpy(longest + 1, "saves/", STRLEN_CONST("saves/"));
   CHECK(!task_cloud_sync_should_ignore_file(longest + 1));
   CHECK(!task_cloud_sync_should_ignore_file("saves/a.atm"));
#endif
   task_cloud_sync_cleanup(task);
   free(task->title);
   free(task);
   for (i = 0; i < sizeof(walk_files) / sizeof(walk_files[0]); i++)
   {
      snprintf(path, sizeof(path), "%s/walk/%s", directory, walk_files[i]);
      filestream_delete(path);
   }
   for (i = 0; i < sizeof(walk_dirs) / sizeof(walk_dirs[0]); i++)
   {
      snprintf(path, sizeof(path), "%s/walk/%s", directory, walk_dirs[i]);
      CHECK(path_rmdir(path));
   }
   snprintf(path, sizeof(path), "%s/walk", directory);
   CHECK(path_rmdir(path));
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

struct entry { const char *key, *hash; };

static struct entry want_server[8], want_local[8];
static bool want_failure;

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
            || strcmp(m->list[i].hash ? m->list[i].hash : "", want[i].hash))
      {
         fprintf(stderr, "FAIL %s: has %s \"%s\"\n", name, m->list[i].key,
               m->list[i].hash ? m->list[i].hash : "");
         failures++;
      }
}

static void diff_done(retro_task_t *task, void *data, void *ud, const char *error)
{
   task_cloud_sync_state_t *st = (task_cloud_sync_state_t*)task->state;
   (void)data;
   CHECK((error != NULL) == want_failure);
   task_cloud_sync_fold_manifest_adds(st);
   if (st->updated_server_manifest)
   {
      check_manifest((const char*)ud, st->updated_server_manifest, want_server);
      check_manifest((const char*)ud, st->updated_local_manifest, want_local);
   }
   retired++;
}

static cloud_manifest_t *manifest_of(const struct entry *e)
{
   cloud_manifest_t *m = (cloud_manifest_t*)calloc(1, sizeof(*m));
   for (; e->key; e++)
      cloud_manifest_append(m, NULL, e->key, *e->hash ? e->hash : NULL);
   cloud_manifest_sort(m);
   return m;
}

/* MD5 of "one" and "two", which the files hold */
#define ONE "f97c5d29941bfb1b2fdab0874906ab82"
#define TWO "b8a9f715dbb64fd5c56e7783c6820a61"
#define OLD "00000000000000000000000000000000"

/* Syncs the files under directory/disk as "saves" */
static void diff(const char *name, const struct entry *on_server,
      const struct entry *on_local, int resolution)
{
   unsigned i;
   char root_path[160], manifest[160];
   struct tcs_root root    = { "saves", NULL };
   retro_task_t *task      = task_init();
   task_cloud_sync_state_t *st = (task_cloud_sync_state_t*)calloc(1, sizeof(*st));
   snprintf(root_path, sizeof(root_path), "%s/disk", directory);
   root.path               = root_path;
   st->dirlist             = task_cloud_sync_copy_roots(&root, 1);
   st->server_manifest     = manifest_of(on_server);
   st->local_manifest      = manifest_of(on_local);
   st->conflict_resolution = resolution;
   strlcpy(st->dir_core_assets, directory, sizeof(st->dir_core_assets));
   retro_atomic_int_init(&st->waiting, 0);
   retro_atomic_int_init(&st->phase, CLOUD_SYNC_PHASE_BUILD_CURRENT_MANIFEST);
   st->cb                  = diff_done;
   st->cb_data             = (void*)name;
   retired                 = 0;
   live                    = 0;
   pending_count           = 0;
   fetches                 = 0;
   *sent = *deleted        = '\0';
   task_cloud_sync_task_setup(task, st, "Cloud Sync");
   task_queue_init(false, NULL);
   task_queue_push(task);
   for (i = 0; i < 2000 && !retired; i++)
   {
      task_queue_check();
      while (pending_count)
      {
         void *fetch = pending[--pending_count];
         task_cloud_sync_fetch_cb(fetch, CS_FILE_KEY(
               ((task_cloud_sync_fetch_state_t*)fetch)->server_file),
               false, NULL);
      }
   }
   CHECK(retired == 1);
   task_queue_deinit();
   snprintf(manifest, sizeof(manifest), "%s/manifest.local", directory);
   filestream_delete(manifest);
   snprintf(manifest, sizeof(manifest), "%s/%s", directory, CLOUD_SYNC_SERVER_MANIFEST);
   filestream_delete(manifest);
}

static void put(const char *name, const char *text)
{
   char path[160], dir[160];
   snprintf(path, sizeof(path), "%s/disk/%s", directory, name);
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
   static const struct entry none[] = { { NULL, NULL } };
   static const struct entry two_left[] = {
      { "saves/a.srm", ONE }, { "saves/b.srm", ONE }, { "saves/c.srm", "" },
      { "saves/d.srm", "" }, { "saves/e.srm", "" }, { NULL, NULL } };
   server = SERVER_OK;

   WANT(five, five, true);
   diff("emptied", five, five, 0);
   CHECK(!*sent && !*deleted && !fetches);

   /* one of them begun anew, and a new one */
   put("a.srm", "two");
   put("new.srm", "two");
   diff("emptied, a new save", five, five, 0);
   CHECK(!*sent && !*deleted && !fetches);
   put("a.srm", NULL);
   put("new.srm", NULL);

   /* The player says they are deleted, or that they are not */
   WANT(five_gone, five_gone, false);
   diff("emptied, keep local", five, five, 1);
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
   put("a.srm", NULL);
}

/* A directory that is not set is none to sync: "" with a slash is "/" */
static void empty_root_lane(void)
{
   struct tcs_root roots[2] = { { "saves", "" }, { "states", "x" } };
   struct tcs_root *map     = task_cloud_sync_copy_roots(roots, 2);
   CHECK(map && !strcmp(map[0].name, "states") && !map[1].name);
   free(map);
}

int main(void)
{
   unsigned t;
   int m;
   retro_atomic_int_init(&off_main, 0);
   retro_atomic_int_init(&ownership_checks, 0);
   retro_atomic_int_init(&worker_allocs, 0);
#if defined(HAVE_THREADS) && !defined(TCS_LOCK_FREE)
   tcs_manifest_lock = slock_new();
#endif
   CHECK(path_mkdir(directory));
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
   }
   /* across drives the move is a copy, then the delete */
   for (m = 1; m <= 3; m++)
   {
      retro_atomic_store_relaxed_int(&refuse_move, m);
      for (t = 0; t < 2; t++)
      {
         lane(t != 0, false, false, false);
         lane(t != 0, true, false, false);
      }
   }
   retro_atomic_store_relaxed_int(&refuse_move, 0);
   CHECK(retro_atomic_load_relaxed_int(&refused) == 12);
   backup_location_lane();
   walk_lane();
   diff_lanes();
   emptied_lanes();
   empty_root_lane();
   puts(failures ? "FAIL cloudsync_commit_test" : "PASS cloudsync_commit_test");
   return failures ? 1 : 0;
}
