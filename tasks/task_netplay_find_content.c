/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2017      - Jean-André Santoni
 *  Copyright (C) 2017-2019 - Andrés Suárez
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

#include <stdlib.h>
#include <stdio.h>

#include <retro_miscellaneous.h>

#include <string/stdstring.h>
#include <lists/string_list.h>
#include <file/file_path.h>
#include <lists/dir_list.h>

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include "../verbosity.h"
#include "../configuration.h"
#include "../paths.h"
#include "../command.h"
#include "../playlist.h"
#include "../core_info.h"
#include "../content.h"
#include "../runloop.h"

#ifndef HAVE_DYNAMIC
#include "../retroarch.h"
#include "../frontend/frontend_driver.h"
#endif

#include "task_content.h"
#include "tasks_internal.h"

#ifdef HAVE_NETWORKING

#include "../network/netplay/netplay.h"
#ifdef __MACH__
#include <TargetConditionals.h>
#endif

enum
{
   /* values */
   STATE_NONE             = 0,
   STATE_LOAD,
   STATE_LOAD_SUBSYSTEM,
   STATE_LOAD_CONTENTLESS,
   /* values mask */
   STATE_MASK             = 0xFF,
   /* flags */
   STATE_RELOAD           = 0x100
};

struct netplay_crc_scan_state
{
   int  state;
   bool running;
};

struct netplay_crc_scan_data
{
   struct
   {
      struct string_list *subsystem_content;
      uint32_t crc;
      char content[NETPLAY_HOST_LONGSTR_LEN];
      char content_path[PATH_MAX_LENGTH];
      char subsystem[NETPLAY_HOST_LONGSTR_LEN];
      char extension[32];
      bool core_loaded;
   } current;
   struct string_list content_paths;
   /* The playlist search, resumed a step at a time: the file names to
    * match in order, each one's first match, the first entry with the
    * CRC ("" when there is none to match), the playlist being read
    * and the next one */
   struct string_list find_names;
   char *find_crc_path;
   playlist_parse_t *find_parse;
   size_t find_playlist;
   size_t find_names_found;
   char find_crc_ident[16];
   bool find_started;
   bool find_subsystem;
   bool find_with_extension;
   playlist_config_t playlist_config;
   /* NUL-terminated playlist names in discovery order, then the history
    * path. The directory prefix lives in playlist_config.path. */
   char *playlist_names;
   size_t playlist_bytes;
   size_t playlist_prefix;
   size_t history_offset;
   char *extensions;
   uint32_t crc;
   char content[NETPLAY_HOST_LONGSTR_LEN];
   char subsystem[NETPLAY_HOST_LONGSTR_LEN];
   char core[PATH_MAX_LENGTH];
   char hostname[512];
};

static struct netplay_crc_scan_state scan_state = {0};

static struct string_list *netplay_copy_subsystem_paths(
      const struct subsystem_paths *paths)
{
   char *storage;
   struct string_list *list = string_list_new_packed(paths->size,
         paths->bytes, &storage);
   unsigned i;
   if (!list)
      return NULL;
   if (paths->size)
      memcpy(storage, subsystem_path_at(paths, 0), paths->bytes);
   for (i = 0; i < paths->size; i++)
   {
      list->elems[i].data = storage +
            (subsystem_path_at(paths, i) - subsystem_path_at(paths, 0));
      list->elems[i].userdata = NULL;
      list->elems[i].attr.i = 0;
   }
   return list;
}

struct netplay_playlist_walk
{
   struct netplay_crc_scan_data *data;
   size_t capacity;
};

static bool netplay_store_playlist_name(struct netplay_playlist_walk *walk,
      const char *name, size_t len)
{
   struct netplay_crc_scan_data *data = walk->data;
   size_t need;
   if (len > SIZE_MAX - data->playlist_bytes)
      return false;
   need = data->playlist_bytes + len;
   if (need > walk->capacity)
   {
      size_t cap = walk->capacity <= SIZE_MAX / 2 ? walk->capacity * 2 : need;
      char *names;
      if (cap < need)
         cap = need;
      if (!(names = (char*)realloc(data->playlist_names, cap)))
         return false;
      data->playlist_names = names;
      walk->capacity = cap;
   }
   memcpy(data->playlist_names + data->playlist_bytes, name, len);
   data->playlist_bytes = need;
   return true;
}

static bool netplay_collect_playlist_name(void *ctx, const char *name, int type)
{
   struct netplay_playlist_walk *walk = (struct netplay_playlist_walk*)ctx;
   size_t len = strlen(name) + 1;
   (void)type;
   return len > PATH_MAX_LENGTH - walk->data->playlist_prefix ||
         netplay_store_playlist_name(walk, name, len);
}

static void netplay_collect_playlists(struct netplay_crc_scan_data *data,
      const char *dir, const char *history)
{
   struct netplay_playlist_walk walk = {data, 0};
   size_t len = strlen(dir);
   if (len < sizeof(data->playlist_config.path))
   {
      dir_list_iter_t *iter = dir_list_iter_new_sink(dir, "lpl", false, true,
            false, netplay_collect_playlist_name, &walk);
      if (iter)
      {
         memcpy(data->playlist_config.path, dir, len);
         if (len && dir[len - 1] != '/' && dir[len - 1] != '\\')
            data->playlist_config.path[len++] = '/';
         data->playlist_prefix = len;
         if (dir_list_iter_step(iter, NULL, NULL) < 0)
            data->playlist_bytes = 0;
         dir_list_iter_free(iter);
      }
   }

   /* The history setting is a complete path and may be outside dir. */
   data->history_offset = data->playlist_bytes;
   netplay_store_playlist_name(&walk, history, strlen(history) + 1);
}

static void netplay_set_next_playlist(struct netplay_crc_scan_data *data)
{
   const char *name = data->playlist_names + data->find_playlist;
   size_t prefix = data->find_playlist == data->history_offset
         ? 0 : data->playlist_prefix;
   data->find_playlist += strlcpy(data->playlist_config.path + prefix, name,
         sizeof(data->playlist_config.path) - prefix) + 1;
}

static bool netplay_find_within_budget(void *ud)
{
   return task_nbio_slice_within_budget(ud, 0, 0);
}

/* What one entry answers: the CRC, and any name still unmatched. A
 * name matches the entry's file name, without its extension unless
 * asked, and only with one of the core's extensions when it has any. */
static void netplay_find_entry(struct netplay_crc_scan_data *data,
      const struct playlist_entry *entry)
{
   size_t i;
   char buf[PATH_MAX_LENGTH];

   if (!entry || !entry->path || !*entry->path)
      return;

   if (     *data->find_crc_ident
         && !data->find_crc_path
         && string_is_equal(entry->crc32, data->find_crc_ident))
      data->find_crc_path = strdup(entry->path);

   if (data->find_names_found >= data->find_names.size)
      return;
   if (data->extensions && data->extensions[strspn(data->extensions, "|")])
   {
      const char *extension = path_get_extension(entry->path);
      if (     (!extension || !*extension)
            || !core_info_has_token(data->extensions, extension))
         return;
   }
   if (!data->find_with_extension)
      fill_pathname(buf, path_basename(entry->path), "", sizeof(buf));
   else
      strlcpy(buf, path_basename(entry->path), sizeof(buf));
   for (i = 0; i < data->find_names.size; i++)
      if (     !data->find_names.elems[i].userdata
            && string_is_equal_case_insensitive(buf,
               data->find_names.elems[i].data)
            && (data->find_names.elems[i].userdata = strdup(entry->path)))
         data->find_names_found++;
}

/* Searches the playlists in order, each read once under the shared
 * window and checked for the CRC and every name together; a match is
 * an entry's first in that order, as searching them one after another
 * found. Stops early once nothing can change the answer: a CRC match
 * (it comes first), or with no CRC to match every name matched.
 * Returns 1 when done, 0 to be called again. */
static int netplay_find_step(struct netplay_crc_scan_data *data,
      nbio_budget_t *b)
{
   while (data->find_parse || data->find_playlist < data->playlist_bytes)
   {
      int r;
      size_t i;
      playlist_t *playlist;

      if (     data->find_crc_path
            || (     !*data->find_crc_ident
                  && data->find_names_found == data->find_names.size))
         return 1;

      if (!data->find_parse)
      {
         netplay_set_next_playlist(data);
         if (!(data->find_parse = playlist_parse_begin(
               &data->playlist_config)))
            continue;
      }
      if (!(r = playlist_parse_step(data->find_parse,
            netplay_find_within_budget, b)))
         return 0;
      if (r < 0)
      {
         playlist_parse_abort(data->find_parse);
         data->find_parse = NULL;
         continue;
      }
      playlist         = playlist_parse_end(data->find_parse);
      data->find_parse = NULL;
      for (i = 0; i < playlist_get_size(playlist); i++)
      {
         const struct playlist_entry *entry = NULL;
         playlist_get_index(playlist, i, &entry);
         netplay_find_entry(data, entry);
      }
      playlist_free(playlist);

      if (!netplay_find_within_budget(b))
         return 0;
   }
   return 1;
}

static void netplay_find_free(struct netplay_crc_scan_data *data)
{
   if (data->find_parse)
      playlist_parse_abort(data->find_parse);
   data->find_parse = NULL;
   free(data->find_crc_path);
   data->find_crc_path = NULL;
   string_list_deinitialize(&data->find_names);
   memset(&data->find_names, 0, sizeof(data->find_names));
}

/* Starts the search for @names (moved in), and the CRC when @crc */
static bool netplay_find_begin(struct netplay_crc_scan_data *data,
      struct string_list *names, bool crc, bool subsystem)
{
   data->find_names       = *names;
   memset(names, 0, sizeof(*names));
   data->find_started     = true;
   data->find_subsystem   = subsystem;
   /* Subsystem content is matched with its extension */
   data->find_with_extension = subsystem;
   if (crc)
      snprintf(data->find_crc_ident, sizeof(data->find_crc_ident),
            "%08lX|crc", (unsigned long)data->crc);
   else
      data->find_crc_ident[0] = '\0';
   return true;
}

/**
 * Execute a search for compatible content for netplay.
 * We prioritize a CRC match, if we have a CRC to match against.
 * If we don't have a CRC, or if there's no CRC match found,
 * fall back to a filename match and hope for the best.
 */
static void task_netplay_crc_scan_handler(retro_task_t *task)
{
   struct netplay_crc_scan_state *state =
      (struct netplay_crc_scan_state*)task->state;
   struct netplay_crc_scan_data  *data  =
      (struct netplay_crc_scan_data*)task->task_data;
   const char                    *title = NULL;
   struct string_list content_list      = {0};
   nbio_budget_t b;

   if (state->state != STATE_NONE)
      goto finished; /* We already have what we need. */

   if (data->find_started)
      goto find;

   /* We really can't do much without the core's path. */
   if (!*data->core)
   {
      title =
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NETPLAY_COMPAT_CONTENT_NO_CORE);
      goto finished;
   }

   if ( !*data->content
       || string_is_equal_case_insensitive(data->content, "N/A"))
   {
      title        =
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NETPLAY_COMPAT_CONTENT_FOUND);
      state->state = STATE_LOAD_CONTENTLESS;

      if (data->current.core_loaded)
         state->state |= STATE_RELOAD;

      goto finished;
   }

   if (data->current.core_loaded && data->crc > 0 && data->current.crc > 0)
   {
      RARCH_LOG("[Lobby] Testing CRC matching for: %08lX...\n",
         (unsigned long)data->crc);
      RARCH_LOG("[Lobby] Current content CRC: %08lX.\n",
         (unsigned long)data->current.crc);

      if (data->current.crc == data->crc)
      {
         RARCH_LOG("[Lobby] CRC match with currently loaded content.\n");

         title        = msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_NETPLAY_COMPAT_CONTENT_FOUND);
         state->state = STATE_LOAD | STATE_RELOAD;
         goto finished;
      }
   }

   if (     !*data->subsystem
         || string_is_equal_case_insensitive(data->subsystem, "N/A"))
   {
      if (     data->current.core_loaded
            && data->extensions
            && *data->current.content
            && *data->current.extension)
      {
         if (     !data->current.subsystem_content
               || !data->current.subsystem_content->size)
         {
            if (string_is_equal_case_insensitive(
                     data->current.content, data->content)
                  && core_info_has_token(
                     data->extensions, data->current.extension))
            {
               RARCH_LOG("[Lobby] Filename match with currently loaded content.\n");

               title        = msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_NETPLAY_COMPAT_CONTENT_FOUND);
               state->state = STATE_LOAD | STATE_RELOAD;
               goto finished;
            }
         }
      }

      if (!data->playlist_bytes)
      {
         title = msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_NETPLAY_COMPAT_CONTENT_NO_PLAYLISTS);
         goto finished;
      }

      {
         union string_list_elem_attr attr;

         if (!string_list_initialize(&content_list))
            goto finished;

         attr.i = 0;
         if (!string_list_append(&content_list, data->content, attr))
            goto finished;

         /* A CRC match first; a filename match as a last resort.
          * One pass over the playlists answers both. */
         if (!netplay_find_begin(data, &content_list, data->crc > 0,
               false))
            goto finished;
         goto find;
      }
   }
   else
   {
      if (!string_list_initialize(&content_list))
         goto finished;
      if (!string_split_noalloc(&content_list, data->content, "|"))
         goto finished;

      if (data->current.core_loaded && data->current.subsystem_content &&
            data->current.subsystem_content->size > 0 &&
            string_is_equal_case_insensitive(data->current.subsystem,
               data->subsystem))
      {
         if (content_list.size == data->current.subsystem_content->size)
         {
            size_t i;
            bool loaded = true;

            for (i = 0; i < content_list.size; i++)
            {
               const char *local_content  = path_basename(
                  data->current.subsystem_content->elems[i].data);
               const char *remote_content = content_list.elems[i].data;

               if (!string_is_equal_case_insensitive(local_content,
                     remote_content))
               {
                  loaded = false;
                  break;
               }
            }

            if (loaded)
            {
               RARCH_LOG("[Lobby] Subsystem match with currently loaded content.\n");

               title        = msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_NETPLAY_COMPAT_CONTENT_FOUND);
               state->state = STATE_LOAD_SUBSYSTEM | STATE_RELOAD;
               goto finished;
            }
         }
      }

      if (!data->playlist_bytes)
      {
         title = msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_NETPLAY_COMPAT_CONTENT_NO_PLAYLISTS);
         goto finished;
      }

      /* Subsystems won't have a CRC.
         Must always match by filename(s). */
      if (!netplay_find_begin(data, &content_list, false, true))
         goto finished;
      goto find;
   }

   title =
      msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NETPLAY_COMPAT_CONTENT_NOT_FOUND);
   goto finished;

find:
   if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
   {
      netplay_find_free(data);
      goto finished;
   }
   /* The playlists are read under the shared window, a step at a time,
    * rather than all of them in one call - twice when the CRC found
    * nothing */
   task_nbio_slice_open(&b);
   if (!netplay_find_step(data, &b))
   {
      task_nbio_slice_close(&b);
      return;
   }
   task_nbio_slice_close(&b);
   if (data->find_crc_path || (data->find_names.size &&
            data->find_names_found == data->find_names.size))
   {
      size_t i;
      bool crc_match = data->find_crc_path != NULL;
      /* The callback takes the search slots and their owned matches. */
      data->content_paths = data->find_names;
      memset(&data->find_names, 0, sizeof(data->find_names));
      for (i = 0; i < data->content_paths.size; i++)
      {
         struct string_list_elem *slot = &data->content_paths.elems[i];
         free(slot->data);
         if (crc_match)
         {
            free(slot->userdata);
            slot->data = data->find_crc_path;
            data->find_crc_path = NULL;
         }
         else
            slot->data = (char*)slot->userdata;
         slot->userdata = NULL;
      }
      if (crc_match)
         RARCH_LOG("[Lobby] Playlist CRC match.\n");
      else
         RARCH_LOG(data->find_subsystem
               ? "[Lobby] Playlist subsystem match.\n"
               : "[Lobby] Playlist filename match.\n");
      title = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NETPLAY_COMPAT_CONTENT_FOUND);
      state->state = data->find_subsystem ? STATE_LOAD_SUBSYSTEM : STATE_LOAD;
   }
   netplay_find_free(data);
   if (!title)
      title = msg_hash_to_str(
         MENU_ENUM_LABEL_VALUE_NETPLAY_COMPAT_CONTENT_NOT_FOUND);

finished:
   string_list_deinitialize(&content_list);

   task_set_progress(task, 100);

   if (title)
   {
      task_free_title(task);
      task_set_title(task, strdup(title));
   }

   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

#ifndef HAVE_DYNAMIC
static bool static_load(const char *core, const char *subsystem,
      const void *content, const char *hostname)
{
#define ARG(arg) (void*)(arg)
   netplay_driver_ctl(RARCH_NETPLAY_CTL_CLEAR_FORK_ARGS, NULL);

   if (!hostname || !*hostname)
   {
      if (!netplay_driver_ctl(RARCH_NETPLAY_CTL_ADD_FORK_ARG, ARG("-H")))
         goto failure;
   }
   else
   {
      if (!netplay_driver_ctl(RARCH_NETPLAY_CTL_ADD_FORK_ARG, ARG("-C")) ||
            !netplay_driver_ctl(RARCH_NETPLAY_CTL_ADD_FORK_ARG, ARG(hostname)))
         goto failure;
   }

   if (subsystem && *subsystem)
   {
      const struct string_list *subsystem_content =
         (const struct string_list*)content;

      if (!netplay_driver_ctl(RARCH_NETPLAY_CTL_ADD_FORK_ARG, ARG("--subsystem")) ||
            !netplay_driver_ctl(RARCH_NETPLAY_CTL_ADD_FORK_ARG, ARG(subsystem)))
         goto failure;

      if (subsystem_content && subsystem_content->size > 0)
      {
         size_t i;

         for (i = 0; i < subsystem_content->size; i++)
         {
            if (!netplay_driver_ctl(RARCH_NETPLAY_CTL_ADD_FORK_ARG,
                  ARG(subsystem_content->elems[i].data)))
               goto failure;
         }
      }
#ifdef HAVE_MENU
      else
      {
         if (!netplay_driver_ctl(RARCH_NETPLAY_CTL_ADD_FORK_ARG, ARG("--menu")))
            goto failure;
      }
#endif
   }
   else
   {
      if (content)
      {
         if (!netplay_driver_ctl(RARCH_NETPLAY_CTL_ADD_FORK_ARG, ARG(content)))
            goto failure;
      }
#ifdef HAVE_MENU
      else
      {
         if (!netplay_driver_ctl(RARCH_NETPLAY_CTL_ADD_FORK_ARG, ARG("--menu")))
            goto failure;
      }
#endif
   }

   if (!frontend_driver_set_fork(FRONTEND_FORK_CORE_WITH_ARGS))
      goto failure;

   path_set(RARCH_PATH_CORE, core);

   retroarch_ctl(RARCH_CTL_SET_SHUTDOWN, NULL);

   return true;

failure:
   RARCH_ERR("[Lobby] Failed to fork RetroArch for netplay.\n");

   netplay_driver_ctl(RARCH_NETPLAY_CTL_CLEAR_FORK_ARGS, NULL);

   return false;

#undef ARG
}
#endif

#ifdef HAVE_DYNAMIC
/* A join whose core the check refused is said, as for subsystem
 * content, not parked: nothing of it is left to connect a later load */
static bool task_netplay_join_refused(const char *core)
{
#ifdef HAVE_CORE_LOAD_CHECK
   if (task_content_core_refused_notify(core))
   {
      path_clear(RARCH_PATH_CORE);
      runloop_state_get_ptr()->flags &= ~RUNLOOP_FLAG_HAS_SET_CORE;
      /* No host: drops the deferred one */
      init_netplay_deferred(NULL, 0, NULL);
      netplay_driver_ctl(RARCH_NETPLAY_CTL_DISABLE, NULL);
      return true;
   }
#endif
   return false;
}

/* The join's core push refused: no load follows it */
static bool task_netplay_core_refused(const char *core)
{
   if (!task_netplay_join_refused(core))
      return false;
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   return true;
}

/* The load that opens the join's core: the one just pushed, or the
 * unload's, still in flight, which takes that core at its core stage.
 * With the core's probe cached the push opened nothing: that load's
 * open is the one the check refuses. */
static void task_netplay_join_no_park(void)
{
#ifdef HAVE_CORE_LOAD_CHECK
   task_content_load_no_park(task_netplay_join_refused);
#endif
}
#endif

static void task_netplay_crc_scan_callback(retro_task_t *task,
      void *task_data, void *user_data, const char *error)
{
   struct netplay_crc_scan_state *state =
      (struct netplay_crc_scan_state*)task->state;
   struct netplay_crc_scan_data  *data  =
      (struct netplay_crc_scan_data*)task_data;

   switch (state->state & STATE_MASK)
   {
      case STATE_LOAD:
         {
            const char *content_path        = (state->state & STATE_RELOAD) ?
               data->current.content_path : data->content_paths.elems[0].data;
#if TARGET_OS_IPHONE
            char tmp[PATH_MAX_LENGTH];
            fill_pathname_expand_special(tmp, content_path, sizeof(tmp));
            content_path = tmp;
#endif
#ifdef HAVE_DYNAMIC
            content_ctx_info_t content_info = {0};

            if (data->current.core_loaded)
               command_event(CMD_EVENT_UNLOAD_CORE, NULL);

            RARCH_LOG("[Lobby] Loading core \"%s\" with content file \"%s\".\n",
               data->core, content_path);

            command_event(CMD_EVENT_NETPLAY_DEINIT, NULL);

            if (!*data->hostname)
            {
               netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_SERVER, NULL);
            }
            else
            {
               netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_CLIENT, NULL);
               command_event(CMD_EVENT_NETPLAY_INIT_DIRECT_DEFERRED,
                  data->hostname);
            }

            if (     !task_push_load_new_core(data->core,
                     NULL, NULL, CORE_TYPE_PLAIN, NULL, NULL)
                  && task_netplay_core_refused(data->core))
               break;
            task_push_load_content_with_core(content_path,
               &content_info, CORE_TYPE_PLAIN, NULL, NULL);
            task_netplay_join_no_park();
#else

            static_load(data->core, NULL, content_path, data->hostname);
#endif
         }
         break;

      case STATE_LOAD_SUBSYSTEM:
         {
            const char *subsystem;
            struct string_list *subsystem_content;

            if (state->state & STATE_RELOAD)
            {
               subsystem         = data->current.subsystem;
               subsystem_content = data->current.subsystem_content;
            }
            else
            {
               subsystem         = data->subsystem;
               subsystem_content = &data->content_paths;
            }

#ifdef HAVE_DYNAMIC
            if (data->current.core_loaded)
               command_event(CMD_EVENT_UNLOAD_CORE, NULL);

            RARCH_LOG("[Lobby] Loading core \"%s\" with subsystem \"%s\".\n",
               data->core, subsystem);

            command_event(CMD_EVENT_NETPLAY_DEINIT, NULL);

            if (*data->hostname)
               netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_CLIENT, NULL);
            else
               netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_SERVER, NULL);

            task_push_load_new_core(data->core,
               NULL, NULL, CORE_TYPE_PLAIN, NULL, NULL);

            content_clear_subsystem();

            if (content_set_subsystem_by_name(subsystem))
            {
               size_t i;
               content_ctx_info_t content_info = {0};

               for (i = 0; i < subsystem_content->size; i++)
                  content_add_subsystem(subsystem_content->elems[i].data);

               if (*data->hostname)
                  command_event(CMD_EVENT_NETPLAY_INIT_DIRECT_DEFERRED,
                     data->hostname);

               task_push_load_subsystem_with_core(NULL, NULL,
                  &content_info, CORE_TYPE_PLAIN, NULL, NULL);
            }
            else
            {
#ifdef HAVE_CORE_LOAD_CHECK
               /* Held back by its check: the dummy core starts without
                * it, as if it had never been set */
               if (task_content_core_refused_notify(data->core))
               {
                  path_clear(RARCH_PATH_CORE);
                  runloop_state_get_ptr()->flags &= ~RUNLOOP_FLAG_HAS_SET_CORE;
               }
               else
#endif
                  RARCH_ERR("[Lobby] Subsystem not found.\n");

               /* Disable netplay if we don't have the subsystem. */
               netplay_driver_ctl(RARCH_NETPLAY_CTL_DISABLE, NULL);

               command_event(CMD_EVENT_UNLOAD_CORE, NULL);
            }
#else
            static_load(data->core, subsystem, subsystem_content,
               data->hostname);
#endif
         }
         break;

      case STATE_LOAD_CONTENTLESS:
         {
#ifdef HAVE_DYNAMIC
            content_ctx_info_t content_info = {0};

            if (data->current.core_loaded)
               command_event(CMD_EVENT_UNLOAD_CORE, NULL);

            RARCH_LOG("[Lobby] Loading contentless core \"%s\".\n", data->core);

            command_event(CMD_EVENT_NETPLAY_DEINIT, NULL);

            if (!*data->hostname)
            {
               netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_SERVER, NULL);
            }
            else
            {
               netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_CLIENT, NULL);
               command_event(CMD_EVENT_NETPLAY_INIT_DIRECT_DEFERRED,
                  data->hostname);
            }

            if (     !task_push_load_new_core(data->core,
                     NULL, NULL, CORE_TYPE_PLAIN, NULL, NULL)
                  && task_netplay_core_refused(data->core))
               break;
            task_push_start_current_core(&content_info);
            task_netplay_join_no_park();
#else
            static_load(data->core, NULL, NULL, data->hostname);
#endif
         }
         break;

      case STATE_NONE:
         {
            if (data->current.core_loaded && (state->state & STATE_RELOAD))
            {
#ifdef HAVE_DYNAMIC
               const char *_msg;
               command_event(CMD_EVENT_UNLOAD_CORE, NULL);

               command_event(CMD_EVENT_NETPLAY_DEINIT, NULL);

               if (!*data->hostname)
               {
                  netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_SERVER, NULL);
               }
               else
               {
                  netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_CLIENT, NULL);
                  command_event(CMD_EVENT_NETPLAY_INIT_DIRECT_DEFERRED,
                     data->hostname);
               }

               if (     !task_push_load_new_core(data->core,
                        NULL, NULL, CORE_TYPE_PLAIN, NULL, NULL)
                     && task_netplay_core_refused(data->core))
                  break;

               if (*data->current.subsystem)
               {
                  content_clear_subsystem();
                  content_set_subsystem_by_name(data->current.subsystem);
               }

               _msg = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NETPLAY_START_WHEN_LOADED);
               runloop_msg_queue_push(_msg, strlen(_msg), 1, 480, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
#else
               const char *_msg = msg_hash_to_str(MSG_NETPLAY_NEED_CONTENT_LOADED);
               runloop_msg_queue_push(_msg, strlen(_msg), 1, 480, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
#endif
            }
            else
               RARCH_WARN("[Lobby] Nothing to load.\n");
         }
         break;

      default:
         break;
   }
}

static void task_netplay_crc_scan_cleanup(retro_task_t *task)
{
   struct netplay_crc_scan_state *state =
      (struct netplay_crc_scan_state*)task->state;
   struct netplay_crc_scan_data  *data  =
      (struct netplay_crc_scan_data*)task->task_data;

   string_list_deinitialize(&data->content_paths);
   /* A task cancelled mid-search */
   netplay_find_free(data);

   string_list_free(data->current.subsystem_content);
   free(data->playlist_names);
   free(data->extensions);

   free(data);

   state->running = false;
}

bool task_push_netplay_crc_scan(uint32_t crc, const char *content,
      const char *subsystem, const char *core, const char *hostname)
{
   size_t i;
   struct netplay_crc_scan_data *data;
   retro_task_t *task;
   const char *pbasename, *pcontent, *psubsystem;
   core_info_list_t         *coreinfos = NULL;
   settings_t               *settings  = config_get_ptr();
   struct retro_system_info *sysinfo    = &runloop_state_get_ptr()->system.info;

   /* Do not run more than one CRC scan task at a time. */
   if (scan_state.running)
      return false;

   data = (struct netplay_crc_scan_data*)calloc(1, sizeof(*data));
   task = task_init();

   if (!data || !task)
   {
      free(data);
      free(task);

      return false;
   }

   data->crc = crc;

   strlcpy(data->content, content, sizeof(data->content));
   strlcpy(data->subsystem, subsystem, sizeof(data->subsystem));
   strlcpy(data->hostname, hostname, sizeof(data->hostname));

   core_info_get_list(&coreinfos);
   for (i = 0; i < coreinfos->count; i++)
   {
      core_info_t *coreinfo = &coreinfos->list[i];

      if (string_is_equal_case_insensitive(coreinfo->core_name, core))
      {
         strlcpy(data->core, coreinfo->path, sizeof(data->core));

         if (coreinfo->supported_extensions)
            data->extensions =
               strdup(coreinfo->supported_extensions);

         break;
      }
   }

   data->playlist_config.capacity            = COLLECTION_SIZE;
   data->playlist_config.old_format          =
      settings->bools.playlist_use_old_format;
   data->playlist_config.compress            =
      settings->bools.playlist_compression;
   data->playlist_config.fuzzy_archive_match =
      settings->bools.playlist_fuzzy_archive_match;
   playlist_config_set_base_content_directory(&data->playlist_config,
      settings->bools.playlist_portable_paths ?
         settings->paths.directory_menu_content : NULL);

   netplay_collect_playlists(data, settings->paths.directory_playlist,
         settings->paths.path_content_history);

   data->current.crc = netplay_content_crc();

   pbasename  = path_get(RARCH_PATH_BASENAME);
   if (pbasename && *pbasename)
      strlcpy(data->current.content, path_basename(pbasename),
         sizeof(data->current.content));

   pcontent   = path_get(RARCH_PATH_CONTENT);
   if (pcontent && *pcontent)
   {
      strlcpy(data->current.content_path, pcontent,
         sizeof(data->current.content_path));
      strlcpy(data->current.extension, path_get_extension(pcontent),
         sizeof(data->current.extension));
   }

   psubsystem = path_get(RARCH_PATH_SUBSYSTEM);
   if (psubsystem && *psubsystem)
      strlcpy(data->current.subsystem, psubsystem,
         sizeof(data->current.subsystem));

   if (path_get_subsystem_list())
      data->current.subsystem_content =
         netplay_copy_subsystem_paths(path_get_subsystem_list());

   data->current.core_loaded =
      string_is_equal_case_insensitive(sysinfo->library_name, core);

   scan_state.state   = STATE_NONE;
   scan_state.running = true;

   task->handler   = task_netplay_crc_scan_handler;
   task->callback  = task_netplay_crc_scan_callback;
   task->cleanup   = task_netplay_crc_scan_cleanup;
   task->task_data = data;
   task->state     = &scan_state;
   task->title     = strdup(
      msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NETPLAY_COMPAT_CONTENT_LOOK));

   task_queue_push(task);

   return true;
}

bool task_push_netplay_content_reload(const char *hostname)
{
   struct netplay_crc_scan_data *data;
   retro_task_t *task;
   const char *pcore;
   uint8_t flags;

   /* Do not run more than one CRC scan task at a time. */
   if (scan_state.running)
      return false;

   pcore = path_get(RARCH_PATH_CORE);
   if ((!pcore || !*pcore) || string_is_equal(pcore, "builtin"))
      return false; /* Nothing to reload. */

   data  = (struct netplay_crc_scan_data*)calloc(1, sizeof(*data));
   task  = task_init();

   if (!data || !task)
   {
      free(data);
      free(task);

      return false;
   }

   scan_state.state = STATE_RELOAD;

   strlcpy(data->core, pcore, sizeof(data->core));

   /* Hostname being NULL indicates this is a host. */
   if (hostname)
      strlcpy(data->hostname, hostname, sizeof(data->hostname));

   flags = content_get_flags();
   if (flags & CONTENT_ST_FLAG_IS_INITED)
   {
      const char *psubsystem = path_get(RARCH_PATH_SUBSYSTEM);
      if (psubsystem && *psubsystem)
      {
         strlcpy(data->current.subsystem, psubsystem,
            sizeof(data->current.subsystem));

         if (path_get_subsystem_list())
         {
            data->current.subsystem_content =
               netplay_copy_subsystem_paths(path_get_subsystem_list());

            if (data->current.subsystem_content &&
                  data->current.subsystem_content->size > 0)
               scan_state.state |= STATE_LOAD_SUBSYSTEM;
         }
      }
      else if (!path_is_empty(RARCH_PATH_BASENAME))
      {
         const char *pcontent = path_get(RARCH_PATH_CONTENT);
         if (pcontent && *pcontent)
         {
            strlcpy(data->current.content_path, pcontent,
               sizeof(data->current.content_path));
            scan_state.state |= STATE_LOAD;
         }
      }
   }

   if (      (flags & CONTENT_ST_FLAG_CORE_DOES_NOT_NEED_CONTENT)
         && !(scan_state.state & (STATE_LOAD|STATE_LOAD_SUBSYSTEM)))
      scan_state.state |= STATE_LOAD_CONTENTLESS;

   data->current.core_loaded = true;

   scan_state.running = true;

   task->handler   = task_netplay_crc_scan_handler;
   task->callback  = task_netplay_crc_scan_callback;
   task->cleanup   = task_netplay_crc_scan_cleanup;
   task->task_data = data;
   task->state     = &scan_state;

   task_queue_push(task);

   return true;
}
#else
bool task_push_netplay_crc_scan(uint32_t crc, const char *content,
      const char *subsystem, const char *core, const char *hostname)
{
   return false;
}

bool task_push_netplay_content_reload(const char *hostname)
{
   return false;
}
#endif
