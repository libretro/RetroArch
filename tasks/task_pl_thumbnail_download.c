/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2014-2017 - Jean-André Santoni
 *  Copyright (C) 2016-2019 - Brad Parker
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

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include <string/stdstring.h>
#include <stddef.h>
#include <file/file_path.h>
#include <net/net_http.h>
#include <features/features_cpu.h>

#include "tasks_internal.h"
#include "task_file_transfer.h"
#ifndef __EMSCRIPTEN__
#include "task_http_thumbnail.h"
#endif

#include "../configuration.h"
#include "../file_path_special.h"
#include "../playlist.h"
#include "../verbosity.h"

#ifdef RARCH_INTERNAL
#include "../gfx/gfx_thumbnail.h"
#ifdef HAVE_MENU
#include "../gfx/gfx_thumbnail_results.h"
#include "../menu/menu_cbs.h"
#include "../menu/menu_driver.h"
#else
#include <queues/message_queue.h>
#endif
#endif

enum pl_thumb_status
{
   PL_THUMB_BEGIN = 0,
   PL_THUMB_PARSE,
   PL_THUMB_ITERATE_ENTRY,
   PL_THUMB_ITERATE_TYPE,
   PL_THUMB_END
};

enum pl_thumb_flags
{
   PL_THUMB_FLAG_OVERWRITE = (1 << 0)
};

/* Watchdog for a pass waiting on its transfer: the transfer's callback
 * wakes the task, and the transfer ends itself when its peer stalls. */
#define PL_THUMB_HTTP_PARK_USEC 1000000
#define PL_THUMB_URL_SIZE 2048

/* Images in a row that could not be written before a pass gives up: the
 * disk is full. More than the nine requests of one entry, whose name
 * alone may be what cannot be written. */
#define PL_THUMB_MAX_WRITE_FAILURES 10

typedef struct pl_thumb_handle
{
   char *system;
   char *dir_thumbnails;
   playlist_t *playlist;
   /* The playlist read in flight, a share of the window a step */
   playlist_parse_t *pl_thumb_parse;
   retro_task_t *http_task;
   const char *playlist_path;
   /* Resolve the menu settings once, before queueing the row. */
   unsigned preview_types;
   unsigned icon_types;
   bool allow_non_png;
   bool other_regions;

   size_t list_size;
   size_t list_index;
   unsigned type_idx;
   uint64_t miss_keys[3]; /* Automatic requests, indexed by type - 1 */
   unsigned requested_types; /* zero for explicit downloads */
   unsigned http_type;
   unsigned downloaded_types;
   bool grid;
   bool cover;
   bool preview;
   unsigned existing_types;
   unsigned write_failures; /* as http_done, before which it is set */

   /* Set by the transfer's callback on the main thread, read by the
    * handler on the worker. */
   retro_atomic_int_t http_done;
   /* The task's ident, for the callback's wake. */
   uint32_t ident;

   enum pl_thumb_status status;
   enum playlist_thumbnail_name_flags name_flags;

   uint8_t flags;
   /* No menu lookup runs on this private copy. The transfer borrows
    * icon_path until its callback returns. The other two output paths
    * hold the URL and the history/favorites directory. */
   gfx_thumbnail_path_data_t paths;
} pl_thumb_handle_t;

/* Only the whole-playlist task parses a playlist. */
typedef struct pl_thumb_batch
{
   pl_thumb_handle_t handle;
   playlist_config_t config;
} pl_thumb_batch_t;

typedef struct pl_entry_id
{
   const char *playlist_path;
   size_t idx;
} pl_entry_id_t;

/*********************/
/* Utility Functions */
/*********************/

/* TODO/FIXME - Disable fetching of Named_Logos so far */

/* Fetches the thumbnail subdirectory (Named_Snaps,
 * Named_Titles, Named_Boxarts, Named_Logos) corresponding to the
 * specified 'type index' (1, 2, 3, 4).
 * Returns true if 'type index' is valid */
static bool gfx_thumbnail_get_sub_directory(
      unsigned type_idx, const char **sub_directory)
{
   if (!sub_directory)
      return false;

   switch (type_idx)
   {
      case 1:
         *sub_directory = "Named_Snaps";
         return true;
      case 2:
         *sub_directory = "Named_Titles";
         return true;
      case 3:
         *sub_directory = "Named_Boxarts";
         return true;
      case 0:
      default:
         break;
   }

   return false;
}

/* Fetches current database name.
 * Returns true if database name is valid. */
static void gfx_thumbnail_get_db_name(
      gfx_thumbnail_path_data_t *path_data, const char **db_name)
{
   if (*path_data->content_db_name)
      *db_name = path_data->content_db_name;
}

/* Fetches current thumbnail image name according to name flag
 * (name is the same for all thumbnail types).
 * Returns true if image name is valid. */
static bool gfx_thumbnail_get_img_name(
      gfx_thumbnail_path_data_t *path_data, const char **img_name,
      enum playlist_thumbnail_name_flags name_flags)
{
   if (!path_data || !img_name || name_flags == PLAYLIST_THUMBNAIL_FLAG_NONE)
      return false;

   if (name_flags & PLAYLIST_THUMBNAIL_FLAG_SHORT_NAME)
   {
      if (!*path_data->content_img_short)
         return false;
      *img_name = path_data->content_img_short;
   }
   else if (name_flags & PLAYLIST_THUMBNAIL_FLAG_STD_NAME)
   {
      if (!*path_data->content_img)
         return false;
      *img_name = path_data->content_img;
   }
   else if (name_flags & PLAYLIST_THUMBNAIL_FLAG_FULL_NAME)
   {
      if (!*path_data->content_img_full)
         return false;
      *img_name = path_data->content_img_full;
   }
   else
      return false;

   return true;
}


/* The thumbnails/<system> folder the menu looks in */
static const char *pl_thumb_system_name(
      gfx_thumbnail_path_data_t *path_data)
{
   const char *db_name = NULL;
   const char *system  = path_data->system;

   gfx_thumbnail_get_db_name(path_data, &db_name);
   if (db_name && *db_name)
      return db_name;
   if (!system || !*system)
      return NULL;
   /* If this is a content history or favorites playlist
    * then the current 'path_data->system' string is
    * meaningless. In this case, we fall back to the
    * content directory name */
   if (   !strcmp(system, "history")
       || !strcmp(system, "favorites"))
   {
      if (!gfx_thumbnail_get_content_dir(path_data, path_data->left_path,
               sizeof(path_data->left_path)))
         return NULL;
      return path_data->left_path;
   }
   return system;
}

/* Only the main thread changes the miss cache or checks expiry.
 * Where 64-bit atomics are available a queued worker can also see
 * a miss reported after its row was queued, without reading the time. */
#define PL_THUMB_MISS_SLOTS 2048
#define PL_THUMB_MISS_WAYS 4
#define PL_THUMB_DAY_US (INT64_C(86400) * 1000000)
#define PL_THUMB_PAUSE_US (300 * 1000000)
static struct
{
#ifdef RETRO_ATOMIC_HAS_64
   /* Android x86 gives int64_t only four-byte alignment. Align the
    * member so every slot satisfies the 64-bit atomic operations. */
#if defined(__GNUC__) || defined(__clang__)
   __attribute__((aligned(8)))
#endif
   retro_atomic_64_t key;
#else
   uint64_t key;
#endif
   retro_time_t until;
} pl_thumb_misses[PL_THUMB_MISS_SLOTS];

static uint64_t pl_thumb_miss_key(unsigned slot)
{
#ifdef RETRO_ATOMIC_HAS_64
   return (uint64_t)retro_atomic_load_relaxed_64(&pl_thumb_misses[slot].key);
#else
   return pl_thumb_misses[slot].key;
#endif
}

/* Keep colliding names together rather than evicting the previous 404.
 * Workers read only atomic keys. Only the main thread chooses a victim. */
static unsigned pl_thumb_miss_bucket(uint64_t key)
{
   return (unsigned)(key % (PL_THUMB_MISS_SLOTS / PL_THUMB_MISS_WAYS))
         * PL_THUMB_MISS_WAYS;
}

static unsigned pl_thumb_find_miss(uint64_t key)
{
   unsigned first = pl_thumb_miss_bucket(key);
   unsigned i;
   for (i = first; i < first + PL_THUMB_MISS_WAYS; i++)
      if (pl_thumb_miss_key(i) == key)
         return i;
   return PL_THUMB_MISS_SLOTS;
}

static unsigned pl_thumb_miss_victim(uint64_t key)
{
   unsigned first = pl_thumb_miss_bucket(key);
   unsigned i, oldest = first;
   for (i = first; i < first + PL_THUMB_MISS_WAYS; i++)
   {
      if (!pl_thumb_miss_key(i))
         return i;
      if (pl_thumb_misses[i].until < pl_thumb_misses[oldest].until)
         oldest = i;
   }
   return oldest;
}

static void pl_thumb_set_miss(unsigned slot, uint64_t key)
{
#ifdef RETRO_ATOMIC_HAS_64
   retro_atomic_store_relaxed_64(&pl_thumb_misses[slot].key, (int64_t)key);
#else
   pl_thumb_misses[slot].key = key;
#endif
}

static retro_atomic_int_t pl_thumb_paused = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_time_t pl_thumb_resume, pl_thumb_report;
static unsigned pl_thumb_missing, pl_thumb_failures, pl_thumb_unwritten;
static uint64_t pl_thumb_first_system;

static uint64_t pl_thumb_hash(uint64_t hash, const char *s)
{
   while (*s)
      hash = (hash ^ (unsigned char)*s++) * UINT64_C(1099511628211);
   return hash;
}

static bool pl_thumb_backoff(retro_time_t now)
{
   if (pl_thumb_resume && now >= pl_thumb_resume)
   {
      pl_thumb_resume = 0;
      retro_atomic_store_release_int(&pl_thumb_paused, 0);
   }
   return pl_thumb_resume != 0;
}

static bool pl_thumb_remote(const char *system, const char *path)
{
   return string_starts_with_case_insensitive(path, "http://")
       || string_starts_with_case_insensitive(path, "https://")
       || (system && !strncmp(system, "remote-", 7)
           && strlen(system + 7) == 8
           && strspn(system + 7, "0123456789abcdefABCDEF") == 8);
}

static unsigned pl_thumb_bit(unsigned type)
{
   return type >= 1 && type <= 3 ? 1u << type : 0;
}

static void pl_thumb_capture_types(pl_thumb_handle_t *handle,
      const settings_t *settings)
{
   const gfx_thumbnail_path_data_t *pd = &handle->paths;
   handle->preview_types = pl_thumb_bit(gfx_thumbnail_resolve_type(
         pd->playlist_right_mode, settings->uints.gfx_thumbnails))
      | pl_thumb_bit(gfx_thumbnail_resolve_type(
         pd->playlist_left_mode, settings->uints.menu_left_thumbnails));
   handle->icon_types = pl_thumb_bit(gfx_thumbnail_resolve_type(
         pd->playlist_icon_mode, settings->uints.menu_icon_thumbnails));
   handle->allow_non_png = settings->bools.playlist_allow_non_png;
   handle->other_regions = settings->bools.playlist_thumbnail_other_regions;
}

static uint64_t pl_thumb_key(pl_thumb_handle_t *handle, uint64_t system,
      unsigned type)
{
   const char *name = NULL;
   if (!gfx_thumbnail_get_img_name(&handle->paths,
            &name, handle->name_flags))
      return 0;
   return pl_thumb_hash((system ^ type) * UINT64_C(1099511628211), name);
}

static unsigned pl_thumb_uncached(pl_thumb_handle_t *handle,
      retro_time_t now)
{
   const char *resolved = pl_thumb_system_name(&handle->paths);
   unsigned mask = handle->requested_types;
   if (resolved)
   {
      uint64_t system = pl_thumb_hash(UINT64_C(14695981039346656037), resolved);
      unsigned type;
      for (type = 1; type <= 3; type++)
      {
         uint64_t key;
         unsigned slot;
         if (!(mask & pl_thumb_bit(type)))
            continue;
         key = pl_thumb_key(handle, system, type);
         handle->miss_keys[type - 1] = key;
         slot = pl_thumb_find_miss(key);
         if (key && slot < PL_THUMB_MISS_SLOTS)
         {
            if (now < pl_thumb_misses[slot].until)
               mask &= ~pl_thumb_bit(type);
            else
               pl_thumb_set_miss(slot, 0);
         }
      }
   }
   return mask;
}

/* Shared by automatic previews and covers across playlists. Only the
 * main thread updates deadlines. Workers observe the existing pause flag. */
static void pl_thumb_transport_result(int status, retro_time_t now)
{
   static unsigned failures;
   unsigned seconds;
   if (status > 0)
   {
      failures = 0;
      if (status != 429)
         return;
      seconds = 60;
   }
   else
   {
      /* Ignore transfers already in flight when the pause started. */
      if (pl_thumb_backoff(now))
         return;
      if (failures < 7)
         failures++;
      if (failures < 3)
         return;
      seconds = failures == 7 ? 60 : 5u << (failures - 3);
   }
   /* Never shorten an existing disk or server error pause. */
   if (pl_thumb_resume < now + seconds * 1000000)
   {
      pl_thumb_resume = now + seconds * 1000000;
      retro_atomic_store_release_int(&pl_thumb_paused, 1);
      RARCH_LOG("[Thumbnail] Automatic downloads paused for %u seconds (%s).\n",
            seconds, status == 429 ? "rate limited" : "no response");
   }
}

static void pl_thumb_result(pl_thumb_handle_t *handle, int status,
      retro_time_t now)
{
   const char *name = pl_thumb_system_name(&handle->paths);
   uint64_t system, key;
   unsigned slot;
   bool pause = false;
   if (!name)
      return;
   system = pl_thumb_hash(UINT64_C(14695981039346656037), name);
   key = handle->requested_types && pl_thumb_bit(handle->http_type)
         ? handle->miss_keys[handle->http_type - 1]
         : pl_thumb_key(handle, system, handle->http_type);
   slot = pl_thumb_find_miss(key);
   if (status == 200)
   {
      if (key && slot < PL_THUMB_MISS_SLOTS)
         pl_thumb_set_miss(slot, 0);
      pl_thumb_failures  = 0;
      pl_thumb_unwritten = 0;
   }
   else if (handle->requested_types && status >= 400)
   {
      if (status == 404)
      {
         if (slot == PL_THUMB_MISS_SLOTS)
            slot = pl_thumb_miss_victim(key);
         pl_thumb_set_miss(slot, key);
         pl_thumb_misses[slot].until = now + PL_THUMB_DAY_US;
         pl_thumb_missing++;
         if (!pl_thumb_report)
            pl_thumb_report = now + 60000000;
      }
      /* A missing image says nothing about service availability. */
      else if (!pl_thumb_backoff(now))
      {
         if (!pl_thumb_failures)
            pl_thumb_first_system = system;
         if (system != pl_thumb_first_system)
            pl_thumb_first_system = 0;
         if (++pl_thumb_failures >= 12 && !pl_thumb_first_system)
         {
            pl_thumb_failures = 0;
            pl_thumb_resume = now + PL_THUMB_PAUSE_US;
            retro_atomic_store_release_int(&pl_thumb_paused, 1);
            pause = true;
         }
      }
   }
   if (pl_thumb_missing && (pause || now >= pl_thumb_report))
   {
      RARCH_LOG("[Thumbnail] %u automatic requests returned HTTP 404.\n",
            pl_thumb_missing);
      pl_thumb_missing = 0;
      pl_thumb_report = 0;
   }
   if (pause)
      RARCH_LOG("[Thumbnail] Automatic downloads paused for 5 minutes after repeated HTTP errors across systems.\n");
}

/* An automatic request that was sent for nothing: with the disk full,
 * so would be those of every other entry looked at. */
static void pl_thumb_write_failed(retro_time_t now)
{
   if (pl_thumb_backoff(now)
         || ++pl_thumb_unwritten < PL_THUMB_MAX_WRITE_FAILURES)
      return;
   pl_thumb_unwritten = 0;
   pl_thumb_resume    = now + PL_THUMB_PAUSE_US;
   retro_atomic_store_release_int(&pl_thumb_paused, 1);
   RARCH_LOG("[Thumbnail] Automatic downloads paused for 5 minutes: they cannot be written.\n");
}

/* These are path components, not a query. Keep the punctuation used
 * in release names literal, and escape fragment and query delimiters. */
static bool pl_thumb_url(char *url, size_t len, const char *system,
      const char *folder, const char *image)
{
   static const char hex[] = "0123456789ABCDEF";
   static const char base[] = FILE_PATH_CORE_THUMBNAILS_URL;
   const char *parts[3];
   size_t pos = sizeof(base) - 1;
   unsigned i;
   parts[0] = system;
   parts[1] = folder;
   parts[2] = image;
   if (len <= pos)
      return false;
   memcpy(url, base, pos);
   for (i = 0; i < 3; i++)
   {
      const unsigned char *p = (const unsigned char*)parts[i];
      if (len - pos <= 1)
         return false;
      url[pos++] = '/';
      while (*p)
      {
         unsigned char c = *p++;
         if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
               || (c >= '0' && c <= '9') || c == '-' || c == '_'
               || c == '.' || c == '~' || c == '(' || c == ')' || c == ',')
         {
            if (len - pos <= 1)
               return false;
            url[pos++] = c;
         }
         else
         {
            if (len - pos <= 3)
               return false;
            url[pos++] = '%';
            url[pos++] = hex[c >> 4];
            url[pos++] = hex[c & 15];
         }
      }
   }
   url[pos] = '\0';
   return true;
}

static bool pl_thumb_prepare_download(pl_thumb_handle_t *pl_thumb,
      char *url, size_t len)
{
   char *path = pl_thumb->paths.icon_path;
   size_t capacity = sizeof(pl_thumb->paths.icon_path);
   const char *img_name    = NULL;
   const char *sub_dir     = NULL;
   const char *system_name = NULL;

   if (!pl_thumb->dir_thumbnails || !*pl_thumb->dir_thumbnails)
      return false;

   /* Extract required strings */
   if (!gfx_thumbnail_get_img_name(&pl_thumb->paths, &img_name, pl_thumb->name_flags))
      return false;
   if (!gfx_thumbnail_get_sub_directory(pl_thumb->type_idx, &sub_dir))
      return false;
   if (!(system_name = pl_thumb_system_name(&pl_thumb->paths)))
      return false;

   if (fill_pathname_join_special_ext(path, pl_thumb->dir_thumbnails,
            system_name, sub_dir, "", capacity) >= capacity - 1
         || fill_pathname_join(path, path, img_name, capacity) >= capacity)
      return false;

   if (!(pl_thumb->flags & PL_THUMB_FLAG_OVERWRITE) && path_is_valid(path))
   {
      pl_thumb->existing_types |= pl_thumb_bit(pl_thumb->type_idx);
      return false;
   }

   return pl_thumb_url(url, len, system_name, sub_dir, img_name);
}

/* Thumbnail download http task callback function
 * > Writes thumbnail file to disk */
void cb_http_task_download_pl_thumbnail(
      retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   http_transfer_data_t *data  = (http_transfer_data_t*)task_data;
   pl_thumb_handle_t *pl_thumb = (pl_thumb_handle_t*)user_data;
   uint32_t ident;
   retro_time_t now;
   bool write_error;

   if (!pl_thumb)
      return;
   now = cpu_features_get_time_usec();

   /* data->data is NULL by design: the body was streamed to the file
    * as it arrived, and task_push_http_download_file() replaces it only
    * when the transfer finished cleanly, so there is nothing to write
    * here.  A transfer that got its 200 can still fail to put the file
    * in place, which only @err reports. */
   if (!(err && *err))
   {
      if (!data)
         err = "No response.";
      else if (data->status != 200)
         err = "File not found.";
   }

   write_error = err && (string_is_equal(err, TASK_HTTP_ERR_WRITE)
         || string_is_equal(err, TASK_HTTP_ERR_TEMP));
   if (!err || !*err)
      pl_thumb->write_failures = 0;
   else if (write_error)
   {
      pl_thumb->write_failures++;
      if (pl_thumb->requested_types)
         pl_thumb_write_failed(now);
   }

   if (pl_thumb->requested_types && pl_thumb->http_type && !write_error
         && (!task || !(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)))
      pl_thumb_transport_result(data ? data->status : 0, now);

   /* Logged from the handle's path while the task still waits on this
    * callback, so the path is still this transfer's */
   /* The file sink commits before reporting success. Remember exactly
    * which artwork changed instead of probing both slots before and
    * after every entry, including failed transfers. */
   if (!err || !*err)
      pl_thumb->downloaded_types |= pl_thumb_bit(pl_thumb->http_type);
   if (data && pl_thumb->http_type && (data->status != 200 || !err || !*err))
      pl_thumb_result(pl_thumb, data->status, now);
   if (pl_thumb->requested_types && data && data->status == 404)
      RARCH_DBG("[Thumbnail] Missing \"%s\" (HTTP 404).\n", pl_thumb->paths.icon_path);
   else if (err && *err)
      RARCH_ERR("[Thumbnail] Download \"%s\" failed: %s\n",
            pl_thumb->paths.icon_path, err);
   else
      RARCH_LOG("[Thumbnail] Download \"%s\".\n", pl_thumb->paths.icon_path);

   /* Once this is seen the task may free pl_thumb */
   ident = pl_thumb->ident;
   retro_atomic_store_release_int(&pl_thumb->http_done, 1);
   task_queue_wake(ident);
}

/* Download thumbnail of the current type for the current
 * playlist entry */
static void download_pl_thumbnail(pl_thumb_handle_t *pl_thumb)
{
   char *path = pl_thumb->paths.icon_path;
#if PATH_MAX_LENGTH >= PL_THUMB_URL_SIZE
   char *url = pl_thumb->paths.right_path;
#else
   /* URL escaping can exceed a small target's local path limit. */
   char url[PL_THUMB_URL_SIZE];
#endif
#ifdef __EMSCRIPTEN__
   char *slash;
#endif

   if (pl_thumb->requested_types &&
         (!(pl_thumb->requested_types & pl_thumb_bit(pl_thumb->type_idx))
          || retro_atomic_load_acquire_int(&pl_thumb_paused)))
      return;
#ifdef RETRO_ATOMIC_HAS_64
   if (pl_thumb->requested_types)
   {
      uint64_t key = pl_thumb->miss_keys[pl_thumb->type_idx - 1];
      if (key && pl_thumb_find_miss(key) < PL_THUMB_MISS_SLOTS)
         return;
   }
#endif
   pl_thumb->http_type = pl_thumb->type_idx;

   if (!pl_thumb_prepare_download(pl_thumb, url, PL_THUMB_URL_SIZE))
      return;

#ifdef __EMSCRIPTEN__
   /* The browser download helper needs an existing directory. */
   if (     (slash = find_last_slash(path))
         && slash > path)
   {
      char c   = *slash;
      bool ok;
      *slash   = '\0';
      ok       = path_mkdir(path);
      *slash   = c;
      if (!ok)
      {
         RARCH_ERR("[Thumbnail] Download \"%s\" failed: %s\n",
               path,
               msg_hash_to_str(MSG_FAILED_TO_CREATE_THE_DIRECTORY));
         return;
      }
   }
#endif
   /* A transfer that cannot start leaves nothing to wait for; one that
    * fails just means the file is missing from the server */
   retro_atomic_store_release_int(&pl_thumb->http_done, 0);
#ifdef __EMSCRIPTEN__
   pl_thumb->http_task = (retro_task_t*)task_push_http_download_file(
         url, path, true, NULL,
         cb_http_task_download_pl_thumbnail, pl_thumb);
#else
   pl_thumb->http_task = (retro_task_t*)task_push_http_thumbnail(
         url, path, cb_http_task_download_pl_thumbnail, pl_thumb);
#endif
   if (!pl_thumb->http_task)
      retro_atomic_store_release_int(&pl_thumb->http_done, 1);
}

/* Whether the transfer this task started has yet to call back.  The
 * callback writes into pl_thumb, so the task does not free it - even
 * when cancelled - until it has; meanwhile a pass parks until the
 * callback wakes it. */
static bool pl_thumb_http_pending(retro_task_t *task,
      pl_thumb_handle_t *pl_thumb)
{
   if (     pl_thumb->http_task
         && !retro_atomic_load_acquire_int(&pl_thumb->http_done))
   {
      task_queue_park(task, PL_THUMB_HTTP_PARK_USEC);
      return true;
   }
   pl_thumb->http_task = NULL;
   return false;
}

/* A row needs only the playlist path for lookup and refresh. */
static retro_task_t *pl_thumb_task_new(const char *dir, const char *name,
      const playlist_config_t *config)
{
   size_t dir_size  = strlen(dir) + 1;
   size_t name_size = strlen(name) + 1;
   size_t base      = config ? sizeof(pl_thumb_batch_t) : sizeof(pl_thumb_handle_t);
   retro_task_t *task;
   pl_thumb_handle_t *handle;
   char *names;

   if (dir_size > (size_t)-1 - base
         || name_size > (size_t)-1 - base - dir_size)
      return NULL;
   if (!(task = task_init_with_state(base + dir_size + name_size)))
      return NULL;
   handle = (pl_thumb_handle_t*)task->state;
   memset(handle, 0, offsetof(pl_thumb_handle_t, paths));
   handle->paths.playlist_index = 0;
   gfx_thumbnail_path_reset(&handle->paths);
   names = (char*)task->state + base;
   handle->dir_thumbnails = names;
   memcpy(names, dir, dir_size);
   names += dir_size;
   memcpy(names, name, name_size);
   if (config)
   {
      pl_thumb_batch_t *batch = (pl_thumb_batch_t*)task->state;
      if (!playlist_config_copy(config, &batch->config))
      {
         free(task);
         return NULL;
      }
      handle->playlist_path = batch->config.path;
      handle->system = names;
   }
   else
      handle->playlist_path = names;
   return task;
}

static void task_pl_thumb_free(retro_task_t *task)
{
   pl_thumb_handle_t *pl_thumb = (pl_thumb_handle_t*)task->state;
   if (pl_thumb->playlist)
   {
      playlist_free(pl_thumb->playlist);
      pl_thumb->playlist = NULL;
   }

   if (pl_thumb->pl_thumb_parse)
   {
      playlist_parse_abort(pl_thumb->pl_thumb_parse);
      pl_thumb->pl_thumb_parse = NULL;
   }
}

/*******************************/
/* Playlist Thumbnail Download */
/*******************************/

static bool pl_thumb_within_budget(void *ud)
{
   return task_nbio_slice_within_budget(ud, 0, 0);
}

enum pl_thumb_step
{
   PL_THUMB_STEP_ON = 0,  /* more to do this step, if the window has room */
   PL_THUMB_STEP_YIELD,   /* waiting: a transfer, or the window */
   PL_THUMB_STEP_DONE
};

/* One state of the pass; @b is the step's share of the window. */
static enum pl_thumb_step pl_thumb_step(retro_task_t *task,
      pl_thumb_handle_t *pl_thumb, nbio_budget_t *b, size_t *last_entry)
{
   enum playlist_thumbnail_name_flags next_flag = PLAYLIST_THUMBNAIL_FLAG_INVALID;

   switch (pl_thumb->status)
   {
      case PL_THUMB_BEGIN:
         /* Load playlist */
         if (!path_is_valid(pl_thumb->playlist_path))
            goto task_finished;

         if (!(pl_thumb->pl_thumb_parse = playlist_parse_begin(
               &((pl_thumb_batch_t*)task->state)->config)))
            goto task_finished;

         pl_thumb->status = PL_THUMB_PARSE;
         break;
      case PL_THUMB_PARSE:
         {
            /* Read under the shared window, not in one blocking call */
            int r = playlist_parse_step(pl_thumb->pl_thumb_parse,
                  pl_thumb_within_budget, b);
            if (!r)
               return PL_THUMB_STEP_YIELD;
            if (r < 0)
            {
               playlist_parse_abort(pl_thumb->pl_thumb_parse);
               pl_thumb->pl_thumb_parse = NULL;
               goto task_finished;
            }
            pl_thumb->playlist       = playlist_parse_end(
                  pl_thumb->pl_thumb_parse);
            pl_thumb->pl_thumb_parse = NULL;
            if (!pl_thumb->playlist)
               goto task_finished;
         }

         pl_thumb->list_size = playlist_size(pl_thumb->playlist);

         if (pl_thumb->list_size < 1)
            goto task_finished;

         if (!gfx_thumbnail_set_system(
                  &pl_thumb->paths,
                  pl_thumb->system, pl_thumb->playlist))
            goto task_finished;

         /* All good - can start iterating */
         pl_thumb->status = PL_THUMB_ITERATE_ENTRY;
         break;
      case PL_THUMB_ITERATE_ENTRY:
         /* Set current thumbnail content */
         if (gfx_thumbnail_set_content_playlist(
                  &pl_thumb->paths, pl_thumb->playlist, pl_thumb->list_index))
         {
            *last_entry = pl_thumb->list_index;

            /* Start iterating over thumbnail type */
            pl_thumb->type_idx  = 1;
            pl_thumb->status    = PL_THUMB_ITERATE_TYPE;
            playlist_update_thumbnail_name_flag(pl_thumb->playlist, pl_thumb->list_index, PLAYLIST_THUMBNAIL_FLAG_FULL_NAME);
            pl_thumb->name_flags = PLAYLIST_THUMBNAIL_FLAG_FULL_NAME;
         }
         else
         {
            /* Current playlist entry is broken - advance to
             * the next one */
            pl_thumb->list_index++;
            if (pl_thumb->list_index >= pl_thumb->list_size)
               pl_thumb->status = PL_THUMB_END;
         }
         break;
      case PL_THUMB_ITERATE_TYPE:
         /* Ensure that we only enqueue one transfer
          * at a time... */

         if (pl_thumb_http_pending(task, pl_thumb))
            return PL_THUMB_STEP_YIELD;

         if (pl_thumb->write_failures >= PL_THUMB_MAX_WRITE_FAILURES)
         {
            RARCH_ERR("[Thumbnail] Stopped at \"%s\", nothing can be written.\n",
                  pl_thumb->paths.icon_path);
            task_set_error(task, strdup(TASK_HTTP_ERR_WRITE));
            goto task_finished;
         }

         /* Check whether all thumbnail types have been processed */
         /* TODO/FIXME - turn 3 into 4 when we re-enable Named_Logos for fetching */
         if (pl_thumb->type_idx > 3)
         {
            next_flag = playlist_get_next_thumbnail_name_flag(pl_thumb->playlist,pl_thumb->list_index);
            if (next_flag == PLAYLIST_THUMBNAIL_FLAG_NONE)
            {
               if (pl_thumb->playlist )
               /* Time to move on to the next entry */
               pl_thumb->list_index++;
               if (pl_thumb->list_index < pl_thumb->list_size)
                  pl_thumb->status = PL_THUMB_ITERATE_ENTRY;
               else
                  pl_thumb->status = PL_THUMB_END;
               break;
            }
            else
            {
               /* Increment the name flag to cover the 3 supported naming conventions.
                * Side-effect: all combinations will be tried (3x3 requests for 1 playlist entry)
                * even if some files were already downloaded, but that may be useful if later on
                * different view priorities are implemented. */
               pl_thumb->type_idx = 1;
               playlist_update_thumbnail_name_flag(pl_thumb->playlist, pl_thumb->list_index, next_flag);
               pl_thumb->name_flags = next_flag;
            }
         }

         /* Download current thumbnail */
         if (pl_thumb)
            download_pl_thumbnail(pl_thumb);

         /* Increment thumbnail type */
         pl_thumb->type_idx++;
         break;
      case PL_THUMB_END:
      default:
         goto task_finished;
   }

   return PL_THUMB_STEP_ON;

task_finished:
   return PL_THUMB_STEP_DONE;
}

static void task_pl_thumbnail_download_handler(retro_task_t *task)
{
   uint8_t flg;
   nbio_budget_t b;
   enum pl_thumb_step r;
   size_t last_entry = SIZE_MAX;
   pl_thumb_handle_t *pl_thumb = NULL;

   if (!task)
      goto task_finished;

   if (!(pl_thumb = (pl_thumb_handle_t*)task->state))
      goto task_finished;

   flg = task_get_flags(task);

   if ((flg & RETRO_TASK_FLG_CANCELLED) > 0)
   {
      if (pl_thumb_http_pending(task, pl_thumb))
         return;
      goto task_finished;
   }

   /* Entries whose thumbnails are all there already, or that cannot
    * have any, take no transfer: as many of them as the window has
    * room for go in one step, rather than a step a thumbnail type
    * each. A transfer started ends the step. */
   task_nbio_slice_open(&b);
   do
   {
      r = pl_thumb_step(task, pl_thumb, &b, &last_entry);
   } while (   r == PL_THUMB_STEP_ON
            && !pl_thumb->http_task
            && pl_thumb_within_budget(&b));

   /* Publish only the last valid entry in this slice. Its label stays
    * in the path data until another entry is tried. Advancing past
    * it by more than one means a broken row overwrote that buffer. */
   if (last_entry != SIZE_MAX)
   {
      gfx_thumbnail_path_data_t *paths = &pl_thumb->paths;
      if ((pl_thumb->list_index - last_entry <= 1
               || gfx_thumbnail_set_content_playlist(paths,
                     pl_thumb->playlist, last_entry))
            && (!task->title || strcmp(task->title, paths->content_label)))
      {
         char *title = strdup(paths->content_label);
         if (title)
         {
            task_free_title(task);
            task_set_title(task, title);
         }
      }
   }
   if (r == PL_THUMB_STEP_DONE && pl_thumb->status == PL_THUMB_END)
      task_set_progress(task, 100);
   else if (last_entry != SIZE_MAX)
      task_set_progress(task, (last_entry * 100) / pl_thumb->list_size);
   task_nbio_slice_close(&b);
   if (r != PL_THUMB_STEP_DONE)
      return;

task_finished:
   /* Here, not in cleanup on the main thread; the finder reads only
    * playlist_path */
   if (pl_thumb && pl_thumb->playlist)
   {
      playlist_free(pl_thumb->playlist);
      pl_thumb->playlist = NULL;
   }
   if (task)
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static bool task_pl_thumbnail_finder(retro_task_t *task, void *user_data)
{
   if (task && user_data && task->handler == task_pl_thumbnail_download_handler)
   {
      pl_thumb_handle_t *pl_thumb = NULL;
      if ((pl_thumb = (pl_thumb_handle_t*)task->state))
         return string_is_equal((const char*)user_data,
         pl_thumb->playlist_path);
   }
   return false;
}

bool task_push_pl_thumbnail_download(
      const char *system,
      const playlist_config_t *playlist_config,
      const char *dir_thumbnails)
{
   task_finder_data_t find_data;
   const char *playlist_file     = NULL;
   retro_task_t *task            = NULL;
   pl_thumb_handle_t *pl_thumb   = NULL;

   /* Sanity check */
   if (!playlist_config)
      goto error;

   if (   (!system || !*system)
       || (!*playlist_config->path)
       || (!dir_thumbnails || !*dir_thumbnails)
       || path_dir_is_away(dir_thumbnails))
      goto error;

   playlist_file                 = path_basename_nocompression(
         playlist_config->path);

   if (!playlist_file || !*playlist_file)
      goto error;

   /* Only parse supported playlist types */
   if (
            string_ends_with_size(playlist_file, "_history.lpl",
               strlen(playlist_file),
               STRLEN_CONST("_history.lpl")
               )
         || string_is_equal(playlist_file,
            FILE_PATH_CONTENT_FAVORITES)
	 || memcmp(system, "history", 7) == 0
	 || memcmp(system, "favorites", 9) == 0)
      goto error;

   /* Concurrent download of thumbnails for the same
    * playlist is not allowed */
   find_data.func                = task_pl_thumbnail_finder;
   find_data.userdata            = (void*)playlist_config->path;

   if (task_queue_find(&find_data))
      return false;

   if (!(task = pl_thumb_task_new(dir_thumbnails, system, playlist_config)))
      goto error;
   pl_thumb = (pl_thumb_handle_t*)task->state;

   /* Configure handle */
   pl_thumb->playlist            = NULL;
   pl_thumb->http_task           = NULL;
   pl_thumb->ident               = task->ident;
   retro_atomic_int_init(&pl_thumb->http_done, 0);
   pl_thumb->list_size           = 0;
   pl_thumb->list_index          = 0;
   pl_thumb->type_idx            = 1;
   pl_thumb->status              = PL_THUMB_BEGIN;

   /* Configure task */
   task->handler                 = task_pl_thumbnail_download_handler;
   task->cleanup                 = task_pl_thumb_free;
   task->title                   = strdup(system);
   task->progress                = 0;
   task->progress_cb             = task_window_progress_cb;
   task->flags                  |= RETRO_TASK_FLG_ALTERNATIVE_LOOK;

   task_queue_push(task);

   return true;

error:
   free(task);
   return false;
}

/*************************************/
/* Playlist Entry Thumbnail Download */
/*************************************/

#if defined(RARCH_INTERNAL) && defined(HAVE_MENU)
/* A short-name download shows only for an entry it matches. */
static void pl_thumb_note_short_name(pl_thumb_handle_t *pl_thumb)
{
   unsigned types = 0;
   unsigned type_idx;
   gfx_thumbnail_path_data_t *pd = &pl_thumb->paths;
   const char *system_name       = pl_thumb_system_name(pd);

   if (!system_name || !*pd->content_img_short)
      return;
   for (type_idx = 1; type_idx <= 3; type_idx++)
   {
      const char *sub_dir = NULL;
      if (((pl_thumb->downloaded_types | pl_thumb->existing_types) & pl_thumb_bit(type_idx))
            && gfx_thumbnail_get_sub_directory(type_idx, &sub_dir))
         types |= 1u << gfx_thumbnail_result_type_of(sub_dir);
   }
   if (types)
      task_pl_thumbnail_match_note_downloads(pl_thumb->playlist_path,
            pd->content_path, pd->content_label, system_name,
            types, pd->content_img_short,
            pl_thumb->allow_non_png,
            pl_thumb->other_regions);
}
#endif

static void cb_task_pl_entry_thumbnail_refresh_menu(
      retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
#if defined(RARCH_INTERNAL) && defined(HAVE_MENU)
   struct menu_state *menu_st = menu_state_get_ptr();
   playlist_t *current = playlist_get_cached();
   pl_thumb_handle_t *handle = task ? (pl_thumb_handle_t*)task->state : NULL;
   const char *path;

   if (!handle)
      return;

   /* The combined grid has no cached playlist. Never retain its view or
    * pass its row to a different menu driver. */
   if (handle->grid)
   {
      if ((handle->downloaded_types || handle->existing_types)
            && menu_st->driver_data && menu_st->driver_ctx
            && menu_st->driver_ctx->refresh_thumbnail_image
            && !strcmp(menu_st->driver_ctx->ident, "ozone"))
         menu_st->driver_ctx->refresh_thumbnail_image(menu_st->userdata,
               handle->list_index, MENU_THUMBNAIL_REFRESH_GRID);
      return;
   }

   if (handle->name_flags & PLAYLIST_THUMBNAIL_FLAG_SHORT_NAME)
      pl_thumb_note_short_name(handle);

   /* Another view may have saved the cover since this row's local miss. */
   if ((!handle->downloaded_types && !(handle->cover && handle->existing_types))
         || !current || !menu_st->driver_data
         || !menu_st->driver_ctx || !menu_st->driver_ctx->refresh_thumbnail_image)
      return;

   path = playlist_get_conf_path(current);
   if (!path || !*path || !string_is_equal(handle->playlist_path, path))
      return;

   if ((handle->cover || handle->preview) && !strcmp(menu_st->driver_ctx->ident, "ozone"))
   {
      menu_st->driver_ctx->refresh_thumbnail_image(menu_st->userdata,
            handle->list_index, handle->cover ? MENU_THUMBNAIL_REFRESH_COVER
                                              : MENU_THUMBNAIL_REFRESH_PREVIEW);
      return;
   }

   if ((handle->downloaded_types & handle->icon_types)
         && !strcmp(menu_st->driver_ctx->ident, "xmb"))
      menu_st->driver_ctx->refresh_thumbnail_image(menu_st->userdata,
            handle->list_index, MENU_THUMBNAIL_REFRESH_ICON);
   if (handle->downloaded_types & handle->preview_types)
      menu_st->driver_ctx->refresh_thumbnail_image(menu_st->userdata,
            handle->list_index, MENU_THUMBNAIL_REFRESH_CONTENT);

#endif
}

static void task_pl_entry_thumbnail_download_handler(retro_task_t *task)
{
   uint8_t flg;
   pl_thumb_handle_t *pl_thumb = NULL;

   if (!task)
      return;

   if (!(pl_thumb = (pl_thumb_handle_t*)task->state))
      goto task_finished;

   flg = task_get_flags(task);

   if ((flg & RETRO_TASK_FLG_CANCELLED) > 0)
   {
      if (pl_thumb_http_pending(task, pl_thumb))
         return;
      goto task_finished;
   }

   switch (pl_thumb->status)
   {
      case PL_THUMB_ITERATE_TYPE:
         {
            /* Ensure that we only enqueue one transfer
             * at a time... */

            if (pl_thumb_http_pending(task, pl_thumb))
               break;

            /* Check whether all thumbnail types have been processed */
            if (pl_thumb->type_idx > 3)
            {
               pl_thumb->status = PL_THUMB_END;
               break;
            }

            /* Update progress */
            task_set_progress(task, ((pl_thumb->type_idx - 1) * 100) / 3);

            /* Download current thumbnail */
            if (pl_thumb)
               download_pl_thumbnail(pl_thumb);

            /* Increment thumbnail type */
            pl_thumb->type_idx++;
         }
         break;
      case PL_THUMB_END:
      default:
         task_set_progress(task, 100);
         goto task_finished;
   }

   return;

task_finished:
   if (task)
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static bool task_pl_entry_thumbnail_finder(retro_task_t *task, void *user_data)
{
   pl_entry_id_t *entry_id     = NULL;
   if (     task
         && user_data
         && task->handler == task_pl_entry_thumbnail_download_handler
         && (entry_id = (pl_entry_id_t*)user_data))
   {
      pl_thumb_handle_t *pl_thumb = NULL;
      if ((pl_thumb = (pl_thumb_handle_t*)task->state))
         return (entry_id->idx == pl_thumb->list_index)
            &&   string_is_equal(entry_id->playlist_path,
                 pl_thumb->playlist_path);
   }
   return false;
}

enum pl_thumb_request
{
   PL_THUMB_ENTRY, PL_THUMB_GRID, PL_THUMB_COVER, PL_THUMB_PREVIEW
};

static bool pl_thumb_push_entry(const char *system, playlist_t *playlist,
      unsigned idx, bool overwrite, bool mute, enum pl_thumb_request request,
      unsigned types)
{
   bool grid = request == PL_THUMB_GRID;
   task_finder_data_t find_data;
   const char *a = NULL;
   settings_t *settings          = config_get_ptr();
   retro_task_t *task            = NULL;
   pl_thumb_handle_t *pl_thumb   = NULL;
   pl_entry_id_t entry_id;
   gfx_thumbnail_path_data_t *
         thumbnail_path_data     = NULL;
   const char *dir_thumbnails    = NULL;
   enum playlist_thumbnail_name_flags next_flag = PLAYLIST_THUMBNAIL_FLAG_INVALID;

   /* Sanity check */
   if (!settings || !playlist)
      goto error;
   if (!overwrite && pl_thumb_backoff(cpu_features_get_time_usec()))
      return false;

   dir_thumbnails                = settings->paths.directory_thumbnails;

   a = grid ? "" : playlist_get_conf_path(playlist);
   if (   (!system || !*system)
       || (!dir_thumbnails || !*dir_thumbnails)
       || path_dir_is_away(dir_thumbnails)
       || (!grid && (!a || !*a)))
      goto error;

   if (idx >= playlist_size(playlist))
      goto error;

   /* Only parse supported playlist types */
   if (string_ends_with_size(system, "_history",
            strlen(system),
            STRLEN_CONST("_history")
            ))
      goto error;

   /* The synchronous finder only borrows the playlist path. */
   entry_id.playlist_path = a;
   entry_id.idx           = idx;
   find_data.func         = task_pl_entry_thumbnail_finder;
   find_data.userdata     = &entry_id;

   if (!grid && task_queue_find(&find_data))
      return false;

   if (!(task = pl_thumb_task_new(dir_thumbnails, a, NULL)))
      goto error;
   pl_thumb = (pl_thumb_handle_t*)task->state;

   /* Initialise thumbnail path data
    * > Have to do this here rather than in the
    *   task handler to avoid thread race conditions */
   thumbnail_path_data = &pl_thumb->paths;

   if (!gfx_thumbnail_set_system(
         thumbnail_path_data, system, playlist))
      goto error;

   if (!gfx_thumbnail_set_content_playlist(
         thumbnail_path_data, playlist, idx))
      goto error;

   pl_thumb->grid = grid;
   pl_thumb->cover = grid || request == PL_THUMB_COVER;
   pl_thumb->preview = request == PL_THUMB_PREVIEW;
   pl_thumb_capture_types(pl_thumb, settings);
   if (pl_thumb->cover)
   {
      /* Visible covers request only the displayed type. Re-entering the
       * viewport must not advance the playlist's thumbnail naming cursor. */
      const char *resolved = pl_thumb_system_name(thumbnail_path_data);
      if ((grid && !*thumbnail_path_data->content_db_name) ||
            !resolved || pl_thumb_remote(resolved, thumbnail_path_data->content_path))
         goto error;
      pl_thumb->requested_types = types;
      next_flag = !grid && *thumbnail_path_data->content_img_full &&
            (settings->bools.playlist_use_filename || thumbnail_path_data->playlist_use_filename)
            ? PLAYLIST_THUMBNAIL_FLAG_FULL_NAME : PLAYLIST_THUMBNAIL_FLAG_STD_NAME;
   }
   else if (!overwrite)
   {
      const char *resolved = pl_thumb_system_name(thumbnail_path_data);
      if (pl_thumb_remote(resolved, thumbnail_path_data->content_path))
         goto error;
      pl_thumb->requested_types = pl_thumb->preview_types;
      if (request == PL_THUMB_PREVIEW)
         pl_thumb->requested_types &= types;
      else if (!strcmp(settings->arrays.menu_driver, "xmb"))
         pl_thumb->requested_types |= pl_thumb->icon_types;
      if (!pl_thumb->requested_types)
         goto error;
   }

   if (!pl_thumb->cover)
   {
      /* Apply flexible thumbnail naming: ROM file name - database name - short name */
      next_flag = playlist_get_next_thumbnail_name_flag(playlist,idx);
      playlist_update_thumbnail_name_flag(playlist, idx, next_flag);
      /* Skip over full name if not enabled. */
      if (next_flag == PLAYLIST_THUMBNAIL_FLAG_FULL_NAME
            && !settings->bools.playlist_use_filename
            && !thumbnail_path_data->playlist_use_filename)
      {
         next_flag = playlist_get_next_thumbnail_name_flag(playlist,idx);
         playlist_update_thumbnail_name_flag(playlist, idx, next_flag);
      }
   }
   if (next_flag == PLAYLIST_THUMBNAIL_FLAG_NONE)
   {
      if (!mute)
      {
         const char *msg = msg_hash_to_str(MSG_NO_THUMBNAIL_DOWNLOAD_POSSIBLE);
         runloop_msg_queue_push(msg, strlen(msg), 1, 100, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      }
      goto error;
   }

   pl_thumb->name_flags          = next_flag;
   if (!overwrite)
   {
      pl_thumb->requested_types = pl_thumb_uncached(pl_thumb, cpu_features_get_time_usec());
      if (!pl_thumb->requested_types)
         goto error;
   }

   /* Configure handle */
   pl_thumb->playlist            = NULL;
   pl_thumb->http_task           = NULL;
   pl_thumb->ident               = task->ident;
   retro_atomic_int_init(&pl_thumb->http_done, 0);
   pl_thumb->list_size           = playlist_size(playlist);
   pl_thumb->list_index          = idx;
   pl_thumb->type_idx            = 1;
   pl_thumb->status              = PL_THUMB_ITERATE_TYPE;
   if (overwrite)
      pl_thumb->flags            = PL_THUMB_FLAG_OVERWRITE;

   /* Configure task */
   task->handler                 = task_pl_entry_thumbnail_download_handler;
   /* The entry label is already resolved. Publish it once before
    * enqueue, and omit display text for automatic muted downloads. */
   task->title                   = mute ? NULL
                                : strdup(thumbnail_path_data->content_label);
   task->progress                = 0;
   task->callback                = cb_task_pl_entry_thumbnail_refresh_menu;
   task->cleanup                 = task_pl_thumb_free;
   task->flags                  |=  RETRO_TASK_FLG_ALTERNATIVE_LOOK;
   if (mute)
      task->flags               |=  RETRO_TASK_FLG_MUTE;
   else
      task->flags               &= ~RETRO_TASK_FLG_MUTE;

   task_queue_push(task);

   return true;

error:

   free(task);
   return false;
}

bool task_push_pl_entry_thumbnail_download(const char *system,
      playlist_t *playlist, unsigned idx, bool overwrite, bool mute)
{
   return pl_thumb_push_entry(system, playlist, idx, overwrite, mute, PL_THUMB_ENTRY, 0);
}

bool task_push_missing_previews(const char *system, playlist_t *playlist,
      unsigned idx, unsigned right_type, unsigned left_type)
{
   unsigned types = pl_thumb_bit(right_type) | pl_thumb_bit(left_type);
   return types && pl_thumb_push_entry(system, playlist, idx, false, true,
         PL_THUMB_PREVIEW, types);
}

static bool pl_thumb_cover_pending(retro_task_t *task, void *data)
{
   (void)data;
   if (task && task->handler == task_pl_entry_thumbnail_download_handler && task->state)
   {
      const pl_thumb_handle_t *h = (const pl_thumb_handle_t*)task->state;
      return h->cover || h->preview;
   }
   return false;
}

bool task_visible_thumbnail_pending(void)
{
   task_finder_data_t query;
   query.func = pl_thumb_cover_pending;
   query.userdata = NULL;
   return task_queue_find(&query);
}

bool task_try_cover_thumbnail_download(const char *system, playlist_t *playlist,
      unsigned idx, unsigned type)
{
   /* Never queue a backlog for rows that may scroll out of view. */
   if (pl_thumb_backoff(cpu_features_get_time_usec()) || task_visible_thumbnail_pending())
      return false;
   if (pl_thumb_bit(type))
      pl_thumb_push_entry(system ? system : "history", playlist, idx,
            false, true, system ? PL_THUMB_COVER : PL_THUMB_GRID, pl_thumb_bit(type));
   return true;
}

bool task_try_grid_thumbnail_download(playlist_t *playlist, unsigned idx)
{
   return task_try_cover_thumbnail_download(NULL, playlist, idx, 3);
}
