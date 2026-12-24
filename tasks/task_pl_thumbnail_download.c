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
#include <file/file_path.h>
#include <net/net_http.h>
#if defined(__PS3__)
#include <streams/file_stream.h>
#endif

#include "tasks_internal.h"
#include "task_file_transfer.h"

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
   PL_THUMB_FLAG_OVERWRITE          = (1 << 0),
   PL_THUMB_FLAG_RIGHT_THUMB_EXISTS = (1 << 1),
   PL_THUMB_FLAG_LEFT_THUMB_EXISTS  = (1 << 2)
};

/* Watchdog for a pass waiting on its transfer: the transfer's callback
 * wakes the task, and the transfer ends itself when its peer stalls. */
#define PL_THUMB_HTTP_PARK_USEC 1000000

typedef struct pl_thumb_handle
{
   char *system;
   char *playlist_path;
   char *dir_thumbnails;
   playlist_t *playlist;
   /* The playlist read in flight, a share of the window a step */
   playlist_parse_t *pl_thumb_parse;
   gfx_thumbnail_path_data_t *thumbnail_path_data;
   retro_task_t *http_task;
   /* The file the transfer in flight writes, lent to its callback */
   char http_path[PATH_MAX_LENGTH];

   /* Captured on the main thread when the per-entry task is pushed:
    * its handler runs on the threaded task queue's worker and
    * resolves thumbnail paths from this, never from live settings. */
   gfx_thumbnail_dir_config_t thumb_dir_config;

   playlist_config_t playlist_config; /* size_t alignment */

   size_t list_size;
   size_t list_index;
   unsigned type_idx;

   /* Set by the transfer's callback on the main thread, read by the
    * handler on the worker. */
   retro_atomic_int_t http_done;
   /* The task's ident, for the callback's wake. */
   uint32_t ident;

   enum pl_thumb_status status;
   enum playlist_thumbnail_name_flags name_flags;

#if defined(__PS3__)
   /* thumbnails/<system>/names.txt, read once a handle: NULL when the
    * system has none */
   char *names;
   char names_system[NAME_MAX_LENGTH];
   /* This version's release, where the lists are (network_buildbot_url) */
   char names_url[NAME_MAX_LENGTH];
#endif

   uint8_t flags;
} pl_thumb_handle_t;

typedef struct pl_entry_id
{
   char *playlist_path;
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
      gfx_thumbnail_path_data_t *path_data, char *s, size_t len)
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
      if (gfx_thumbnail_get_content_dir(path_data, s, len) == 0)
         return NULL;
      return s;
   }
   return system;
}

#if defined(__PS3__)
/* Each line of names.txt is a digit of the folders that hold the image
 * (1 Named_Snaps, 2 Named_Titles, 4 Named_Boxarts) and its name without
 * ".png", as libretro-thumbnails spells it. */
/* Systems whose list was asked for this run, each followed by '\n'.
 * Only the task queue's worker reads or writes it. */
static char pl_thumb_names_asked[2048];

/* Fetches names.txt for @system to @path from the release
 * ("names-<system, '_' for ' '>.txt"), once a run: until it has
 * arrived, the label's own name is fetched, as without a list */
static void pl_thumb_names_fetch(pl_thumb_handle_t *pl_thumb,
      const char *system, const char *path)
{
   char url[PATH_MAX_LENGTH];
   char name[NAME_MAX_LENGTH + 16];
   char dir[PATH_MAX_LENGTH];
   char key[NAME_MAX_LENGTH + 1];
   size_t asked = strlen(pl_thumb_names_asked);

   if (!*pl_thumb->names_url)
      return;
   snprintf(key, sizeof(key), "%s\n", system);
   if (     strstr(pl_thumb_names_asked, key)
         || asked + strlen(key) >= sizeof(pl_thumb_names_asked))
      return;
   strlcpy(pl_thumb_names_asked + asked, key,
         sizeof(pl_thumb_names_asked) - asked);

   snprintf(name, sizeof(name), "names-%s.txt", system);
   string_replace_all_chars(name, ' ', '_');
   fill_pathname_join_special(url, pl_thumb->names_url, name, sizeof(url));
   fill_pathname_basedir(dir, path, sizeof(dir));
   if (!path_mkdir(dir))
      return;
   task_push_http_download_file(url, path, true, NULL, NULL, NULL);
}

static const char *pl_thumb_names(pl_thumb_handle_t *pl_thumb,
      const char *system)
{
   char path[PATH_MAX_LENGTH];
   void *buf   = NULL;
   int64_t len = 0;

   if (string_is_equal(pl_thumb->names_system, system))
      return pl_thumb->names;
   free(pl_thumb->names);
   pl_thumb->names = NULL;
   strlcpy(pl_thumb->names_system, system,
         sizeof(pl_thumb->names_system));
   fill_pathname_join_special(path, pl_thumb->dir_thumbnails, system,
         sizeof(path));
   fill_pathname_join_special(path, path, "names.txt", sizeof(path));
   if (filestream_read_file(path, &buf, &len) && len > 0)
      pl_thumb->names = (char*)buf;
   else
   {
      free(buf);
      pl_thumb_names_fetch(pl_thumb, system, path);
   }
   return pl_thumb->names;
}

/* Length of a name's title: up to its first " (" */
static size_t pl_thumb_title_len(const char *s, size_t len)
{
   size_t i;
   for (i = 0; i + 1 < len; i++)
      if (s[i] == ' ' && s[i + 1] == '(')
         return i;
   return len;
}

static bool pl_thumb_same_title(const char *a, const char *b, size_t len)
{
   size_t i;
   for (i = 0; i < len; i++)
      if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i]))
         return false;
   return true;
}

/* Whether @name's title is @title (case aside), or "The X - Y" written
 * as No-Intro's "X, The - Y" */
static bool pl_thumb_title_matches(const char *name, size_t name_len,
      const char *title, size_t title_len)
{
   size_t len = pl_thumb_title_len(name, name_len);
   size_t head;
   if (len == title_len)
      return pl_thumb_same_title(name, title, title_len);
   if (     title_len <= 4 || len != title_len + 1
         || !pl_thumb_same_title(title, "The ", 4))
      return false;
   /* head: "X", up to the subtitle's " - " */
   for (head = 4; head + 3 <= title_len; head++)
      if (!strncmp(title + head, " - ", 3))
         break;
   if (head + 3 > title_len)
      head = title_len;
   return pl_thumb_same_title(name, title + 4, head - 4)
      && !strncmp(name + head - 4, ", The", 5)
      && pl_thumb_same_title(name + head + 1, title + head,
            title_len - head);
}

/* No-Intro's spelling of a short region tag, or NULL */
static const char *pl_thumb_region(const char *tag, size_t len)
{
   static const char *map[][2] = {
      { "NA", "USA" },    { "US", "USA" },     { "JP", "Japan" },
      { "EU", "Europe" }, { "TW", "Taiwan" },  { "KR", "Korea" },
      { "FR", "France" }, { "DE", "Germany" }, { "ES", "Spain" },
      { "IT", "Italy" },  { "AU", "Australia" }, { "BR", "Brazil" },
      { "CN", "China" },  { "UK", "UK" },      { "NL", "Netherlands" },
      { "SE", "Sweden" }
   };
   size_t i;
   for (i = 0; i < ARRAY_SIZE(map); i++)
      if (len == 2 && !strncmp(tag, map[i][0], 2))
         return map[i][1];
   return NULL;
}

/* Lower is better: the label's own region, then USA, World, Europe and
 * Japan; releases with more tags (Rev, Beta, Proto) after plain ones */
static int pl_thumb_score(const char *name, size_t len, const char *region)
{
   static const char *order[] = { "USA", "World", "Europe", "Japan" };
   int score = 5 * 16;
   size_t i, region_len;
   const char *tag = name + pl_thumb_title_len(name, len);

   if (tag + 2 <= name + len)
   {
      tag += 2;
      region_len = 0;
      while (tag + region_len < name + len
            && tag[region_len] != ')' && tag[region_len] != ',')
         region_len++;
      if (region && strlen(region) == region_len
            && !strncmp(tag, region, region_len))
         score = 0;
      else
         for (i = 0; i < ARRAY_SIZE(order); i++)
            if (strlen(order[i]) == region_len
                  && !strncmp(tag, order[i], region_len))
            {
               score = (int)(i + 1) * 16;
               break;
            }
   }
   for (i = 0; i < len; i++)
      if (name[i] == '(')
         score++;
   return score;
}

/* Writes to @s the name, out of names.txt, of the image of type @bit
 * to fetch for @img (a label with ".png"): the label itself, else the
 * label with its short region tag in No-Intro's spelling, else the
 * best release with the same title. Returns false when there is none. */
static bool pl_thumb_resolve(const char *names, unsigned bit,
      const char *img, char *s, size_t len)
{
   char want[NAME_MAX_LENGTH];
   char want_rev[NAME_MAX_LENGTH];
   const char *region = NULL;
   const char *best   = NULL;
   const char *line;
   size_t best_len    = 0;
   int best_score     = 0;
   size_t img_len     = strlen(img);
   size_t title_len;

   if (img_len > 4 && string_is_equal(img + img_len - 4, ".png"))
      img_len -= 4;
   title_len  = pl_thumb_title_len(img, img_len);
   want[0]    = '\0';
   want_rev[0] = '\0';

   /* "Title (NA)" and "Title (NA, Rev 1)" */
   if (title_len + 4 < img_len)
   {
      const char *tag = img + title_len + 2;
      size_t tag_len  = 0;
      while (tag + tag_len < img + img_len
            && tag[tag_len] != ')' && tag[tag_len] != ',')
         tag_len++;
      if ((region = pl_thumb_region(tag, tag_len)))
      {
         const char *rev = strstr(tag, ", Rev ");
         snprintf(want, sizeof(want), "%.*s (%s)",
               (int)title_len, img, region);
         if (rev && rev < img + img_len)
         {
            size_t rev_len = 0;
            rev += 2;
            while (rev + rev_len < img + img_len
                  && rev[rev_len] != ')' && rev[rev_len] != ','
                  && rev[rev_len] != '-')
               rev_len++;
            while (rev_len && rev[rev_len - 1] == ' ')
               rev_len--;
            snprintf(want_rev, sizeof(want_rev), "%s (%.*s)",
                  want, (int)rev_len, rev);
         }
      }
   }

   for (line = names; *line; )
   {
      const char *end  = strchr(line, '\n');
      const char *name = line + 1;
      size_t name_len;
      if (!end)
         end = line + strlen(line);
      name_len = (size_t)(end - name);
      if (end > line && ((unsigned)(line[0] - '0') & bit))
      {
         if (name_len == img_len && !strncmp(name, img, img_len))
         {
            best = name;
            best_len = name_len;
            break;
         }
         if (*want_rev && name_len == strlen(want_rev)
               && !strncmp(name, want_rev, name_len))
            best_score = -2, best = name, best_len = name_len;
         else if (best_score > -2 && *want
               && name_len == strlen(want) && !strncmp(name, want, name_len))
            best_score = -1, best = name, best_len = name_len;
         else if (     best_score >= 0
               && pl_thumb_title_matches(name, name_len, img, title_len))
         {
            int score = pl_thumb_score(name, name_len, region);
            if (!best || score < best_score)
               best_score = score, best = name, best_len = name_len;
         }
      }
      line = *end ? end + 1 : end;
   }

   if (!best || best_len + 5 > len)
      return false;
   memcpy(s, best, best_len);
   strlcpy(s + best_len, ".png", len - best_len);
   return true;
}
#endif

/* Fetches local and remote paths for current thumbnail
 * of current type */
static bool task_pl_thumbnail_get_thumbnail_paths(
   pl_thumb_handle_t *pl_thumb,
   char *path, size_t path_size,
   char *s, size_t len)
{
   char content_dir[DIR_MAX_LENGTH];
   char tmp_buf[PATH_MAX_LENGTH];
   const char *img_name    = NULL;
   const char *sub_dir     = NULL;
   const char *system_name = NULL;

   content_dir[0]          = '\0';

   if (!pl_thumb->thumbnail_path_data)
      return false;

   if (!pl_thumb->dir_thumbnails || !*pl_thumb->dir_thumbnails)
      return false;

   /* Extract required strings */
   if (!gfx_thumbnail_get_img_name(pl_thumb->thumbnail_path_data, &img_name, pl_thumb->name_flags))
      return false;
   if (!gfx_thumbnail_get_sub_directory(pl_thumb->type_idx, &sub_dir))
      return false;
   if (!(system_name = pl_thumb_system_name(pl_thumb->thumbnail_path_data,
         content_dir, sizeof(content_dir))))
      return false;

   /* Generate local path */
   fill_pathname_join_special(path, pl_thumb->dir_thumbnails,
         system_name, path_size);
   fill_pathname_join_special(tmp_buf, path, sub_dir, sizeof(tmp_buf));
   fill_pathname_join_special(path, tmp_buf, img_name, path_size);

   if (!path || !*path)
      return false;

   /* Generate remote path, in tmp_buf, which the local one is done
    * with; one longer than that is not encoded, as the encoding of it
    * would not fit in @s either */
#if defined(__PS3__)
   /* thumbnails.libretro.com served no files on 18 December 2026; the
    * libretro-thumbnails repositories hold the same ones, one per
    * system, named with '_' for ' ' */
   {
      char repo[NAME_MAX_LENGTH];
      char remote[NAME_MAX_LENGTH];
      const char *names = pl_thumb_names(pl_thumb, system_name);
      /* The local file keeps the label's name, which the menu looks
       * for; the image fetched for it is the label's match in the
       * repository's names, so "(NA)" finds "(USA)" and a title missing
       * in one region finds another */
      if (names)
      {
         if (!pl_thumb_resolve(names, 1u << (pl_thumb->type_idx - 1),
                  img_name, remote, sizeof(remote)))
            return false;
         img_name = remote;
      }
      strlcpy(repo, system_name, sizeof(repo));
      string_replace_all_chars(repo, ' ', '_');
      if ((size_t)snprintf(tmp_buf, sizeof(tmp_buf),
               "https://raw.githubusercontent.com/libretro-thumbnails/%s/master/%s/%s",
               repo, sub_dir, img_name) >= sizeof(tmp_buf))
         return false;
   }
#else
   if ((size_t)snprintf(tmp_buf, sizeof(tmp_buf), "%s/%s/%s/%s",
            FILE_PATH_CORE_THUMBNAILS_URL,
            system_name, sub_dir, img_name) >= sizeof(tmp_buf))
      return false;
#endif

   net_http_urlencode_full(s, tmp_buf, len);

   return s && *s;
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

   if (!pl_thumb)
      return;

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

   /* Logged from the handle's path while the task still waits on this
    * callback, so the path is still this transfer's */
   if (err && *err)
      RARCH_ERR("[Thumbnail] Download \"%s\" failed: %s\n",
            pl_thumb->http_path, err);
   else
      RARCH_LOG("[Thumbnail] Download \"%s\".\n", pl_thumb->http_path);

   /* Once this is seen the task may free pl_thumb */
   ident = pl_thumb->ident;
   retro_atomic_store_release_int(&pl_thumb->http_done, 1);
   task_queue_wake(ident);
}

/* Download thumbnail of the current type for the current
 * playlist entry */
static void download_pl_thumbnail(pl_thumb_handle_t *pl_thumb)
{
   char url[2048];
   char *slash;

   url[0] = '\0';

   /* Check if paths are valid */
   if (!task_pl_thumbnail_get_thumbnail_paths(pl_thumb,
            pl_thumb->http_path, sizeof(pl_thumb->http_path),
            url,  sizeof(url)))
      return;

   /* Only download missing thumbnails */
   if (     path_is_valid(pl_thumb->http_path)
         && !(pl_thumb->flags & PL_THUMB_FLAG_OVERWRITE))
      return;

   /* The body is streamed straight to the file as it arrives, so the
    * output directory has to exist before the transfer starts: made
    * from the path itself, cut at its last separator for the call */
   if (     (slash = find_last_slash(pl_thumb->http_path))
         && slash > pl_thumb->http_path)
   {
      char c   = *slash;
      bool ok;
      *slash   = '\0';
      ok       = path_mkdir(pl_thumb->http_path);
      *slash   = c;
      if (!ok)
      {
         RARCH_ERR("[Thumbnail] Download \"%s\" failed: %s\n",
               pl_thumb->http_path,
               msg_hash_to_str(MSG_FAILED_TO_CREATE_THE_DIRECTORY));
         return;
      }
   }

   /* A transfer that cannot start leaves nothing to wait for; one that
    * fails just means the file is missing from the server */
   retro_atomic_store_release_int(&pl_thumb->http_done, 0);
   if (!(pl_thumb->http_task = (retro_task_t*)task_push_http_download_file(
         url, pl_thumb->http_path, true, NULL,
         cb_http_task_download_pl_thumbnail, pl_thumb)))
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

static void free_pl_thumb_handle(pl_thumb_handle_t *pl_thumb)
{
   if (pl_thumb->system)
   {
      free(pl_thumb->system);
      pl_thumb->system = NULL;
   }

   if (pl_thumb->playlist_path)
   {
      free(pl_thumb->playlist_path);
      pl_thumb->playlist_path = NULL;
   }

   if (pl_thumb->dir_thumbnails)
   {
      free(pl_thumb->dir_thumbnails);
      pl_thumb->dir_thumbnails = NULL;
   }

#if defined(__PS3__)
   free(pl_thumb->names);
   pl_thumb->names = NULL;
#endif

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

   if (pl_thumb->thumbnail_path_data)
   {
      free(pl_thumb->thumbnail_path_data);
      pl_thumb->thumbnail_path_data = NULL;
   }

   free(pl_thumb);
   pl_thumb = NULL;
}

/* Not in the handler: a finder reads the handle until the task retires */
static void task_pl_thumb_free(retro_task_t *task)
{
   pl_thumb_handle_t *pl_thumb = NULL;
   if (task && (pl_thumb = (pl_thumb_handle_t*)task->state))
      free_pl_thumb_handle(pl_thumb);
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
      pl_thumb_handle_t *pl_thumb, nbio_budget_t *b)
{
   enum playlist_thumbnail_name_flags next_flag = PLAYLIST_THUMBNAIL_FLAG_INVALID;

   switch (pl_thumb->status)
   {
      case PL_THUMB_BEGIN:
         /* Load playlist */
         if (!path_is_valid(pl_thumb->playlist_config.path))
            goto task_finished;

         if (!(pl_thumb->pl_thumb_parse = playlist_parse_begin(
               &pl_thumb->playlist_config)))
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

         /* Initialise thumbnail path data */
         if (!(pl_thumb->thumbnail_path_data = gfx_thumbnail_path_init()))
            goto task_finished;

         if (!gfx_thumbnail_set_system(
                  pl_thumb->thumbnail_path_data,
                  pl_thumb->system, pl_thumb->playlist))
            goto task_finished;

         /* All good - can start iterating */
         pl_thumb->status = PL_THUMB_ITERATE_ENTRY;
         break;
      case PL_THUMB_ITERATE_ENTRY:
         /* Set current thumbnail content */
         if (gfx_thumbnail_set_content_playlist(
                  pl_thumb->thumbnail_path_data, pl_thumb->playlist, pl_thumb->list_index))
         {
            /* Update progress display */
            task_free_title(task);
            if (*pl_thumb->thumbnail_path_data->content_label)
               task_set_title(task, strdup(pl_thumb->thumbnail_path_data->content_label));
            else
               task_set_title(task, strdup(""));
            task_set_progress(task, (pl_thumb->list_index * 100) / pl_thumb->list_size);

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
         task_set_progress(task, 100);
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
      r = pl_thumb_step(task, pl_thumb, &b);
   } while (   r == PL_THUMB_STEP_ON
            && !pl_thumb->http_task
            && pl_thumb_within_budget(&b));
   task_nbio_slice_close(&b);
   if (r != PL_THUMB_STEP_DONE)
      return;

task_finished:
   /* Here, not in cleanup on the main thread; the finder reads only
    * playlist_config */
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
         pl_thumb->playlist_config.path);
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
   retro_task_t *task            = task_init();
   pl_thumb_handle_t *pl_thumb   = (pl_thumb_handle_t*)calloc(1, sizeof(pl_thumb_handle_t));

   /* Sanity check */
   if (!playlist_config || !task || !pl_thumb)
      goto error;

   if (   (!system || !*system)
       || (!*playlist_config->path)
       || (!dir_thumbnails || !*dir_thumbnails))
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
      goto error;

   /* Configure handle */
   if (!playlist_config_copy(playlist_config, &pl_thumb->playlist_config))
      goto error;

   pl_thumb->system              = strdup(system);
   pl_thumb->playlist_path       = NULL;
   pl_thumb->dir_thumbnails      = strdup(dir_thumbnails);
#if defined(__PS3__)
   strlcpy(pl_thumb->names_url,
         config_get_ptr()->paths.network_buildbot_url,
         sizeof(pl_thumb->names_url));
#endif
   pl_thumb->playlist            = NULL;
   pl_thumb->thumbnail_path_data = NULL;
   pl_thumb->http_task           = NULL;
   pl_thumb->ident               = task->ident;
   retro_atomic_int_init(&pl_thumb->http_done, 0);
   pl_thumb->list_size           = 0;
   pl_thumb->list_index          = 0;
   pl_thumb->type_idx            = 1;
   pl_thumb->status              = PL_THUMB_BEGIN;

   /* Configure task */
   task->handler                 = task_pl_thumbnail_download_handler;
   task->state                   = pl_thumb;
   task->cleanup                 = task_pl_thumb_free;
   task->title                   = strdup(system);
   task->progress                = 0;
   task->progress_cb             = task_window_progress_cb;
   task->flags                  |= RETRO_TASK_FLG_ALTERNATIVE_LOOK;

   task_queue_push(task);

   return true;

error:
   if (task)
   {
      free(task);
      task = NULL;
   }

   if (pl_thumb)
   {
      free(pl_thumb);
      pl_thumb = NULL;
   }

   return false;
}

/*************************************/
/* Playlist Entry Thumbnail Download */
/*************************************/

#if defined(RARCH_INTERNAL) && defined(HAVE_MENU)
/* A short-name download shows only for an entry it matches. */
static void pl_thumb_note_short_name(pl_thumb_handle_t *pl_thumb)
{
   char content_dir[DIR_MAX_LENGTH];
   char path[PATH_MAX_LENGTH];
   unsigned type_idx;
   gfx_thumbnail_path_data_t *pd = pl_thumb->thumbnail_path_data;
   const char *system_name       = pl_thumb_system_name(pd,
         content_dir, sizeof(content_dir));

   if (!system_name || !*pd->content_img_short)
      return;
   for (type_idx = 1; type_idx <= 3; type_idx++)
   {
      size_t _len;
      const char *sub_dir = NULL;
      if (!gfx_thumbnail_get_sub_directory(type_idx, &sub_dir))
         continue;
      fill_pathname_join_special_ext(path, pl_thumb->dir_thumbnails,
            system_name, sub_dir, "", sizeof(path));
      _len = fill_pathname_slash(path, sizeof(path));
      strlcpy(path + _len, pd->content_img_short, sizeof(path) - _len);
      if (path_is_valid(path))
         task_pl_thumbnail_match_note_download(pl_thumb->playlist_path,
               pd->content_path, pd->content_label, system_name,
               gfx_thumbnail_result_type_of(sub_dir), pd->content_img_short,
               pl_thumb->thumb_dir_config.playlist_allow_non_png,
               pl_thumb->thumb_dir_config.playlist_thumbnail_other_regions);
   }
}
#endif

static void cb_task_pl_entry_thumbnail_refresh_menu(
      retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
#if defined(RARCH_INTERNAL) && defined(HAVE_MENU)
   const char *a = NULL;
   pl_thumb_handle_t *pl_thumb     = NULL;
   bool do_refresh                 = false;
   playlist_t *current_playlist    = playlist_get_cached();
   menu_handle_t *menu             = menu_state_get_ptr()->driver_data;
#ifdef HAVE_MATERIALUI
   const char *menu_driver         = menu_driver_ident();
#endif

   if (!task)
      return;

   pl_thumb                        = (pl_thumb_handle_t*)task->state;

   if (!pl_thumb || !pl_thumb->thumbnail_path_data)
      return;

   if (pl_thumb->name_flags & PLAYLIST_THUMBNAIL_FLAG_SHORT_NAME)
      pl_thumb_note_short_name(pl_thumb);

   /* Only refresh if current playlist hasn't changed,
    * and menu selection pointer is on the same entry
    * (Note: this is crude, but it's sufficient to prevent
    * 'refresh' from getting spammed when switching
    * playlists or scrolling through one playlist at
    * maximum speed with on demand downloads enabled)
    * NOTE: GLUI requires special treatment, since
    * it displays multiple thumbnails at a time... */
   if (!current_playlist || !menu)
      return;
   a = playlist_get_conf_path(current_playlist);
   if (!a || !*a)
      return;

#ifdef HAVE_MATERIALUI
   if (menu_driver && !strcmp(menu_driver, "glui"))
   {
      if (!string_is_equal(pl_thumb->playlist_path, a))
         return;
   }
   else
#endif
   {
      if (!string_is_equal(pl_thumb->playlist_path, a))
         return;
   }

   /* Only refresh if left/right thumbnails did not exist
    * when the task began, but do exist now
    * (with the caveat that we must also refresh if existing
    * files have been overwritten) */

   if (   !(pl_thumb->flags & PL_THUMB_FLAG_RIGHT_THUMB_EXISTS)
         ||(pl_thumb->flags & PL_THUMB_FLAG_OVERWRITE))
      if (gfx_thumbnail_update_path(pl_thumb->thumbnail_path_data, GFX_THUMBNAIL_RIGHT))
      {
         if (*pl_thumb->thumbnail_path_data->right_path)
            do_refresh = path_is_valid(pl_thumb->thumbnail_path_data->right_path);
      }

   if (!do_refresh)
      if (    !(pl_thumb->flags & PL_THUMB_FLAG_LEFT_THUMB_EXISTS)
            || (pl_thumb->flags & PL_THUMB_FLAG_OVERWRITE))
      {
         if (gfx_thumbnail_update_path(pl_thumb->thumbnail_path_data, GFX_THUMBNAIL_LEFT))
         {
            if (*pl_thumb->thumbnail_path_data->left_path)
               do_refresh = path_is_valid(pl_thumb->thumbnail_path_data->left_path);
         }
      }

   if (do_refresh)
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      unsigned i                 = (unsigned)pl_thumb->list_index;
      if (     menu_st->driver_ctx
            && menu_st->driver_ctx->refresh_thumbnail_image)
         menu_st->driver_ctx->refresh_thumbnail_image(
               menu_st->userdata, i);

   }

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
      case PL_THUMB_BEGIN:
         /* Check whether current right/left thumbnails
          * already exist (required for menu refresh callback) */
         pl_thumb->flags &= ~PL_THUMB_FLAG_RIGHT_THUMB_EXISTS;
         pl_thumb->flags &= ~PL_THUMB_FLAG_LEFT_THUMB_EXISTS;

         if (gfx_thumbnail_update_path_cfg(pl_thumb->thumbnail_path_data,
                  GFX_THUMBNAIL_RIGHT, &pl_thumb->thumb_dir_config))
         {
            if (     *pl_thumb->thumbnail_path_data->right_path
                  && path_is_valid(pl_thumb->thumbnail_path_data->right_path))
               pl_thumb->flags |= PL_THUMB_FLAG_RIGHT_THUMB_EXISTS;
         }

         if (gfx_thumbnail_update_path_cfg(pl_thumb->thumbnail_path_data,
                  GFX_THUMBNAIL_LEFT, &pl_thumb->thumb_dir_config))
         {
            if (     *pl_thumb->thumbnail_path_data->left_path
                  && path_is_valid(pl_thumb->thumbnail_path_data->left_path))
               pl_thumb->flags |= PL_THUMB_FLAG_LEFT_THUMB_EXISTS;
         }

         /* Set task title */
         task_free_title(task);
         if (*pl_thumb->thumbnail_path_data->content_label)
            task_set_title(task, strdup(pl_thumb->thumbnail_path_data->content_label));
         else
            task_set_title(task, strdup(""));
         task_set_progress(task, 0);

         /* All good - can start iterating */
         pl_thumb->status = PL_THUMB_ITERATE_TYPE;
         break;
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

bool task_push_pl_entry_thumbnail_download(
      const char *system,
      playlist_t *playlist,
      unsigned idx,
      bool overwrite,
      bool mute)
{
   task_finder_data_t find_data;
   const char *a = NULL;
   settings_t *settings          = config_get_ptr();
   retro_task_t *task            = task_init();
   pl_thumb_handle_t *pl_thumb   = (pl_thumb_handle_t*)calloc(1, sizeof(pl_thumb_handle_t));
   pl_entry_id_t *entry_id       = (pl_entry_id_t*)malloc(sizeof(pl_entry_id_t));
   char *playlist_path           = NULL;
   gfx_thumbnail_path_data_t *
         thumbnail_path_data     = NULL;
   const char *dir_thumbnails    = NULL;
   enum playlist_thumbnail_name_flags next_flag = PLAYLIST_THUMBNAIL_FLAG_INVALID;

   /* Sanity check */
   if (!settings || !task || !pl_thumb || !playlist || !entry_id)
      goto error;

   dir_thumbnails                = settings->paths.directory_thumbnails;

   a = playlist_get_conf_path(playlist);
   if (   (!system || !*system)
       || (!dir_thumbnails || !*dir_thumbnails)
       || (!a || !*a))
      goto error;

   if (idx >= playlist_size(playlist))
      goto error;

   /* Only parse supported playlist types */
   if (string_ends_with_size(system, "_history",
            strlen(system),
            STRLEN_CONST("_history")
            ))
      goto error;

   /* Copy playlist path
    * (required for task finder and menu refresh functionality) */
   playlist_path                 = strdup(a);

   /* Concurrent download of thumbnails for the same
    * playlist entry is not allowed */
   entry_id->playlist_path       = playlist_path;
   entry_id->idx                 = idx;

   find_data.func                = task_pl_entry_thumbnail_finder;
   find_data.userdata            = (void*)entry_id;

   if (task_queue_find(&find_data))
      goto error;

   free(entry_id);
   entry_id = NULL;

   /* Initialise thumbnail path data
    * > Have to do this here rather than in the
    *   task handler to avoid thread race conditions */
   thumbnail_path_data = gfx_thumbnail_path_init();

   if (!thumbnail_path_data)
      goto error;

   if (!gfx_thumbnail_set_system(
         thumbnail_path_data, system, playlist))
      goto error;

   if (!gfx_thumbnail_set_content_playlist(
         thumbnail_path_data, playlist, idx))
      goto error;

   /* Apply flexible thumbnail naming: ROM file name - database name - short name */
   next_flag = playlist_get_next_thumbnail_name_flag(playlist,idx);
   playlist_update_thumbnail_name_flag(playlist, idx, next_flag);
   /* Skip over full name if not enabled. */
   if (next_flag == PLAYLIST_THUMBNAIL_FLAG_FULL_NAME && !settings->bools.playlist_use_filename)
   {
      next_flag = playlist_get_next_thumbnail_name_flag(playlist,idx);
      playlist_update_thumbnail_name_flag(playlist, idx, next_flag);
   }
   if (next_flag == PLAYLIST_THUMBNAIL_FLAG_NONE)
   {
      const char *_msg = msg_hash_to_str(MSG_NO_THUMBNAIL_DOWNLOAD_POSSIBLE);
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      goto error;

   }

   /* Configure handle
    * > Note: playlist_config is unused by this task */
   pl_thumb->system              = NULL;
   pl_thumb->playlist_path       = playlist_path;
   pl_thumb->dir_thumbnails      = strdup(dir_thumbnails);
#if defined(__PS3__)
   strlcpy(pl_thumb->names_url,
         config_get_ptr()->paths.network_buildbot_url,
         sizeof(pl_thumb->names_url));
#endif
   pl_thumb->playlist            = NULL;
   pl_thumb->thumbnail_path_data = thumbnail_path_data;
   pl_thumb->http_task           = NULL;
   pl_thumb->ident               = task->ident;
   retro_atomic_int_init(&pl_thumb->http_done, 0);
   pl_thumb->list_size           = playlist_size(playlist);
   pl_thumb->list_index          = idx;
   pl_thumb->type_idx            = 1;
   pl_thumb->name_flags          = next_flag;
   pl_thumb->status              = PL_THUMB_BEGIN;
   gfx_thumbnail_dir_config_capture(&pl_thumb->thumb_dir_config);

   if (overwrite)
      pl_thumb->flags            = PL_THUMB_FLAG_OVERWRITE;

   /* Configure task */
   task->handler                 = task_pl_entry_thumbnail_download_handler;
   task->state                   = pl_thumb;
   task->title                   = strdup(system);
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

   if (task)
   {
      free(task);
      task = NULL;
   }

   if (pl_thumb)
   {
      free(pl_thumb);
      pl_thumb = NULL;
   }

   if (entry_id)
   {
      free(entry_id);
      entry_id = NULL;
   }

   if (playlist_path)
   {
      free(playlist_path);
      playlist_path = NULL;
   }

   if (thumbnail_path_data)
   {
      free(thumbnail_path_data);
      thumbnail_path_data = NULL;
   }

   return false;
}
