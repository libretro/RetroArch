/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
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
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <compat/strl.h>
#include <file/file_path.h>
#ifdef HAVE_COMPRESSION
#include <file/archive_file.h>
#endif
#include <lists/string_list.h>
#include <net/net_http.h>
#include <queues/task_queue.h>
#include <retro_atomic.h>
#include <streams/file_stream.h>
#include <streams/interface_stream.h>
#include <string/stdstring.h>

#include "tasks_internal.h"
#include "task_file_transfer.h"
#include "../file_path_special.h"
#include "../verbosity.h"
#ifdef HAVE_LIBRETRODB
#include "../database_info.h"
#include "task_database_cue.h"
#endif

#define BACKDROP_DL_PARK_USEC 1000000
/* Content up to this size is hashed whole, as the scanner does for
 * cartridges; anything bigger without a serial is only named */
#define BACKDROP_DL_CRC_MAX   (64 * 1024 * 1024)
#define BACKDROP_DL_SYSTEMS   8
/* libretro's server, then its GitHub mirror of the same art */
#define BACKDROP_DL_HOSTS     2
/* Repository symlinks followed for one name */
#define BACKDROP_DL_LINKS     4

enum backdrop_dl_status
{
   BACKDROP_DL_IDENTIFY = 0,
   BACKDROP_DL_LOOKUP,
   BACKDROP_DL_FETCH,
   BACKDROP_DL_WAIT,
   BACKDROP_DL_END
};

typedef struct backdrop_dl
{
   retro_task_t *http_task;
   retro_atomic_int_t http_done;
   retro_atomic_int_t http_ok;
   uint32_t ident;
   uint32_t crc;
   unsigned system_count;
   unsigned cur;      /* system looked up, or fetched from */
   unsigned host;
   unsigned links;    /* symlinks followed for this name */
   int matched;       /* system the database named the game in, or -1 */
   enum backdrop_dl_status status;
   char systems[BACKDROP_DL_SYSTEMS][NAME_MAX_LENGTH];
   char content[PATH_MAX_LENGTH];
   char stem[NAME_MAX_LENGTH];
   char out[PATH_MAX_LENGTH];
   char part[PATH_MAX_LENGTH]; /* the download, until it is checked */
   char rdb_dir[DIR_MAX_LENGTH];
   char name[NAME_MAX_LENGTH];
   char link[NAME_MAX_LENGTH]; /* a symlink's target, while followed */
   char file[NAME_MAX_LENGTH]; /* the file name last asked for */
   char serial[256];
   char path[PATH_MAX_LENGTH];
   char url[2048];
} backdrop_dl_t;

/* A disc's serial, else the CRC of a cartridge or archive member */
static void backdrop_dl_identify(backdrop_dl_t *dl)
{
   const char *ext = path_get_extension(dl->content);
#ifdef HAVE_LIBRETRODB
   uint64_t size   = 0;
   uint8_t regions = 0;

   dl->serial[0]   = '\0';
   if (string_is_equal_noncase(ext, "cue"))
      task_database_cue_get_serial(dl->content, dl->serial,
            sizeof(dl->serial), &size);
   else if (string_is_equal_noncase(ext, "gdi"))
      task_database_gdi_get_serial(dl->content, dl->serial,
            sizeof(dl->serial), &size);
   else if (string_is_equal_noncase(ext, "chd"))
      task_database_chd_get_serial(dl->content, dl->serial,
            sizeof(dl->serial), &size, &regions);
   else if (string_is_equal_noncase(ext, "pbp"))
      task_database_pbp_get_serial(dl->content, dl->serial,
            sizeof(dl->serial), &size);
   else if (string_is_equal_noncase(ext, "cso"))
      task_database_ciso_get_serial(dl->content, dl->serial,
            sizeof(dl->serial), &size);
   else if (string_is_equal_noncase(ext, "iso"))
      intfstream_file_get_serial(dl->content, 0, INT64_MAX, dl->serial,
            sizeof(dl->serial), &size);
   if (*dl->serial)
      return;
#endif

#ifdef HAVE_COMPRESSION
   if (     path_contains_compressed_file(dl->content)
         || path_is_compressed_file(dl->content))
   {
      dl->crc = file_archive_get_file_crc32(dl->content);
      return;
   }
#endif
   if (path_get_size(dl->content) <= BACKDROP_DL_CRC_MAX)
   {
      intfstream_t *fd = intfstream_open_file(dl->content,
            RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
      if (fd)
      {
         if (!intfstream_get_crc(fd, &dl->crc))
            dl->crc = 0;
         intfstream_close(fd);
      }
   }
   (void)ext;
}

#ifdef HAVE_LIBRETRODB
/* The game's name in @system's database, as the scanner finds it */
static bool backdrop_dl_lookup(backdrop_dl_t *dl, const char *system)
{
   char query[600];
   database_info_list_t *list = NULL;
   bool found                 = false;

   fill_pathname_join_special(dl->path, dl->rdb_dir, system,
         sizeof(dl->path));
   strlcat(dl->path, ".rdb", sizeof(dl->path));
   if (!path_is_valid(dl->path))
      return false;

   if (*dl->serial)
   {
      char *hex = bin_to_hex_alloc((const uint8_t*)dl->serial,
            strlen(dl->serial));
      if (!hex)
         return false;
      if ((size_t)snprintf(query, sizeof(query), "{'serial': b'%s'}",
               hex) >= sizeof(query))
      {
         free(hex);
         return false;
      }
      free(hex);
   }
   else if (dl->crc)
      snprintf(query, sizeof(query), "{crc:b\"%08lX\"}",
            (unsigned long)dl->crc);
   else
      return false;

   if (     (list = database_info_list_new_filtered(dl->path, query,
                  DB_EXTRACT_NAME))
         && list->count
         && list->list[0].name
         && *list->list[0].name)
   {
      strlcpy(dl->name, list->list[0].name, sizeof(dl->name));
      found = true;
   }
   if (list)
      database_info_list_free(list);
   return found;
}
#endif

/* The box art URL of @name in @system on the current host */
static bool backdrop_dl_url(backdrop_dl_t *dl, const char *system,
      const char *name)
{
   char *file = dl->file;
   char repo[NAME_MAX_LENGTH];
   char *p;
   int n;

   /* The server's names follow the thumbnail convention: these
    * characters become underscores (gfx_thumbnail_get_img_name) */
   strlcpy(file, name, sizeof(dl->file));
   while ((p = strpbrk(file, "&*/:`\"<>?\\|")))
      *p = '_';

   if (dl->host == 0)
      n = snprintf(dl->path, sizeof(dl->path), "%s/%s/Named_Boxarts/%s.png",
            FILE_PATH_CORE_THUMBNAILS_URL, system, file);
   else
   {
      /* A system's GitHub repository is its name with '_' for ' ' */
      strlcpy(repo, system, sizeof(repo));
      for (p = repo; *p; p++)
         if (*p == ' ')
            *p = '_';
      n = snprintf(dl->path, sizeof(dl->path),
            "https://raw.githubusercontent.com/libretro-thumbnails/%s/master/Named_Boxarts/%s.png",
            repo, file);
   }
   if (n < 0 || (size_t)n >= sizeof(dl->path))
      return false;
   net_http_urlencode_full(dl->url, dl->path, sizeof(dl->url));
   return *dl->url != '\0';
}

/* 1 when the download is a whole PNG; 2 when it is a repository
 * symlink, as the GitHub mirror serves one: its target's name, now in
 * dl->link; 0 for anything else, such as a cut file or a link to
 * itself */
static int backdrop_dl_check(backdrop_dl_t *dl)
{
   static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
   void *buf   = NULL;
   int64_t len = 0;
   int ret     = 0;
   const uint8_t *b;

   if (!filestream_read_file(dl->part, &buf, &len) || !buf)
      return 0;
   b = (const uint8_t*)buf;
   if (len >= 8 && !memcmp(b, sig, sizeof(sig)))
   {
      /* IHDR first, then chunks that fit the file up to IEND */
      size_t pos = 8;
      while (pos + 12 <= (size_t)len)
      {
         uint32_t n = ((uint32_t)b[pos]     << 24)
                    | ((uint32_t)b[pos + 1] << 16)
                    | ((uint32_t)b[pos + 2] <<  8)
                    |  (uint32_t)b[pos + 3];
         if (n > (size_t)len - pos - 12)
            break;
         if (pos == 8 && memcmp(b + pos + 4, "IHDR", 4))
            break;
         if (!memcmp(b + pos + 4, "IEND", 4))
         {
            ret = 1;
            break;
         }
         pos += 12 + n;
      }
   }
   else if (len > 4 && (size_t)len < sizeof(dl->link))
   {
      char target[NAME_MAX_LENGTH];
      const char *base;
      char *end;
      size_t i;

      strlcpy(target, (const char*)b, sizeof(target));
      string_trim_whitespace_right(target);
      for (i = 0; target[i]; i++)
         if ((unsigned char)target[i] < 0x20)
            break;
      base = path_basename(target);
      if (     !target[i]
            && (end = (char*)strrchr(base, '.'))
            && string_is_equal_noncase(end, ".png")
            && end > base)
      {
         *end = '\0';
         if (!string_is_equal(base, dl->file))
         {
            strlcpy(dl->link, base, sizeof(dl->link));
            ret = 2;
         }
      }
   }
   free(buf);
   return ret;
}

static void cb_http_backdrop_dl(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   http_transfer_data_t *data = (http_transfer_data_t*)task_data;
   backdrop_dl_t *dl          = (backdrop_dl_t*)user_data;
   uint32_t ident;

   if (!dl)
      return;
   if (!(err && *err) && data && data->status == 200)
      retro_atomic_store_release_int(&dl->http_ok, 1);
   /* Once this is seen the task may free dl */
   ident = dl->ident;
   retro_atomic_store_release_int(&dl->http_done, 1);
   task_queue_wake(ident);
}

/* The next (system, name, host) to try: the database's match on each
 * host, or without one the file's own name in each system */
static bool backdrop_dl_next(backdrop_dl_t *dl)
{
   dl->links   = 0;
   *dl->link   = '\0';
   if (++dl->host < BACKDROP_DL_HOSTS)
      return true;
   dl->host = 0;
   if (dl->matched >= 0)
      return false;
   return ++dl->cur < dl->system_count;
}

static void backdrop_dl_fetch(retro_task_t *task, backdrop_dl_t *dl)
{
   const char *system = dl->systems[dl->matched >= 0
      ? (unsigned)dl->matched : dl->cur];
   const char *name   = *dl->link   ? dl->link
                      : dl->matched >= 0 ? dl->name : dl->stem;

   if (!backdrop_dl_url(dl, system, name))
   {
      if (!backdrop_dl_next(dl))
         dl->status = BACKDROP_DL_END;
      return;
   }
   retro_atomic_store_release_int(&dl->http_done, 0);
   retro_atomic_store_release_int(&dl->http_ok, 0);
   if (!(dl->http_task = (retro_task_t*)task_push_http_download_file(
         dl->url, dl->part, true, NULL, cb_http_backdrop_dl, dl)))
      retro_atomic_store_release_int(&dl->http_done, 1);
   dl->status = BACKDROP_DL_WAIT;
}

/* Whether the transfer started has yet to call back; it writes into
 * dl, so dl outlives it even when the task is cancelled */
static bool backdrop_dl_http_pending(retro_task_t *task, backdrop_dl_t *dl)
{
   if (dl->http_task && !retro_atomic_load_acquire_int(&dl->http_done))
   {
      task_queue_park(task, BACKDROP_DL_PARK_USEC);
      return true;
   }
   dl->http_task = NULL;
   return false;
}

static void task_backdrop_dl_handler(retro_task_t *task)
{
   backdrop_dl_t *dl = (backdrop_dl_t*)task->state;
   bool ok           = false;

   if (!dl)
      goto finished;

   if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
   {
      if (backdrop_dl_http_pending(task, dl))
         return;
      goto finished;
   }

   switch (dl->status)
   {
      case BACKDROP_DL_IDENTIFY:
         /* The body is streamed into the file, so its folder must exist */
         fill_pathname_parent_dir(dl->path, dl->out, sizeof(dl->path));
         if (!path_is_directory(dl->path) && !path_mkdir(dl->path))
         {
            dl->status = BACKDROP_DL_END;
            return;
         }
         backdrop_dl_identify(dl);
         dl->status = BACKDROP_DL_LOOKUP;
         return;
      case BACKDROP_DL_LOOKUP:
#ifdef HAVE_LIBRETRODB
         /* One database per pass */
         if (dl->cur < dl->system_count)
         {
            if (backdrop_dl_lookup(dl, dl->systems[dl->cur]))
            {
               dl->matched = (int)dl->cur;
               RARCH_LOG("[Backdrop] \"%s\" is \"%s\" in \"%s\".\n",
                     dl->stem, dl->name, dl->systems[dl->cur]);
               dl->status  = BACKDROP_DL_FETCH;
            }
            else
               dl->cur++;
            return;
         }
#endif
         dl->cur    = 0;
         dl->status = dl->system_count ? BACKDROP_DL_FETCH : BACKDROP_DL_END;
         return;
      case BACKDROP_DL_FETCH:
         backdrop_dl_fetch(task, dl);
         return;
      case BACKDROP_DL_WAIT:
         if (backdrop_dl_http_pending(task, dl))
            return;
         if (retro_atomic_load_acquire_int(&dl->http_ok))
         {
            switch (backdrop_dl_check(dl))
            {
               case 1:
                  /* Over a broken one Auto-Load passed by */
                  filestream_delete(dl->out);
                  if (filestream_rename(dl->part, dl->out) == 0)
                  {
                     RARCH_LOG("[Backdrop] Downloaded \"%s\".\n", dl->out);
                     ok = true;
                  }
                  break;
               case 2:
                  if (dl->links++ < BACKDROP_DL_LINKS)
                  {
                     dl->status = BACKDROP_DL_FETCH;
                     return;
                  }
                  break;
               default:
                  RARCH_WARN("[Backdrop] \"%s\" is not a PNG image.\n",
                        dl->url);
                  break;
            }
            if (ok)
               break;
         }
         dl->status = backdrop_dl_next(dl)
            ? BACKDROP_DL_FETCH : BACKDROP_DL_END;
         return;
      case BACKDROP_DL_END:
      default:
         RARCH_LOG("[Backdrop] No box art found for \"%s\".\n", dl->stem);
         break;
   }

finished:
   if (!ok)
      task_set_error(task, strdup("No box art found."));
   if (dl && path_is_valid(dl->part))
      filestream_delete(dl->part);
   free(dl);
   task->state = NULL;
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

bool task_push_backdrop_download(const char *content, const char *out,
      const char *rdb_dir, const struct string_list *systems,
      retro_task_callback_t cb)
{
   size_t i;
   retro_task_t *task;
   backdrop_dl_t *dl;

   if (     !content || !*content
         || !out     || !*out
         || !systems || !systems->size)
      return false;
   if (!(dl = (backdrop_dl_t*)calloc(1, sizeof(*dl))))
      return false;
   if (!(task = task_init()))
   {
      free(dl);
      return false;
   }

   strlcpy(dl->content, content, sizeof(dl->content));
   strlcpy(dl->out, out, sizeof(dl->out));
   strlcpy(dl->part, out, sizeof(dl->part));
   strlcat(dl->part, ".part", sizeof(dl->part));
   if (rdb_dir)
      strlcpy(dl->rdb_dir, rdb_dir, sizeof(dl->rdb_dir));
   fill_pathname_base(dl->stem, out, sizeof(dl->stem));
   path_remove_extension(dl->stem);
   for (i = 0; i < systems->size && dl->system_count < BACKDROP_DL_SYSTEMS;
         i++)
      if (systems->elems[i].data && *systems->elems[i].data)
         strlcpy(dl->systems[dl->system_count++], systems->elems[i].data,
               NAME_MAX_LENGTH);
   dl->matched = -1;
   dl->ident   = task->ident;
   retro_atomic_int_init(&dl->http_done, 0);
   retro_atomic_int_init(&dl->http_ok, 0);

   task->handler  = task_backdrop_dl_handler;
   task->state    = dl;
   task->callback = cb;
   task->flags   |= RETRO_TASK_FLG_MUTE;
   task_queue_push(task);
   return true;
}
