/* The playlist thumbnail tasks waiting on their transfers, on the
 * threaded task queue, and a finished one on the unthreaded queue.
 *
 * The suite includes tasks/task_pl_thumbnail_download.c so it can run
 * the per-entry handler on a handle it builds, against the real queue.
 * task_push_http_thumbnail() is stubbed with a task of its own that
 * stands in for the transfer: it finishes when the lane lets it, and its
 * callback is the thumbnail task's own.
 *
 * Lanes:
 *  - waiting: while a transfer runs the handler parks, and the
 *    transfer's callback wakes it - a few passes per thumbnail, not one
 *    per worker spin;
 *  - cancel: a task cancelled with a transfer in flight finishes only
 *    after the transfer's callback, which writes into the task's handle;
 *  - finished: a playlist download finished with its retirement still
 *    to come has freed its playlist but keeps the handle a push's
 *    finder reads;
 *  - finished, unthreaded: the same on the unthreaded queue.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_timers.h>
#include <rthreads/rthreads.h>
#include <features/features_cpu.h>

#include "../../../tasks/task_pl_thumbnail_download.c"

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

/* ---- the transfer stand-in ---- */

static retro_atomic_int_t transfers_pushed;
static retro_atomic_int_t transfers_go;     /* 1: transfers may finish */
static retro_atomic_int_t transfer_callbacks;
static retro_atomic_int_t parent_retired_after;  /* callbacks seen at retire */
static retro_atomic_int_t parent_retired;

struct transfer
{
   retro_task_callback_t cb;
   void                 *user_data;
   retro_time_t          due;
   const char           *borrowed_path;
   char                  original_path[PATH_MAX_LENGTH];
};

static void transfer_handler(retro_task_t *task)
{
   struct transfer *t = (struct transfer*)task->state;
   if (     retro_atomic_load_acquire_int(&transfers_go)
         && cpu_features_get_time_usec() >= t->due)
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
   else
      retro_sleep(1);
}

static void transfer_callback(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   struct transfer *t = (struct transfer*)task->state;
   pl_thumb_handle_t *handle = (pl_thumb_handle_t*)t->user_data;
   http_transfer_data_t response;
   (void)user_data;
   (void)task_data;
   memset(&response, 0, sizeof(response));
   CHECK(*t->borrowed_path && !strcmp(t->borrowed_path, t->original_path),
         "output path changed before the transfer callback");
   response.status = handle->http_type == 2 ? 404 : 200;
   t->cb(task, &response, t->user_data, handle->http_type == 3 ? "disk error" : err);
   retro_atomic_fetch_add_int(&transfer_callbacks, 1);
}

static void transfer_cleanup(retro_task_t *task)
{
   free(task->state);
   task->state = NULL;
}

void *task_push_http_thumbnail(const char *url, const char *path,
      retro_task_callback_t cb,
      void *user_data)
{
   retro_task_t    *task = task_init();
   struct transfer *t    = (struct transfer*)calloc(1, sizeof(*t));
   (void)url;
   if (!task || !t)
   {
      free(task);
      free(t);
      return NULL;
   }
   t->borrowed_path = path;
   strlcpy(t->original_path, path, sizeof(t->original_path));
   t->cb           = cb;
   t->user_data    = user_data;
   t->due          = cpu_features_get_time_usec() + 15000;
   task->state     = t;
   task->handler   = transfer_handler;
   task->callback  = transfer_callback;
   task->cleanup   = transfer_cleanup;
   task->flags    |= RETRO_TASK_FLG_MUTE;
   retro_atomic_fetch_add_int(&transfers_pushed, 1);
   task_queue_push(task);
   return task;
}

/* ---- the rest of the frontend, stubbed ---- */

void RARCH_DBG(const char *fmt, ...) { (void)fmt; }
bool path_dir_is_away(const char *dir) { (void)dir; return false; }
void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }
const char *msg_hash_to_str(enum msg_hash_enums msg) { (void)msg; return ""; }
bool path_is_valid(const char *path)
{
   return string_is_equal(path, "Lane.lpl")
         || string_is_equal(path_basename(path), "Cached.png");
}
bool path_mkdir(const char *dir) { (void)dir; return true; }
static bool saw_last_entry;
void task_window_progress_cb(retro_task_t *task)
{
   if ((task_get_flags(task) & RETRO_TASK_FLG_FINISHED)
         && task_get_progress(task) == 100 && task->title
         && !strcmp(task->title, "Last"))
      saw_last_entry = true;
}

static retro_atomic_int_t playlists_freed;
playlist_parse_t *playlist_parse_begin(const playlist_config_t *config)
{ (void)config; return (playlist_parse_t*)malloc(1); }
int playlist_parse_step(playlist_parse_t *p,
      bool (*budget_cb)(void *userdata), void *userdata)
{ (void)p; (void)budget_cb; (void)userdata; return 1; }
playlist_t *playlist_parse_end(playlist_parse_t *p)
{ free(p); return (playlist_t*)malloc(1); }
void playlist_parse_abort(playlist_parse_t *p) { free(p); }
void playlist_free(playlist_t *playlist)
{ free(playlist); retro_atomic_fetch_add_int(&playlists_freed, 1); }
/* A lane sets these for a playlist of entries that take no transfer */
size_t stub_playlist_entries;
bool stub_thumbnails_resolve;
size_t playlist_size(playlist_t *playlist)
{ (void)playlist; return stub_playlist_entries; }

/* ---- counting the handler's passes ---- */

static retro_task_t      *watched;
static retro_atomic_int_t passes;

uint8_t __real_task_get_flags(retro_task_t *task);
uint8_t __wrap_task_get_flags(retro_task_t *task)
{
   if (task == watched)
      retro_atomic_fetch_add_int(&passes, 1);
   return __real_task_get_flags(task);
}

/* ---- driving it ---- */

static void parent_callback(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   pl_thumb_handle_t *handle = (pl_thumb_handle_t*)task->state;
   (void)task_data; (void)user_data; (void)err;
   if (retro_atomic_load_acquire_int(&transfer_callbacks) == 3)
      CHECK(handle->downloaded_types == pl_thumb_bit(1),
            "missing or failed file reported as downloaded");
   retro_atomic_store_release_int(&parent_retired_after,
         retro_atomic_load_acquire_int(&transfer_callbacks));
   retro_atomic_store_release_int(&parent_retired, 1);
}

static retro_task_t *push_entry(void)
{
   retro_task_t *task = pl_thumb_task_new("/tmp/pl_thumbnail_wait_test", "Lane.lpl", NULL);
   pl_thumb_handle_t *pl_thumb = (pl_thumb_handle_t*)task->state;
   gfx_thumbnail_path_data_t *pd = &pl_thumb->paths;

   strlcpy(pd->system,           "Lane System",  sizeof(pd->system));
   strlcpy(pd->content_img_full, "entry.png",    sizeof(pd->content_img_full));
   pl_thumb->type_idx            = 1;
   pl_thumb->name_flags          = PLAYLIST_THUMBNAIL_FLAG_FULL_NAME;
   pl_thumb->status              = PL_THUMB_ITERATE_TYPE;
   pl_thumb->ident               = task->ident;
   retro_atomic_int_init(&pl_thumb->http_done, 0);

   task->handler  = task_pl_entry_thumbnail_download_handler;
   task->callback = parent_callback;
   task->cleanup  = task_pl_thumb_free;
   task->flags   |= RETRO_TASK_FLG_MUTE;

   retro_atomic_store_release_int(&transfers_pushed, 0);
   retro_atomic_store_release_int(&transfer_callbacks, 0);
   retro_atomic_store_release_int(&parent_retired, 0);
   retro_atomic_store_release_int(&parent_retired_after, -1);
   retro_atomic_store_release_int(&passes, 0);
   watched = task;
   task_queue_push(task);
   return task;
}

static void pump_until_retired(void)
{
   retro_time_t start = cpu_features_get_time_usec();
   while (!retro_atomic_load_acquire_int(&parent_retired)
         && cpu_features_get_time_usec() - start < 5000000)
   {
      task_queue_check();
      retro_sleep(1);
   }
   /* the transfers retire too */
   task_queue_wait(NULL, NULL);
}

static void lane_waiting(void)
{
   unsigned had = failures;

   retro_atomic_store_release_int(&transfers_go, 1);
   push_entry();
   pump_until_retired();

   CHECK(retro_atomic_load_acquire_int(&parent_retired) == 1,
         "the entry task did not retire");
   CHECK(retro_atomic_load_acquire_int(&transfers_pushed) == 3,
         "%d transfers, wanted one per thumbnail type",
         retro_atomic_load_acquire_int(&transfers_pushed));
   /* Per type: the pass that pushes, the one the callback wakes, and a
    * watchdog or a wake that lands mid-pass now and then. */
   CHECK(retro_atomic_load_acquire_int(&passes) <= 15,
         "the handler ran %d times over three transfers",
         retro_atomic_load_acquire_int(&passes));
   if (failures == had)
      fprintf(stderr, "[pass] waiting: %d passes over %d transfers\n",
            retro_atomic_load_acquire_int(&passes),
            retro_atomic_load_acquire_int(&transfers_pushed));
}

static void lane_cancel(void)
{
   unsigned      had = failures;
   retro_task_t *task;
   retro_time_t  start;

   retro_atomic_store_release_int(&transfers_go, 0);
   task  = push_entry();
   start = cpu_features_get_time_usec();
   while (!retro_atomic_load_acquire_int(&transfers_pushed)
         && cpu_features_get_time_usec() - start < 2000000)
   {
      task_queue_check();
      retro_sleep(1);
   }
   CHECK(retro_atomic_load_acquire_int(&transfers_pushed) == 1,
         "no transfer started");

   task_queue_cancel_task(task);
   for (start = 0; start < 30; start++)
   {
      task_queue_check();
      retro_sleep(1);
   }
   CHECK(!retro_atomic_load_acquire_int(&parent_retired),
         "a cancelled task retired with its transfer still running");

   retro_atomic_store_release_int(&transfers_go, 1);
   pump_until_retired();

   CHECK(retro_atomic_load_acquire_int(&parent_retired) == 1,
         "the cancelled task did not retire");
   CHECK(retro_atomic_load_acquire_int(&parent_retired_after) >= 1,
         "the cancelled task retired before its transfer called back");
   if (failures == had)
      fprintf(stderr, "[pass] cancel: the task outlives its transfer's callback\n");
}

static bool download_finished(retro_task_t *task, void *user_data)
{
   (void)user_data;
   return task->handler == task_pl_thumbnail_download_handler
      && (task_get_flags(task) & RETRO_TASK_FLG_FINISHED);
}

static void lane_finished(void)
{
   unsigned           had = failures;
   playlist_config_t  config;
   task_finder_data_t find_data;
   retro_time_t       start;

   memset(&config, 0, sizeof(config));
   strlcpy(config.path, "Lane.lpl", sizeof(config.path));
   find_data.func     = download_finished;
   find_data.userdata = NULL;
   CHECK(task_push_pl_thumbnail_download("Lane System", &config,
         "/thumbs"), "the playlist download was not pushed");
   /* No task_queue_check(), so it finishes but is not retired */
   start = cpu_features_get_time_usec();
   while (!task_queue_find(&find_data)
         && cpu_features_get_time_usec() - start < 2000000)
      retro_sleep(1);
   CHECK(task_queue_find(&find_data), "the playlist download did not finish");
   /* Let the worker get past the rest of the handler */
   retro_sleep(20);
   CHECK(retro_atomic_load_acquire_int(&playlists_freed) == 1,
         "the finished download's playlist waits for its retirement");
   CHECK(!task_push_pl_thumbnail_download("Lane System", &config,
         "/thumbs"), "a second download of the playlist was pushed");
   task_queue_wait(NULL, NULL);
   CHECK(retro_atomic_load_acquire_int(&playlists_freed) == 1,
         "the playlist was freed %d times",
         retro_atomic_load_acquire_int(&playlists_freed));
   if (failures == had)
      fprintf(stderr, "[pass] finished: its playlist is freed, its handle "
            "outlives the handler\n");
}

static void finish_now(retro_task_t *task)
{
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void lane_finished_unthreaded(void)
{
   unsigned           had   = failures;
   retro_task_t      *ahead = task_init();
   playlist_config_t  config;

   CHECK(ahead, "no task to finish first");
   if (!ahead)
      return;
   memset(&config, 0, sizeof(config));
   strlcpy(config.path, "Lane.lpl", sizeof(config.path));
   retro_atomic_store_release_int(&playlists_freed, 0);
   task_queue_init(false, NULL);
   ahead->handler = finish_now;
   task_queue_push(ahead);
   CHECK(task_push_pl_thumbnail_download("Lane System", &config,
         "/thumbs"), "the playlist download was not pushed");
   /* Both finish; a budget of one retires only the task ahead */
   task_queue_set_budget(0, 1, 0);
   task_queue_check();
   CHECK(retro_atomic_load_acquire_int(&playlists_freed) == 1,
         "the finished download's playlist waits for its retirement");
   CHECK(!task_push_pl_thumbnail_download("Lane System", &config,
         "/thumbs"), "a second download of the playlist was pushed");
   task_queue_set_budget(0, 0, 0);
   task_queue_check();
   task_queue_deinit();
   CHECK(retro_atomic_load_acquire_int(&playlists_freed) == 1,
         "the playlist was freed %d times",
         retro_atomic_load_acquire_int(&playlists_freed));
   if (failures == had)
      fprintf(stderr, "[pass] finished, unthreaded: its playlist is freed, "
            "its handle outlives the handler\n");
}

static bool download_running(retro_task_t *task, void *data)
{
   (void)data;
   return task->handler == task_pl_thumbnail_download_handler;
}

/* Entries that take no transfer (here: no thumbnail path resolves) go
 * as many to a step as the window has room for, not a step a
 * thumbnail type each. */
static void lane_batched(void)
{
   unsigned           had    = failures;
   unsigned           ticks  = 0;
   task_finder_data_t find_data;
   playlist_config_t  config;

   memset(&config, 0, sizeof(config));
   strlcpy(config.path, "Lane.lpl", sizeof(config.path));
   stub_playlist_entries   = 1000;
   stub_thumbnails_resolve = true;
   retro_atomic_store_release_int(&transfers_pushed, 0);
   task_queue_init(false, NULL);
   CHECK(task_push_pl_thumbnail_download("Lane System", &config,
         "/thumbs"), "the batched download was not pushed");
   find_data.func     = download_running;
   find_data.userdata = NULL;
   /* A frame apart, as the main loop runs them.  The window grants 4 ms
    * of work per 16.7 ms of wall time.  Back to back, once a step had
    * spent it, each step to the end of the period took one entry, so a
    * TSan build or a busy host took 200 to 400 steps; a frame apart,
    * 1000 entries take one or two.  The 1000-step cap only stops a
    * task that never finishes. */
   while (task_queue_find(&find_data) && ticks < 1000)
   {
      task_queue_check();
      ticks++;
      retro_sleep(17);
   }
   task_queue_deinit();
   stub_playlist_entries   = 0;
   stub_thumbnails_resolve = false;
   CHECK(retro_atomic_load_acquire_int(&transfers_pushed) == 0,
         "%d transfers", retro_atomic_load_acquire_int(&transfers_pushed));
   CHECK(saw_last_entry, "broken final row lost the last valid title");
   /* One a step was 1 + 5 a entry */
   CHECK(ticks < 200, "1000 entries took %u steps", ticks);
   if (failures == had)
      fprintf(stderr, "[pass] batched: 1000 entries in %u steps\n", ticks);
}

extern char stub_entry_path[32];
extern bool stub_use_filename;

/* Inspect before the unthreaded queue runs its first pass. */
static bool entry_ready(retro_task_t *task, void *data)
{
   pl_thumb_handle_t *handle = (pl_thumb_handle_t*)task->state;
   bool muted = *(bool*)data;
   if (task->handler != task_pl_entry_thumbnail_download_handler
         || !!(task->flags & RETRO_TASK_FLG_MUTE) != muted)
      return false;
   CHECK(!strcmp(handle->dir_thumbnails, "/thumbs")
         && handle->preview_types == pl_thumb_bit(3)
         && handle->icon_types == pl_thumb_bit(2)
         && handle->allow_non_png && !handle->other_regions,
         "queued row lost its original thumbnail settings");
   CHECK(handle->name_flags == (handle->paths.playlist_use_filename
            ? PLAYLIST_THUMBNAIL_FLAG_FULL_NAME : PLAYLIST_THUMBNAIL_FLAG_STD_NAME),
         "wrong name for playlist match mode");
   return handle->status == PL_THUMB_ITERATE_TYPE
         && (muted ? !task->title
                   : task->title && !strcmp(task->title, "Entry"));
}

static bool classic_cover_ready(retro_task_t *task, void *data)
{
   pl_thumb_handle_t *h = (pl_thumb_handle_t*)task->state;
   (void)data;
   return task->handler == task_pl_entry_thumbnail_download_handler
         && h && h->cover && !h->grid && h->requested_types == pl_thumb_bit(2)
         && h->name_flags == PLAYLIST_THUMBNAIL_FLAG_STD_NAME;
}

static bool preview_ready(retro_task_t *task, void *data)
{
   pl_thumb_handle_t *h = (pl_thumb_handle_t*)task->state;
   return task->handler == task_pl_entry_thumbnail_download_handler
         && h && !h->cover && h->requested_types == *(unsigned*)data;
}

static void lane_entry_key(void)
{
   bool muted = true;
   task_finder_data_t query;
   settings_t *settings = config_get_ptr();
   playlist_t *playlist = playlist_parse_end(playlist_parse_begin(NULL));
   task_queue_init(false, NULL);
   stub_playlist_entries = 1;
   stub_thumbnails_resolve = true;
   settings->uints.gfx_thumbnails = 3;
   settings->uints.menu_icon_thumbnails = 2;
   settings->bools.playlist_allow_non_png = true;
   strlcpy(settings->paths.directory_thumbnails, "/thumbs",
         sizeof(settings->paths.directory_thumbnails));
   strlcpy(stub_entry_path, "A.lpl", sizeof(stub_entry_path));
   CHECK(task_push_pl_entry_thumbnail_download("Lane", playlist, 0, false, true),
         "first entry rejected");
   CHECK(!task_push_pl_entry_thumbnail_download("Lane", playlist, 0, false, true),
         "duplicate entry accepted");
   /* The queued key must survive changes to the caller's path. */
   stub_entry_path[0] = 'B';
   stub_use_filename = true;
   CHECK(task_push_pl_entry_thumbnail_download("Lane", playlist, 0, false, true),
         "same index in another playlist rejected");
   stub_entry_path[0] = 'C';
   stub_use_filename = true;
   pl_thumb_resume = cpu_features_get_time_usec() + PL_THUMB_PAUSE_US;
   CHECK(!task_push_pl_entry_thumbnail_download("Lane", playlist, 0, false, true),
         "automatic download ignored backoff");
   CHECK(task_push_pl_entry_thumbnail_download("Lane", playlist, 0, true, false),
         "manual download blocked by backoff");
   settings->paths.directory_thumbnails[0] = '\0';
   settings->uints.gfx_thumbnails = 0;
   settings->uints.menu_icon_thumbnails = 0;
   settings->bools.playlist_allow_non_png = false;
   settings->bools.playlist_thumbnail_other_regions = true;
   query.func     = entry_ready;
   query.userdata = &muted;
   CHECK(task_queue_find(&query), "muted entry not ready without a title");
   muted = false;
   CHECK(task_queue_find(&query), "manual entry missing initial content label");
   pl_thumb_resume = 0;
   stub_entry_path[0] = '\0';
   stub_playlist_entries = 998;
   strlcpy(settings->paths.directory_thumbnails, "/thumbs",
         sizeof(settings->paths.directory_thumbnails));
   CHECK(task_try_grid_thumbnail_download(playlist, 997),
         "grid rejected a view without a playlist path");
   CHECK(!task_try_grid_thumbnail_download(playlist, 0),
         "grid allowed a backlog while a cover was pending");
   CHECK(!task_try_cover_thumbnail_download("Lane", playlist, 997, 2),
         "classic list bypassed a pending grid cover");
   task_queue_reset();
   task_queue_check();
   strlcpy(stub_entry_path, "Lane.lpl", sizeof(stub_entry_path));
   settings->uints.gfx_thumbnails = 2;
   settings->uints.menu_left_thumbnails = 1;
   CHECK(task_try_cover_thumbnail_download("Lane", playlist, 997, 2),
         "classic cover rejected");
   query.func = classic_cover_ready;
   CHECK(task_queue_find(&query), "classic cover requested unused artwork");
   CHECK(task_visible_thumbnail_pending(), "preview missed a pending classic cover");
   task_queue_reset();
   task_queue_check();
   CHECK(!task_visible_thumbnail_pending(), "cancelled cover blocked previews");
   {
      unsigned mask = pl_thumb_bit(1);
      query.func = preview_ready;
      query.userdata = &mask;
      CHECK(!task_push_missing_previews("Lane", playlist, 0, 0, 0),
            "local previews triggered a transfer");
      CHECK(task_push_missing_previews("Lane", playlist, 0, 0, 1)
            && task_queue_find(&query), "left miss requested local right artwork");
      CHECK(!task_try_grid_thumbnail_download(playlist, 997)
            && !task_try_cover_thumbnail_download("Lane", playlist, 997, 2),
            "cover list bypassed a pending preview");
      task_queue_reset();
      task_queue_check();
      mask |= pl_thumb_bit(2);
      CHECK(task_push_missing_previews("Lane", playlist, 1, 2, 1)
            && task_queue_find(&query), "two misses did not share one task");
   }
   settings->uints.gfx_thumbnails = settings->uints.menu_left_thumbnails = 0;
   stub_entry_path[0] = 0;
   settings->paths.directory_thumbnails[0] = '\0';
   stub_playlist_entries = 1;
   playlist_free(playlist);
   task_queue_reset();
   task_queue_check();
   task_queue_deinit();
}

static void lane_colliding_misses(void)
{
   static pl_thumb_handle_t h;
   unsigned i;
   retro_time_t now = cpu_features_get_time_usec();
   h.requested_types = pl_thumb_bit(3);
   h.http_type = 3;
   strlcpy(h.paths.system, "Grid", sizeof(h.paths.system));
   for (i = 0; i <= PL_THUMB_MISS_WAYS; i++)
   {
      h.miss_keys[2] = 17 + i * PL_THUMB_MISS_SLOTS;
      pl_thumb_result(&h, 404, now + i);
   }
   CHECK(pl_thumb_find_miss(17) == PL_THUMB_MISS_SLOTS,
         "full bucket did not replace its oldest miss");
   for (i = 1; i <= PL_THUMB_MISS_WAYS; i++)
   {
      h.miss_keys[2] = 17 + i * PL_THUMB_MISS_SLOTS;
      CHECK(pl_thumb_find_miss(h.miss_keys[2]) < PL_THUMB_MISS_SLOTS,
            "colliding cover would be requested again");
      pl_thumb_result(&h, 200, now + PL_THUMB_MISS_WAYS);
   }
}

static void lane_transport(void)
{
   retro_time_t now = cpu_features_get_time_usec();
   unsigned i;
   static const unsigned delays[] = {5, 10, 20, 40, 60, 60};
   pl_thumb_transport_result(200, now);
   pl_thumb_transport_result(0, now);
   pl_thumb_transport_result(-1, now);
   CHECK(!pl_thumb_backoff(now), "isolated network failures paused previews");
   for (i = 0; i < sizeof(delays) / sizeof(delays[0]); i++)
   {
      pl_thumb_transport_result(-1, now);
      CHECK(retro_atomic_load_acquire_int(&pl_thumb_paused),
            "queued workers did not see network pause");
      now += delays[i] * 1000000;
      CHECK(pl_thumb_backoff(now - 1) && !pl_thumb_backoff(now),
            "wrong network retry interval");
   }
   pl_thumb_transport_result(404, now);
   pl_thumb_transport_result(-1, now);
   CHECK(!pl_thumb_backoff(now), "valid HTTP response did not reset network failures");
   pl_thumb_transport_result(429, now);
   CHECK(pl_thumb_backoff(now + 59999999) && !pl_thumb_backoff(now + 60000000),
         "rate limit did not pause automatic downloads");
   now += 60000000;
   for (i = 0; i < PL_THUMB_MAX_WRITE_FAILURES; i++)
      pl_thumb_write_failed(now);
   pl_thumb_transport_result(429, now);
   CHECK(pl_thumb_backoff(now + PL_THUMB_PAUSE_US - 1)
         && !pl_thumb_backoff(now + PL_THUMB_PAUSE_US),
         "rate limit shortened a disk error pause");
}

static void lane_automatic(void)
{
   static pl_thumb_handle_t handle;
   settings_t *settings = config_get_ptr();
   unsigned i;
   retro_time_t now = cpu_features_get_time_usec();
   settings->uints.gfx_thumbnails = 3;
   settings->uints.menu_icon_thumbnails = 2;
   pl_thumb_capture_types(&handle, settings);
   CHECK(handle.preview_types == (1u << 3),
         "unused title and screenshot slots requested");
   handle.paths.playlist_left_mode = PLAYLIST_THUMBNAIL_MODE_SCREENSHOTS;
   handle.paths.playlist_right_mode = PLAYLIST_THUMBNAIL_MODE_OFF;
   pl_thumb_capture_types(&handle, settings);
   CHECK(handle.preview_types == (1u << 1) && handle.icon_types == (1u << 2),
         "playlist overrides or icon slot ignored");
   CHECK(pl_thumb_remote("remote-56dd9ba6", "au30sec.mp4")
         && pl_thumb_remote("history", "HTTPS://example.org/a.mp4")
         && !pl_thumb_remote("remote-games", "games/a.rom"),
         "wrong remote classification");

   handle.name_flags = PLAYLIST_THUMBNAIL_FLAG_STD_NAME;
   handle.http_type = 1;
   handle.requested_types = (1u << 1) | (1u << 3);
   strlcpy(handle.paths.system, "A", sizeof(handle.paths.system));
   strlcpy(handle.paths.content_img, "Cached.png", sizeof(handle.paths.content_img));
   CHECK(pl_thumb_uncached(&handle, now) == handle.requested_types,
         "unexpected initial miss");
   pl_thumb_result(&handle, 404, now);
#ifdef RETRO_ATOMIC_HAS_64
   /* Another row finished after this one was queued. A local hit in
    * the stub lets us detect even a redundant filesystem probe. */
   handle.dir_thumbnails = "/thumbs";
   handle.type_idx = 1;
   download_pl_thumbnail(&handle);
   CHECK(!*handle.paths.icon_path, "queued duplicate probed a known miss");
#endif
   CHECK(pl_thumb_uncached(&handle, now) == (1u << 3), "404 affected another type");
   handle.paths.system[0] = 'B';
   CHECK(pl_thumb_uncached(&handle, now) == handle.requested_types,
         "same filename on another system suppressed");
   handle.paths.system[0] = 'A';
   CHECK(pl_thumb_uncached(&handle, now + PL_THUMB_DAY_US) == handle.requested_types,
         "cached miss did not expire");
   pl_thumb_result(&handle, 404, now);
   handle.requested_types = 0;
   pl_thumb_result(&handle, 200, now);
   handle.requested_types = (1u << 1) | (1u << 3);
   CHECK(pl_thumb_uncached(&handle, now) == handle.requested_types,
         "success did not invalidate a miss");
   for (i = 0; i < 14; i++)
   {
      handle.paths.system[0] = (i & 1) ? 'A' : 'B';
      pl_thumb_uncached(&handle, now);
      pl_thumb_result(&handle, 404, now);
   }
   CHECK(!pl_thumb_backoff(now), "missing art paused unrelated playlists");
   pl_thumb_result(&handle, 200, now);
   for (i = 0; i < 12; i++)
      pl_thumb_result(&handle, 503, now);
   CHECK(!pl_thumb_backoff(now), "one system paused all downloads");
   handle.paths.system[0] = 'C';
   pl_thumb_uncached(&handle, now);
   pl_thumb_result(&handle, 503, now);
   CHECK(pl_thumb_backoff(now), "repeated errors did not pause downloads");
   CHECK(pl_thumb_uncached(&handle, now) == handle.requested_types,
         "temporary error cached as a miss");
   CHECK(!pl_thumb_backoff(now + PL_THUMB_PAUSE_US), "backoff did not expire");
}

static void lane_url(void)
{
   static const char expected[] = FILE_PATH_CORE_THUMBNAILS_URL
         "/Nintendo%20-%20Wii%20U/Named_Boxarts/Game%20(USA)%20(En,Fr)%23%3F%25.png";
   static pl_thumb_handle_t handle;
   char url[sizeof(expected)];
   handle.dir_thumbnails = "/thumbs";
   handle.type_idx = 3;
   handle.name_flags = PLAYLIST_THUMBNAIL_FLAG_STD_NAME;
   strlcpy(handle.paths.system, "Lane", sizeof(handle.paths.system));
   strlcpy(handle.paths.content_img, "Cached.png", sizeof(handle.paths.content_img));
   url[0] = '!';
   CHECK(!pl_thumb_prepare_download(&handle, url, sizeof(url))
         && handle.existing_types == pl_thumb_bit(3) && url[0] == '!',
         "local hit should skip URL construction");
   strlcpy(handle.paths.system, "favorites", sizeof(handle.paths.system));
   strlcpy(handle.paths.content_img, "Game (USA) (En,Fr)#?%.png",
         sizeof(handle.paths.content_img));
   CHECK(pl_thumb_prepare_download(&handle, handle.paths.right_path,
            sizeof(handle.paths.right_path))
         && !strcmp(handle.paths.right_path, expected)
         && !strcmp(path_basename(handle.paths.icon_path), handle.paths.content_img)
         && !strcmp(pl_thumb_system_name(&handle.paths), "Nintendo - Wii U"),
         "favorites directory, URL and output path must coexist");
   CHECK(pl_thumb_url(url, sizeof(url), "Nintendo - Wii U", "Named_Boxarts",
            "Game (USA) (En,Fr)#?%.png") && !strcmp(url, expected),
         "wrong release name or unescaped URL delimiters");
   CHECK(!pl_thumb_url(url, sizeof(url) - 1, "Nintendo - Wii U", "Named_Boxarts",
            "Game (USA) (En,Fr)#?%.png"), "truncated URL accepted");
}

/* A full disk: a pass gives up after a few images that could not be
 * written, not after the last of thousands, and so do the automatic
 * downloads, for a while */
static void lane_disk_full(void)
{
   unsigned had              = failures;
   retro_task_t *task        = task_init();
   pl_thumb_handle_t *handle = (pl_thumb_handle_t*)calloc(1, sizeof(*handle));
   retro_time_t now          = cpu_features_get_time_usec();
   size_t last_entry         = SIZE_MAX;
   unsigned i;
   nbio_budget_t b;
   http_transfer_data_t response;
   memset(&response, 0, sizeof(response));
   response.status    = 200;
   retro_atomic_int_init(&handle->http_done, 0);
   for (i = 0; i < PL_THUMB_MAX_WRITE_FAILURES; i++)
      cb_http_task_download_pl_thumbnail(NULL, &response, handle,
            (i & 1) ? TASK_HTTP_ERR_WRITE : TASK_HTTP_ERR_TEMP);
   CHECK(handle->write_failures == PL_THUMB_MAX_WRITE_FAILURES,
         "%u failed writes counted", handle->write_failures);
   /* One that was cut off says nothing about the disk */
   cb_http_task_download_pl_thumbnail(NULL, &response, handle, "cut off");
   CHECK(handle->write_failures == PL_THUMB_MAX_WRITE_FAILURES,
         "another error counted");
   handle->status     = PL_THUMB_ITERATE_TYPE;
   handle->type_idx   = 1;
   task_nbio_slice_open(&b);
   CHECK(pl_thumb_step(task, handle, &b, &last_entry) == PL_THUMB_STEP_DONE,
         "the pass went on with the disk full");
   task_nbio_slice_close(&b);
   CHECK(task->error && !strcmp(task->error, TASK_HTTP_ERR_WRITE),
         "the pass did not say why it stopped");
   cb_http_task_download_pl_thumbnail(NULL, &response, handle, NULL);
   CHECK(!handle->write_failures, "a written image does not count anew");

   pl_thumb_resume = 0;
   pl_thumb_unwritten = 0;
   for (i = 1; i < PL_THUMB_MAX_WRITE_FAILURES; i++)
      pl_thumb_write_failed(now);
   CHECK(!pl_thumb_backoff(now), "automatic downloads paused too soon");
   pl_thumb_write_failed(now);
   CHECK(pl_thumb_backoff(now), "automatic downloads went on");
   CHECK(!pl_thumb_backoff(now + PL_THUMB_PAUSE_US), "and never came back");
   free(task->error);
   free(task);
   free(handle);
   if (failures == had)
      fprintf(stderr, "[pass] a full disk ends the pass\n");
}

int main(void)
{
   lane_url();
   task_queue_init(true, NULL);
   lane_waiting();
   lane_cancel();
   lane_finished();
   task_queue_deinit();
   lane_finished_unthreaded();
   lane_batched();
   lane_entry_key();
   lane_colliding_misses();
   lane_automatic();
   lane_transport();
   lane_disk_full();

   if (failures)
   {
      fprintf(stderr, "%u failure(s)\n", failures);
      return 1;
   }
   fprintf(stderr, "all lanes passed\n");
   return 0;
}
