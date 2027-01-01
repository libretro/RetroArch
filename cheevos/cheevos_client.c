/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2019-2023 - Brian Weiss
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

#include "cheevos_client.h"

#include "cheevos.h"

#include <compat/strl.h>
#include <features/features_cpu.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include <sys/stat.h>
#include <assert.h>

#include "../frontend/frontend_driver.h"
#include "../tasks/tasks_internal.h"

#include "../file_path_special.h"
#include "../paths.h"
#include "../runloop.h"
#include "../version.h"

#ifdef HAVE_PRESENCE
#include "../network/presence.h"
#endif

#ifdef HAVE_MENU
#include "cheevos_menu.h"
#include "../menu/menu_driver.h"
#endif

#include "../deps/rcheevos/include/rc_api_runtime.h"
#include "../deps/rcheevos/include/rc_api_user.h"

/* Define this macro to log URLs. */
#undef CHEEVOS_LOG_URLS

/* Define this macro to have the password and token logged.
 * THIS WILL DISCLOSE THE USER'S PASSWORD, TAKE CARE! */
#undef CHEEVOS_LOG_PASSWORD

 /* Define this macro with a string to load a JSON file from disk with
  * that name instead of downloading the game data from retroachievements.org. */
#undef CHEEVOS_JSON_OVERRIDE

/* Define this macro with a string to save the JSON file to disk with
 * that name. */
#undef CHEEVOS_SAVE_JSON

/* Define this macro to log downloaded badge images. */
#undef CHEEVOS_LOG_BADGES

#ifdef HAVE_THREADS
#define RCHEEVOS_CONCURRENT_BADGE_DOWNLOADS 2
#else
#define RCHEEVOS_CONCURRENT_BADGE_DOWNLOADS 1
#endif

/****************************
 * user agent construction  *
 ****************************/

static int append_no_spaces(char *s, char* stop, const char* text)
{
   char *ptr = s;

   while (ptr < stop && *text)
   {
      if (*text == ' ')
      {
         *ptr++ = '_';
         ++text;
      }
      else
         *ptr++ = *text++;
   }

   *ptr = '\0';
   return (int)(ptr - s);
}

void rcheevos_get_user_agent(rcheevos_locals_t *locals,
      char *s, size_t len)
{
   char* ptr;
   struct retro_system_info *sysinfo = &runloop_state_get_ptr()->system.info;

   /* if we haven't calculated the non-changing portion yet, do so now
    * [retroarch version + os version] */
   if (!locals->user_agent_prefix[0])
   {
      const frontend_ctx_driver_t *frontend = frontend_get_ptr();

      if (frontend && frontend->get_os)
      {
         int major    = 0;
         int minor    = 0;
         char *prefix = locals->user_agent_prefix;
         size_t _len  = strlcpy_lit(prefix, "RetroArch/" PACKAGE_VERSION " (",
               sizeof(locals->user_agent_prefix));
         /* 64 leaves room for the version after the name */
         frontend->get_os(prefix + _len, 64, &major, &minor);
         _len        += strlen(prefix + _len);
         snprintf(prefix + _len, sizeof(locals->user_agent_prefix) - _len,
            " %d.%d)", major, minor);
      }
      else
         snprintf(locals->user_agent_prefix, sizeof(locals->user_agent_prefix),
            "RetroArch/%s", PACKAGE_VERSION);
   }

   /* append the non-changing portion */
   ptr = s + strlcpy(s, locals->user_agent_prefix, len);

   /* if a core is loaded, append its information */
   if (sysinfo && sysinfo->library_name && *sysinfo->library_name)
   {
      char *stop = s + len - 1;
      const char *path = path_get(RARCH_PATH_CORE);
      *ptr++ = ' ';

      if (path && *path)
      {
         append_no_spaces(ptr, stop, path_basename(path));
         path_remove_extension(ptr);
         ptr += strlen(ptr);
      }
      else
         ptr += append_no_spaces(ptr, stop, sysinfo->library_name);

      if (sysinfo->library_version)
      {
         *ptr++ = '/';
         ptr += append_no_spaces(ptr, stop, sysinfo->library_version);
      }
   }

   *ptr = '\0';
}

/****************************
 * server interaction       *
 ****************************/

#ifdef CHEEVOS_LOG_URLS
#ifndef CHEEVOS_LOG_PASSWORD
static void rcheevos_filter_url_param(char* url, char* param)
{
   char *next;
   size_t param_len = strlen(param);
   char      *start = strchr(url, '?');
   if (!start)
      start         = url;
   else
      ++start;

   for (;;)
   {
      next = strchr(start, '&');

      if (start[param_len] == '=' && memcmp(start, param, param_len) == 0)
      {
         if (next)
            /* Source and destination overlap within url; strcpy is
             * undefined for that, memmove is not. */
            memmove(start, next + 1, strlen(next + 1) + 1);
         else if (start > url)
            start[-1] = '\0';
         else
            *start    = '\0';

         return;
      }

      if (!next)
         return;

      start = next + 1;
   }
}
#endif
#endif

void rcheevos_log_url(const char* url)
{
#ifdef CHEEVOS_LOG_URLS
 #ifdef CHEEVOS_LOG_PASSWORD
   CHEEVOS_LOG(RCHEEVOS_TAG "GET %s\n", url);
 #else
   char copy[256];
   strlcpy(copy, url, sizeof(copy));
   rcheevos_filter_url_param(copy, "p");
   rcheevos_filter_url_param(copy, "t");
   CHEEVOS_LOG(RCHEEVOS_TAG "GET %s\n", copy);
 #endif
#else
   (void)url;
#endif
}

static void rcheevos_log_post_url(const char* url, const char* post)
{
#ifdef CHEEVOS_LOG_URLS
 #ifdef CHEEVOS_LOG_PASSWORD
   if (post && post[0])
      CHEEVOS_LOG(RCHEEVOS_TAG "POST %s %s\n", url, post);
   else
      CHEEVOS_LOG(RCHEEVOS_TAG "POST %s\n", url);
 #else
   if (post && post[0])
   {
      char post_copy[2048];
      strlcpy(post_copy, post, sizeof(post_copy));
      rcheevos_filter_url_param(post_copy, "p");
      rcheevos_filter_url_param(post_copy, "t");

      if (post_copy[0])
         CHEEVOS_LOG(RCHEEVOS_TAG "POST %s %s\n", url, post_copy);
      else
         CHEEVOS_LOG(RCHEEVOS_TAG "POST %s\n", url);
   }
   else
   {
      CHEEVOS_LOG(RCHEEVOS_TAG "POST %s\n", url);
   }
 #endif
#else
   (void)url;
   (void)post;
#endif
}

/****************************
 * dispatch                 *
 ****************************/

typedef struct rc_client_http_task_data_t
{
   rc_client_server_callback_t callback;
   void* callback_data;
} rc_client_http_task_data_t;

/* libretro-common retires HTTP task callbacks on the client owner thread. */
static void rcheevos_client_http_task_callback(retro_task_t* task,
   void* task_data, void* user_data, const char* error)
{
   rc_client_http_task_data_t* callback_data = (rc_client_http_task_data_t*)user_data;
   http_transfer_data_t* http_data = (http_transfer_data_t*)task_data;
   rc_api_server_response_t server_response;
   assert(task_is_on_main_thread());
   memset(&server_response, 0, sizeof(server_response));

   if (!http_data)
   {
      CHEEVOS_LOG(RCHEEVOS_TAG "http_task returned null\n");
      callback_data->callback(&server_response, callback_data->callback_data);
   }
   else if (http_data->status < 0)
   {
      CHEEVOS_LOG(RCHEEVOS_TAG "http_task returned %d\n", http_data->status);
      callback_data->callback(&server_response, callback_data->callback_data);
   }
   else
   {
      server_response.body = http_data->data;
      server_response.body_length = http_data->len;
      server_response.http_status_code = http_data->status;

      callback_data->callback(&server_response, callback_data->callback_data);
   }

   free(callback_data);
}

#ifdef CHEEVOS_SAVE_JSON
static void rcheevos_client_http_task_save_callback(retro_task_t* task,
   void* task_data, void* user_data, const char* error)
{
   http_transfer_data_t* http_data = (http_transfer_data_t*)task_data;

   if (http_data)
   {
      filestream_write_file(CHEEVOS_SAVE_JSON, http_data->data, http_data->len);
      CHEEVOS_LOG(RCHEEVOS_TAG "Captured game info. Wrote %u bytes to %s\n", http_data->len, CHEEVOS_SAVE_JSON);
   }

   rcheevos_client_http_task_callback(task, task_data, user_data, error);
}
#endif

#ifdef CHEEVOS_JSON_OVERRIDE
void rcheevos_client_http_load_response(const rc_api_request_t* request,
   rc_client_server_callback_t callback, void* callback_data)
{
   char* contents;
   long  ftell_ret;
   size_t _len = 0;
   FILE* file  = fopen(CHEEVOS_JSON_OVERRIDE, "rb");

   /* NULL-check the fopen: this is a debug-only override path
    * (only compiled when CHEEVOS_JSON_OVERRIDE is defined) but
    * a missing or unreadable override file would NULL-deref the
    * subsequent fseek/ftell/fread calls.  Match the failure
    * contract used elsewhere in this file by invoking the
    * callback with a zeroed/empty response so rc_client doesn't
    * hang waiting for a reply. */
   if (!file)
   {
      callback(NULL, 0, callback_data);
      return;
   }

   fseek(file, 0, SEEK_END);
   ftell_ret = ftell(file);
   fseek(file, 0, SEEK_SET);

   /* ftell can return -1 on stream error.  Pre-patch _len was
    * declared size_t and assigned directly from ftell, so a
    * negative return became (size_t)-1 == SIZE_MAX, malloc
    * (SIZE_MAX + 1) wrapped to malloc(0) returning a tiny
    * non-NULL block, and the subsequent contents[_len] = 0
    * write at offset SIZE_MAX corrupted the heap. */
   if (ftell_ret < 0)
   {
      fclose(file);
      callback(NULL, 0, callback_data);
      return;
   }
   _len = (size_t)ftell_ret;

   contents = (char*)malloc(_len + 1);
   /* NULL-check the malloc: without this the contents[_len] = 0
    * write below and the fread into contents NULL-deref. */
   if (!contents)
   {
      fclose(file);
      callback(NULL, 0, callback_data);
      return;
   }
   fread((void*)contents, 1, _len, file);
   fclose(file);

   contents[_len] = 0;
   CHEEVOS_LOG(RCHEEVOS_TAG "Loaded game info. Read %u bytes to %s\n", _len, CHEEVOS_JSON_OVERRIDE);

   callback(contents, 200, callback_data);
}
#endif

void rcheevos_client_server_call(const rc_api_request_t* request,
   rc_client_server_callback_t callback, void* callback_data, rc_client_t* client)
{
   rcheevos_locals_t *rcheevos_locals   = (rcheevos_locals_t*)get_rcheevos_locals();
   rc_client_http_task_data_t *taskdata = (rc_client_http_task_data_t*)
      malloc(sizeof(rc_client_http_task_data_t));

   /* NULL-check the malloc: the two field writes below NULL-deref
    * on OOM.  On failure invoke the callback with a zeroed server
    * response so rc_client doesn't wait forever for a reply it
    * won't get; matches the zeroed-response convention used in
    * rcheevos_client_http_task_callback above for failed requests. */
   if (!taskdata)
   {
      rc_api_server_response_t server_response;
      memset(&server_response, 0, sizeof(server_response));
      callback(&server_response, callback_data);
      return;
   }

   taskdata->callback      = callback;
   taskdata->callback_data = callback_data;

   if (request->post_data)
   {
      rcheevos_log_post_url(request->url, request->post_data);

#ifdef CHEEVOS_JSON_OVERRIDE
      if (strstr(request->post_data, "r=patch") || strstr(request->post_data, "r=achievementsets"))
      {
         rcheevos_client_http_load_response(request, callback, callback_data);
         return;
      }
#endif

#ifdef CHEEVOS_SAVE_JSON
      if (strstr(request->post_data, "r=patch") || strstr(request->post_data, "r=achievementsets"))
      {
         task_push_http_post_transfer_with_user_agent(request->url,
            request->post_data, true, "POST", rcheevos_locals->user_agent_core,
            rcheevos_client_http_task_save_callback, taskdata);
         return;
      }
#endif

      task_push_http_post_transfer_with_user_agent(request->url,
         request->post_data, true, "POST", rcheevos_locals->user_agent_core,
         rcheevos_client_http_task_callback, taskdata);

#ifdef HAVE_PRESENCE
      if (strstr(request->post_data, "r=ping"))
         presence_update(PRESENCE_RETROACHIEVEMENTS);
#endif
   }
   else
   {
      rcheevos_log_url(request->url);
      task_push_http_transfer_with_user_agent(request->url,
         true, "GET", rcheevos_locals->user_agent_core,
         rcheevos_client_http_task_callback, taskdata);
   }
}

/****************************
 * downloading badges       *
 ****************************/

/* The main thread's: started from the menu, advanced by the downloads'
 * task callbacks. */
typedef struct rc_client_download_queue_t
{
   const rc_client_t* client;
   const rc_client_game_t* game;
   rc_client_achievement_list_t* list;
   uint32_t pass;
   uint32_t bucket_index;
   uint32_t achievement_index;
   uint32_t count;
   uint32_t outstanding_requests;
} rc_client_download_queue_t;

static void rcheevos_client_fetch_next_badge(rc_client_download_queue_t* queue);

typedef struct rc_client_download_task_data_t
{
   rc_client_download_queue_t* queue;
   char badge_fullpath[PATH_MAX_LENGTH];
   char badge_name[32];
   char url[256];
   int retry_count;
} rc_client_download_task_data_t;

static void rcheevos_client_download_task_callback(retro_task_t* task,
   void* task_data, void* user_data, const char* error)
{
   rc_client_download_task_data_t* callback_data = (rc_client_download_task_data_t*)user_data;
   http_transfer_data_t* http_data = (http_transfer_data_t*)task_data;

   if (!http_data)
   {
      CHEEVOS_LOG(RCHEEVOS_TAG "No data received for badge %s (%s)\n", callback_data->badge_name, callback_data->url);
   }
   else if (http_data->status != 200)
   {
      CHEEVOS_LOG(RCHEEVOS_TAG "HTTP status code %d for badge %s (%s)\n", http_data->status, callback_data->badge_name, callback_data->url);

      /* -1 status code is an internal networking failure. go ahead and retry a few times */
      if (http_data->status == -1 && callback_data->retry_count++ < 4)
      {
         rcheevos_locals_t* rcheevos_locals = get_rcheevos_locals();

         task_push_http_transfer_with_user_agent(callback_data->url,
            true, "GET", rcheevos_locals->user_agent_core,
            rcheevos_client_download_task_callback, callback_data);
         return;
      }
   }
   else if (!filestream_write_file_staged(callback_data->badge_fullpath, http_data->data, http_data->len))
   {
      CHEEVOS_LOG(RCHEEVOS_TAG "Error writing %s\n", callback_data->badge_fullpath);
   }
   else
   {
      rcheevos_update_badge_references(callback_data->badge_name);
   }

   if (callback_data->queue)
   {
      callback_data->queue->count++;
      rcheevos_client_fetch_next_badge(callback_data->queue);
   }

   free(callback_data);
}

static bool rcheevos_client_build_local_badge_path(char badge_fullpath[], size_t badge_fullpath_size, const char* badge_name)
{
   char* badge_fullname;
   size_t badge_fullname_size;

   /* make sure the directory exists */
   fill_pathname_application_special(badge_fullpath, badge_fullpath_size,
      APPLICATION_SPECIAL_DIRECTORY_THUMBNAILS_CHEEVOS_BADGES);

   if (!path_is_directory(badge_fullpath))
   {
      if (path_dir_is_away(config_get_ptr()->paths.directory_thumbnails))
         return false;
      CHEEVOS_LOG(RCHEEVOS_TAG "Creating %s\n", badge_fullpath);
      path_mkdir(badge_fullpath);
   }

   fill_pathname_slash(badge_fullpath, badge_fullpath_size);
   badge_fullname = badge_fullpath + strlen(badge_fullpath);
   badge_fullname_size = badge_fullpath_size - (badge_fullname - badge_fullpath);

   /* badge_name is supplied by the achievement server (or, on a
    * compromised TLS path, an attacker-controlled MITM).
    * fill_pathname_slash ensures we are anchored under the
    * badges directory, but if badge_name contains '..', '/', '\\'
    * or other path-component separators the resulting filesystem
    * write escapes that directory.  Validate that badge_name is
    * a single safe filename component (alphanumerics plus '_' and
    * '-' suffixed by '_lock' on the lock variant); the underscore
    * is enough because real badge names from the server are
    * numeric IDs ("12345") or numeric IDs with a "_lock" suffix.
    * Reject anything else rather than synthesising a sanitised
    * version, since a bogus badge name from the server is itself
    * a signal that something is wrong. */
   {
      const char* p;
      bool        ok = (badge_name && *badge_name);
      for (p = badge_name; ok && *p; p++)
      {
         char c = *p;
         if (!((c >= '0' && c <= '9')
            || (c >= 'a' && c <= 'z')
            || (c >= 'A' && c <= 'Z')
            || c == '_' || c == '-'))
            ok = false;
      }
      if (!ok)
      {
         CHEEVOS_LOG(RCHEEVOS_TAG "Rejecting badge with unsafe name.\n");
         return false;
      }
   }

   snprintf(badge_fullname, badge_fullname_size, "%s" FILE_PATH_PNG_EXTENSION, badge_name);
   return true;
}

bool rcheevos_client_download_badge(rc_client_download_queue_t* queue,
   const char* url, const char* badge_name)
{
   rc_client_download_task_data_t* taskdata;
   rcheevos_locals_t* rcheevos_locals = get_rcheevos_locals();
   char badge_fullpath[512] = "";

   if (!rcheevos_client_build_local_badge_path(badge_fullpath, sizeof(badge_fullpath), badge_name))
      return false;

   if (path_is_valid(badge_fullpath))
      return false;

#ifdef CHEEVOS_LOG_BADGES
   CHEEVOS_LOG(RCHEEVOS_TAG "Downloading %s from %s\n", badge_name, url);
#else
   rcheevos_log_url(url);
#endif

   taskdata = (rc_client_download_task_data_t*)malloc(sizeof(*taskdata));
   /* NULL-check: the field writes below NULL-deref on OOM, and
    * task_push_http_transfer_with_user_agent would dispatch a
    * task callback with a NULL taskdata that
    * rcheevos_client_download_task_callback dereferences via
    * callback_data->queue / badge_fullpath.  On OOM return
    * false - the caller treats this as a download failure and
    * the queue (if present) continues with the next badge when
    * prompted, matching the path_is_valid() early-return at
    * line 473 above. */
   if (!taskdata)
      return false;
   taskdata->queue = queue;
   strlcpy(taskdata->badge_fullpath, badge_fullpath, sizeof(taskdata->badge_fullpath));
   strlcpy(taskdata->badge_name, badge_name, sizeof(taskdata->badge_name));
   strlcpy(taskdata->url, url, sizeof(taskdata->url));
   taskdata->retry_count = 0;

#ifndef HAVE_SSL
   if (string_starts_with(taskdata->url, "https:"))
      strlcpy(&taskdata->url[4], &url[5], sizeof(taskdata->url) - 4);
#endif

   task_push_http_transfer_with_user_agent(taskdata->url,
      true, "GET", rcheevos_locals->user_agent_core,
      rcheevos_client_download_task_callback, taskdata);

   return true;
}

void rcheevos_client_expire_badge(const char* badge_name, time_t expire_at)
{
   char badge_fullpath[512] = "";

   if (!rcheevos_client_build_local_badge_path(badge_fullpath, sizeof(badge_fullpath), badge_name))
      return;

   if (path_is_valid(badge_fullpath))
   {
      struct stat file_stat;
      if (stat(badge_fullpath, &file_stat) != 0 && file_stat.st_mtime < expire_at)
         filestream_delete(badge_fullpath);
   }
}

bool rcheevos_client_download_badge_from_url(const char* url, const char* badge_name)
{
   return rcheevos_client_download_badge(NULL, url, badge_name);
}

static void rcheevos_client_fetch_next_badge(rc_client_download_queue_t* queue)
{
   char badge_name[32];
   const char* next_badge;
   const rc_client_achievement_bucket_t *bucket;
   const rc_client_achievement_t *achievement;
   const char *url = NULL;
   bool done       = false;

   do
   {
      next_badge = NULL;

      /* if the game is no longer loaded, stop processing the queue */
      if (queue->game != rc_client_get_game_info(queue->client))
         queue->pass = 3;

#ifdef HAVE_MENU
      if (!(menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE))
      {
         /* menu is no longer open, stop processing the queue so we don't interrupt emulation */
         queue->pass = 3;
      }
#endif

      while (queue->pass < 2)
      {
         if (queue->bucket_index >= queue->list->num_buckets)
         {
            queue->bucket_index = 0;
            queue->pass++;
            continue;
         }

         bucket = &queue->list->buckets[queue->bucket_index];

         if (queue->achievement_index >= bucket->num_achievements)
         {
            queue->achievement_index = 0;
            queue->bucket_index++;
            continue;
         }

         achievement = bucket->achievements[queue->achievement_index++];
         if (!achievement->badge_name[0])
            continue;

         if (queue->pass == 1)
         {
            /* Second pass - get all unlocked badges */
            url        = achievement->badge_url;
            next_badge = achievement->badge_name;
         }
         /* First pass - don't need locked badge for
          * achievement player has already unlocked */
         else if (achievement->unlock_time)
            continue;
         else
         {
            /* First pass - get locked badge */
            url = achievement->badge_locked_url;
            snprintf(badge_name, sizeof(badge_name), "%s_lock", achievement->badge_name);
            next_badge = badge_name;
         }

         break;
      }

      if (!next_badge)
      {
         if (--queue->outstanding_requests == 0)
         {
            if (queue->pass == 2)
            {
               /* all badges successfully loaded */
               get_rcheevos_locals()->badges_loaded = true;
            }

            done = true; /* destroy queue */
         }
      }

      /* If the badge already exists (download_badge returns false), continue
       * looping to the next item. otherwise, a download was queued, so break
       * out of the loop. */
      if (next_badge)
      {
         if (rcheevos_client_download_badge(queue, url, next_badge))
            break;
      }
   } while (next_badge);

   if (done)
   {
      /* queue complete */
      if (queue->count)
      {
         CHEEVOS_LOG(RCHEEVOS_TAG "Downloaded %u badges\n", queue->count);
      }
      rc_client_destroy_achievement_list(queue->list);

      get_rcheevos_locals()->badges_loading = false;
      free(queue);
   }
}

void rcheevos_client_download_placeholder_badge(void)
{
   char url[256] = "";

   if (rc_client_achievement_get_image_url(NULL, RC_CLIENT_ACHIEVEMENT_STATE_UNLOCKED, url, sizeof(url)) == RC_OK)
      rcheevos_client_download_badge(NULL, url, "00000");
}

void rcheevos_client_download_achievement_badges(rc_client_t* client)
{
   size_t i;
   rc_client_download_queue_t *queue = (rc_client_download_queue_t*)
      calloc(1, sizeof(*queue));

   /* NULL-check the calloc: the five field writes below NULL-deref
    * on OOM.  Function is void-returning; the user-visible
    * consequence of skipping on OOM is that badge textures don't
    * download this session (existing cached badges still display;
    * missing ones show the default placeholder).  Triggered again
    * next time the game is loaded. */
   if (!queue)
      return;

   queue->client = client;
   queue->game   = rc_client_get_game_info(client);
   queue->list   = rc_client_create_achievement_list(client,
      RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE_AND_UNOFFICIAL,
      RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_PROGRESS);
   queue->outstanding_requests = RCHEEVOS_CONCURRENT_BADGE_DOWNLOADS;

   for (i = 0; i < RCHEEVOS_CONCURRENT_BADGE_DOWNLOADS; i++)
      rcheevos_client_fetch_next_badge(queue);
}

#undef RCHEEVOS_CONCURRENT_BADGE_DOWNLOADS

static void rcheevos_client_download_user_badge(void)
{
   rcheevos_locals_t* rcheevos_locals = get_rcheevos_locals();

   const rc_client_user_t* user = rc_client_get_user_info(rcheevos_locals->client);
   if (user)
   {
      char badge_name[32];
      snprintf(badge_name, sizeof(badge_name), "u%u", rc_djb2(user->username));

      rcheevos_client_download_badge_from_url(user->avatar_url, badge_name);
   }
}

static void rcheevos_client_download_subset_badge(const char* badge_name)
{
   rcheevos_locals_t* rcheevos_locals = get_rcheevos_locals();

   const rc_client_game_t* game = rc_client_get_game_info(rcheevos_locals->client);
   if (game && strcmp(game->badge_name, &badge_name[1]) == 0)
   {
      rcheevos_client_download_badge_from_url(game->badge_url, badge_name);
   }
   else
   {
      rc_client_subset_list_t* subset_list = rc_client_create_subset_list(rcheevos_locals->client);
      uint32_t i;
      for (i = 0; i < subset_list->num_subsets; ++i)
      {
         if (strcmp(subset_list->subsets[i]->badge_name, &badge_name[1]) == 0)
         {
            rcheevos_client_download_badge_from_url(subset_list->subsets[i]->badge_url, badge_name);
            break;
         }
      }
      rc_client_destroy_subset_list(subset_list);
   }
}

static void rcheevos_client_download_achievement_badge(const char* badge_name, bool locked)
{
   /* have to find the achievement associated to badge_name, then fetch either badge_url
    * or badge_locked_url based on the locked parameter */
   rcheevos_locals_t* rcheevos_locals = get_rcheevos_locals();
   rc_client_achievement_list_t* list = rc_client_create_achievement_list(rcheevos_locals->client,
      RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE_AND_UNOFFICIAL,
      RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_PROGRESS);
   if (list)
   {
      const char* url = NULL;
      uint32_t i, j;
      for (i = 0; i < list->num_buckets && !url; i++)
      {
         for (j = 0; j < list->buckets[i].num_achievements; j++)
         {
            const rc_client_achievement_t* achievement = list->buckets[i].achievements[j];
            if (achievement && strcmp(achievement->badge_name, badge_name) == 0)
            {
               url = locked ? achievement->badge_locked_url : achievement->badge_url;
               break;
            }
         }
      }

      if (url)
      {
         char locked_badge_name[32];
         if (locked)
         {
            snprintf(locked_badge_name, sizeof(locked_badge_name), "%s_lock", badge_name);
            badge_name = locked_badge_name;
         }

         rcheevos_client_download_badge_from_url(url, badge_name);
      }

      rc_client_destroy_achievement_list(list);
   }
}

/* A badge file is missing locally: fetch it. Which URL depends on the
 * kind of badge, which the name's first letter says. */
void rcheevos_badge_request_download(const char* badge, bool locked)
{
   if (!badge || !badge[0])
      return;
   if (badge[0] == 'i')
      rcheevos_client_download_subset_badge(badge);
   else if (badge[0] == 'u')
      rcheevos_client_download_user_badge();
   else
      rcheevos_client_download_achievement_badge(badge, locked);
}
