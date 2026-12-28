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

#include <array/array_storage.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include <string/stdstring.h>
#include <file/file_path.h>
#include <formats/rm3u.h>
#include <formats/rm3u_stream.h>

#include "tasks_internal.h"

#include "../msg_hash.h"
#include "../file_path_special.h"
#include "../playlist.h"
#include "../core_info.h"
#include "../verbosity.h"

enum pl_manager_status
{
   PL_MANAGER_BEGIN = 0,
   PL_MANAGER_PARSE_RESET_CORE,
   PL_MANAGER_PARSE_VALIDATE,
   PL_MANAGER_ITERATE_ENTRY_RESET_CORE,
   PL_MANAGER_ITERATE_ENTRY_VALIDATE,
   PL_MANAGER_VALIDATE_END,
   PL_MANAGER_ITERATE_ENTRY_CHECK_DUPLICATE,
   PL_MANAGER_CHECK_DUPLICATE_END,
   PL_MANAGER_ITERATE_FETCH_M3U,
   PL_MANAGER_ITERATE_CLEAN_M3U,
   PL_MANAGER_END
};

typedef struct pl_manager_handle
{
   char *m3u_paths; /* NUL-terminated paths consumed in discovery order. */
   struct retro_array_size m3u_paths_size;
   size_t m3u_count, m3u_pos;
   char *playlist_name;
   playlist_t *playlist;
   size_t list_size;
   size_t list_index;
   size_t m3u_index;
   playlist_config_t playlist_config; /* size_t alignment */
   playlist_parse_t *parse;           /* in-flight playlist read */
   /* One byte per entry: deleted at the end of the pass */
   uint8_t *pl_manager_marks;
   playlist_dup_scan_t *pl_manager_dup_scan;
   /* The write in progress; begun even when nothing needed writing */
   playlist_write_t *pl_manager_write;
   bool pl_manager_write_begun;
   enum pl_manager_status status;
   /* Its changes went to the file: the file is this playlist */
   bool pl_manager_written;
   playlist_look_t look;
   playlist_look_t look_core;
   /* It is not known whether an entry that is not there was deleted */
   bool unchecked;
} pl_manager_handle_t;

/* Per-frame I/O window, consulted between batches of parse work.
 *
 * Loading the playlist used to be a single blocking playlist_init()
 * inside one handler invocation - tens of milliseconds of JSON for a
 * large collection, on the thread driving the frame loop whenever
 * Threaded Tasks is off, while the progress bar the user is watching
 * cannot repaint.  The rest of both handlers was already a per-entry
 * state machine; only the load was not. */
static bool pl_manager_within_budget(void *ud)
{
   return task_nbio_slice_within_budget(ud, 0, 0);
}

/* Advance an in-flight parse under the shared window.
 * Returns 1 when the playlist is ready, 0 while it is still being
 * read, -1 on failure. */
static int pl_manager_parse_step(pl_manager_handle_t *pl_manager)
{
   nbio_budget_t b;
   int r;

   task_nbio_slice_open(&b);
   r = playlist_parse_step(pl_manager->parse,
         pl_manager_within_budget, &b);
   task_nbio_slice_close(&b);

   if (r == 0)
      return 0;

   if (r < 0)
   {
      playlist_parse_abort(pl_manager->parse);
      pl_manager->parse = NULL;
      return -1;
   }

   pl_manager->playlist   = playlist_parse_end(pl_manager->parse);
   pl_manager->parse      = NULL;

   if (!pl_manager->playlist)
      return -1;

   pl_manager->list_size  = playlist_size(pl_manager->playlist);

   if (pl_manager->list_size < 1)
      return -1;

   return 1;
}

/*********************/
/* Utility Functions */
/*********************/

/* Writes the playlist under the shared window, a batch of entries a
 * step, so a large one holds no frame. Returns 1 once the write is
 * done (or there was nothing to write), 0 while it goes on. */
static int pl_manager_write_step(pl_manager_handle_t *pl_manager)
{
   nbio_budget_t b;
   int r;

   if (!pl_manager->pl_manager_write_begun)
   {
      pl_manager->pl_manager_write_begun = true;
      pl_manager->pl_manager_write       =
         playlist_write_begin(pl_manager->playlist);
   }
   if (!pl_manager->pl_manager_write)
      return 1;

   task_nbio_slice_open(&b);
   r = playlist_write_step(pl_manager->pl_manager_write,
         pl_manager->playlist, pl_manager_within_budget, &b);
   task_nbio_slice_close(&b);
   if (!r)
      return 0;

   /* Its changes went to the file only if it moved into place */
   pl_manager->pl_manager_written = playlist_write_end(
         pl_manager->pl_manager_write, pl_manager->playlist);
   pl_manager->pl_manager_write   = NULL;
   return 1;
}

/* The last title is replaced when the changes did not get into the file */
static void pl_manager_tell_unsaved(retro_task_t *task,
      pl_manager_handle_t *pl_manager)
{
   char msg[NAME_MAX_LENGTH + 64];
   if (playlist_is_saved(pl_manager->playlist))
      return;
   snprintf(msg, sizeof(msg), "%s \"%s\".",
         msg_hash_to_str(MSG_FAILED_TO_SAVE), pl_manager->playlist_name);
   task_free_title(task);
   task_set_title(task, strdup(msg));
   task_set_error(task, strdup(msg));
}

static void task_pl_manager_free(retro_task_t *task)
{
   pl_manager_handle_t *pl_manager;
   if (!task || !(pl_manager = (pl_manager_handle_t*)task->state))
      return;

   RETRO_ARRAY_FREE(pl_manager->m3u_paths, pl_manager->m3u_paths_size);

   /* A parse abandoned part way - the task was cancelled while the
    * playlist was still being read - owns both the handle and the
    * partially built playlist. */
   if (pl_manager->parse)
   {
      playlist_parse_abort(pl_manager->parse);
      pl_manager->parse = NULL;
   }

   if (pl_manager->playlist)
   {
      playlist_free(pl_manager->playlist);
      pl_manager->playlist = NULL;
   }

   free(pl_manager->look.buf);
   pl_manager->look.buf         = NULL;
   free(pl_manager->look_core.buf);
   pl_manager->look_core.buf    = NULL;
   free(pl_manager->pl_manager_marks);
   pl_manager->pl_manager_marks = NULL;
   playlist_dup_scan_free(pl_manager->pl_manager_dup_scan);
   pl_manager->pl_manager_dup_scan = NULL;
   /* Cancelled part way through the write: the file stays as it was */
   playlist_write_abort(pl_manager->pl_manager_write);
   pl_manager->pl_manager_write = NULL;
}

static void cb_task_pl_manager(
      retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   pl_manager_handle_t *pl_manager = NULL;
   playlist_t *cached_playlist     = playlist_get_cached();

   /* If no playlist is currently cached, no action
    * is required */
   if (!task || !cached_playlist)
      return;

   pl_manager = (pl_manager_handle_t*)task->state;

   if (!pl_manager)
      return;

   /* If the playlist manager task has modified the
    * currently cached playlist, then it must be re-cached
    * (otherwise changes will be lost if the currently
    * cached playlist is saved to disk for any reason...).
    * A task that changed nothing, or failed to write its
    * changes, left the file, and so the cache, as it was. */
   if (     pl_manager->pl_manager_written
         && string_is_equal(
            pl_manager->playlist_config.path,
            playlist_get_conf_path(cached_playlist)))
   {
      playlist_config_t playlist_config;

      /* What the task wrote is the playlist it holds: that
       * becomes the cache, with no read back of the file */
      if (playlist_cached_adopt(pl_manager->playlist))
      {
         pl_manager->playlist = NULL;
         return;
      }

      /* Copy configuration of cached playlist
       * (could use pl_manager->playlist_config,
       * but doing it this way guarantees that
       * the cached playlist is preserved in
       * its original state) */
      if (playlist_config_copy(
            playlist_get_config(cached_playlist),
            &playlist_config))
      {
         playlist_free_cached();
         playlist_init_cached(&playlist_config);
      }
   }
}

/**************************/
/* Reset Associated Cores */
/**************************/

static void task_pl_manager_reset_cores_handler(retro_task_t *task)
{
   uint8_t flg;
   pl_manager_handle_t *pl_manager = NULL;

   if (!task)
      goto task_finished;

   pl_manager = (pl_manager_handle_t*)task->state;

   if (!pl_manager)
      goto task_finished;

   flg = task_get_flags(task);

   if ((flg & RETRO_TASK_FLG_CANCELLED) > 0)
      goto task_finished;

   switch (pl_manager->status)
   {
      case PL_MANAGER_BEGIN:
         /* Load playlist */
         if (!path_is_valid(pl_manager->playlist_config.path))
            goto task_finished;

         if (!(pl_manager->parse = playlist_parse_begin(
               &pl_manager->playlist_config)))
            goto task_finished;

         pl_manager->status = PL_MANAGER_PARSE_RESET_CORE;
         break;
      case PL_MANAGER_PARSE_RESET_CORE:
         {
            int r = pl_manager_parse_step(pl_manager);
            if (r < 0)
               goto task_finished;
            if (r > 0)
               /* All good - can start iterating */
               pl_manager->status = PL_MANAGER_ITERATE_ENTRY_RESET_CORE;
         }
         break;
      case PL_MANAGER_ITERATE_ENTRY_RESET_CORE:
         {
            nbio_budget_t b;
            const struct playlist_entry *entry = NULL;
            bool progressed                    = false;

            /* As many entries as the frame's window has room for */
            task_nbio_slice_open(&b);
            while (pl_manager->list_index < pl_manager->list_size)
            {
               struct playlist_entry update_entry = {0};
               if (progressed && !pl_manager_within_budget(&b))
                  break;
               progressed = true;

               /* Get current entry */
               playlist_get_index(
                     pl_manager->playlist, pl_manager->list_index, &entry);

               if (entry)
               {
                  /* Reset core association
                   * > The update function reads our entry as const,
                   *   so these casts are safe */
                  update_entry.core_path = (char*)"DETECT";
                  update_entry.core_name = (char*)"DETECT";

                  playlist_update(
                        pl_manager->playlist, pl_manager->list_index,
                        &update_entry);
               }

               /* Increment entry index */
               pl_manager->list_index++;
            }
            task_nbio_slice_close(&b);

            /* Update progress display: the last entry of the batch */
            if (entry)
            {
               size_t _len;
               char task_title[128];
               task_free_title(task);
               _len = strlcpy(task_title,
                     msg_hash_to_str(MSG_PLAYLIST_MANAGER_RESETTING_CORES),
                     sizeof(task_title));

               if (entry->label && *entry->label)
                  strlcpy(task_title + _len, entry->label, sizeof(task_title) - _len);
               else if (entry->path && *entry->path)
                  fill_pathname(task_title + _len, path_basename(entry->path), "",
                        sizeof(task_title) - _len);

               task_set_title(task, strdup(task_title));
            }
            task_set_progress(task, (pl_manager->list_index * 100) / pl_manager->list_size);

            if (pl_manager->list_index >= pl_manager->list_size)
               pl_manager->status = PL_MANAGER_END;
         }
         break;
      case PL_MANAGER_END:
         /* Save playlist changes to disk, a batch of entries a step */
         if (!pl_manager_write_step(pl_manager))
            break;
         {
            size_t _len;
            char task_title[128];
            /* Update progress display */
            task_free_title(task);
            _len = strlcpy(task_title,
                  msg_hash_to_str(MSG_PLAYLIST_MANAGER_CORES_RESET),
                  sizeof(task_title));
            strlcpy(task_title + _len, pl_manager->playlist_name, sizeof(task_title) - _len);

            task_set_title(task, strdup(task_title));
            pl_manager_tell_unsaved(task, pl_manager);
         }
         /* fall-through */
      default:
         task_set_progress(task, 100);
         goto task_finished;
   }

   return;

task_finished:
   if (task)
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static bool task_pl_manager_reset_cores_finder(
      retro_task_t *task, void *user_data)
{
   pl_manager_handle_t *pl_manager = NULL;

   if (!task || !user_data)
      return false;

   if (task->handler != task_pl_manager_reset_cores_handler)
      return false;

   if (!(pl_manager = (pl_manager_handle_t*)task->state))
      return false;

   return string_is_equal((const char*)user_data,
         pl_manager->playlist_config.path);
}

static bool pl_manager_push(
      const playlist_config_t *config, retro_task_finder_t finder,
      retro_task_handler_t handler, enum msg_hash_enums title)
{
   task_finder_data_t find_data;
   pl_manager_handle_t *handle;
   char task_title[128];
   retro_task_t *task;
   const char *base;
   size_t size;

   if (!config || !*config->path)
      return false;

   find_data.func     = finder;
   find_data.userdata = (void*)config->path;
   if (task_queue_find(&find_data))
      return false;

   base = path_basename(config->path);
   size = strlen(base) + 1;
   if (size > NAME_MAX_LENGTH)
      size = NAME_MAX_LENGTH;

   /* The name lives exactly as long as the handle. Strip the extension
    * directly in the trailing storage, leaving the config path intact. */
   if (!(task = task_init_with_state(sizeof(*handle) + size)))
      return false;
   handle = (pl_manager_handle_t*)task->state;
   memset(handle, 0, sizeof(*handle));
   handle->playlist_name = (char*)(handle + 1);
   if (!fill_pathname(handle->playlist_name, base, "", size)
         || !playlist_config_copy(config, &handle->playlist_config))
   {
      free(task);
      return false;
   }

   strlcpy(task_title, msg_hash_to_str(title), sizeof(task_title));
   strlcat(task_title, handle->playlist_name, sizeof(task_title));
   task->handler  = handler;
   task->title    = strdup(task_title);
   task->callback = cb_task_pl_manager;
   task->cleanup  = task_pl_manager_free;
   task->flags   |= RETRO_TASK_FLG_ALTERNATIVE_LOOK;

   if (task_queue_push(task))
      return true;
   free(task->title);
   free(task);
   return false;
}

bool task_push_pl_manager_reset_cores(const playlist_config_t *playlist_config)
{
   return pl_manager_push(playlist_config, task_pl_manager_reset_cores_finder,
         task_pl_manager_reset_cores_handler, MSG_PLAYLIST_MANAGER_RESETTING_CORES);
}

/******************/
/* Clean Playlist */
/******************/

/* Resets the core of an entry to DETECT when its file was deleted, or
 * when there is no name or no path with the other, and corrects its name.
 * One whose drive or share is not there keeps its core. */
static void pl_manager_validate_core_association(
      pl_manager_handle_t *pl_manager, size_t entry_index,
      const char *core_path, const char *core_name)
{
   struct playlist_entry update_entry = {0};
   core_info_t *core_info             = NULL;
   int there;

   if (!core_path || !*core_path)
      goto reset_core;

   /* Handle 'DETECT' entries */
   if (string_is_equal(core_path, "DETECT"))
   {
      if (!core_name || !string_is_equal(core_name, "DETECT"))
         goto reset_core;
      return;
   }
   /* Handle 'builtin' entries */
   if (string_is_equal(core_path, "builtin"))
   {
      if (!core_name || !*core_name)
         goto reset_core;
      return;
   }

   /* Handle file path entries */
   if (!(there = path_is_valid(core_path)) && path_is_share(core_path))
      there = path_presence_soon(core_path);
   if (     there <= 0
         && core_info_find(core_path, &core_info)
         && path_is_valid(core_info->path))
      there = 1;
   if (!there)
   {
      if (playlist_content_is_gone(&pl_manager->look_core, core_path, NULL))
         goto reset_core;
      there = -1;
   }
   if (there < 0)
   {
      pl_manager->unchecked = true;
      return;
   }

   /* The name is the one in its info file. Without that the list of
    * cores has the name of the core file, which is no better than what
    * the entry has; a core that is not in the list can still be run. */
   if (     core_info_find(core_path, &core_info)
         && (core_info->flags & CORE_INFO_FLAG_HAS_INFO)
         && core_info->display_name && *core_info->display_name
         && (!core_name || !string_is_equal(core_name, core_info->display_name)))
   {
      update_entry.core_name = core_info->display_name;
      playlist_update(pl_manager->playlist, entry_index, &update_entry);
   }
   return;

reset_core:
   /* The update function reads our entry as const,
    * so these casts are safe */
   update_entry.core_path = (char*)"DETECT";
   update_entry.core_name = (char*)"DETECT";

   playlist_update(pl_manager->playlist, entry_index, &update_entry);
}

static bool pl_manager_ensure_marks(pl_manager_handle_t *handle)
{
   if (!handle->pl_manager_marks)
      handle->pl_manager_marks = (uint8_t*)calloc(handle->list_size, 1);
   return handle->pl_manager_marks != NULL;
}

static void task_pl_manager_clean_playlist_handler(retro_task_t *task)
{
   uint8_t flg;
   pl_manager_handle_t *pl_manager = NULL;

   if (!task)
      goto task_finished;

   pl_manager = (pl_manager_handle_t*)task->state;

   if (!pl_manager)
      goto task_finished;

   flg        = task_get_flags(task);

   if ((flg & RETRO_TASK_FLG_CANCELLED) > 0)
      goto task_finished;

   switch (pl_manager->status)
   {
      case PL_MANAGER_BEGIN:
         {
            /* Load playlist */
            if (!path_is_valid(pl_manager->playlist_config.path))
               goto task_finished;

            if (!(pl_manager->parse = playlist_parse_begin(
                  &pl_manager->playlist_config)))
               goto task_finished;

            pl_manager->status = PL_MANAGER_PARSE_VALIDATE;
         }
         break;
      case PL_MANAGER_PARSE_VALIDATE:
         {
            int r = pl_manager_parse_step(pl_manager);
            if (r < 0)
               goto task_finished;
            if (r > 0)
               /* All good - can start iterating */
               pl_manager->status = PL_MANAGER_ITERATE_ENTRY_VALIDATE;
         }
         break;
      case PL_MANAGER_ITERATE_ENTRY_VALIDATE:
         {
            nbio_budget_t b;
            bool progressed = false;

            task_nbio_slice_open(&b);
            while (pl_manager->list_index < pl_manager->list_size)
            {
               const struct playlist_entry *entry = NULL;
               if (progressed && !pl_manager_within_budget(&b))
                  break;
               progressed = true;

               /* Get current entry */
               playlist_get_index(
                     pl_manager->playlist, pl_manager->list_index, &entry);

               if (entry)
               {
                  /* Check whether playlist content exists on
                   * the filesystem. What its share does not say,
                   * or went with its drive, stays. */
                  int there = playlist_content_path_presence(entry->path);
                  if (!there && !playlist_content_is_gone(&pl_manager->look,
                           entry->path, NULL))
                     there = -1;
                  if (there < 0)
                     pl_manager->unchecked = true;
                  if (!there)
                  {
                     /* A valid playlist needs no marks or compaction here. */
                     if (!pl_manager_ensure_marks(pl_manager))
                     {
                        task_nbio_slice_close(&b);
                        goto task_finished;
                     }
                     pl_manager->pl_manager_marks[pl_manager->list_index] = 1;
                  }
                  /* Content is valid - check if core is valid */
                  else
                     pl_manager_validate_core_association(
                           pl_manager, pl_manager->list_index,
                           entry->core_path, entry->core_name);
               }

               pl_manager->list_index++;
            }
            task_nbio_slice_close(&b);

            /* Update progress display */
            task_set_progress(task, (pl_manager->list_index * 100) / pl_manager->list_size);

            if (pl_manager->list_index >= pl_manager->list_size)
            {
               uint8_t *marks = pl_manager->pl_manager_marks;
               if (marks)
               {
                  size_t kept;
                  playlist_delete_marked(pl_manager->playlist, marks);
                  kept = playlist_size(pl_manager->playlist);
                  /* Reuse the surviving prefix for the duplicate scan,
                   * unless more than half the storage would sit idle. */
                  if (kept < 2 || kept < pl_manager->list_size - kept)
                  {
                     free(marks);
                     pl_manager->pl_manager_marks = NULL;
                  }
                  else
                     memset(marks, 0, kept);
                  pl_manager->list_size = kept;
               }
               pl_manager->status    = PL_MANAGER_VALIDATE_END;
            }
         }
         break;
      case PL_MANAGER_VALIDATE_END:
         /* Sanity check - if all (or all but one)
          * playlist entries were removed during the
          * 'validate' phase, we can stop now */
         if (pl_manager->list_size < 2)
         {
            pl_manager->status = PL_MANAGER_END;
            break;
         }

         /* ...otherwise, reset index counter and
          * start the duplicates check */
         pl_manager->list_index = 0;
         pl_manager->status = PL_MANAGER_ITERATE_ENTRY_CHECK_DUPLICATE;
         break;
      case PL_MANAGER_ITERATE_ENTRY_CHECK_DUPLICATE:
         {
            nbio_budget_t b;
            int r;

            /* An entry with the same content + core paths as any
             * entry after it is deleted: found through a hash of the
             * content paths rather than by comparing every pair, and
             * deleted together at the end */
            if (     !pl_manager->pl_manager_dup_scan
                  && (     !pl_manager_ensure_marks(pl_manager)
                        || !(pl_manager->pl_manager_dup_scan =
                              playlist_dup_scan_new(pl_manager->playlist))))
            {
               /* Keep what the validate pass did */
               pl_manager->status = PL_MANAGER_END;
               break;
            }

            task_nbio_slice_open(&b);
            r = playlist_dup_scan_step(pl_manager->pl_manager_dup_scan,
                  pl_manager->playlist, pl_manager->pl_manager_marks,
                  pl_manager_within_budget, &b);
            task_nbio_slice_close(&b);

            if (r > 0)
            {
               playlist_delete_marked(pl_manager->playlist,
                     pl_manager->pl_manager_marks);
               free(pl_manager->pl_manager_marks);
               pl_manager->pl_manager_marks    = NULL;
               playlist_dup_scan_free(pl_manager->pl_manager_dup_scan);
               pl_manager->pl_manager_dup_scan = NULL;
               pl_manager->list_size = playlist_size(pl_manager->playlist);
               pl_manager->status    = PL_MANAGER_CHECK_DUPLICATE_END;
            }
         }
         break;
      case PL_MANAGER_CHECK_DUPLICATE_END:
         /* Sanity check - if all (or all but one)
          * playlist entries were removed during the
          * 'check duplicate' phase, we can stop now */
         if (pl_manager->list_size < 2)
         {
            pl_manager->status = PL_MANAGER_END;
            break;
         }

         /* ...otherwise, reset index counter and
          * start building the M3U file list */
         pl_manager->list_index = 0;
         pl_manager->status = PL_MANAGER_ITERATE_FETCH_M3U;
         break;
      case PL_MANAGER_ITERATE_FETCH_M3U:
         {
            nbio_budget_t b;
            bool progressed = false;

            task_nbio_slice_open(&b);
            while (pl_manager->list_index < pl_manager->list_size)
            {
               const struct playlist_entry *entry = NULL;
               if (progressed && !pl_manager_within_budget(&b))
                  break;
               progressed = true;

               /* Get current entry */
               playlist_get_index(
                     pl_manager->playlist, pl_manager->list_index, &entry);

               /* If this is an M3U file, add it to the
                * M3U list for later processing */
               if (entry && rm3u_is_m3u_filestream(entry->path))
               {
                  size_t used = pl_manager->m3u_paths_size.count;
                  size_t len  = strlen(entry->path) + 1;
                  /* Deleting playlist entries later can invalidate their paths. */
                  if (len <= SIZE_MAX - used &&
                        RETRO_ARRAY_RESIZE(char, pl_manager->m3u_paths,
                           pl_manager->m3u_paths_size, used + len) == used + len)
                  {
                     memcpy(pl_manager->m3u_paths + used, entry->path, len);
                     pl_manager->m3u_count++;
                  }
               }

               /* Increment entry index */
               pl_manager->list_index++;
            }
            task_nbio_slice_close(&b);

            /* Update progress display */
            task_set_progress(task, (pl_manager->list_index * 100) / pl_manager->list_size);

            if (pl_manager->list_index >= pl_manager->list_size)
            {
               /* Check whether we have any M3U files
                * to process */
               if (pl_manager->m3u_count > 0)
                  pl_manager->status = PL_MANAGER_ITERATE_CLEAN_M3U;
               else
                  pl_manager->status = PL_MANAGER_END;
            }
         }
         break;
      case PL_MANAGER_ITERATE_CLEAN_M3U:
         {
            const char *m3u_path =
                  pl_manager->m3u_paths + pl_manager->m3u_pos;

            if (m3u_path && *m3u_path)
            {
               rm3u_t *m3u = NULL;

               /* Update progress display */
               task_set_progress(task, (pl_manager->m3u_index * 100) / pl_manager->m3u_count);

               /* Load M3U file */
               m3u = rm3u_load_filestream(m3u_path);

               if (m3u)
               {
                  size_t i;

                  /* Loop over M3U entries */
                  for (i = 0; i < rm3u_get_size(m3u); i++)
                  {
                     rm3u_entry_t *m3u_entry = NULL;

                     /* Delete any playlist items matching the
                      * content path of the M3U entry */
                     if (rm3u_get_entry(m3u, i, &m3u_entry))
                        playlist_delete_by_path(
                              pl_manager->playlist, m3u_entry->full_path);
                  }

                  rm3u_free(m3u);
               }
            }

            /* Increment M3U file index */
            pl_manager->m3u_pos += strlen(m3u_path) + 1;
            pl_manager->m3u_index++;
            if (pl_manager->m3u_index >= pl_manager->m3u_count)
               pl_manager->status = PL_MANAGER_END;
         }
         break;
      case PL_MANAGER_END:
         /* Save playlist changes to disk, a batch of entries a step */
         if (!pl_manager_write_step(pl_manager))
            break;
         {
            size_t _len;
            char task_title[128];
            /* Update progress display */
            task_free_title(task);

            _len = strlcpy(task_title,
                  msg_hash_to_str(MSG_PLAYLIST_MANAGER_PLAYLIST_CLEANED),
                  sizeof(task_title));

            if (string_starts_with(FILE_PATH_CONTENT_FAVORITES, pl_manager->playlist_name))
               strlcpy(task_title + _len, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FAVORITES_TAB),
                     sizeof(task_title) - _len);
            else if (string_starts_with(FILE_PATH_CONTENT_HISTORY, pl_manager->playlist_name))
               strlcpy(task_title + _len, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_HISTORY_TAB),
                     sizeof(task_title) - _len);
            else if (string_starts_with(FILE_PATH_CONTENT_IMAGE_HISTORY, pl_manager->playlist_name))
               strlcpy(task_title + _len, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_IMAGES_TAB),
                     sizeof(task_title) - _len);
            else if (string_starts_with(FILE_PATH_CONTENT_MUSIC_HISTORY, pl_manager->playlist_name))
               strlcpy(task_title + _len, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MUSIC_TAB),
                     sizeof(task_title) - _len);
            else if (string_starts_with(FILE_PATH_CONTENT_VIDEO_HISTORY, pl_manager->playlist_name))
               strlcpy(task_title + _len, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_TAB),
                     sizeof(task_title) - _len);
            else
               strlcpy(task_title + _len, pl_manager->playlist_name,
                     sizeof(task_title) - _len);

            task_set_title(task, strdup(task_title));
            if (pl_manager->unchecked)
            {
               const char *msg = msg_hash_to_str(MSG_PLAYLIST_ENTRIES_UNCHECKED);
               RARCH_WARN("[Playlist] \"%s\": %s\n",
                     pl_manager->playlist_name, msg);
               task_free_title(task);
               task_set_title(task, strdup(msg));
            }
            pl_manager_tell_unsaved(task, pl_manager);
         }
         /* fall-through */
      default:
         task_set_progress(task, 100);
         goto task_finished;
   }

   return;

task_finished:
   if (task)
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static bool task_pl_manager_clean_playlist_finder(
      retro_task_t *task, void *user_data)
{
   pl_manager_handle_t *pl_manager = NULL;

   if (!task || !user_data)
      return false;

   if (task->handler != task_pl_manager_clean_playlist_handler)
      return false;

   pl_manager = (pl_manager_handle_t*)task->state;
   if (!pl_manager)
      return false;

   return string_is_equal((const char*)user_data,
         pl_manager->playlist_config.path);
}

bool task_push_pl_manager_clean_playlist(
      const playlist_config_t *playlist_config)
{
   return pl_manager_push(playlist_config, task_pl_manager_clean_playlist_finder,
         task_pl_manager_clean_playlist_handler, MSG_PLAYLIST_MANAGER_CLEANING_PLAYLIST);
}
