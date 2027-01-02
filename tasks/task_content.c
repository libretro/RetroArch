/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2016-2019 - Brad Parker
 *  Copyright (C) 2016-2019 - Andrés Suárez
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
#include <sys/types.h>
#include <string.h>
#include <time.h>

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

#ifdef _WIN32
#ifdef _XBOX
#include <xtl.h>
#define setmode _setmode
#define INVALID_FILE_ATTRIBUTES -1
#else
#include <io.h>
#include <fcntl.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#endif

#ifdef __WINRT__
#include <Fileapifromapp.h>
#include "../os/uwp/uwp_func.h"
#endif

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include <boolean.h>

#include <encodings/crc32.h>
#include <compat/strl.h>
#include <compat/posix_string.h>
#include <file/file_path.h>
#include <file/archive_file.h>
#include <formats/data_transfer.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>
#include <lists/dir_list.h>
#include <vfs/vfs_implementation.h>
#include "../msg_hash_lbl_str.h"
#include "../gfx/video_driver.h"

#include <retro_miscellaneous.h>

#ifdef HAVE_MENU
#include "../menu/menu_driver.h"
#endif

#ifdef HAVE_GFX_WIDGETS
#include "../gfx/gfx_widgets.h"
#endif

#ifdef HAVE_WAYLAND
/* gfx/common/wayland_common.c */
void gfx_ctx_wl_release_kept(void);
#endif
/* Desktop Windows: __WINRT__ is what says a build is not
 * (retro_environment.h). WINAPI_FAMILY says nothing - <windows.h>
 * defines it in every build - and asking that it not be defined
 * compiled this out on the desktop too. */
#include <retro_environment.h>
#if defined(_WIN32) && defined(HAVE_THREADS)
#include <retro_atomic.h>
#endif
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
/* gfx/common/win32_common.c */
void win32_window_release_kept(void);
#endif

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
#include "../menu/menu_shader.h"
#endif

#ifdef HAVE_CHEEVOS
#include "../cheevos/cheevos.h"
#endif

#if defined(ANDROID) && defined(HAVE_SAF)
#include <vfs/vfs_implementation_saf.h>
#endif

#include "task_content.h"
#include "../frontend/clipboard.h"
#ifdef HAVE_NFSCLIENT
#include "../libretro-common/vfs/vfs_implementation_nfs.h"
#endif
#include "patch_stream.h"
#include "tasks_internal.h"
#include "task_content_prefetch.h"
#include "task_file_transfer.h"

#include "../command.h"
#include "../core_info.h"
#ifdef HAVE_CORE_LOAD_CHECK
#include "../core_load_check.h"
#include "../core_trust_runtime.h"
#endif
#include "../content.h"
#include "../core.h"
#include "../configuration.h"
#include "../config.def.h"
#include "../defaults.h"
#include "../dynamic.h"
#include "../file_path_special.h"
#include "../frontend/frontend.h"
#include "../msg_hash.h"
#include "../playlist.h"
#include "../paths.h"
#include "../retroarch.h"
#include "../runloop.h"
#include "../share_cancel.h"
#include "../core_session.h"
#include "../verbosity.h"

#ifdef HAVE_PRESENCE
#include "../network/presence.h"
#endif

#if defined(HAVE_MENU) || (defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC))
#define CONTENT_LOAD_HAS_SNAPSHOT
#endif

#define MAX_ARGS 32

typedef char task_content_session_max_checked[
      RARCH_MAIN_WRAP_SESSION_MAX == CORE_SESSION_MAX ? 1 : -1];

typedef struct content_stream content_stream_t;
typedef struct content_information_ctx content_information_ctx_t;

struct content_load_path
{
   const char *path;
   char *replacement;
   int flags;
};

struct content_load_paths
{
   struct content_load_path *elems;
   size_t size;
   size_t cap;
};

struct content_stream
{
   const uint8_t *b;
   size_t c;
   uint32_t a;
   uint32_t crc;
};

enum content_information_flags
{
   CONTENT_INFO_FLAG_BLOCK_EXTRACT               = (1 << 0),
   CONTENT_INFO_FLAG_NEED_FULLPATH               = (1 << 1),
   CONTENT_INFO_FLAG_SET_SUPPORTS_NO_GAME_ENABLE = (1 << 2),
   CONTENT_INFO_FLAG_PATCH_IS_BLOCKED            = (1 << 3),
   CONTENT_INFO_FLAG_IS_IPS_PREF                 = (1 << 4),
   CONTENT_INFO_FLAG_IS_BPS_PREF                 = (1 << 5),
   CONTENT_INFO_FLAG_IS_UPS_PREF                 = (1 << 6),
   CONTENT_INFO_FLAG_IS_XDELTA_PREF              = (1 << 7)
};

struct content_information_ctx
{
   const char *name_ips;
   const char *name_bps;
   const char *name_ups;
   const char *name_xdelta;

   const char *valid_extensions;
   const char *directory_cache;

   struct
   {
      struct retro_subsystem_info *data;
      unsigned size;
   } subsystem;

   uint16_t flags;
};

#if defined(HAVE_GFX_WIDGETS)
/* True while the deferred load path has a launch notification on
 * screen that it started BEFORE the read, so it could carry the read
 * percentage.  Only one deferral runs at a time
 * (CONTENT_ST_FLAG_DEFERRED_LOAD_PENDING), so one flag covers it.
 * Consumed by content_load(), which must not restart the card the
 * user has been watching. */
static bool content_load_animation_showing = false;
#endif

/*************************************/
/* Content file info functions START */
/*************************************/

static void content_file_override_free(
      content_state_t *p_content)
{
   free(p_content->content_override_list);
   p_content->content_override_list  = NULL;
   p_content->content_override_count = 0;
}

static bool content_file_override_get_ext(
      content_state_t *p_content,
      const char *ext,
      const content_file_override_t **override)
{
   size_t i;
   if (!p_content || !ext || !*ext)
      return false;

   for (i = 0; i < p_content->content_override_count; i++)
   {
      const content_file_override_t *entry = &p_content->content_override_list[i];
      if (string_is_equal_noncase(entry->ext, ext))
      {
         if (override)
            *override = entry;
         return true;
      }
   }
   return false;
}

bool content_file_override_set(
      const struct retro_system_content_info_override *overrides)
{
   content_state_t *p_content = content_state_get_ptr();
   content_file_override_t *entries = NULL;
   size_t i, pass, slots = 0, bytes = 0, count = 0;
   char *name = NULL;

   if (!p_content || !overrides)
      return false;

   /* Count valid tokens, then fill one owned block of entries and names. */
   for (pass = 0; pass < 2; pass++)
   {
      for (i = 0; overrides[i].extensions; i++)
      {
         const char *ptr = overrides[i].extensions;
         while (*ptr)
         {
            size_t j;
            size_t len = strcspn(ptr, "|");
            if (len && len < 32)
            {
               if (!pass)
               {
                  if (bytes > SIZE_MAX - (len + 1))
                     return false;
                  bytes += len + 1;
                  slots++;
               }
               else
               {
                  memcpy(name, ptr, len);
                  name[len] = '\0';
                  for (j = 0; j < count; j++)
                     if (string_is_equal_noncase(entries[j].ext, name))
                        break;
                  if (j == count)
                  {
                     entries[count].ext             = name;
                     entries[count].need_fullpath   = overrides[i].need_fullpath;
                     entries[count].persistent_data = overrides[i].persistent_data;
                     RARCH_LOG("[Content Override] File Extension: '%3s' - need_fullpath: %s, persistent_data: %s\n",
                           name, overrides[i].need_fullpath ? "TRUE" : "FALSE",
                           overrides[i].persistent_data ? "TRUE" : "FALSE");
                     count++;
                     name += len + 1;
                  }
               }
            }
            ptr += len;
            if (*ptr)
               ptr++;
         }
      }

      if (!pass && slots)
      {
         if (slots > (SIZE_MAX - bytes) / sizeof(*entries))
            return false;
         entries = (content_file_override_t*)malloc(slots * sizeof(*entries) + bytes);
         if (!entries)
            return false;
         name = (char*)(entries + slots);
      }
   }

   content_file_override_free(p_content);
   p_content->content_override_list  = entries;
   p_content->content_override_count = count;
   return true;
}

/* Frees any content data that is not flagged
 * as 'persistent'. Should be called after
 * content_file_load() */
static void content_file_list_free_transient_data(
      content_file_list_t *file_list)
{
   size_t i;

   if (!file_list)
      return;

   for (i = 0; i < file_list->size; i++)
   {
      content_file_info_t *file_info = &file_list->entries[i];

      if (file_info->data &&
          !file_info->persistent_data &&
          !file_info->data_borrowed)
      {
         free((void*)file_info->data);

         file_info->data      = NULL;
         file_info->data_size = 0;
      }
   }
}

static void content_file_list_free_entry(
      content_file_info_t *file_info)
{
   if (!file_info)
      return;

   /* All path fields borrow storage from the full path allocation. */
   free(file_info->full_path);
   file_info->full_path    = NULL;
   file_info->archive_path = NULL;
   file_info->archive_file = NULL;
   file_info->dir          = NULL;
   file_info->name         = NULL;
   file_info->ext          = NULL;

   if (file_info->meta)
   {
      free(file_info->meta);
      file_info->meta = NULL;
   }

   if (file_info->data && !file_info->data_borrowed)
      free((void*)file_info->data);
   file_info->data            = NULL;
   file_info->data_size       = 0;

   file_info->file_in_archive = false;
   file_info->persistent_data = false;
   file_info->data_borrowed   = false;
}

/* Each record owns a file path and its optional private directory.
 * The list's tail points back to its first record until unload. */
struct content_temporary_file
{
   struct content_temporary_file *next;
};

static void content_delete_temporary(const char *path)
{
   RARCH_LOG("[Content] %s: \"%s\".\n",
         msg_hash_to_str(MSG_REMOVING_TEMPORARY_CONTENT_FILE), path);
   if (filestream_delete(path) != 0)
      RARCH_ERR("[Content] %s: \"%s\".\n",
            msg_hash_to_str(MSG_FAILED_TO_REMOVE_TEMPORARY_FILE), path);
}

static void content_file_list_free(
      content_file_list_t *file_list)
{
   if (!file_list)
      return;

   if (file_list->entries)
   {
      size_t i;

      for (i = 0; i < file_list->size; i++)
      {
         content_file_info_t *file_info = &file_list->entries[i];
         content_file_list_free_entry(file_info);
      }
   }

   if (file_list->temporary_files)
   {
      struct content_temporary_file *node = file_list->temporary_files->next;
      file_list->temporary_files->next = NULL;
      while (node)
      {
         struct content_temporary_file *next = node->next;
         const char *path = (const char*)(node + 1);
         const char *dir = path + strlen(path) + 1;
         content_delete_temporary(path);
         if (*dir)
            content_delete_temporary(dir);
         free(node);
         node = next;
      }
   }

   free(file_list);
}

void content_console_list_free(content_file_list_t *list)
{
   content_file_list_free(list);
}

static content_file_list_t *content_file_list_init(size_t len)
{
   content_file_list_t *file_list;

   size_t per_file = sizeof(*file_list->entries)
                   + sizeof(*file_list->game_info)
                   + sizeof(*file_list->game_info_ext);

   /* All three descriptors have pointer/size_t alignment. Their count
    * and addresses stay fixed for the lifetime of the core's content. */
   if (len > ((size_t)-1 - sizeof(*file_list)) / per_file)
      return NULL;
   file_list = (content_file_list_t*)calloc(1, sizeof(*file_list) + len * per_file);
   if (!file_list)
      return NULL;
   file_list->size          = len;
   file_list->entries       = (content_file_info_t*)(file_list + 1);
   file_list->game_info     = (struct retro_game_info*)(file_list->entries + len);
   file_list->game_info_ext = (struct retro_game_info_ext*)(file_list->game_info + len);
   return file_list;
}

static struct content_temporary_file *content_temporary_new(
      const char *path, const char *dir)
{
   size_t path_len = strlen(path) + 1;
   size_t dir_len = dir ? strlen(dir) + 1 : 1;
   struct content_temporary_file *node = (struct content_temporary_file*)
         malloc(sizeof(*node) + path_len + dir_len);
   if (node)
   {
      char *name = (char*)(node + 1);
      memcpy(name, path, path_len);
      memcpy(name + path_len, dir ? dir : "", dir_len);
   }
   return node;
}

static const char *content_file_list_track(content_file_list_t *list,
      struct content_temporary_file *node)
{
   node->next = list->temporary_files ? list->temporary_files->next : node;
   if (list->temporary_files)
      list->temporary_files->next = node;
   list->temporary_files = node;
   return (const char*)(node + 1);
}

/* The caller retains the data buffer on failure. */
static bool content_file_list_set_info(
      content_file_list_t *file_list,
      const char *path,
      void *data,
      size_t data_size,
      bool persistent_data,
      size_t idx)
{
   content_file_info_t *file_info            = NULL;
   struct retro_game_info *game_info         = NULL;
   struct retro_game_info_ext *game_info_ext = NULL;

   if (  !file_list
       || (idx >= file_list->size))
      return false;

   file_info     = &file_list->entries[idx];
   game_info     = &file_list->game_info[idx];
   game_info_ext = &file_list->game_info_ext[idx];

   /* Clear any existing info */
   content_file_list_free_entry(file_info);

   game_info->path                = NULL;
   game_info->data                = NULL;
   game_info->size                = 0;
   game_info->meta                = NULL;

   game_info_ext->full_path       = NULL;
   game_info_ext->archive_path    = NULL;
   game_info_ext->archive_file    = NULL;
   game_info_ext->dir             = NULL;
   game_info_ext->name            = NULL;
   game_info_ext->ext             = NULL;
   game_info_ext->meta            = NULL;
   game_info_ext->data            = NULL;
   game_info_ext->size            = 0;
   game_info_ext->file_in_archive = false;
   game_info_ext->persistent_data = false;

   if (   ( data && !data_size)
       || (!data &&  data_size))
      return false;

   if (path && *path)
   {
      char dir_buf[DIR_MAX_LENGTH];
      const char *dir;
      const char *name;
      bool borrow_name;
      char archive[PATH_MAX_LENGTH];
      const char *delim = path_get_archive_delim(path);
      const char *ext   = path_get_extension(path);
      const char *base  = path;
      size_t path_len   = strlen(path) + 1;
      size_t ext_offset = *ext ? (size_t)(ext - path) : path_len - 1;
      size_t ext_len    = 0;
      const unsigned char *ch;
      size_t archive_len = 0;
      size_t dir_len, name_len, extra;
      char *p;

      /* An archive member takes its directory and canonical name
       * from the parent archive. Keep the original truncation limit. */
      if (delim)
      {
         archive_len = (size_t)(delim - path) + 1;
         if (archive_len > sizeof(archive))
            archive_len = sizeof(archive);
         memcpy(archive, path, archive_len - 1);
         archive[archive_len - 1] = '\0';
         base = archive;
      }

      name = path_basename(base);
      if (name > base && *name
            && (delim ? archive_len : path_len) <= sizeof(dir_buf))
      {
         /* The basename starts just after the final directory separator. */
         dir = base;
         dir_len = (size_t)(name - base) - 1;
      }
      else
      {
         /* Preserve parent handling for roots, bare names, trailing
          * separators and paths truncated at the directory limit. */
         dir = dir_buf;
         dir_len = fill_pathname_parent_dir(dir_buf, base, sizeof(dir_buf));
         if (dir_len && PATH_CHAR_IS_SLASH(dir_buf[dir_len - 1]))
            dir_len--;
      }
      /* The core name is the basename truncated to NAME_MAX_LENGTH
       * before removing its last extension. */
      {
         size_t i;
         size_t dot = SIZE_MAX;
         for (i = 0; i < NAME_MAX_LENGTH - 1 && name[i]; i++)
            if (name[i] == '.')
               dot = i;
         name_len    = dot == SIZE_MAX ? i : dot;
         borrow_name = !name[i] && dot == SIZE_MAX;
      }
      /* An ASCII extension already in lowercase can borrow the suffix of
       * full_path. Non-ASCII bytes still go through string_to_lower(). */
      for (ch = (const unsigned char*)ext; *ch; ch++)
         if ((*ch >= 'A' && *ch <= 'Z') || *ch >= 0x80)
         {
            ext_len = path_len - ext_offset;
            break;
         }
      extra = archive_len + (dir_len ? dir_len + 1 : 0);
      if (name_len && !borrow_name)
         extra += name_len + 1;
      if (   path_len > SIZE_MAX - extra
          || ext_len > SIZE_MAX - extra - path_len)
         return false;

      p = (char*)malloc(path_len + extra + ext_len);
      if (!p)
         return false;

      file_info->full_path = p;
      memcpy(p, path, path_len);
      p += path_len;
      if (delim)
      {
         file_info->file_in_archive = true;
         if (delim[1])
            file_info->archive_file = file_info->full_path + (delim - path) + 1;
         file_info->archive_path = p;
         memcpy(p, archive, archive_len);
         p += archive_len;
      }
      if (dir_len)
      {
         file_info->dir = p;
         memcpy(p, dir, dir_len);
         p[dir_len] = '\0';
         p += dir_len + 1;
      }
      if (name_len)
      {
         if (borrow_name)
            file_info->name = (delim ? file_info->archive_path
                  : file_info->full_path) + (name - base);
         else
         {
            file_info->name = p;
            memcpy(p, name, name_len);
            p[name_len] = '\0';
            p += name_len + 1;
         }
      }
      /* The core expects a lowercase extension, even for mixed-case paths. */
      if (ext_len)
      {
         memcpy(p, ext, ext_len);
         file_info->ext = string_to_lower(p);
      }
      else
         file_info->ext = file_info->full_path + ext_offset;
   }

   /* Take ownership only after all fallible work has succeeded. */
   file_info->data            = data;
   file_info->data_size       = data_size;
   file_info->persistent_data = persistent_data;

   /* Assign retro_game_info pointers */
   game_info->path                = file_info->full_path;
   game_info->data                = file_info->data;
   game_info->size                = file_info->data_size;
   game_info->meta                = file_info->meta;

   /* Assign retro_game_info_ext pointers */
   game_info_ext->full_path       = file_info->full_path;
   game_info_ext->archive_path    = file_info->archive_path;
   game_info_ext->archive_file    = file_info->archive_file;
   game_info_ext->dir             = file_info->dir;
   game_info_ext->name            = file_info->name;
   game_info_ext->ext             = file_info->ext;
   game_info_ext->meta            = file_info->meta;
   game_info_ext->data            = file_info->data;
   game_info_ext->size            = file_info->data_size;
   game_info_ext->file_in_archive = file_info->file_in_archive;
   game_info_ext->persistent_data = file_info->persistent_data;

   return true;
}

/***********************************/
/* Content file info functions END */
/***********************************/

/*****************************************************/
/* Content information context helper functions START */
/*****************************************************/

static const char *content_prepare_cache_directory(const settings_t *settings)
{
   const char *dir = settings ? settings->paths.directory_cache : NULL;
   if (!dir || !*dir)
      return NULL;
   /* As without one, and not made where its drive was mounted */
   if (path_dir_is_away(dir))
      return NULL;
   if (!path_is_directory(dir))
      path_mkdir(dir);
   return dir;
}

/**
 * content_information_ctx_init:
 *
 * Borrows settings and runloop strings for the synchronous content_init() call.
 *
 * @param content_ctx          : context to initialise.
 * @param settings             : current settings (may be NULL).
 * @param runloop_st           : current runloop state (may be NULL).
 **/
static void content_information_ctx_init(
      content_information_ctx_t *content_ctx,
      settings_t *settings,
      runloop_state_t *runloop_st)
{
   content_ctx->flags              = 0;
   content_ctx->directory_cache    = NULL;
   content_ctx->name_ips           = NULL;
   content_ctx->name_bps           = NULL;
   content_ctx->name_ups           = NULL;
   content_ctx->name_xdelta        = NULL;
   content_ctx->valid_extensions   = NULL;
   content_ctx->subsystem.data     = NULL;
   content_ctx->subsystem.size     = 0;

#ifdef HAVE_PATCH
   {
      uint32_t rarch_flags = retroarch_get_flags();
      if (rarch_flags & RARCH_FLAGS_IPS_PREF)
         content_ctx->flags |= CONTENT_INFO_FLAG_IS_IPS_PREF;
      if (rarch_flags & RARCH_FLAGS_BPS_PREF)
         content_ctx->flags |= CONTENT_INFO_FLAG_IS_BPS_PREF;
      if (rarch_flags & RARCH_FLAGS_UPS_PREF)
         content_ctx->flags |= CONTENT_INFO_FLAG_IS_UPS_PREF;
#ifdef HAVE_XDELTA
      if (rarch_flags & RARCH_FLAGS_XDELTA_PREF)
         content_ctx->flags |= CONTENT_INFO_FLAG_IS_XDELTA_PREF;
#endif /* HAVE_XDELTA */
      if (runloop_st && (runloop_st->flags & RUNLOOP_FLAG_PATCH_BLOCKED))
         content_ctx->flags |= CONTENT_INFO_FLAG_PATCH_IS_BLOCKED;
   }
#endif /* HAVE_PATCH */

   if (runloop_st)
   {
      rarch_system_info_t *sys_info     = &runloop_st->system;
      struct retro_system_info *sysinfo = &sys_info->info;

      if (*runloop_st->name.ips)
         content_ctx->name_ips      = runloop_st->name.ips;
      if (*runloop_st->name.bps)
         content_ctx->name_bps      = runloop_st->name.bps;
      if (*runloop_st->name.ups)
         content_ctx->name_ups      = runloop_st->name.ups;
      if (*runloop_st->name.xdelta)
         content_ctx->name_xdelta   = runloop_st->name.xdelta;

      if (settings && settings->bools.set_supports_no_game_enable)
         content_ctx->flags |= CONTENT_INFO_FLAG_SET_SUPPORTS_NO_GAME_ENABLE;

      content_ctx->directory_cache = content_prepare_cache_directory(settings);

      if (sysinfo->valid_extensions && *sysinfo->valid_extensions)
         content_ctx->valid_extensions = sysinfo->valid_extensions;

      if (sysinfo->block_extract)
         content_ctx->flags |= CONTENT_INFO_FLAG_BLOCK_EXTRACT;
      if (sysinfo->need_fullpath)
         content_ctx->flags |= CONTENT_INFO_FLAG_NEED_FULLPATH;

      content_ctx->subsystem.data = sys_info->subsystem.data;
      content_ctx->subsystem.size = sys_info->subsystem.size;
   }
}

/***************************************************/
/* Content information context helper functions END */
/***************************************************/

/********************************/
/* Content file functions START */
/********************************/

#define BLCK_BLOCK_EXTRACT 1
#define BLCK_NEED_FULLPATH 2
#define BLCK_REQUIRED      4
#define BLCK_PERSISTENT    8

#ifdef HAVE_COMPRESSION
/* data_transfer source bridge for archive entries */
static int64_t content_file_entry_source_read(void *ud, uint8_t *dst,
      size_t n)
{
   return file_archive_entry_source_read(
         (file_archive_entry_source_t*)ud, dst, (int64_t)n);
}
#endif

/* data_transfer source bridge for a plain file */
static int64_t content_file_plain_source_read(void *ud, uint8_t *dst,
      size_t n)
{
   return filestream_read((RFILE*)ud, dst, (int64_t)n);
}

#ifdef HAVE_PATCH
/* Open a streaming applier for whatever patch this load would apply, or
 * NULL to leave the load on the existing whole-buffer patch pass. */
static patch_stream_t *content_file_patch_stream_open(
      content_information_ctx_t *content_ctx,
      size_t idx,
      enum rarch_content_type first_content_type,
      size_t src_len,
      void **patch_data,
      const char **patch_path)
{
   if (      idx != 0
         ||  first_content_type != RARCH_CONTENT_NONE
         || (content_ctx->flags & CONTENT_INFO_FLAG_PATCH_IS_BLOCKED))
   {
      *patch_data = NULL;
      *patch_path = NULL;
      return NULL;
   }

   return patch_content_stream_open(
         content_ctx->flags & CONTENT_INFO_FLAG_IS_IPS_PREF,
         content_ctx->flags & CONTENT_INFO_FLAG_IS_BPS_PREF,
         content_ctx->flags & CONTENT_INFO_FLAG_IS_UPS_PREF,
         content_ctx->flags & CONTENT_INFO_FLAG_IS_XDELTA_PREF,
         content_ctx->name_ips,
         content_ctx->name_bps,
         content_ctx->name_ups,
         content_ctx->name_xdelta,
         src_len, patch_data, patch_path);
}
#endif

#ifdef HAVE_PATCH
/* Abandon a streaming patch whose source never fully arrived.
 *
 * A stream that has seen only part of its source must never be
 * finished: the appliers treat a short source as a legitimately short
 * one and zero-fill the rest, so finishing here would silently replace
 * the content with a patch applied to a truncated ROM.  Dropping the
 * stream instead leaves the load to its fallback read, after which the
 * ordinary whole-buffer pass patches the complete buffer. */
static void content_file_patch_stream_drop(void **ps, void **patch_data)
{
   if (*ps)
   {
      patch_stream_free((patch_stream_t*)*ps);
      *ps = NULL;
   }
   free(*patch_data);
   *patch_data = NULL;
}
#endif

/* Drive a source-mode transfer to completion, advancing a streaming
 * patch (if any) over each span as it arrives, and detach the filled
 * buffer.  Shared by the archive-entry and plain-file loads so both get
 * the same interleaving and the same ownership handoff.
 *
 * Returns the detached buffer (caller frees) or NULL, in which case the
 * transfer has already been released. */
static uint8_t *content_file_pump_source(data_transfer_t *dt,
      void *patch_stream, size_t *out_len)
{
   uint8_t *out           = NULL;
#ifdef HAVE_PATCH
   patch_stream_t *ps     = (patch_stream_t*)patch_stream;
   const uint8_t  *base   = NULL;
   size_t          fed    = 0;
   size_t          total  = 0;
   size_t          avail  = 0;

   if (ps)
   {
      /* The transfer's buffer is one allocation that never moves, and
       * stays alive, detached as the content, until the patch is
       * finished: the patch reads the source there, not from a copy */
      base = data_transfer_ptr(dt, &total);
      patch_stream_set_source(ps, base);
   }
#else
   (void)patch_stream;
#endif

   while (     !data_transfer_complete(dt)
            && !data_transfer_failed(dt))
   {
#ifdef HAVE_PATCH
      avail = data_transfer_iterate(dt, 0);
      if (ps && avail > fed)
      {
         patch_stream_feed(ps, base + fed, avail - fed);
         fed = avail;
         /* Once the stream is dead its finish will fail anyway, so
          * stop pushing the rest of the content through it - the load
          * itself still has to complete. */
         if (patch_stream_failed(ps))
            ps = NULL;
      }
#else
      data_transfer_iterate(dt, 0);
#endif
   }

#ifdef HAVE_PATCH
   if (ps)
   {
      avail = data_transfer_avail(dt);
      if (avail > fed)
         patch_stream_feed(ps, base + fed, avail - fed);
   }
#endif

   if (!(out = (uint8_t*)data_transfer_source_detach(dt, out_len)))
      data_transfer_free(dt);
   return out;
}

/* ---- prefetch cache: bytes read ahead of the load ---- */

struct content_deferred_menu_load
{
   uint8_t *data;
   size_t size;
   char *fullpath;
   char *core_path;              /* the world this belongs to      */
   enum rarch_core_type type;
   content_ctx_info_t info;      /* argv-free by the deferral gate */
   bool showed_animation;        /* launch card already on screen */
};

/* Take (transfer ownership of) a prefetched buffer for this exact
 * path, if the prefetch task deposited one. */
static uint8_t *content_file_prefetch_take(content_state_t *p_content,
      const char *path, size_t *size)
{
   size_t i;
   for (i = 0; i < p_content->prefetch_count; i++)
   {
      struct content_deferred_menu_load *d = p_content->prefetch[i];
      if (d && string_is_equal(d->fullpath, path))
      {
         uint8_t *data = d->data;
         *size = d->size;
         p_content->prefetch[i] = NULL;
         free(d);
         return data;
      }
   }
   return NULL;
}

/**
 * content_file_load_into_memory:
 * @content_path : path of the content file.
 * @data         : buffer into which the content file will be read.
 * @data_size    : size of the resultant content buffer.
 *
 * Reads the content file into memory. Also performs soft patching
 * (see patch_content function) if soft patching has not been
 * blocked by the user.
 *
 * Returns: non-0 if successful, 0 on error.
 **/
static size_t content_file_load_into_memory(
      content_information_ctx_t *content_ctx,
      content_state_t *p_content,
      const char *content_path,
      bool content_compressed,
      size_t idx,
      enum rarch_content_type first_content_type,
      uint8_t **data)
{
   uint8_t *content_data = NULL;
   int64_t content_size  = 0;
#ifdef HAVE_PATCH
   /* Soft patching normally runs as a separate pass once the whole file
    * is resident.  When the patch can be resolved ahead of the load - it
    * depends only on the preference flags and which patch files exist,
    * never on the content - the applier is opened here and advanced over
    * each span as it arrives, so the patch keeps pace with the load
    * instead of following it.  NULL means there is nothing streamable
    * and the existing patch_content pass below runs unchanged. */
   void           *patch_data = NULL;
   const char     *patch_src  = NULL;
   bool            streamed   = false;
#endif
   /* Streaming patch handle, kept opaque and declared unconditionally so
    * the load paths can hand it to the pump without a HAVE_PATCH branch
    * of their own.  Always NULL when patching is compiled out. */
   void           *patch_ps   = NULL;

   RARCH_LOG("[Content] %s: \"%s\".\n",
         msg_hash_to_str(MSG_LOADING_CONTENT_FILE), content_path);

   /* A prefetched buffer for this exact path short-circuits the
    * read entirely: the bytes streamed in ahead of the load, a
    * budgeted slice per task tick, while the frontend kept
    * running. */
   {
      size_t pre_size = 0;
      if ((content_data = content_file_prefetch_take(p_content,
            content_path, &pre_size)))
         content_size = (int64_t)pre_size;
   }
   /* Read content from file into memory buffer */
#ifdef HAVE_COMPRESSION
   if (content_data)
   {
      /* prefetched above */
   }
   else if (content_compressed)
   {
      /* Prefer the incremental entry source on the data_transfer
       * spine: the entry inflates chunk by chunk directly into the
       * exact-size destination as it is read - decompression and
       * loading interleave instead of running as one opaque gulp -
       * and the pump takes a byte budget, so this read is ready to
       * be sliced across task ticks once the surrounding load flow
       * is.  (Today it is still pumped to completion in place:
       * behaviour and bytes are identical to the classic path.)
       * Backends without independently decodable entries (7z solid
       * blocks) and anything unexpected fall back to the classic
       * whole-entry read below. */
      int64_t src_usize                 = 0;
      file_archive_entry_source_t *src  =
            file_archive_entry_source_open(content_path, &src_usize);
      if (src)
      {
         if (src_usize > 0)
         {
            data_transfer_t *dt = data_transfer_open_source(
                  (size_t)src_usize, content_file_entry_source_read,
                  src);
            if (dt)
            {
               size_t out_len = 0;
#ifdef HAVE_PATCH
               patch_ps = content_file_patch_stream_open(content_ctx,
                     idx, first_content_type, (size_t)src_usize,
                     &patch_data, &patch_src);
#endif
               if ((content_data = content_file_pump_source(dt,
                     patch_ps, &out_len)))
                  content_size = (int64_t)out_len;
#ifdef HAVE_PATCH
               else
                  content_file_patch_stream_drop(&patch_ps, &patch_data);
#endif
            }
         }
         file_archive_entry_source_close(src);
      }
      if (!content_data)
      {
         if (!file_archive_compressed_read(content_path,
               (void**)&content_data, NULL, &content_size))
            return 0;
      }
   }
   else
#endif
   if (!content_data)
   {
      /* Plain file: pump it through the same source-mode transfer the
       * archive path uses, rather than one blocking whole-file read.
       * That puts uncompressed content - the common case - on the
       * sliceable spine too, and lets a patch advance alongside the
       * read instead of running as a pass afterwards.
       *
       * Falls back to filestream_read_file if the file cannot be
       * opened, sized, or transferred, so nothing that loaded before
       * stops loading now. */
      RFILE *fp = filestream_open(content_path,
            RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);

      if (fp)
      {
         int64_t fsize = filestream_get_size(fp);

         if (fsize > 0)
         {
            data_transfer_t *dt = data_transfer_open_source((size_t)fsize,
                  content_file_plain_source_read, fp);

            if (dt)
            {
               size_t out_len = 0;
#ifdef HAVE_PATCH
               patch_ps = content_file_patch_stream_open(content_ctx,
                     idx, first_content_type, (size_t)fsize,
                     &patch_data, &patch_src);
#endif
               if ((content_data = content_file_pump_source(dt,
                     patch_ps, &out_len)))
                  content_size = (int64_t)out_len;
#ifdef HAVE_PATCH
               else
                  content_file_patch_stream_drop(&patch_ps, &patch_data);
#endif
            }
         }
         filestream_close(fp);
      }

      if (!content_data)
      {
         if (!filestream_read_file(content_path,
               (void**)&content_data, &content_size))
            return 0;
      }
   }

   if (content_size < 0)
   {
      /* Nothing downstream can use this, and the patch stream must not
       * outlive the function that owns it. */
#ifdef HAVE_PATCH
      content_file_patch_stream_drop(&patch_ps, &patch_data);
#endif
      free(content_data);
      return 0;
   }

#ifdef HAVE_PATCH
   /* Complete a streamed patch.  The source is still fully resident here
    * (the transfer buffer we just detached), so a patch that turns out to
    * be malformed costs nothing: keep the unpatched buffer and let the
    * normal pass below try again, which is exactly what happens today
    * when an applier rejects a patch. */
   if (patch_ps)
   {
      size_t patched_len = (size_t)content_size;

      /* The source was fed from content_data itself: an IPS patch goes
       * on it where it lies, any other replaces it */
      if (      content_data
            &&  patch_stream_finish_into((patch_stream_t*)patch_ps,
                     &content_data, &patched_len))
      {
         content_size = (int64_t)patched_len;
         streamed     = true;
         if (idx == 0)
            p_content->flags |= CONTENT_ST_FLAG_FIRST_PATCHED;

         if (config_get_ptr()->bools.notification_show_patch_applied)
         {
            /* Same wording as the whole-buffer path: the patch's
             * file name, not the format it happens to be. */
            char msg[128];
            const char *patch_filename = patch_src
                  ? path_basename_nocompression(patch_src) : NULL;
            size_t _len = snprintf(msg, sizeof(msg),
                  msg_hash_to_str(MSG_APPLYING_PATCH),
                  patch_filename ? patch_filename :
                        msg_hash_to_str(MENU_ENUM_LABEL_VALUE_UNKNOWN));
            runloop_msg_queue_push(msg, _len, 1, 180, false, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
         }
      }
      patch_stream_free((patch_stream_t*)patch_ps);
      patch_ps = NULL;
      free(patch_data);
      patch_data = NULL;
   }
#endif

   /* First content file is significant: attempt to do
    * soft patching, CRC checking, etc. */
   if (idx == 0)
   {
      /* If we have a media type, ignore patches. */
      if (first_content_type == RARCH_CONTENT_NONE)
      {
#ifdef HAVE_PATCH
         /* Attempt to apply a patch, unless one was already streamed
          * alongside the load above. */
         if (     !streamed
               && !(content_ctx->flags & CONTENT_INFO_FLAG_PATCH_IS_BLOCKED)
               && patch_content(
                  content_ctx->flags & CONTENT_INFO_FLAG_IS_IPS_PREF,
                  content_ctx->flags & CONTENT_INFO_FLAG_IS_BPS_PREF,
                  content_ctx->flags & CONTENT_INFO_FLAG_IS_UPS_PREF,
                  content_ctx->flags & CONTENT_INFO_FLAG_IS_XDELTA_PREF,
                  content_ctx->name_ips,
                  content_ctx->name_bps,
                  content_ctx->name_ups,
                  content_ctx->name_xdelta,
                  (uint8_t**)&content_data,
                  (void*)&content_size))
            p_content->flags |= CONTENT_ST_FLAG_FIRST_PATCHED;
#endif
      }
   }

   *data      = content_data;

   return (size_t)content_size;
}

#ifdef HAVE_COMPRESSION
static bool content_file_extract_from_archive(
      content_information_ctx_t *content_ctx,
      content_file_list_t *file_list,
      const char *valid_exts,
      const char **content_path,
      char **err_string)
{
   const char *tmp_path_ptr = NULL;
   size_t _len;
   unsigned i;
   char tmp_path[PATH_MAX_LENGTH];
   char tmp_dir[DIR_MAX_LENGTH];
   struct content_temporary_file *node;

   tmp_path[0]  = '\0';

   /* TODO/FIXME - localize */
   RARCH_LOG("[Content] Core requires uncompressed content - "
         "extracting archive to temporary directory...\n");

   /* The member is written under a directory of our own rather than
    * straight into the cache or content directory.  Extraction keeps
    * the member's own basename - savefile and savestate paths are
    * derived from it, so a uniquified file name would silently move
    * a user's saves - and a name that is already taken beside the
    * archive would otherwise be overwritten here and deleted again
    * on teardown, taking an unrelated file with it.  A directory of
    * our own makes the collision impossible instead of detecting it.
    *
    * The cache directory is the parent when one is configured;
    * otherwise the archive's own directory is, which is the only
    * location known to exist and be writable at this point. */
   if (content_ctx->directory_cache && *content_ctx->directory_cache)
   {
      strlcpy(tmp_dir, content_ctx->directory_cache, sizeof(tmp_dir));
      fill_pathname_slash(tmp_dir, sizeof(tmp_dir));
   }
   else
      fill_pathname_basedir(tmp_dir, *content_path, sizeof(tmp_dir));

   _len = strlen(tmp_dir);

   /* First name not already on disk wins.  A stale directory from a
    * previous run - a crash between extraction and teardown - is
    * therefore stepped over rather than reused, so its contents can
    * never be mistaken for this load's content. */
   for (i = 0; i < 1024; i++)
   {
      snprintf(tmp_dir + _len, sizeof(tmp_dir) - _len,
            ".extract-%u", i);
      if (!path_is_valid(tmp_dir))
         break;
   }

   if (i == 1024 || !path_mkdir(tmp_dir))
      goto error;

   /* Attempt to extract file  */
   if (!file_archive_extract_file(
         *content_path, valid_exts, tmp_dir,
         tmp_path, sizeof(tmp_path)))
   {
      /* Only ever removes the directory created just above, and it
       * is empty on this path, so nothing else can be caught by it. */
      filestream_delete(tmp_dir);
      goto error;
   }

   /* Add path of extracted file to temporary content
    * list (so it can be deleted when deinitialising
    * the core) */
   if (!(node = content_temporary_new(tmp_path, tmp_dir)))
   {
      filestream_delete(tmp_path);
      filestream_delete(tmp_dir);
      goto error;
   }
   tmp_path_ptr = content_file_list_track(file_list, node);

   /* Update content path pointer */
   *content_path = tmp_path_ptr;

   /* TODO/FIXME - localize */
   RARCH_LOG("[Content] Content successfully extracted to: \"%s\".\n",
         tmp_path);

   return true;

error:
   /* tmp_path is spent on this path - whatever the extraction left in
    * it is unused - so it carries the message rather than a second
    * buffer of its size sitting in the frame for the error case. */
   snprintf(tmp_path, sizeof(tmp_path), "%s: \"%s\".\n",
         msg_hash_to_str(MSG_FAILED_TO_EXTRACT_CONTENT_FROM_COMPRESSED_FILE),
         *content_path);
   *err_string = strdup(tmp_path);
   return false;
}
#endif

#ifdef HAVE_COMPRESSION
struct content_archive_choice
{
   char *joined;
   size_t prefix;
   size_t capacity;
   bool failed;
};

static void content_archive_choose_name(const char *name, void *ctx)
{
   struct content_archive_choice *choice = (struct content_archive_choice*)ctx;
   size_t len;
   if (choice->failed)
      return;
   if (choice->joined)
   {
      const char *best = choice->joined + choice->prefix;
      int order = dir_list_compare_paths(name, best, false);
      /* Archive order breaks ties between case-equivalent names. */
      if (order >= 0)
         return;
   }
   len = strlen(name) + 1;
   if (len > choice->capacity)
   {
      char *buf = len <= SIZE_MAX - choice->prefix
            ? (char*)realloc(choice->joined, choice->prefix + len) : NULL;
      if (!buf)
      {
         choice->failed = true;
         return;
      }
      choice->joined = buf;
      choice->capacity = len;
   }
   memcpy(choice->joined + choice->prefix, name, len);
}

static char *content_archive_first_path(const char *archive, const char *exts)
{
   struct content_archive_choice choice = {0};
   size_t base_len = strlen(archive);
   if (base_len > PATH_MAX_LENGTH - 2)
      base_len = PATH_MAX_LENGTH - 2;
   choice.prefix = base_len + 1;
   if (!file_archive_visit_filtered_names(archive, exts,
            content_archive_choose_name, &choice)
         || choice.failed || !choice.joined || !choice.joined[choice.prefix])
      goto error;
   memcpy(choice.joined, archive, base_len);
   choice.joined[base_len] = '#';
   if (choice.capacity > PATH_MAX_LENGTH - choice.prefix)
      choice.joined[PATH_MAX_LENGTH - 1] = '\0';
   return choice.joined;
error:
   free(choice.joined);
   return NULL;
}
#endif

static void content_file_get_path(
      struct content_load_path *elem,
      const char *valid_exts,
      const char **path,
      bool *path_is_compressed)
{
#ifdef HAVE_COMPRESSION
   bool block_extract;
   bool path_is_archive;
   bool path_is_inside_archive;
#endif
   const char *content_path = *path;

   if (!content_path || !*content_path)
   {
      *path = NULL;
      return;
   }

#if defined(ANDROID) && defined(HAVE_SAF)
   /* Convert content:// URIs to the path format used by the VFS */
   if (strncmp(content_path, "content://", sizeof "content://" - 1) == 0)
   {
      char *serialized_path = retro_vfs_path_from_content_saf(content_path);
      if (serialized_path)
      {
         /* The element owns the replacement. */
         free(elem->replacement);
         elem->replacement = serialized_path;
         elem->path = serialized_path;
         content_path = serialized_path;
      }
   }
#endif

#ifdef HAVE_COMPRESSION
   /* Check whether we are dealing with a
    * compressed file */
   block_extract          = (elem->flags & BLCK_BLOCK_EXTRACT) != 0;
   path_is_archive        = path_is_compressed_file(content_path);
   path_is_inside_archive = path_contains_compressed_file(content_path);
   /* A core that blocks extraction is handed a 'parent'
    * archive file as it is: read whole, or staged as a file */
   *path_is_compressed    = path_is_inside_archive
                         || (path_is_archive && !block_extract);

   /* If extraction is permitted and content is a
    * 'parent' archive file, must determine which
    * internal file to load
    * > file_archive_compressed_read() requires
    *   a 'complete' file path:
    *   <parent_archive>#<internal_file> */
   if (      !block_extract
          && path_is_archive
          && !path_is_inside_archive)
   {
      char *joined = content_archive_first_path(content_path, valid_exts);
      if (joined)
      {
         free(elem->replacement);
         elem->replacement = joined;
         elem->path = joined;
         content_path = joined;
      }
   }
#endif

   *path = content_path;
}

static void content_file_apply_overrides(
      content_state_t *p_content,
      struct content_load_path *elem,
      const char *path)
{
   const content_file_override_t *override = NULL;

   /* Check whether an override has been set
    * for files of this type */
   if (content_file_override_get_ext(p_content,
         path_get_extension(path), &override))
   {
      /* A frontend request for persistent data survives an override. */
      elem->flags &= BLCK_BLOCK_EXTRACT | BLCK_REQUIRED | BLCK_PERSISTENT;
      if (override->need_fullpath)
         elem->flags |= BLCK_NEED_FULLPATH;
      if (override->persistent_data)
         elem->flags |= BLCK_PERSISTENT;
   }
}

/**
 * content_file_load:
 * @special          : subsystem of content to be loaded. Can be NULL.
 *
 * Load content file (for libretro core).
 *
 * Returns : true if successful, otherwise false.
 **/
#if defined(HAVE_SMBCLIENT) || defined(HAVE_NFSCLIENT)
/* smb:// or nfs://: a path only the VFS can open. */
static bool content_path_is_network(const char *path)
{
   return path && (string_starts_with(path, "smb://") || string_starts_with(path, "nfs://"));
}
#endif

/* An extra console borrows one session ROM path for this call and
 * reads it without soft patches. Only replacements belong to its list. */
static bool content_file_list_build(
      content_state_t *p_content,
      content_file_list_t *file_list,
      struct content_load_path *elems,
      content_information_ctx_t *content_ctx,
      enum msg_hash_enums *error_enum,
      char **err_string,
      const struct retro_subsystem_info *special,
      enum rarch_content_type *first_type,
      const char *session_rom,
      const content_file_info_t *const *lends,
      unsigned num_lends,
      bool *vfs_copy)
{
   size_t i;
   content_information_ctx_t unpatched;
#if defined(__WINRT__) || defined(HAVE_SMBCLIENT) || defined(HAVE_NFSCLIENT)
   rarch_system_info_t *sys_info              = &runloop_state_get_ptr()->system;
#endif

   *first_type = RARCH_CONTENT_NONE;
   *vfs_copy   = false;
   /* console 0's build: whether its first file gets patched is found
    * out as it is read */
   if (!session_rom)
      p_content->flags &= ~CONTENT_ST_FLAG_FIRST_PATCHED;
   else
   {
      unpatched        = *content_ctx;
      unpatched.flags |= CONTENT_INFO_FLAG_PATCH_IS_BLOCKED;
      content_ctx      = &unpatched;
   }

   for (i = 0; i < file_list->size; i++)
   {
      const char *content_path = session_rom
            ? session_rom : elems[i].path;
      uint8_t *content_data    = NULL;
      size_t content_size      = 0;
      const char *valid_exts   = special
            ? special->roms[i].valid_extensions
            : content_ctx->valid_extensions;
      bool content_compressed  = false;
      bool borrowed            = false;

      /* Get content path */
      content_file_get_path(&elems[i], valid_exts,
            &content_path, &content_compressed);

      /* If content is missing and core requires content,
       * return an error */
      if (!content_path || !*content_path)
      {
         if ((elems[i].flags & BLCK_REQUIRED) != 0)
         {
            *error_enum = MSG_ERROR_LIBRETRO_CORE_REQUIRES_CONTENT;
            return false;
         }
      }
      else
      {
         /* If this is the first item of content,
          * get content type */
         if (i == 0)
            *first_type = path_is_media_type(content_path);

         /* Apply any file-type-specific content
          * handling overrides */
         if (p_content->content_override_list)
            content_file_apply_overrides(p_content, &elems[i], content_path);

         /* If core does not require 'fullpath', load
          * the content into memory */

         /* Doesn't need fullpath? */
         if (!((elems[i].flags & BLCK_NEED_FULLPATH) != 0))
         {
            unsigned j;
            content_data = NULL;
            /* the same file another list holds, unpatched and kept
             * until that list is freed: read where it lies */
            for (j = 0; j < num_lends && !borrowed; j++)
               if (string_is_equal(lends[j]->full_path, content_path))
               {
                  content_data = (uint8_t*)lends[j]->data;
                  content_size = lends[j]->data_size;
                  borrowed     = true;
               }
            if (     !borrowed
                  && (content_size = content_file_load_into_memory(
                  content_ctx, p_content, content_path,
                  content_compressed, i, *first_type,
                  &content_data)) == 0)
            {
               char msg[PATH_MAX_LENGTH];
               snprintf(msg, sizeof(msg), "%s: \"%s\".\n",
                     msg_hash_to_str(MSG_COULD_NOT_READ_CONTENT_FILE),
                     content_path);
               *err_string = strdup(msg);
               return false;
            }
         }
         else
         {
#ifdef HAVE_COMPRESSION
            /* If this is compressed content and need_fullpath
             * is true, extract it to a temporary file */
            if (    content_compressed
                && !((elems[i].flags & BLCK_BLOCK_EXTRACT) != 0)
                && !content_file_extract_from_archive(content_ctx, file_list,
                     valid_exts, &content_path, err_string))
               return false;
#endif
#if defined(HAVE_SMBCLIENT) || defined(HAVE_NFSCLIENT)
            /* Network content for a core that reads paths itself: an
             * smb:// or nfs:// path means nothing to its fopen(), so
             * the file is staged into the cache directory and the
             * copy handed over (and removed when the content is
             * unloaded). A core that goes through the VFS streams the
             * original, which is what keeps large disc images usable.
             * Compressed content was extracted through the VFS above
             * and is already local by the time it gets here. */
            if (   !sys_info->supports_vfs
                && !content_compressed
                && content_path_is_network(content_path))
            {
               char new_path[PATH_MAX_LENGTH];

               if (!content_ctx->directory_cache || !*content_ctx->directory_cache
                     || !path_is_directory(content_ctx->directory_cache))
               {
                  char msg[PATH_MAX_LENGTH];
                  /* TODO/FIXME - localize */
                  snprintf(msg, sizeof(msg),
                        "%s: \"%s\". (this core needs a local file; set a Cache Directory)\n",
                        msg_hash_to_str(MSG_COULD_NOT_READ_CONTENT_FILE),
                        content_path);
                  *err_string = strdup(msg);
                  return false;
               }
               /* A private directory of its own, so the copy can never
                * land on (and later remove) an unrelated cache file, and
                * two remote files sharing a name cannot collide; the
                * basename is kept inside it for the save paths. The
                * copy is written under a part name and renamed into
                * place only once complete. */
               {
                  char stage_dir[PATH_MAX_LENGTH];
                  char part_path[PATH_MAX_LENGTH];
                  static unsigned stage_seq = 0;
                  unsigned attempt;
                  bool made = false;
                  struct content_temporary_file *node;

                  for (attempt = 0; attempt < 64 && !made; attempt++)
                  {
                     snprintf(new_path, sizeof(new_path), "retroarch-stage-%u-%u",
                           (unsigned)cpu_features_get_time_usec(), ++stage_seq);
                     fill_pathname_join_special(stage_dir, content_ctx->directory_cache,
                           new_path, sizeof(stage_dir));
                     if (!path_is_directory(stage_dir) && !path_is_valid(stage_dir))
                        made = path_mkdir(stage_dir);
                  }
                  if (!made)
                  {
                     char msg[PATH_MAX_LENGTH];
                     snprintf(msg, sizeof(msg), "%s: \"%s\". (no staging directory in the cache)\n",
                           msg_hash_to_str(MSG_COULD_NOT_READ_CONTENT_FILE),
                           content_path);
                     *err_string = strdup(msg);
                     return false;
                  }
                  fill_pathname_join_special(new_path, stage_dir,
                        path_basename(content_path), sizeof(new_path));
                  strlcpy(part_path, new_path, sizeof(part_path));
                  strlcat(part_path, ".part", sizeof(part_path));
                  RARCH_LOG("[Content] Core does not support VFS - staging network content to \"%s\".\n",
                        new_path);
                  if (!(node = content_temporary_new(new_path, stage_dir)))
                  {
                     filestream_delete(stage_dir);
                     return false;
                  }
                  if (filestream_copy(content_path, part_path) != 0
                        || filestream_rename(part_path, new_path) != 0)
                  {
                     char msg[PATH_MAX_LENGTH];
#ifdef HAVE_NFSCLIENT
                     if (content_path[0] == 'n')
                        RARCH_ERR("[Content] NFS: %s\n", nfs_get_last_error());
#endif
                     free(node);
                     filestream_delete(part_path);
                     filestream_delete(stage_dir);
                     snprintf(msg, sizeof(msg), "%s: \"%s\". (during copy read or write)\n",
                           msg_hash_to_str(MSG_COULD_NOT_READ_CONTENT_FILE),
                           content_path);
                     *err_string = strdup(msg);
                     return false;
                  }
                  content_path = content_file_list_track(file_list, node);
                  *vfs_copy = true;
               }
            }
#endif
#ifdef __WINRT__
            /* TODO: When support for the 'actual' VFS is added,
             * there will need to be some more logic here */
            if (   !sys_info->supports_vfs
                && !is_path_accessible_using_standard_io(content_path))
            {
               /* Try to copy ACL to file first. If successful, this should mean that cores using standard I/O can still access them
               *  It would be better to set the ACL to allow full access for all application packages. However,
               *  this is substantially easier than writing out new functions to do this
               *  Copy ACL from localstate
               *  I am genuinely really proud of these work arounds
               */
               wchar_t wcontent_path[MAX_PATH];
               /* A path that does not convert, or does not fit with
                * its terminator, has no ACL set */
               if (mbstowcs(wcontent_path, content_path, MAX_PATH) < MAX_PATH)
                  uwp_set_acl(wcontent_path, L"S-1-15-2-1");
               if (!is_path_accessible_using_standard_io(content_path))
               {
                  /* Fallback to a file copy into an accessible directory */
                  char new_basedir[DIR_MAX_LENGTH];
                  char new_path[PATH_MAX_LENGTH];
                  struct content_temporary_file *node;

                  RARCH_LOG("[Content] Core does not support VFS"
                     " - copying to cache directory...\n");

                  if (content_ctx->directory_cache && *content_ctx->directory_cache)
                     strlcpy(new_basedir, content_ctx->directory_cache,
                        sizeof(new_basedir));
                  else
                     new_basedir[0] = '\0';

                  if ( (!new_basedir || !*new_basedir)
                     || !path_is_directory(new_basedir)
                     || !is_path_accessible_using_standard_io(new_basedir))
                  {
                     size_t _len;
                     DWORD basedir_attribs;
                     RARCH_WARN("[Content] Tried copying to cache directory, "
                        "but cache directory was not set or found. "
                        "Setting cache directory to root of writable app directory...\n");
                     _len = strlcpy(new_basedir, uwp_dir_data, sizeof(new_basedir));
                     strlcpy_lit(new_basedir + _len,
                           "VFSCACHE\\",
                           sizeof(new_basedir) - _len);
                     basedir_attribs = GetFileAttributes(new_basedir);
                     if (       (basedir_attribs == INVALID_FILE_ATTRIBUTES)
                           || (!(basedir_attribs & FILE_ATTRIBUTE_DIRECTORY)))
                     {
                        if (!CreateDirectoryA(new_basedir, NULL))
                           strlcpy(new_basedir, uwp_dir_data, sizeof(new_basedir));
                     }
                  }
                  fill_pathname_join_special(new_path, new_basedir,
                     path_basename(content_path), sizeof(new_path));

                  /* filestream_copy() goes through the VFS copy, and
                   * the destination directory is created for us. */
                  if (!(node = content_temporary_new(new_path, NULL)))
                     return false;
                  if (filestream_copy(content_path, new_path) != 0)
                  {
                     char msg[PATH_MAX_LENGTH];
                     free(node);
                     /* TODO/FIXME - localize */
                     snprintf(msg, sizeof(msg), "%s: \"%s\". (during copy read or write)\n",
                        msg_hash_to_str(MSG_COULD_NOT_READ_CONTENT_FILE),
                        content_path);
                     *err_string = strdup(msg);
                     return false;
                  }

                  content_path = content_file_list_track(file_list, node);

                  *vfs_copy = true;
               }
            }
#endif
            RARCH_LOG("[Content] %s\n", msg_hash_to_str(
                  MSG_CONTENT_LOADING_SKIPPED_IMPLEMENTATION_WILL_DO_IT));

            /* First content file is significant: need to
             * perform CRC calculation, but defer this
             * until value is used */
            if (i == 0)
            {
            }
         }
      }

      /* Add current entry to content file list */
      if (!content_file_list_set_info(
            file_list,
            content_path, content_data, content_size,
            ((elems[i].flags & BLCK_PERSISTENT) != 0), i))
      {
         RARCH_LOG("[Content] Failed to process content file: \"%s\".\n", content_path);
         if (content_data && !borrowed)
            free((void*)content_data);
         *error_enum = MSG_FAILED_TO_LOAD_CONTENT;
         return false;
      }
      file_list->entries[i].data_borrowed = borrowed;
   }

   return true;
}

static bool content_file_load(
      content_state_t *p_content,
      struct content_load_paths *content,
      content_information_ctx_t *content_ctx,
      enum msg_hash_enums *error_enum,
      char **err_string,
      const struct retro_subsystem_info *special)
{
   retro_ctx_load_content_info_t load_info;
   bool vfs_copy;
   enum rarch_content_type first_type;

   if (!content_file_list_build(p_content, p_content->content_list, content->elems,
            content_ctx, error_enum, err_string, special, &first_type, NULL,
            NULL, 0, &vfs_copy))
      return false;

   /* Load content into core */
   load_info.count      = content->size;
   load_info.first_path = content->elems[0].path;
   load_info.special = special;
   load_info.info    = p_content->content_list->game_info;

   if (!core_load_game(&load_info))
   {
      /* This is probably going to fail on multifile ROMs etc.
       * so give a visible explanation of what is likely wrong */
      if (vfs_copy)
         *error_enum = MSG_ERROR_LIBRETRO_CORE_REQUIRES_VFS;
      else
         *error_enum = MSG_FAILED_TO_LOAD_CONTENT;

      return false;
   }

#ifdef HAVE_CHEEVOS
   if (!special)
   {
      const char *first_content_path =
            p_content->content_list->entries[0].full_path;
      if (first_content_path && *first_content_path)
      {
         if (first_type == RARCH_CONTENT_NONE)
         {
            if (!core_session_pending())
            {
               content_file_info_t *e = &p_content->content_list->entries[0];
               rcheevos_load(p_content->content_list->game_info);
               /* lent to the hasher instead of freed after the load */
               if (     e->data
                     && !e->persistent_data
                     && !e->data_borrowed
                     && rcheevos_hash_data_take(e->data))
               {
                  e->data      = NULL;
                  e->data_size = 0;
               }
               return true;
            }
            p_content->flags |= CONTENT_ST_FLAG_SESSION_CHEEVOS_PENDING;
            return true;
         }
      }
   }
   rcheevos_pause_hardcore();
#endif

   return true;
}

static const struct retro_subsystem_info *content_file_init_subsystem(
      const struct retro_subsystem_info *subsystem_data,
      size_t subsystem_current_count,
      enum msg_hash_enums *error_enum,
      char **err_string,
      bool *ret)
{
   const struct subsystem_paths *subsystem              = path_get_subsystem_list();
   const struct retro_subsystem_info *special = libretro_find_subsystem_info(
            subsystem_data, (unsigned)subsystem_current_count,
            path_get(RARCH_PATH_SUBSYSTEM));

   if (!special)
   {
      char msg[128];
      /* TODO/FIXME - localize */
      snprintf(msg, sizeof(msg),
            "Failed to find subsystem \"%s\" in libretro implementation.\n",
            path_get(RARCH_PATH_SUBSYSTEM));
      *err_string = strdup(msg);
      *ret = false;
      return NULL;
   }

   if (special->num_roms)
   {
      if (!subsystem)
      {
         *error_enum = MSG_ERROR_LIBRETRO_CORE_REQUIRES_SPECIAL_CONTENT;
         *ret = false;
         return NULL;
      }

      if (special->num_roms != subsystem->size)
      {
         char msg[128];
         /* TODO/FIXME - localize */
         snprintf(msg, sizeof(msg),
               "Libretro core requires %u content files for "
               "subsystem \"%s\", but %u content files were provided.\n",
               special->num_roms, special->desc,
               (unsigned)subsystem->size);
         *err_string = strdup(msg);
         *ret = false;
         return NULL;
      }
   }
   else if (subsystem && subsystem->size)
   {
      char msg[128];
      /* TODO/FIXME - localize */
      snprintf(msg, sizeof(msg),
            "Libretro core takes no content for subsystem \"%s\", "
            "but %u content files were provided.\n",
            special->desc,
            (unsigned)subsystem->size);
      *err_string = strdup(msg);
      *ret = false;
      return NULL;
   }

   *ret = true;
   return special;
}

static bool content_file_set_attributes(
      struct content_load_paths *content,
      const struct retro_subsystem_info *special,
      content_information_ctx_t *content_ctx)
{
   const struct subsystem_paths *subsystem = path_get_subsystem_list();

   if (!path_is_empty(RARCH_PATH_SUBSYSTEM) && special)
   {
      size_t i;

      /* Reserve the entire list before appending. The inline array
       * supplied by content_init must never reach realloc(). */
      if (subsystem && subsystem->size > content->cap)
      {
         struct content_load_path *elems = (struct content_load_path*)
               calloc(subsystem->size, sizeof(*elems));
         if (!elems)
            return false;
         content->elems = elems;
         content->cap   = subsystem->size;
      }

      /* A subsystem that takes no content may have no list */
      for (i = 0; subsystem && i < subsystem->size; i++)
      {
         int flags;

         flags = 0;
         if (special->roms[i].block_extract)
            flags |= BLCK_BLOCK_EXTRACT;
         if (special->roms[i].need_fullpath)
            flags |= BLCK_NEED_FULLPATH;
         if (special->roms[i].required)
            flags |= BLCK_REQUIRED;

         content->elems[i].path = subsystem_path_at(subsystem, i);
         content->elems[i].flags = flags;
         content->size++;
      }
   }
   else
   {
      int flags;
      const char *content_path = path_get(RARCH_PATH_CONTENT);
      uint8_t content_flags    = content_get_flags();

      flags = 0;
      if (content_ctx->flags & CONTENT_INFO_FLAG_BLOCK_EXTRACT)
         flags |= BLCK_BLOCK_EXTRACT;
      if (content_ctx->flags & CONTENT_INFO_FLAG_NEED_FULLPATH)
         flags |= BLCK_NEED_FULLPATH;
      if (!(content_flags
            & CONTENT_ST_FLAG_CORE_DOES_NOT_NEED_CONTENT))
         flags |= BLCK_REQUIRED;

      /* If runahead is supported and we are not using
       * subsystems, content data buffer must *always*
       * be persistent, since user may toggle second
       * instance runahead at any time (and secondary
       * core initialisation requires valid data) */
#if defined(HAVE_RUNAHEAD)
      flags |= BLCK_PERSISTENT;
#endif

      if (!content_path || !*content_path)
      {
         if (  (content_flags & CONTENT_ST_FLAG_CORE_DOES_NOT_NEED_CONTENT)
             && content_ctx->flags
             &  CONTENT_INFO_FLAG_SET_SUPPORTS_NO_GAME_ENABLE)
            content_path = "";
         else
            return true;
      }
      content->elems[0].path = content_path;
      content->elems[0].flags = flags;
      content->size = 1;
   }
   return true;
}

/**
 * content_init_file:
 *
 * Initializes and loads a content file for the currently
 * selected libretro core.
 *
 * Returns : true if successful, otherwise false.
 **/
static bool content_file_init(
      content_information_ctx_t *content_ctx,
      content_state_t *p_content,
      struct content_load_paths *content,
      enum msg_hash_enums *error_enum,
      char **err_string)
{
   bool subsystem_path_is_empty               = path_is_empty(RARCH_PATH_SUBSYSTEM);
   bool ret                                   = subsystem_path_is_empty;
   const struct retro_subsystem_info *special = subsystem_path_is_empty ?
         NULL : content_file_init_subsystem(content_ctx->subsystem.data,
               content_ctx->subsystem.size, error_enum, err_string, &ret);

   if (!ret)
      return false;

   if (!content_file_set_attributes(content, special, content_ctx))
   {
      *error_enum = MSG_FAILED_TO_LOAD_CONTENT;
      return false;
   }

   if (content->size > 0)
   {
      content_file_list_t *file_list = content_file_list_init(content->size);
      if (file_list)
      {
         p_content->content_list     = file_list;
         ret = content_file_load(p_content, content, content_ctx,
               error_enum, err_string, special);

         content_file_list_free_transient_data(p_content->content_list);
#ifdef CORE_INSTANCE_HAVE_CONSOLES
         /* consoles 1+ read their ROMs as console 0 did, with the core's
          * content overrides but unpatched, and keep the data for the
          * session as console 0 does */
         if (ret && core_session_pending() >= 2)
         {
            runloop_state_t *runloop_st = runloop_state_get_ptr();
            unsigned k;
            for (k = 1; k < core_session_pending(); k++)
            {
               runloop_console_t *rec     = &runloop_st->consoles[k];
               struct content_load_path elem = {0};
               const char *rom            = core_session_rom(k);
               content_file_list_t *files = content_file_list_init(1);
               enum msg_hash_enums why    = MSG_FAILED_TO_LOAD_CONTENT;
               char *why_string           = NULL;
               enum rarch_content_type first_type;
               bool vfs_copy;
               const content_file_info_t *lends[CORE_SESSION_MAX];
               unsigned num_lends         = 0;
               unsigned j;

               /* Consoles below k unload after it: a ROM one of them
                * holds is borrowed, not read again. Console 0's only
                * if no patch went on it. */
               for (j = 0; j < k; j++)
               {
                  const content_file_list_t *held = j
                     ? runloop_st->consoles[j].content
                     : p_content->content_list;
                  const content_file_info_t *e    =
                        (held && held->size) ? &held->entries[0] : NULL;
                  if (     e && e->data && e->persistent_data
                        && e->full_path
                        && (j || !(p_content->flags
                              & CONTENT_ST_FLAG_FIRST_PATCHED)))
                     lends[num_lends++] = e;
               }

               elem.flags = BLCK_REQUIRED | BLCK_PERSISTENT;
               if (content_ctx->flags & CONTENT_INFO_FLAG_BLOCK_EXTRACT)
                  elem.flags |= BLCK_BLOCK_EXTRACT;
               if (content_ctx->flags & CONTENT_INFO_FLAG_NEED_FULLPATH)
                  elem.flags |= BLCK_NEED_FULLPATH;

               content_file_list_free(rec->content);
               rec->content = NULL;
               if (     rom && files
                     && content_file_list_build(p_content, files, &elem,
                        content_ctx, &why, &why_string, NULL, &first_type,
                        rom, lends, num_lends, &vfs_copy))
               {
                  rec->content = files;
                  files        = NULL;
               }
               else
               {
                  RARCH_ERR("[Content] Console %u: %s%s", k + 1,
                        why_string ? why_string : msg_hash_to_str(why),
                        why_string ? "" : "\n");
                  rec->failed = true;
               }
               content_file_list_free(files);
               free(elem.replacement);
               free(why_string);
            }
         }
#endif
         return ret;
      }
   }

   if (!special)
   {
      *error_enum = MSG_ERROR_LIBRETRO_CORE_REQUIRES_CONTENT;
      return false;
   }
   return true;
}

/******************************/
/* Content file functions END */
/******************************/

/**
 * content_load_init_wrap:
 * @args                 : Input arguments.
 * @argc                 : Count of arguments.
 * @argv                 : Arguments.
 *
 * Generates an @argc and @argv pair based on @args
 * of type rarch_main_wrap.
 **/
static char *content_load_init_wrap(
      const struct rarch_main_wrap *args,
      int *argc, char **argv, bool lend_session)
{
   const char *source[MAX_ARGS];
   char *block, *tail;
   size_t bytes = 0;
   int i, owned;
   bool has_session = args->session_count >= 2
      && args->session_count <= RARCH_MAIN_WRAP_SESSION_MAX;

   *argc = 0;
   source[(*argc)++] = "retroarch";

   if (has_session)
   {
      if (*argc < MAX_ARGS)
         source[(*argc)++] = "--session";
   }
   else if (args->content_path)
   {
      RARCH_LOG("[Core] Using content: \"%s\".\n", args->content_path);
      source[(*argc)++] = args->content_path;
   }
#ifdef HAVE_MENU
   else
   {
      RARCH_LOG("[Core] %s\n",
            msg_hash_to_str(MSG_NO_CONTENT_STARTING_DUMMY_CORE));
      source[(*argc)++] = "--menu";
   }
#endif

   if (args->sram_path && *argc + 1 < MAX_ARGS)
   {
      source[(*argc)++] = "-s";
      source[(*argc)++] = args->sram_path;
   }

   if (args->state_path && *argc + 1 < MAX_ARGS)
   {
      source[(*argc)++] = "-S";
      source[(*argc)++] = args->state_path;
   }

   if (args->config_path && *argc + 1 < MAX_ARGS)
   {
      source[(*argc)++] = "-c";
      source[(*argc)++] = args->config_path;
   }

#ifdef HAVE_DYNAMIC
   if (args->libretro_path && *argc + 1 < MAX_ARGS)
   {
      source[(*argc)++] = "-L";
      source[(*argc)++] = args->libretro_path;
   }
#endif

   if ((args->flags & RARCH_MAIN_WRAP_FLAG_VERBOSE) && *argc < MAX_ARGS)
      source[(*argc)++] = "-v";

   owned = *argc;
   if (has_session)
   {
      unsigned r;
      if (*argc < MAX_ARGS)
         source[(*argc)++] = "--";
      owned = *argc;
      for (r = 0; r < args->session_count && *argc < MAX_ARGS; r++)
      {
         if (args->session_roms[r])
         {
            RARCH_LOG("[Core] Using session content %u: \"%s\".\n",
                  r, args->session_roms[r]);
            source[(*argc)++] = args->session_roms[r];
         }
      }
   }

   /* Frontends receive writable argv. Only the job's session ROMs are
    * already owned for the entire parse and frontend argument pass. */
   if (!lend_session)
      owned = *argc;
   for (i = 0; i < owned; i++)
   {
      size_t n = strlen(source[i]) + 1;
      if (n > SIZE_MAX - bytes)
         return NULL;
      bytes += n;
   }
   if (!(block = (char*)malloc(bytes)))
      return NULL;
   tail = block;
   for (i = 0; i < owned; i++)
   {
      size_t n = strlen(source[i]) + 1;
      argv[i] = tail;
      memcpy(tail, source[i], n);
      tail += n;
   }
   for (; i < *argc; i++)
      argv[i] = (char*)source[i];
   return block;
}

/* ---- the content load: a job the frame loop advances in stages ---- */

enum content_load_stage
{
   CONTENT_LOAD_STAGE_NONE = 0,
   /* The old session closes: SRAM written, core unloaded; the drivers
    * stay up when staged. */
   CONTENT_LOAD_STAGE_DEINIT,
   /* A save or load state task is still inside the old core: the
    * close waits for it, presenting, and finishes when it is out. */
   CONTENT_LOAD_STAGE_CLOSE_WAIT,
   /* The new core's library is opened on the task worker, presenting,
    * now that the old one is closed. */
   CONTENT_LOAD_STAGE_CORE_PRELOAD,
   /* The new core comes up behind those drivers: configuration,
    * task queue, dlopen, retro_init, the content read, retro_load_game. */
   CONTENT_LOAD_STAGE_CORE,
   /* One driver reinit against the new core, then the session tail
    * and whatever the entry point asked for after the load. */
   CONTENT_LOAD_STAGE_DRIVERS,
   CONTENT_LOAD_STAGE_FIRMWARE,
   CONTENT_LOAD_STAGE_SESSION,
   /* Ahead of all others: a share is asked for the content on a task
    * worker, presenting, with the old session still up. */
   CONTENT_LOAD_STAGE_SHARE
};

/* What an entry point wants done once the load is through. */
enum content_load_after
{
   CONTENT_LOAD_AFTER_HISTORY          = 1 << 0,
   CONTENT_LOAD_AFTER_HISTORY_MENU     = 1 << 1, /* launched from menu   */
   CONTENT_LOAD_AFTER_HISTORY_CLI      = 1 << 2,
   CONTENT_LOAD_AFTER_HISTORY_UI       = 1 << 3, /* companion UI         */
   CONTENT_LOAD_AFTER_QUICK_MENU       = 1 << 4,
   CONTENT_LOAD_AFTER_QUICK_MENU_KEEP  = 1 << 5, /* without a menu flush */
   CONTENT_LOAD_AFTER_MENU_ON_FAIL     = 1 << 6, /* retroarch_menu_running */
   CONTENT_LOAD_AFTER_DUMMY_IS_FAIL    = 1 << 7, /* the dummy core counts as failure */
   CONTENT_LOAD_AFTER_QUIT_ON_FAIL     = 1 << 8, /* retroarch_main_quit_failure */
   /* Not after-work: a re-run whose box was up skips the firmware stage */
   CONTENT_LOAD_AFTER_FIRMWARE_ASKED   = 1 << 9,
   CONTENT_LOAD_AFTER_SESSION_UNLOAD   = 1 << 10,
   CONTENT_LOAD_AFTER_UNLOAD           = 1 << 11
};

#ifdef HAVE_CORE_LOAD_CHECK
struct content_load_parked;
#endif

#ifdef HAVE_MENU
struct content_firmware
{
   size_t index;
   unsigned missing_count;
   char system_dir[DIR_MAX_LENGTH];
   char target[PATH_MAX_LENGTH];
   char download[PATH_MAX_LENGTH];
#ifdef HAVE_NETWORKING
   char url[PATH_MAX_LENGTH];
#endif
   char message[1024];
   bool shown;
   bool downloading;
   bool failed;
   bool archive;
   bool confirmed;
   bool cancelled;
   bool has_download;
   bool download_requested;
};

#if defined(HAVE_NETWORKING)
static bool content_firmware_path_valid(const char *path)
{
   const char *part = path;
   const char *end;
   if (string_is_empty(path) || *path == '/' || *path == '\\')
      return false;

   do
   {
      end = part + strcspn(part, "/\\");
      if (end == part || (end - part == 2 && !memcmp(part, "..", 2))
            || memchr(part, ':', end - part))
         return false;
      part = end + 1;
   } while (*end);

   return true;
}

static void content_firmware_download_finish(struct content_firmware *firmware,
      bool success)
{
   filestream_delete(firmware->download);
   firmware->downloading = false;

   if (!success || !path_is_valid(firmware->target))
      firmware->failed = true;
}

#ifdef HAVE_COMPRESSION
static void content_firmware_extracted(retro_task_t *task,
      void *task_data, void *user_data, const char *err)
{
   struct content_firmware *firmware = (struct content_firmware*)user_data;
   content_firmware_download_finish(firmware, !err);
}
#endif

static void content_firmware_downloaded(retro_task_t *task,
      void *task_data, void *user_data, const char *err)
{
   http_transfer_data_t *data = (http_transfer_data_t*)task_data;
   struct content_firmware *firmware = (struct content_firmware*)user_data;
   bool success = !err && data && data->status >= 200 && data->status < 300;
#ifdef HAVE_COMPRESSION
   if (success && firmware->archive)
   {
      if (task_push_decompress(firmware->download, firmware->system_dir,
               NULL, NULL, NULL, content_firmware_extracted, firmware,
               NULL, false))
         return;

      success = false;
   }
   else
#endif
   if (success)
      success = filestream_rename(firmware->download, firmware->target) == 0;

   content_firmware_download_finish(firmware, success);
}
#endif
#endif

struct content_load_job
{
#ifdef HAVE_IMAGEVIEWER
   struct clipboard_image image;
#endif
#ifdef HAVE_MENU
   struct content_firmware *firmware;
#endif
   struct rarch_main_wrap wrap_args;
   char **argv_ptr;
   int   *argc_ptr;
   char *rarch_argv[MAX_ARGS];
   char *argv_storage;
   char *session_roms[CORE_SESSION_MAX]; /* borrowed from session_block */
   char *session_block;
   content_ctx_info_t info;
   retro_task_callback_t cb;
   void *user_data;
   int rarch_argc;
   unsigned after;
   unsigned session_count;
   enum content_load_stage stage;
#ifdef CONTENT_LOAD_HAS_SNAPSHOT
   enum content_load_stage share_next; /* the stage after the share's */
   retro_time_t share_since;
   uint32_t share_ask;   /* the task whose answer is waited for */
   unsigned share_rom;   /* of a subsystem's, the one asked for */
   int  share_there;     /* path_presence()'s answer */
   bool share_told;      /* the player knows what is waited for */
#endif
   bool staged;     /* advanced from the frame loop; else run in one go */
   bool verbosity;
   bool ok;
   bool fell_back;  /* the core failed; the dummy core took its place */
   bool session_cancelled;
   bool session_reserved; /* also held through dummy fallback */
#ifdef HAVE_MENU
   bool firmware_tell; /* not asked: say what firmware is missing */
#endif
#ifdef HAVE_CORE_LOAD_CHECK
   struct content_load_parked *parked;   /* to re-run if the core is refused */
   bool (*refused)(const char *core_path); /* or takes the refusal */
#endif
};

struct content_session_validation
{
   char *core_path; /* owns the block containing the ROM paths too */
   char *roms[CORE_SESSION_MAX];
   content_ctx_info_t info;
   retro_task_callback_t cb;
   void *user_data;
   unsigned count;
   unsigned checked;
   bool core_missing;
};

/* One load at a time: an entry point called while a job is in flight
 * is refused, as the prefetch deferral refuses a second deferral. */
static struct content_load_job content_load_job;
/* The main thread borrows the task until completion or cancellation. */
static retro_task_t *content_load_validation;
/* How the last job ended, for the unstaged caller's return value. */
static bool content_load_job_result;

#ifdef HAVE_CORE_LOAD_CHECK
/* Borrowed from the core check until it retires or re-runs the park. */
static struct content_load_parked *content_load_session_park;
/* Main-thread pending slots can outlive the rerun callback. */
static struct content_load_parked *content_pending_subsystem_park;
static void content_load_parked_free(void *ud);
#ifdef HAVE_MENU
static void content_load_prev_park_end(enum core_load_park_end end);
#endif
#endif

#if defined(_WIN32) && defined(HAVE_THREADS)
enum content_load_win32_slot
{
   CONTENT_LOAD_WIN32_IDLE,
   CONTENT_LOAD_WIN32_NATIVE,
   CONTENT_LOAD_WIN32_SESSION
};

static retro_atomic_int_t content_load_win32_slot =
   RETRO_ATOMIC_INT_INITIALIZER(CONTENT_LOAD_WIN32_IDLE);

bool task_content_win32_load_begin(void)
{
   return retro_atomic_cas_int(&content_load_win32_slot,
         CONTENT_LOAD_WIN32_IDLE, CONTENT_LOAD_WIN32_NATIVE);
}

void task_content_win32_load_end(void)
{
   retro_atomic_store_release_int(&content_load_win32_slot,
         CONTENT_LOAD_WIN32_IDLE);
}

static bool content_load_try_session(void)
{
   return retro_atomic_cas_int(&content_load_win32_slot,
         CONTENT_LOAD_WIN32_IDLE, CONTENT_LOAD_WIN32_SESSION);
}

/* A refused staged job can still be falling back while its warning
 * is parked. Either owner keeps native writes out. */
static void content_load_release_session(void)
{
   if (     !content_load_validation
         && !content_load_job.session_reserved
#ifdef HAVE_CORE_LOAD_CHECK
         && !content_load_session_park
#endif
      )
      retro_atomic_store_release_int(&content_load_win32_slot,
            CONTENT_LOAD_WIN32_IDLE);
}
#else
#define content_load_try_session() true
#define content_load_release_session() ((void)0)
#endif

#ifdef HAVE_MENU
void task_content_firmware_download(void)
{
   struct content_firmware *firmware = content_load_job.firmware;
   if (firmware)
   {
      firmware->confirmed = true;
      firmware->download_requested = firmware->has_download;
   }
}

#if defined(HAVE_NETWORKING)
static void content_firmware_download_start(struct content_firmware *firmware,
      const char *url)
{
   char parent[PATH_MAX_LENGTH];
   char title[NAME_MAX_LENGTH];
   size_t _len;
   strlcpy(parent, firmware->download, sizeof(parent));
   path_basedir_wrapper(parent);

   if (!path_mkdir(parent))
   {
      firmware->failed = true;
      return;
   }
   /* Left by a download that was cut off: the name is ours */
   filestream_delete(firmware->download);

   firmware->downloading = true;

   /* Named as every other download is: "Downloading: <file>" */
   _len = 0;
   strlcpy_append(title, sizeof(title), &_len,
         msg_hash_to_str(MSG_DOWNLOADING));
   strlcpy_append(title, sizeof(title), &_len, ": ");
   strlcpy_append(title, sizeof(title), &_len,
         path_basename(firmware->target));

   /* The HTTP task copies the borrowed URL and title on submission. */
   if (!task_push_http_download_file(url, firmware->download,
            false, title, content_firmware_downloaded, firmware))
      content_firmware_download_finish(firmware, false);
}
#endif

/* Why none of it is there: the folder is gone with its drive */
static void content_firmware_add_away(char *s, size_t len,
      const char *system_dir)
{
   strlcat(s, "\n", len);
   strlcat(s, msg_hash_to_str(MSG_NOT_FOUND_OR_DRIVE_AWAY), len);
   strlcat(s, " \"", len);
   strlcat(s, system_dir, len);
   strlcat(s, "\"", len);
}

static void content_firmware_system_dir(char *s, size_t len,
      const char *content)
{
   settings_t *settings = config_get_ptr();
   if ((settings->bools.systemfiles_in_content_dir
            || string_is_empty(settings->paths.directory_system))
         && !string_is_empty(content))
      fill_pathname_basedir(s, content, len);
   else
      strlcpy(s, settings->paths.directory_system, len);
}

static core_info_t *content_firmware_find_core(const char *path, bool session)
{
   core_info_t *core = NULL;
   if (!session)
   {
      if (core_info_find(path, &core) && core->firmware_count)
         return core;
      return NULL;
   }
   if ((core = core_info_find_path(path)) && core->firmware_count)
      return core;
   return NULL;
}

static bool content_load_firmware(struct content_load_job *job)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   settings_t *settings      = config_get_ptr();
   struct content_firmware *firmware = job->firmware;
   core_info_t *core          = NULL;
   core_info_firmware_t *entry;
   bool download_available   = false;
   bool waits;
   const char *content       = path_get(RARCH_PATH_CONTENT);
#if defined(HAVE_NETWORKING)
   const char *url           = NULL;
   const char *download_url;
#endif

   if (firmware && firmware->downloading)
      return false;
   if (job->after & CONTENT_LOAD_AFTER_SESSION_UNLOAD)
      return true;
   if (job->session_cancelled)
      return true;

   waits = menu_st->dialog_st.confirm_cmd || menu_st->dialog_st.pending_cmd;

   /* A refused probe leaves load_no_content as the last core set it.
    * Once passed, a wait behind a confirm, this box's own included,
    * asks nothing again until the confirm is answered. */
   if (     !(firmware && waits)
         && (   !settings->bools.core_firmware_notification_enable
             || !menu_st->driver_data
             || !menu_core_warning_can_open()
             || !(core = content_firmware_find_core(path_get(RARCH_PATH_CORE),
                     job->session_count != 0))
             || (string_is_empty(content)
                && !runloop_state_get_ptr()->system.load_no_content
                && !(core->flags & CORE_INFO_FLAG_SUPPORTS_NO_GAME))))
      return true;

   if (waits)
   {
      /* Show the confirm this waits behind */
      if (!(menu_st->flags & MENU_ST_FLAG_ALIVE))
         retroarch_menu_running();
      return false;
   }

   if (!firmware)
   {
      firmware = (struct content_firmware*)calloc(1, sizeof(*firmware));
      if (!firmware)
         return true;

      job->firmware = firmware;
      content_firmware_system_dir(firmware->system_dir,
            sizeof(firmware->system_dir), content);
   }

   if (firmware->shown && !firmware->download_requested)
   {
      firmware->cancelled = !firmware->has_download && !firmware->confirmed;
      return true;
   }

   if (firmware->index >= core->firmware_count)
   {
      if (firmware->shown)
      {
         if (firmware->failed)
         {
            const char *msg = msg_hash_to_str(MSG_CORE_FIRMWARE_DOWNLOAD_FAILED);
            runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
         }

         return true;
      }

      if (!firmware->missing_count)
         return true;

      strlcat(firmware->message, "\n\n", sizeof(firmware->message));
      strlcat(firmware->message, msg_hash_to_str(firmware->has_download
               ? MSG_CORE_FIRMWARE_DOWNLOAD_PROMPT
               : MSG_CORE_FIRMWARE_CONTINUE_PROMPT), sizeof(firmware->message));
      firmware->shown = true;
      firmware->index = 0;

      menu_dialog_confirm_set(menu_st, MSG_CORE_FIRMWARE_MISSING,
            CMD_EVENT_CORE_FIRMWARE_DOWNLOAD);
      menu_st->dialog_st.confirm_text = firmware->message;
      retroarch_menu_running();

      return false;
   }

   entry = &core->firmware[firmware->index++];
   if (entry->optional || string_is_empty(entry->path))
      return false;

   fill_pathname_join(firmware->target, firmware->system_dir,
         entry->path, sizeof(firmware->target));

   if (path_is_valid(firmware->target))
      return false;

#if defined(HAVE_NETWORKING)
   download_url = entry->url;
   if (!string_is_empty(download_url)
         && !strchr(download_url, ':')
         && content_firmware_path_valid(download_url))
   {
      int written     = snprintf(firmware->url, sizeof(firmware->url),
            "%ssystem/%s", DEFAULT_BUILDBOT_ASSETS_SERVER_URL, download_url);
      download_url    = written >= 0
            && (size_t)written < sizeof(firmware->url)
            ? firmware->url : NULL;
   }

   if (!string_is_empty(firmware->system_dir)
         && !path_dir_is_away(firmware->system_dir)
         && content_firmware_path_valid(entry->path)
         && !string_is_empty(download_url)
         && (string_starts_with_size(download_url, "https://", 8)
            || string_starts_with_size(download_url, "http://", 7)))
   {
      char url_path[PATH_MAX_LENGTH];
      strlcpy(url_path, download_url, sizeof(url_path));
      url_path[strcspn(url_path, "?#")] = '\0';
      firmware->archive = path_is_compressed_file(url_path);
#ifndef HAVE_COMPRESSION
      if (!firmware->archive)
#endif
      {
         if (firmware->archive)
         {
            char name[64];
            snprintf(name, sizeof(name), ".retroarch-firmware.%s",
                  path_get_extension(url_path));
            fill_pathname_join(firmware->download, firmware->system_dir,
                  name, sizeof(firmware->download));
         }
         else
         {
            size_t len = strlcpy(firmware->download, firmware->target,
                  sizeof(firmware->download));
            if (len + sizeof(".download") > sizeof(firmware->download))
               return false;
            strlcpy_lit(firmware->download + len, ".download",
                  sizeof(firmware->download) - len);
         }

         download_available = true;

         if (firmware->shown)
            url = download_url;
         else
            firmware->has_download = true;
      }
   }
#endif
   if (firmware->shown)
   {
#if defined(HAVE_NETWORKING)
      if (url)
         content_firmware_download_start(firmware, url);
#endif
      return false;
   }

   if (!firmware->missing_count)
   {
      strlcpy(firmware->message, msg_hash_to_str(MSG_CORE_FIRMWARE_MISSING),
            sizeof(firmware->message));
      if (path_dir_is_away(firmware->system_dir))
         content_firmware_add_away(firmware->message,
               sizeof(firmware->message), firmware->system_dir);
   }

   strlcat(firmware->message, "\n\n", sizeof(firmware->message));
   {
      char number[32];
      snprintf(number, sizeof(number), "%u. ", ++firmware->missing_count);
      strlcat(firmware->message, number, sizeof(firmware->message));
   }

   strlcat(firmware->message, entry->path, sizeof(firmware->message));
   strlcat(firmware->message, "\n[", sizeof(firmware->message));
   strlcat(firmware->message, msg_hash_to_str(download_available
            ? MSG_CORE_FIRMWARE_DOWNLOAD_AVAILABLE
            : MSG_CORE_FIRMWARE_SUPPLY_MANUALLY), sizeof(firmware->message));
   strlcat(firmware->message, "]", sizeof(firmware->message));

   if (!string_is_empty(entry->desc))
   {
      strlcat(firmware->message, "\n", sizeof(firmware->message));
      strlcat(firmware->message, entry->desc, sizeof(firmware->message));
   }

   return false;
}

/* Off the stack, which holds the tell's two paths */
static char content_firmware_tell_msg[PATH_MAX_LENGTH];

/* The box's notice for a load nothing asked on: logs each required file
 * the loaded core is missing, and puts the first on screen */
static void content_firmware_tell(bool session)
{
   char system_dir[DIR_MAX_LENGTH];
   char target[PATH_MAX_LENGTH];
   core_info_t *core = NULL;
   const char *first = NULL;
   unsigned more     = 0;
   size_t i;

   if (     !config_get_ptr()->bools.core_firmware_notification_enable
         || !(core = content_firmware_find_core(path_get(RARCH_PATH_CORE),
                 session)))
      return;

   content_firmware_system_dir(system_dir, sizeof(system_dir),
         path_get(RARCH_PATH_CONTENT));

   for (i = 0; i < core->firmware_count; i++)
   {
      core_info_firmware_t *entry = &core->firmware[i];
      if (entry->optional || string_is_empty(entry->path))
         continue;
      fill_pathname_join(target, system_dir, entry->path, sizeof(target));
      if (path_is_valid(target))
         continue;
      RARCH_WARN("[Content] Required firmware is missing: \"%s\".\n", target);
      if (first)
         more++;
      else
         first = entry->path;
   }

   if (!first)
      return;

   strlcpy(content_firmware_tell_msg,
         msg_hash_to_str(MSG_CORE_FIRMWARE_MISSING),
         sizeof(content_firmware_tell_msg));
   strlcat(content_firmware_tell_msg, " ", sizeof(content_firmware_tell_msg));
   strlcat(content_firmware_tell_msg, first,
         sizeof(content_firmware_tell_msg));
   if (more)
   {
      char number[32];
      snprintf(number, sizeof(number), " (+%u)", more);
      strlcat(content_firmware_tell_msg, number,
            sizeof(content_firmware_tell_msg));
   }
   if (path_dir_is_away(system_dir))
      content_firmware_add_away(content_firmware_tell_msg,
            sizeof(content_firmware_tell_msg), system_dir);
   runloop_msg_queue_push(content_firmware_tell_msg,
         strlen(content_firmware_tell_msg), 2, 360, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
}
#endif

/* Validation keeps the core path at the start of the block. A parked
 * launch already owns its core path and only needs the ROMs. */
static char *content_session_pack(char **out, const char *const *roms,
      unsigned count, const char *core_path)
{
   size_t lengths[CORE_SESSION_MAX];
   size_t core_size = core_path ? strlen(core_path) + 1 : 0;
   size_t total     = core_size;
   unsigned i;
   char *block, *p;

   if (!count || count > CORE_SESSION_MAX)
      return NULL;
   for (i = 0; i < count; i++)
   {
      lengths[i] = strlen(roms[i]) + 1;
      if (lengths[i] > SIZE_MAX - total)
         return NULL;
      total += lengths[i];
   }
   if (!(block = (char*)malloc(total)))
      return NULL;
   if (core_size)
      memcpy(block, core_path, core_size);
   for (p = block + core_size, i = 0; i < count; i++)
   {
      memcpy(p, roms[i], lengths[i]);
      out[i] = p;
      p     += lengths[i];
   }
   return block;
}

static void content_load_job_clear_session(struct content_load_job *job)
{
   free(job->session_block);
   job->session_block = NULL;
   memset(job->session_roms, 0, sizeof(job->session_roms));
   job->session_count = 0;
}

static void content_load_job_free(struct content_load_job *job)
{
#ifdef HAVE_IMAGEVIEWER
   free(job->image.pixels);
   job->image.pixels = NULL;
#endif
   free(job->argv_storage);
   job->argv_storage = NULL;
   content_load_job_clear_session(job);
#ifdef HAVE_MENU
   if (job->firmware)
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      /* The dialog borrows the message: it goes with it */
      if (menu_st->dialog_st.confirm_text == job->firmware->message)
         menu_dialog_confirm_clear(menu_st);
      free(job->firmware);
      job->firmware = NULL;
   }
#endif
#ifdef HAVE_CORE_LOAD_CHECK
   content_load_parked_free(job->parked);
   job->parked    = NULL;
#endif
   job->cb        = NULL;
   job->user_data = NULL;
   job->stage     = CONTENT_LOAD_STAGE_NONE;
}

/* The arguments the core stage parses, from the job's content info. */
static void content_load_job_args(struct content_load_job *job)
{
   struct rarch_main_wrap *wrap_args = &job->wrap_args;

   /* The following snippet breaks command-line arguments on Haiku which in turn
      prevents from using RA without a menu or to start it from a front-end like ES-DE.
      All things considered, the risk/reward is favorable to just skipping this. */
#ifndef __HAIKU__
   if (job->info.environ_get)
      job->info.environ_get(job->argc_ptr,
            job->argv_ptr, job->info.args, wrap_args);
#endif
   if (job->session_count >= 2 && job->session_count <= CORE_SESSION_MAX)
   {
      unsigned i;
      for (i = 0; i < job->session_count; i++)
         wrap_args->session_roms[i] = job->session_roms[i];
      wrap_args->session_count = job->session_count;
      wrap_args->flags        |= RARCH_MAIN_WRAP_FLAG_TOUCHED;
   }
   if (wrap_args->flags & RARCH_MAIN_WRAP_FLAG_TOUCHED)
   {
      job->argv_storage = content_load_init_wrap(wrap_args, &job->rarch_argc,
            job->rarch_argv, job->session_count >= 2 &&
                  job->session_count <= CORE_SESSION_MAX);
      if (!job->argv_storage)
         job->rarch_argc = 0;
      job->argv_ptr = job->rarch_argv;
      job->argc_ptr = &job->rarch_argc;
   }

   wrap_args->argc = *job->argc_ptr;
   wrap_args->argv = job->argv_ptr;
}

void menu_content_environment_get(int *argc, char *argv[],
      void *args, void *params_data);

/* The core stage failed after the old session was closed - a library
 * that opened and then turned out not to be a core, say.  The load
 * lands on the dummy core instead, as every caller already allows for:
 * the drivers come back and the menu has something to run against. */
static void content_load_job_fall_back(struct content_load_job *job)
{
   struct rarch_main_wrap *wrap_args = &job->wrap_args;

   free(job->argv_storage);
   job->argv_storage = NULL;
   memset(job->rarch_argv, 0, sizeof(job->rarch_argv));
   job->rarch_argc          = 0;
   content_load_job_clear_session(job);
   memset(wrap_args, 0, sizeof(*wrap_args));

   job->info.argc           = 0;
   job->info.argv           = NULL;
   job->info.args           = NULL;
   job->info.environ_get    = menu_content_environment_get;
   job->argv_ptr            = NULL;
   job->argc_ptr            = &job->info.argc;
   job->fell_back           = true;

   path_clear(RARCH_PATH_CONTENT);
   runloop_set_current_core_type(CORE_TYPE_DUMMY, true);
   content_load_job_args(job);
   /* An opened library the failed core stage did not take */
   runloop_core_preload_cancel();
}

/* The close of the old session.  Staged, the drivers stay up
 * (runloop_event_deinit_core keys off content_switching) and keep
 * presenting until the driver stage. */
static bool content_load_stage_deinit(struct content_load_job *job)
{
   content_load_job_args(job);

   /* Staged, a save or load state task still inside the core is
    * waited out from the frame loop, one check per frame; in one go,
    * here. */
   if (!job->staged)
   {
      retroarch_ctl(RARCH_CTL_MAIN_DEINIT, NULL);
      return false;
   }
   return retroarch_main_deinit_begin();
}

static bool content_load_stage_core(struct content_load_job *job)
{
   /* Staged, the previous session's drivers are still up: they are
    * found once freed, in the driver stage. */
   if ((job->wrap_args.flags & RARCH_MAIN_WRAP_FLAG_TOUCHED) && !job->argv_storage)
      return false;
   return retroarch_main_init_core(job->wrap_args.argc,
         job->wrap_args.argv, !job->staged, &job->verbosity);
}

static bool content_load_stage_drivers(struct content_load_job *job)
{
   return retroarch_main_init_drivers(job->staged, job->verbosity);
}

/* Everything content_load() did once retroarch_main_init() had
 * returned true. */
static void content_load_tail(struct content_load_job *job,
      content_state_t *p_content)
{
   if (p_content->flags & CONTENT_ST_FLAG_PENDING_SUBSYSTEM_INIT)
      content_clear_subsystem();

#ifdef HAVE_GFX_WIDGETS
#ifdef HAVE_CONFIGFILE
   /* The load went through, so a load content animation is safe to
    * trigger.
    *
    * Unless the deferred path already started one before the read,
    * so it could carry the read percentage: restarting it here would
    * replay the card the user has been watching.  Clear the
    * percentage instead - the read is over - and leave it be. */
   if (gfx_widgets_ready())
   {
      if (content_load_animation_showing)
      {
         gfx_widget_set_load_content_progress(-1);
         content_load_animation_showing = false;
      }
      else
      {
         /* Note: Have to read settings value here
          * (It will be invalid if we try to read
          *  it earlier...) */
         settings_t *settings              = config_get_ptr();
         bool show_load_content_animation  = settings && settings->bools.menu_show_load_content_animation;
         if (show_load_content_animation)
            gfx_widget_start_load_content_animation();
      }
   }
#endif
#endif

#ifdef HAVE_MENU
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   menu_shader_manager_init();
#endif
#endif

#ifdef HAVE_MENU
   retroarch_favorites_init();
   command_event(CMD_EVENT_HISTORY_INIT, NULL);
#endif

   command_event(CMD_EVENT_RESUME, NULL);
   command_event(CMD_EVENT_VIDEO_SET_ASPECT_RATIO, NULL);

   frontend_driver_process_args(job->argc_ptr, job->argv_ptr);
   frontend_driver_content_loaded();
}

#if defined(HAVE_DYNAMIC) && defined(HAVE_MENU)
static void content_file_prefetch_free(content_state_t *p_content);
#endif
static void task_push_to_history_list(content_state_t *p_content,
      bool launched_from_menu, bool launched_from_cli,
      bool launched_from_companion_ui);

static void task_content_load_notify_finish(const char *error)
{
   const char *path = path_get(RARCH_PATH_CONTENT);
   task_notify_fire(&content_state_get_ptr()->load_notify,
         (path && *path) ? (void*)path : NULL, error);
}

bool task_content_load_pending(void)
{
   return content_load_validation
      || content_load_job.stage != CONTENT_LOAD_STAGE_NONE;
}

bool task_content_session_load_pending(void)
{
#if defined(_WIN32) && defined(HAVE_THREADS)
   if (!task_is_on_main_thread())
      return retro_atomic_load_acquire_int(&content_load_win32_slot)
            == CONTENT_LOAD_WIN32_SESSION;
#endif
   if (content_load_validation || content_load_job.session_reserved)
      return true;
#ifdef HAVE_CORE_LOAD_CHECK
   if (content_load_session_park)
      return true;
#endif
   return false;
}

bool task_content_session_waiting(void)
{
   return content_load_job.stage == CONTENT_LOAD_STAGE_SESSION;
}

#ifdef CONTENT_LOAD_HAS_SNAPSHOT
static void content_load_cancel_before_core(struct content_load_job *job,
      content_state_t *p_content, const char *error);
#endif

bool task_content_cancel_session_load(enum content_session_cancel reason)
{
   retro_task_t *task = content_load_validation;
   struct content_load_job *job = &content_load_job;
   content_load_validation = NULL;
#ifdef CONTENT_LOAD_HAS_SNAPSHOT
   /* Nothing is done yet for one that waits for a share */
   if (job->stage == CONTENT_LOAD_STAGE_SHARE)
   {
      if (job->share_ask)
         task_queue_cancel_ident(job->share_ask);
      if (content_state_get_ptr()->flags & CONTENT_ST_FLAG_PENDING_SUBSYSTEM_INIT)
         content_clear_subsystem();
      job->after &= ~CONTENT_LOAD_AFTER_MENU_ON_FAIL;
      content_load_cancel_before_core(job, content_state_get_ptr(), NULL);
   }
#endif
   /* Validation never parks, so it does not need a queue wake. */
   if (task)
   {
      task_set_flags(task, RETRO_TASK_FLG_CANCELLED, true);
      content_load_release_session();
   }
#ifdef HAVE_CORE_LOAD_CHECK
   if (content_load_session_park && reason != CONTENT_SESSION_CANCEL_QUIT)
   {
      core_load_check_park_cancel(content_load_session_park);
#ifdef HAVE_MENU
      /* Unload clears the selection; park retirement must not restore it. */
      if (reason == CONTENT_SESSION_CANCEL_UNLOAD)
         content_load_prev_park_end(CORE_LOAD_PARK_END_DROPPED);
#endif
   }
#endif
   if (reason == CONTENT_SESSION_CANCEL_QUIT)
      job->after &= ~CONTENT_LOAD_AFTER_SESSION_UNLOAD;
   if (job->session_count)
   {
      job->session_cancelled = true;
      if (job->stage == CONTENT_LOAD_STAGE_SESSION)
         task_content_session_finished(false);
      else if (reason == CONTENT_SESSION_CANCEL_UNLOAD)
      {
         /* The normal unload cannot queue its dummy core until this
          * job has released the load slot. */
         job->after |= CONTENT_LOAD_AFTER_SESSION_UNLOAD;
         return true;
      }
      else if (     reason == CONTENT_SESSION_CANCEL_CLOSE
                 && job->stage >= CONTENT_LOAD_STAGE_CLOSE_WAIT
                 && job->stage <= CONTENT_LOAD_STAGE_CORE)
         /* Teardown already started. The menu needs the dummy core. */
         job->after |= CONTENT_LOAD_AFTER_SESSION_UNLOAD;
   }
   return false;
}

static enum msg_hash_enums content_load_session_refusal(const char *core_path,
      const char *const *roms, unsigned count)
{
   enum msg_hash_enums refusal = MSG_UNKNOWN;
   if (string_is_empty(core_path))
      return MSG_SESSION_NO_CORE;
   if (strlen(core_path) >= PATH_MAX_LENGTH)
      return MSG_FAILED_TO_LOAD_CONTENT;
   core_session_can_start(roms, count, false, &refusal);
   return refusal;
}

static const char *content_load_session_error(enum msg_hash_enums refusal)
{
   const char *msg = msg_hash_to_str(refusal);
   runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   return msg;
}

/* Asked before a request writes anything: the load in flight still
 * reads the paths and state it would write */
static bool content_load_in_flight(void)
{
   if (!task_content_load_pending())
      return false;
   RARCH_LOG("[Content] A content load is already in flight.\n");
   return true;
}

/* A user's load: also turned away while a session launch owns the
 * next load, its Security Warning included. */
static bool content_load_refused(void)
{
   if (content_load_in_flight())
      return true;
   if (!task_content_session_load_pending())
      return false;
   RARCH_LOG("[Content] A session launch owns the next load.\n");
   return true;
}

#ifdef CONTENT_LOAD_HAS_SNAPSHOT
/* The session an entry point is about to write the next load's
 * identity over: what a firmware or Security Warning Cancel puts back */
static struct content_load_prev
{
   struct retro_system_info sysinfo;
   enum rarch_core_type type;
   enum rarch_core_type explicit_type;
   unsigned subsystem_current_count;
   char core[PATH_MAX_LENGTH];
   char core_last[PATH_MAX_LENGTH];
   char content[PATH_MAX_LENGTH];
   char basename[PATH_MAX_LENGTH];
   char label[PATH_MAX_LENGTH];
   char db_name[PATH_MAX_LENGTH];
   char crc32[32];
   char library_name[NAME_MAX_LENGTH];
   char library_version[64];
   char valid_extensions[256];
   char core_info_path[PATH_MAX_LENGTH];
   bool load_no_content;
   bool has_set_core;
   bool valid;
   bool parked;   /* its load waits on a Security Warning */
   bool held;     /* a parked load's re-run runs: it keeps this one */
   bool closed;   /* a load's DEINIT ran since the save */
} content_load_prev;

/* A deferred load keeps the one taken for it: its request wrote over
 * the session already */
static void content_load_prev_save(void)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   content_state_t *p_content  = content_state_get_ptr();
   core_info_t *core_info      = NULL;
   if (content_load_prev.held)
      return;
   /* A load over a parked one takes its snapshot: the session before
    * either, which the park's end then leaves alone */
   if (content_load_prev.parked)
   {
      content_load_prev.parked = false;
      return;
   }
   if (p_content->flags & CONTENT_ST_FLAG_DEFERRED_LOAD_PENDING)
      return;
   content_load_prev.closed = false;
   strlcpy(content_load_prev.core, path_get(RARCH_PATH_CORE),
         sizeof(content_load_prev.core));
   strlcpy(content_load_prev.core_last, path_get(RARCH_PATH_CORE_LAST),
         sizeof(content_load_prev.core_last));
   strlcpy(content_load_prev.content, path_get(RARCH_PATH_CONTENT),
         sizeof(content_load_prev.content));
   strlcpy(content_load_prev.basename, path_get(RARCH_PATH_BASENAME),
         sizeof(content_load_prev.basename));
   strlcpy(content_load_prev.label, runloop_st->name.label,
         sizeof(content_load_prev.label));
   strlcpy(content_load_prev.db_name, p_content->companion_ui_db_name,
         sizeof(content_load_prev.db_name));
   strlcpy(content_load_prev.crc32, p_content->companion_ui_crc32,
         sizeof(content_load_prev.crc32));
   strlcpy(content_load_prev.library_name, runloop_st->current_library_name,
         sizeof(content_load_prev.library_name));
   strlcpy(content_load_prev.library_version,
         runloop_st->current_library_version,
         sizeof(content_load_prev.library_version));
   strlcpy(content_load_prev.valid_extensions,
         runloop_st->current_valid_extensions,
         sizeof(content_load_prev.valid_extensions));
   core_info_get_current_core(&core_info);
   strlcpy(content_load_prev.core_info_path,
         (core_info && core_info->path) ? core_info->path : "",
         sizeof(content_load_prev.core_info_path));
   content_load_prev.sysinfo         = runloop_st->system.info;
   content_load_prev.load_no_content = runloop_st->system.load_no_content;
   content_load_prev.type          = runloop_st->current_core_type;
   content_load_prev.explicit_type = runloop_st->explicit_current_core_type;
   content_load_prev.has_set_core  =
      (runloop_st->flags & RUNLOOP_FLAG_HAS_SET_CORE) ? true : false;
   content_load_prev.subsystem_current_count =
      runloop_st->subsystem_current_count;
   content_load_prev.valid         = true;
}

/* A core really ran, as opposed to one only chosen */
static bool content_load_prev_ran(void)
{
   return content_load_prev.type != CORE_TYPE_DUMMY
      && !content_load_prev.has_set_core;
}

/* The closed library's name, and its strings, gone with it */
static void content_load_prev_forget_library(void)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   content_load_prev.library_name[0]     = '\0';
   content_load_prev.library_version[0]  = '\0';
   content_load_prev.valid_extensions[0] = '\0';
   content_load_prev.core_info_path[0]   = '\0';
   memset(&content_load_prev.sysinfo, 0, sizeof(content_load_prev.sysinfo));
   content_load_prev.sysinfo.library_name     =
      runloop_st->current_library_name;
   content_load_prev.sysinfo.library_version  =
      runloop_st->current_library_version;
   content_load_prev.sysinfo.valid_extensions =
      runloop_st->current_valid_extensions;
   content_load_prev.load_no_content     = false;
}

/* The closed game, from behind a core that stays chosen */
static void content_load_prev_forget_game(void)
{
   content_load_prev.content[0]  = '\0';
   content_load_prev.basename[0] = '\0';
   content_load_prev.label[0]    = '\0';
   content_load_prev.db_name[0]  = '\0';
   content_load_prev.crc32[0]    = '\0';
}

/* As Close Content leaves a session */
static void content_load_prev_forget(void)
{
   content_load_prev.core[0]                 = '\0';
   content_load_prev_forget_game();
   content_load_prev_forget_library();
   content_load_prev.type                    = CORE_TYPE_DUMMY;
   content_load_prev.explicit_type           = CORE_TYPE_DUMMY;
   content_load_prev.has_set_core            = false;
   content_load_prev.subsystem_current_count = 0;
}

static void content_load_prev_restore(void)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   content_state_t *p_content  = content_state_get_ptr();
   bool reprobe                = false;
#if defined(HAVE_MENU) && defined(HAVE_DYNAMIC)
   bool reload                 = false;
#endif
   if (!content_load_prev.valid)
      return;
   content_load_prev.valid = false;
   if (content_load_prev.closed)
   {
      runloop_st->flags &= ~RUNLOOP_FLAG_CORE_RUNNING;
      if (content_load_prev_ran())
      {
#if defined(HAVE_MENU) && defined(HAVE_DYNAMIC)
         reload = *content_load_prev.core_last != '\0';
#endif
         content_load_prev_forget();
      }
      else
      {
         content_load_prev_forget_game();
         /* sysinfo points at runloop_st's buffers, or into the closed
          * library: only the first are a probe's, still good */
         if (     content_load_prev.type != CORE_TYPE_DUMMY
               && content_load_prev.sysinfo.library_name
               != runloop_st->current_library_name)
            content_load_prev_forget_library();
      }
   }
#ifdef HAVE_DYNAMIC
   /* Naming no core, its library name is a probe's from ahead of the
    * save: LOAD_CONTENT's */
   if (!*content_load_prev.core && content_load_prev.type == CORE_TYPE_DUMMY)
      content_load_prev_forget_library();
#endif
   path_set(RARCH_PATH_CORE, content_load_prev.core);
   path_set(RARCH_PATH_CORE_LAST, content_load_prev.core_last);
   path_set(RARCH_PATH_CONTENT, content_load_prev.content);
   path_set(RARCH_PATH_BASENAME, content_load_prev.basename);
   strlcpy(runloop_st->name.label, content_load_prev.label,
         sizeof(runloop_st->name.label));
   strlcpy(p_content->companion_ui_db_name, content_load_prev.db_name,
         sizeof(p_content->companion_ui_db_name));
   strlcpy(p_content->companion_ui_crc32, content_load_prev.crc32,
         sizeof(p_content->companion_ui_crc32));
   /* Directly: runloop_set_current_core_type() keeps the type an entry
    * point set until the next core init */
   runloop_st->current_core_type          = content_load_prev.type;
   runloop_st->explicit_current_core_type = content_load_prev.explicit_type;
   if (content_load_prev.has_set_core)
      runloop_st->flags |=  RUNLOOP_FLAG_HAS_SET_CORE;
   else
      runloop_st->flags &= ~RUNLOOP_FLAG_HAS_SET_CORE;
   /* The core the menu names, which the entry point's probe replaced.
    * sysinfo points at these buffers, or into a library still open. */
   strlcpy(runloop_st->current_library_name, content_load_prev.library_name,
         sizeof(runloop_st->current_library_name));
   strlcpy(runloop_st->current_library_version,
         content_load_prev.library_version,
         sizeof(runloop_st->current_library_version));
   strlcpy(runloop_st->current_valid_extensions,
         content_load_prev.valid_extensions,
         sizeof(runloop_st->current_valid_extensions));
   runloop_st->system.info            = content_load_prev.sysinfo;
   runloop_st->system.load_no_content = content_load_prev.load_no_content;
#ifdef HAVE_DYNAMIC
   /* The probe's subsystem tables, the one thing not kept here: a
    * running core's own are what the menu reads, so they matter only
    * for a core Load Core named, read again when the session had some
    * and the entry point's probe wrote others over them. Only a plain
    * core, or a dummy session that names one, is RARCH_PATH_CORE: a
    * built-in core runs under whatever path was named before it. A
    * refused core's open would only be refused again. */
   reprobe = content_load_prev.subsystem_current_count
      && runloop_st->subsystem_current_count
      && !runloop_st->system.subsystem.data
      && *content_load_prev.core
      && (   content_load_prev.type == CORE_TYPE_PLAIN
          || (   content_load_prev.type == CORE_TYPE_DUMMY
              && *content_load_prev.library_name))
#ifdef HAVE_CORE_LOAD_CHECK
      && !core_load_check_refused(content_load_prev.core)
#endif
      ;
#endif
   /* The probe loads the core's info itself */
   if (!reprobe || !command_event(CMD_EVENT_LOAD_CORE, NULL))
      core_info_load(content_load_prev.core_info_path);
#if defined(HAVE_MENU) && defined(HAVE_DYNAMIC)
   /* A closed game's core comes back as Close Content leaves it */
   if (reload)
      menu_state_get_ptr()->flags |= MENU_ST_FLAG_PENDING_RELOAD_CORE;
#endif
   /* After the probe, which zeroes it */
   runloop_st->subsystem_current_count =
      content_load_prev.subsystem_current_count;
}
#endif

/* The entry point's after-load work, and the job's end. */
static void content_load_finish(struct content_load_job *job,
      content_state_t *p_content, const char *error)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   retro_task_callback_t cb    = job->cb;
   void *user_data             = job->user_data;
   unsigned after              = job->after;
   bool unload                 = (after & CONTENT_LOAD_AFTER_SESSION_UNLOAD) != 0;
   bool ok                     = job->ok;
   bool unload_ok              = ok && (unload || !job->fell_back)
      && runloop_st->current_core_type == CORE_TYPE_DUMMY;
   bool close_failed_session   = !ok && job->stage == CONTENT_LOAD_STAGE_SESSION
                                    && (unload || !job->session_cancelled);
   bool release_session        = job->session_reserved;

   if (unload || job->session_cancelled)
      after &= ~(CONTENT_LOAD_AFTER_MENU_ON_FAIL | CONTENT_LOAD_AFTER_QUIT_ON_FAIL);

   runloop_st->content_switching = false;
   /* A library opened for a core stage that never took it */
   runloop_core_preload_cancel();
#ifdef CONTENT_LOAD_HAS_SNAPSHOT
   if (!content_load_prev.parked)
      content_load_prev.valid = false;
#endif
#ifdef HAVE_MENU
   /* A Load State slot asked for with this load, left over when the
    * load failed before the content came up */
   {
      menu_handle_t *menu = menu_state_get_ptr()->driver_data;
      if (menu)
         menu->state_slot_run_pending = false;
   }
#endif

   if (ok)
      content_load_tail(job, p_content);
   if (unload)
      ok = false;

   /* The core asked for failed and the dummy core took its place: the
    * load failed, said now that there are drivers to say it on. */
   if (job->fell_back)
   {
      if (ok)
      {
         const char *_msg = msg_hash_to_str(MSG_FAILED_TO_LOAD_CONTENT);
         runloop_msg_queue_push(_msg, strlen(_msg), 2, 180, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
      }
      ok = false;
   }

   /* A load that fell back to the dummy core did not start the core
    * the caller asked for. */
   if (     ok
         && (after & CONTENT_LOAD_AFTER_DUMMY_IS_FAIL)
         && runloop_st->current_core_type == CORE_TYPE_DUMMY)
      ok = false;

   if (!ok && (after & CONTENT_LOAD_AFTER_QUIT_ON_FAIL))
      retroarch_main_quit_failure();

   if (ok)
   {
      if (after & CONTENT_LOAD_AFTER_HISTORY)
         task_push_to_history_list(p_content,
               (after & CONTENT_LOAD_AFTER_HISTORY_MENU) != 0,
               (after & CONTENT_LOAD_AFTER_HISTORY_CLI)  != 0,
               (after & CONTENT_LOAD_AFTER_HISTORY_UI)   != 0);
#ifdef HAVE_MENU
      /* Only a plain core is RARCH_PATH_CORE: a refused load ends on the
       * dummy core (its re-run asks), media may run on a built-in one */
      if (     job->firmware_tell
            && runloop_st->current_core_type == CORE_TYPE_PLAIN)
         content_firmware_tell(job->session_count
               || (!job->staged && core_session_pending()));
      if (after & CONTENT_LOAD_AFTER_QUICK_MENU)
      {
         bool flush_menu = !(after & CONTENT_LOAD_AFTER_QUICK_MENU_KEEP);
         menu_driver_ctl(RARCH_MENU_CTL_SET_PENDING_QUICK_MENU,
               flush_menu ? NULL : &flush_menu);
      }
#endif
   }
#ifdef HAVE_MENU
   else if (after & CONTENT_LOAD_AFTER_MENU_ON_FAIL)
      retroarch_menu_running();
#endif

#if defined(HAVE_DYNAMIC) && defined(HAVE_MENU)
   content_file_prefetch_free(p_content);   /* leftovers, if any */
#endif
   content_load_job_result = ok;
   content_load_job_free(job);
   if (close_failed_session)
   {
      if (!command_event(CMD_EVENT_UNLOAD_CORE, NULL))
         retroarch_main_quit_failure();
      /* The replacement dummy job can still change the paths. */
      if (release_session && job->stage != CONTENT_LOAD_STAGE_NONE)
      {
         job->session_reserved = true;
         release_session       = false;
      }
   }
   else if (unload || (after & CONTENT_LOAD_AFTER_UNLOAD))
      task_notify_fire(&p_content->unload_notify, NULL,
            unload_ok ? NULL : msg_hash_to_str(MSG_FAILED_TO_LOAD_CONTENT));
   if (!(after & CONTENT_LOAD_AFTER_UNLOAD))
      task_content_load_notify_finish(ok ? NULL : (error ? error
            : msg_hash_to_str(MSG_FAILED_TO_LOAD_CONTENT)));
   if (release_session)
   {
      job->session_reserved = false;
      content_load_release_session();
   }
   if (cb)
      cb(NULL, NULL, user_data, ok ? NULL : (error ? error : "failed"));
}

bool task_content_session_finished(bool ok)
{
   struct content_load_job *job = &content_load_job;
   if (job->stage != CONTENT_LOAD_STAGE_SESSION)
      return false;
   job->ok = ok;
   content_load_finish(job, content_state_get_ptr(), NULL);
   return true;
}

#ifdef HAVE_CORE_LOAD_CHECK
static bool content_load(content_ctx_info_t *info,
      content_state_t *p_content, unsigned after, bool staged);
static bool content_load_session(content_ctx_info_t *info,
      content_state_t *p_content, unsigned after, bool staged,
      const char *session_core, char **session_roms, unsigned session_count,
      char **session_block, retro_task_callback_t cb, void *user_data);

/* A staged load the check refused, kept to run again as it was asked.
 * One allocation: the strings live behind the struct. */
struct content_load_parked
{
   content_ctx_info_t info;
   retro_task_callback_t cb;
   void *user_data;
   const char *core_path;
   const char *content_path; /* NULL: none */
   const char *label;
   const char *db_name;
   const char *crc32;
   const char *subsystem_ident;
   char *session_roms[CORE_SESSION_MAX]; /* borrowed from session_block */
   char *session_block;
   unsigned owners; /* park callback and pending subsystem */
   unsigned after;
   unsigned session_count;
   unsigned subsystem_rom_id;
   int subsystem_id;
   int subsystem_rom_num;
   bool subsystem_init;
};

static void content_load_parked_release(struct content_load_parked *d)
{
   if (--d->owners == 0)
      free(d);
}

static void content_load_parked_free(void *ud)
{
   struct content_load_parked *d = (struct content_load_parked*)ud;
   if (!d)
      return;
   if (content_load_session_park == d)
   {
      content_load_session_park = NULL;
      content_load_release_session();
   }
   if (d->cb)
      d->cb(NULL, NULL, d->user_data, "failed");
   free(d->session_block);
   content_load_parked_release(d);
}

static void content_load_parked_run(void *ud)
{
   struct content_load_parked *d = (struct content_load_parked*)ud;
   runloop_state_t *runloop_st   = runloop_state_get_ptr();
   content_state_t *p_content    = content_state_get_ptr();
   if (d->session_count >= 2)
   {
      retro_task_callback_t cb = d->cb;
      void *user_data          = d->user_data;
      enum msg_hash_enums refusal = content_load_session_refusal(d->core_path,
            (const char *const*)d->session_roms, d->session_count);
      content_load_session_park = NULL;
      d->cb        = NULL;
      d->user_data = NULL;
      if (     refusal == MSG_UNKNOWN
            && content_load_session(&d->info, p_content, d->after, true,
                  d->core_path, d->session_roms, d->session_count,
                  &d->session_block, cb, user_data))
         return;
      if (refusal == MSG_UNKNOWN)
         refusal = MSG_FAILED_TO_LOAD_CONTENT;
      core_load_check_forget(d->core_path);
#ifdef HAVE_MENU
      content_load_prev_park_end(CORE_LOAD_PARK_END_CANCELLED);
#endif
      content_load_release_session();
      if (d->after & CONTENT_LOAD_AFTER_QUIT_ON_FAIL)
         retroarch_main_quit_failure();
#ifdef HAVE_MENU
      else
         retroarch_menu_running();
#endif
      {
         const char *error = content_load_session_error(refusal);
         if (cb)
            cb(NULL, NULL, user_data, error);
      }
      return;
   }
#ifdef HAVE_MENU
   content_load_prev_save();
#endif
   path_set(RARCH_PATH_CORE, d->core_path);
   if (d->content_path)
      path_set(RARCH_PATH_CONTENT, d->content_path);
   else
      path_clear(RARCH_PATH_CONTENT);
   strlcpy(runloop_st->name.label, d->label,
         sizeof(runloop_st->name.label));
   strlcpy(p_content->companion_ui_db_name, d->db_name,
         sizeof(p_content->companion_ui_db_name));
   strlcpy(p_content->companion_ui_crc32, d->crc32,
         sizeof(p_content->companion_ui_crc32));
   content_clear_subsystem();
   /* As it was: content_set_subsystem() would read the current core's
    * subsystems, the dummy core's by now */
   if (d->subsystem_init)
   {
      strlcpy(p_content->pending_subsystem_ident,
            d->subsystem_ident,
            sizeof(p_content->pending_subsystem_ident));
      p_content->pending_subsystem_id      = d->subsystem_id;
      p_content->pending_subsystem_rom_num = d->subsystem_rom_num;
      p_content->pending_subsystem_rom_id  = d->subsystem_rom_id;
      d->owners++;
      content_pending_subsystem_park = d;
      memcpy(p_content->pending_subsystem_content_paths, d + 1,
            d->subsystem_rom_id * sizeof(const char*));
      p_content->flags |= CONTENT_ST_FLAG_PENDING_SUBSYSTEM_INIT;
   }
   runloop_set_current_core_type(CORE_TYPE_PLAIN, true);
   if (!content_load(&d->info, p_content, d->after, true))
   {
      if (d->after & CONTENT_LOAD_AFTER_QUIT_ON_FAIL)
         retroarch_main_quit_failure();
#ifdef HAVE_MENU
      else
         retroarch_menu_running();
#endif
   }
}

/* Empty fields share a literal. Only a missing content path is NULL. */
static size_t content_load_parked_size(const char *s)
{
   return s && *s ? strlen(s) + 1 : 0;
}

static const char *content_load_parked_put(char **tail, const char *s, size_t n)
{
   char *r = *tail;
   if (!n)
      return "";
   memcpy(r, s, n);
   *tail += n;
   return r;
}

/* The struct and its strings in one block; content NULL or "" for none */
static struct content_load_parked *content_load_parked_alloc(
      const char *core, const char *content, const char *label,
      const char *db_name, const char *crc32, const char *ident,
      const char *const *paths, unsigned count)
{
   struct content_load_parked *d = NULL;
   char *tail                    = NULL;
   size_t core_len     = content_load_parked_size(core);
   size_t content_len  = content_load_parked_size(content);
   size_t label_len    = content_load_parked_size(label);
   size_t db_name_len  = content_load_parked_size(db_name);
   size_t crc32_len    = content_load_parked_size(crc32);
   size_t ident_len    = content_load_parked_size(ident);
   size_t len = sizeof(*d) + core_len + content_len + label_len
         + db_name_len + crc32_len + ident_len;
   unsigned i;
   size_t path_size[RARCH_MAX_SUBSYSTEM_ROMS];
   const char **stored;
   if (count > RARCH_MAX_SUBSYSTEM_ROMS)
      return NULL;
   len += count * sizeof(*stored);
   for (i = 0; i < count; i++)
   {
      path_size[i] = content_load_parked_size(paths[i]);
      if (path_size[i] > SIZE_MAX - len)
         return NULL;
      len += path_size[i];
   }
   if (!(d = (struct content_load_parked*)calloc(1, len)))
      return NULL;
   d->owners          = 1;
   /* Only selected slots need pointers. Their owned strings follow. */
   stored             = (const char**)(d + 1);
   tail               = (char*)(stored + count);
   d->core_path       = content_load_parked_put(&tail, core, core_len);
   d->content_path    = content_len
      ? content_load_parked_put(&tail, content, content_len) : NULL;
   d->label           = content_load_parked_put(&tail, label, label_len);
   d->db_name         = content_load_parked_put(&tail, db_name, db_name_len);
   d->crc32           = content_load_parked_put(&tail, crc32, crc32_len);
   d->subsystem_ident = content_load_parked_put(&tail, ident, ident_len);
   for (i = 0; i < count; i++)
      stored[i] = content_load_parked_put(&tail, paths[i], path_size[i]);
   return d;
}

/* What the re-run needs, taken before the core stage's dummy fallback
 * changes it */
static struct content_load_parked *content_load_parked_new(
      struct content_load_job *job)
{
   struct content_load_parked *d = NULL;
   runloop_state_t *runloop_st   = runloop_state_get_ptr();
   content_state_t *p_content    = content_state_get_ptr();
   bool subsystem = (p_content->flags & CONTENT_ST_FLAG_PENDING_SUBSYSTEM_INIT) != 0;
   if (!(d = content_load_parked_alloc(path_get(RARCH_PATH_CORE),
               job->session_count ? NULL : path_get(RARCH_PATH_CONTENT),
               runloop_st->name.label,
               p_content->companion_ui_db_name,
               p_content->companion_ui_crc32,
               subsystem ? p_content->pending_subsystem_ident : NULL,
               p_content->pending_subsystem_content_paths,
               subsystem ? p_content->pending_subsystem_rom_id : 0)))
      return NULL;
   /* A menu load again: no startup argv */
   d->info.environ_get   = job->info.environ_get;
   d->after              = job->after;
#ifdef HAVE_MENU
   /* Asked before the Security Warning: its answer does not ask again */
   if (job->firmware && job->firmware->shown)
      d->after          |= CONTENT_LOAD_AFTER_FIRMWARE_ASKED;
#endif
   d->subsystem_init     = subsystem;
   d->subsystem_id       = p_content->pending_subsystem_id;
   d->subsystem_rom_num  = p_content->pending_subsystem_rom_num;
   d->subsystem_rom_id   = p_content->pending_subsystem_rom_id;
   return d;
}

#ifdef HAVE_MENU
static void content_load_prev_park_end(enum core_load_park_end end)
{
   switch (end)
   {
      case CORE_LOAD_PARK_END_RERAN:
         content_load_prev.held = false;
         return;
      default:
         break;
   }
   /* A re-run can fail before it queues a load and adopts the snapshot. */
   if (     !content_load_prev.parked
         && !(end == CORE_LOAD_PARK_END_CANCELLED && content_load_prev.held))
      return;
   content_load_prev.parked = false;
   switch (end)
   {
      case CORE_LOAD_PARK_END_CANCELLED:
         content_load_prev.held = false;
         content_load_prev_restore();
         menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                     |  MENU_ST_FLAG_PREVENT_POPULATE;
         break;
      case CORE_LOAD_PARK_END_RERUN:
         /* The re-run's entry point keeps it, for its own Cancel */
         content_load_prev.held = true;
         break;
      default:
         content_load_prev.valid = false;
         break;
   }
}

/* The refused core's load waits on its warning: what a Cancel puts
 * back. The check says which path names that core, however written. */
static void content_load_prev_park(void)
{
   if (!content_load_prev.valid)
      return;
   if (     *content_load_prev.core_last
         && core_load_check_refused(content_load_prev.core_last))
      content_load_prev.core_last[0] = '\0';
   if (     !content_load_prev_ran()
         && *content_load_prev.core
         && core_load_check_refused(content_load_prev.core))
      content_load_prev_forget();
   content_load_prev.parked = true;
   core_load_check_park_on_end(content_load_prev_park_end);
}
#endif

/* After the core stage: parks the snapshot if that stage's open of the
 * core was refused, else drops it */
static void content_load_park(struct content_load_job *job)
{
   unsigned s;
   struct content_load_parked *d = job->parked;
   job->parked                   = NULL;
   if (!d)
      return;
   if (!core_load_check_refused(d->core_path))
   {
      content_load_parked_free(d);
      return;
   }
   if (!core_load_check_park(d->core_path, content_load_parked_run,
             content_load_parked_free, d))
   {
      content_load_parked_free(d);
      return;
   }
   for (s = 0; s < job->session_count; s++)
   {
      d->session_roms[s]   = job->session_roms[s];
      job->session_roms[s] = NULL;
   }
   d->session_block   = job->session_block;
   job->session_block = NULL;
   d->session_count   = job->session_count;
   if (d->session_count)
      content_load_session_park = d;
   job->session_count = 0;
   d->cb              = job->cb;
   d->user_data       = job->user_data;
   job->cb            = NULL;
   job->user_data     = NULL;
#ifdef HAVE_MENU
   content_load_prev_park();
#endif
}

static bool content_load_park_core(const char *core_path,
      core_load_rerun_t rerun);

/* A parked Load Core run again: refused again (its core changed since
 * the check), it parks again with the same rerun; else a failed open
 * the check did not refuse is said, as the runloop's is */
static void content_load_core_open(const char *core_path,
      core_load_rerun_t rerun)
{
   content_ctx_info_t content_info = {0};
   if (     !task_push_load_new_core(core_path, NULL, &content_info,
               CORE_TYPE_PLAIN, NULL, NULL)
         && !content_load_park_core(core_path, rerun)
         && !core_load_check_refused(core_path))
      runloop_core_open_failed_tell(core_path);
#ifdef HAVE_MENU
   menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                               |  MENU_ST_FLAG_PREVENT_POPULATE;
#endif
}

static void content_load_core_rerun(void *ud)
{
   content_load_core_open((const char*)ud, content_load_core_rerun);
}

/* The companion UI's Load Core starts a core that runs without content */
static void content_load_core_start_no_content(void)
{
   content_ctx_info_t content_info = {0};
   if (     runloop_state_get_ptr()->system.load_no_content
         && config_get_ptr()->bools.set_supports_no_game_enable)
   {
      path_clear(RARCH_PATH_CONTENT);
      task_push_load_content_with_current_core_from_companion_ui(NULL,
            &content_info, CORE_TYPE_PLAIN, NULL, NULL);
   }
}

/* As content_load_core_rerun(), then started if it runs without
 * content, as the companion UI's Load Core starts it after a probe */
static void content_load_core_start_rerun(void *ud)
{
   /* Set by the probe only when it succeeds */
   runloop_state_get_ptr()->system.load_no_content = false;
   content_load_core_open((const char*)ud, content_load_core_start_rerun);
   content_load_core_start_no_content();
}

static bool content_load_park_core(const char *core_path,
      core_load_rerun_t rerun)
{
   char *d = NULL;
   if (     !core_path
         || task_content_session_load_pending()
         || !core_load_check_refused(core_path)
         || !(d = strdup(core_path)))
      return false;
   if (core_load_check_park(d, rerun, free, d))
   {
#ifdef HAVE_MENU
      content_load_prev_park();
#endif
      return true;
   }
   free(d);
   return false;
}

bool task_content_park_core_load(const char *core_path)
{
   return content_load_park_core(core_path, content_load_core_rerun);
}

bool task_content_park_core_start(const char *core_path)
{
   return content_load_park_core(core_path, content_load_core_start_rerun);
}

void task_content_load_core_start(const char *core_path)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   bool no_content             = runloop_st->system.load_no_content;
#ifdef HAVE_MENU
   bool saved                  = !task_content_load_pending();
#endif
   if (task_content_session_load_pending())
      return;
#ifdef HAVE_MENU
   if (saved)
      content_load_prev_save();
#endif
   path_set(RARCH_PATH_CORE, core_path);
   /* Set by the open only when it succeeds */
   runloop_st->system.load_no_content = false;
   /* Before the park: only the open's refusal parks */
   command_event(CMD_EVENT_LOAD_CORE, NULL);
   /* The running core's open read back the flag just cleared */
   if (runloop_core_probe_live())
      runloop_st->system.load_no_content = no_content;
   if (!task_content_park_core_start(core_path))
   {
#ifdef HAVE_MENU
      if (saved)
         content_load_prev.valid = false;
#endif
      content_load_core_start_no_content();
   }
}

bool task_content_core_refused_notify(const char *core_path)
{
   char msg[NAME_MAX_LENGTH + 128];
   if (!core_path || !core_load_check_refused(core_path))
      return false;
   if (core_load_check_refused_seed(core_path))
      strlcpy(msg, msg_hash_to_str(MSG_CORE_LOAD_REFUSED_SEED_PENDING),
            sizeof(msg));
   else
   {
      RARCH_WARN("[Core] Not loading \"%s\": not trusted. Load it from Load Core and choose Always Trust to approve it.\n",
            core_path);
      snprintf(msg, sizeof(msg),
            msg_hash_to_str(MSG_CORE_LOAD_REFUSED_LOAD_CORE),
            path_basename_nocompression(core_path));
   }
   runloop_msg_queue_push(msg, strlen(msg), 2, 360, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
#ifdef HAVE_MENU
   /* Not parked, so no Cancel will put the snapshot back */
   if (!content_load_prev.parked)
      content_load_prev.valid = false;
#endif
   return true;
}

void task_content_load_no_park(bool (*refused)(const char *core_path))
{
   struct content_load_job *job = &content_load_job;
   if (job->stage == CONTENT_LOAD_STAGE_NONE)
      return;
   job->refused = refused;
   /* Past its preload stage, a load has kept its snapshot already */
   content_load_parked_free(job->parked);
   job->parked  = NULL;
}

void task_content_load_refused(const char *core_path)
{
   struct content_load_job *job = &content_load_job;
   if (job->stage != CONTENT_LOAD_STAGE_NONE && job->refused)
      job->refused(core_path);
}

#ifdef HAVE_MENU
/* The startup load again, as a menu load: its startup-only options
 * (-H, --record, --entryslot, subsystems) aren't replayed */
static void content_load_startup_rerun(void *ud)
{
   struct content_load_parked *d   = (struct content_load_parked*)ud;
   content_ctx_info_t content_info = {0};
   rarch_system_info_t *sys_info   = &runloop_state_get_ptr()->system;
   if (d->content_path)
      task_push_load_content_with_new_core_from_menu(d->core_path,
            d->content_path, &content_info, CORE_TYPE_PLAIN, NULL, NULL);
   /* With no content, started only by a core that runs without it, as
    * at startup; else loaded, waiting for content. On the probe's word
    * alone (it sets the flag only when it succeeds): a core outside
    * the core info list starts at startup too. */
   else
   {
      sys_info->load_no_content = false;
      /* Refused again (its core changed since the check): asks again */
      if (     !task_push_load_new_core(d->core_path, NULL, &content_info,
                  CORE_TYPE_PLAIN, NULL, NULL)
            && task_content_park_startup(d->core_path, NULL))
         return;
      if (     sys_info->load_no_content
            && config_get_ptr()->bools.set_supports_no_game_enable)
         task_push_load_contentless_core_from_menu(d->core_path);
      else
         menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                     |  MENU_ST_FLAG_PREVENT_POPULATE;
   }
}
#endif

bool task_content_park_startup(const char *core_path,
      const char *content_path)
{
   struct content_load_parked *d = NULL;
   core_load_rerun_t rerun       = content_load_parked_run;
   unsigned count                = core_session_pending();
   unsigned i;

   if (count && !content_load_try_session())
      return false;
   if (     !core_path || !*core_path
          || !core_load_check_refused(core_path)
          || !(d = content_load_parked_alloc(core_path, count ? NULL : content_path,
                NULL, NULL, NULL, NULL, NULL, 0)))
      goto release;
   /* Dummy fallback unloads the request; the park owns what Load Once
    * will give back to the staged session launcher. */
   if (count)
   {
      const char *roms[CORE_SESSION_MAX];
      for (i = 0; i < count; i++)
         roms[i] = core_session_rom(i);
      if (!(d->session_block = content_session_pack(d->session_roms,
                  roms, count, NULL)))
         goto error;
   }
   d->session_count = count;
#ifdef HAVE_MENU
   if (menu_core_warning_can_open())
   {
      if (count)
      {
         d->info.environ_get = menu_content_environment_get;
         d->after            = CONTENT_LOAD_AFTER_QUICK_MENU
                             | CONTENT_LOAD_AFTER_MENU_ON_FAIL
                             | CONTENT_LOAD_AFTER_DUMMY_IS_FAIL;
      }
      else
         rerun = content_load_startup_rerun;
   }
   else
#endif
   {
      /* No menu: a staged load, as the menu's are; failing, it ends
       * RetroArch, as the startup load would have */
      d->info.environ_get = menu_content_environment_get;
      d->after            = CONTENT_LOAD_AFTER_HISTORY
                          | CONTENT_LOAD_AFTER_HISTORY_MENU
                          | CONTENT_LOAD_AFTER_HISTORY_CLI
                          | CONTENT_LOAD_AFTER_DUMMY_IS_FAIL
                          | CONTENT_LOAD_AFTER_QUIT_ON_FAIL;
   }
   if (core_load_check_park(d->core_path, rerun,
            content_load_parked_free, d))
   {
      if (count)
         content_load_session_park = d;
#ifdef HAVE_MENU
      /* No session before the startup load: Cancel ends on No Core */
      if (!content_load_prev.valid)
      {
         memset(&content_load_prev, 0, sizeof(content_load_prev));
         content_load_prev_forget();
         content_load_prev.valid = true;
      }
      content_load_prev_park();
#endif
      return true;
   }
error:
   content_load_parked_free(d);
release:
   if (count)
      content_load_release_session();
   return false;
}
#endif

static void content_load_cancel_before_core(struct content_load_job *job,
      content_state_t *p_content, const char *error)
{
#ifdef HAVE_CORE_LOAD_CHECK
   /* The launch did not consume its check or Load Once. */
   core_load_check_forget(path_get(RARCH_PATH_CORE));
#endif
#ifdef CONTENT_LOAD_HAS_SNAPSHOT
   content_load_prev_restore();
#endif
   content_load_finish(job, p_content, error);
}

#ifdef CONTENT_LOAD_HAS_SNAPSHOT
/* Whether @path is read into memory for @core. One that opens its content
 * itself, or is not known not to, may make something else of a name. */
static bool content_load_reads_path(content_state_t *p_content,
      const char *path, const char *core)
{
#ifdef HAVE_DYNAMIC
   if (core)
   {
      bool need_fullpath = true;
      /* The one that is running is not probed: what it declared is here */
      if (!runloop_core_probe_need_fullpath(core,
               path_get_extension(path), &need_fullpath)
            && string_is_equal(core, content_load_prev.core))
      {
         const content_file_override_t *override = NULL;
         need_fullpath = content_load_prev.sysinfo.need_fullpath;
         if (content_file_override_get_ext(p_content,
                  path_get_extension(path), &override))
            need_fullpath = override->need_fullpath;
      }
      return !need_fullpath;
   }
#endif
   return false;
}

/* Whether the file at @path, or the archive it is in, is not there, and a
 * load of it is bound to fail for that: it is read for @core, or its folder
 * went with its drive. */
static bool content_load_path_is_gone(content_state_t *p_content,
      const char *path, const char *core)
{
   char file[PATH_MAX_LENGTH];
   char *slash;
   char *delim;
   if (     !path || !path_is_absolute(path) || strstr(path, "://")
         || strlcpy(file, path, sizeof(file)) >= sizeof(file))
      return false;
   if ((delim = (char*)path_get_archive_delim(file)))
      *delim = '\0';
   if (path_is_valid(file))
      return false;
   if (content_load_reads_path(p_content, path, core))
      return true;
   if (!(slash = (char*)find_last_slash(file)) || slash == file)
      return false;
   *slash = '\0';
   return path_dir_is_away(file);
}

/* Says that @path is not there, and ends the load before anything is done
 * for it. */
static void content_load_refuse_path(struct content_load_job *job,
      content_state_t *p_content, const char *path)
{
   const char *why = msg_hash_to_str(MSG_NOT_FOUND_OR_DRIVE_AWAY);
   size_t _len     = strlen(why) + strlen(path) + 4;
   char *msg       = (char*)malloc(_len);
   if (msg)
   {
      snprintf(msg, _len, "%s \"%s\"", why, path);
      RARCH_ERR("[Content] %s\n", msg);
      runloop_msg_queue_push(msg, _len - 1, 2, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   }
   if (p_content->flags & CONTENT_ST_FLAG_PENDING_SUBSYSTEM_INIT)
      content_clear_subsystem();
   /* The game goes on, with no menu over it for a load from outside the
    * menu. With no game, there is only the menu to go back to. */
   if (!content_load_prev_ran())
      job->after |=  CONTENT_LOAD_AFTER_MENU_ON_FAIL;
   else if (job->after & CONTENT_LOAD_AFTER_HISTORY_UI)
      job->after &= ~CONTENT_LOAD_AFTER_MENU_ON_FAIL;
   content_load_cancel_before_core(job, p_content, msg);
   free(msg);
}

/* The core the load is for, NULL for one that is built in, or for a
 * subsystem's content */
static const char *content_load_core_path(const content_state_t *p_content)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   enum rarch_core_type type   = runloop_st->current_core_type;
   if (p_content->flags & CONTENT_ST_FLAG_PENDING_SUBSYSTEM_INIT)
      return NULL;
   if (runloop_st->flags & RUNLOOP_FLAG_HAS_SET_CORE)
      type = runloop_st->explicit_current_core_type;
   /* Still the session's that is up, where no game is running */
   return (type == CORE_TYPE_PLAIN || type == CORE_TYPE_DUMMY)
      ? path_get(RARCH_PATH_CORE) : NULL;
}

/* What is loaded from a share RetroArch's own client reaches, from
 * job->share_rom on: NULL for nothing more */
static const char *content_load_share_path(struct content_load_job *job,
      content_state_t *p_content)
{
   const char *path;
   if (!content_load_prev.valid || job->session_count)
      return NULL;
   if (p_content->flags & CONTENT_ST_FLAG_PENDING_SUBSYSTEM_INIT)
   {
      for (; (int)job->share_rom < p_content->pending_subsystem_rom_num;
            job->share_rom++)
         if (path_is_share(
               p_content->pending_subsystem_content_paths[job->share_rom]))
            return p_content->pending_subsystem_content_paths[job->share_rom];
      return NULL;
   }
   path = path_get(RARCH_PATH_CONTENT);
   return (!job->share_rom && path_is_share(path)) ? path : NULL;
}

/* A question to a share. It may outlive the load that asked. */
struct content_load_ask
{
   int there;
   char path[1];
};

static bool content_load_ask_cancelled(void *data)
{
   return (task_get_flags((retro_task_t*)data)
         & RETRO_TASK_FLG_CANCELLED) != 0;
}

static void content_load_ask_handler(retro_task_t *task)
{
   struct content_load_ask *ask = (struct content_load_ask*)task->state;
   vfs_cancel_t scope;
   share_cancel_begin(&scope, content_load_ask_cancelled, task);
   ask->there = path_presence(ask->path);
   share_cancel_end();
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void content_load_ask_done(retro_task_t *task,
      void *task_data, void *user_data, const char *err)
{
   struct content_load_ask *ask = (struct content_load_ask*)task->state;
   struct content_load_job *job = &content_load_job;
   (void)task_data; (void)user_data; (void)err;
   if (     job->stage     == CONTENT_LOAD_STAGE_SHARE
         && job->share_ask == task->ident)
   {
      job->share_there = ask->there;
      job->share_ask   = 0;
   }
}

static void content_load_ask_cleanup(retro_task_t *task)
{
   free(task->state);
}

/* On an extra worker where there is one: the others' work does not wait
 * for the share, nor this for theirs. */
static bool content_load_ask_push(struct content_load_job *job,
      const char *path)
{
   char *delim;
   retro_task_t *task;
   size_t _len                  = strlen(path) + 1;
   struct content_load_ask *ask = (struct content_load_ask*)
      calloc(1, sizeof(*ask) + _len);
   if (!ask)
      return false;
   if (!(task = task_init()))
   {
      free(ask);
      return false;
   }
   memcpy(ask->path, path, _len);
   if ((delim = (char*)path_get_archive_delim(ask->path)))
      *delim = '\0';
   task->state     = ask;
   task->handler   = content_load_ask_handler;
   task->callback  = content_load_ask_done;
   task->cleanup   = content_load_ask_cleanup;
   task->flags    |= RETRO_TASK_FLG_MUTE | RETRO_TASK_FLG_PARALLEL;
   job->share_ask  = task->ident;
   if (task_queue_push(task))
      return true;
   job->share_ask  = 0;
   free(task);
   free(ask);
   return false;
}

/* The share stage: waits for the answer, and ends the load for content
 * that is not there, or a share that does not say. */
static void content_load_share_step(struct content_load_job *job,
      content_state_t *p_content)
{
   const char *path = content_load_share_path(job, p_content);
   if (job->share_ask)
   {
      /* A share that answers at once has nothing said about it */
      if (     !job->share_told && path
            && cpu_features_get_time_usec() - job->share_since > 500000)
      {
         char msg[NAME_MAX_LENGTH + 64];
         size_t _len     = snprintf(msg, sizeof(msg), "%s: \"%s\"",
               msg_hash_to_str(MSG_LOADING_CONTENT_FILE),
               path_basename(path));
         job->share_told = true;
         runloop_msg_queue_push(msg, MIN(_len, sizeof(msg) - 1), 1, 180,
               false, NULL, MESSAGE_QUEUE_ICON_DEFAULT,
               MESSAGE_QUEUE_CATEGORY_INFO);
      }
      return;
   }
   if (path && job->share_since)
   {
      if (     job->share_there < 0
            || (  !job->share_there
               && content_load_reads_path(p_content, path,
                     content_load_core_path(p_content))))
      {
         content_load_refuse_path(job, p_content, path);
         return;
      }
      job->share_rom++;
      path = content_load_share_path(job, p_content);
   }
   if (path && content_load_ask_push(job, path))
   {
      if (!job->share_since)
         job->share_since = cpu_features_get_time_usec();
      return;
   }
   job->stage = job->share_next;
}

/* A game that is running is not closed for one that is not there. */
static bool content_load_keeps_game(struct content_load_job *job,
      content_state_t *p_content)
{
   int i;
   const char *path = NULL;
   if (     !content_load_prev.valid
         || !content_load_prev_ran()
         || job->session_count
         || (job->after & CONTENT_LOAD_AFTER_SESSION_UNLOAD)
         || runloop_state_get_ptr()->current_core_type == CORE_TYPE_DUMMY)
      return false;
   if (p_content->flags & CONTENT_ST_FLAG_PENDING_SUBSYSTEM_INIT)
   {
      for (i = 0; i < p_content->pending_subsystem_rom_num && !path; i++)
         if (content_load_path_is_gone(p_content,
                  p_content->pending_subsystem_content_paths[i], NULL))
            path = p_content->pending_subsystem_content_paths[i];
   }
   else if (content_load_path_is_gone(p_content, path_get(RARCH_PATH_CONTENT),
            runloop_state_get_ptr()->current_core_type == CORE_TYPE_PLAIN
            ? path_get(RARCH_PATH_CORE) : NULL))
      path = path_get(RARCH_PATH_CONTENT);
   if (!path)
      return false;
   content_load_refuse_path(job, p_content, path);
   return true;
}
#endif

/* Runs the job's current stage and moves it on. */
static void content_load_step(struct content_load_job *job,
      content_state_t *p_content)
{
   bool cancelled = job->session_cancelled
      && !(job->after & CONTENT_LOAD_AFTER_SESSION_UNLOAD);

   switch (job->stage)
   {
#ifdef CONTENT_LOAD_HAS_SNAPSHOT
      case CONTENT_LOAD_STAGE_SHARE:
         content_load_share_step(job, p_content);
         break;
#endif
      case CONTENT_LOAD_STAGE_FIRMWARE:
#ifdef HAVE_MENU
#ifdef CONTENT_LOAD_HAS_SNAPSHOT
         if (!job->firmware && content_load_keeps_game(job, p_content))
            break;
#endif
         if (!content_load_firmware(job))
            break;
         if (cancelled || (job->firmware && job->firmware->cancelled))
         {
            job->after |= CONTENT_LOAD_AFTER_MENU_ON_FAIL;
            content_load_cancel_before_core(job, p_content, NULL);
            break;
         }
#endif
         job->stage = CONTENT_LOAD_STAGE_DEINIT;
         break;
      case CONTENT_LOAD_STAGE_DEINIT:
         if (cancelled)
         {
            content_load_cancel_before_core(job, p_content, NULL);
            break;
         }
#ifdef HAVE_NETWORKING
         /* Netplay can be enabled while the validated launch is staged. */
         if (job->session_count && !(job->after & CONTENT_LOAD_AFTER_SESSION_UNLOAD))
         {
            enum msg_hash_enums refusal = MSG_UNKNOWN;
            if (!core_session_can_start((const char *const*)job->session_roms,
                     job->session_count, false, &refusal))
            {
               const char *error = content_load_session_error(refusal);
               content_load_cancel_before_core(job, p_content, error);
               break;
            }
         }
#endif
#ifdef CONTENT_LOAD_HAS_SNAPSHOT
         if (content_load_keeps_game(job, p_content))
            break;
         content_load_prev.closed = true;
#endif
         if (job->session_count)
            content_clear_subsystem();
         if (!content_load_stage_deinit(job))
         {
            job->stage = (job->staged
                  && !(job->after & CONTENT_LOAD_AFTER_SESSION_UNLOAD)
                  && runloop_core_preload_begin())
               ? CONTENT_LOAD_STAGE_CORE_PRELOAD
               : CONTENT_LOAD_STAGE_CORE;
            break;
         }
         job->stage = CONTENT_LOAD_STAGE_CLOSE_WAIT;
         /* fall through */
      case CONTENT_LOAD_STAGE_CLOSE_WAIT:
         if (retroarch_main_deinit_pending())
            break;
         retroarch_main_deinit_finish();
         /* The old core is closed now: its library open may start */
         job->stage = (job->staged
               && !cancelled
               && !(job->after & CONTENT_LOAD_AFTER_SESSION_UNLOAD)
               && runloop_core_preload_begin())
            ? CONTENT_LOAD_STAGE_CORE_PRELOAD
            : CONTENT_LOAD_STAGE_CORE;
         break;
      case CONTENT_LOAD_STAGE_CORE_PRELOAD:
         if (!job->session_cancelled)
         {
            if (!runloop_core_preload_ready())
               break;
#ifdef HAVE_CORE_LOAD_CHECK
            /* The core may move after its preload check. */
            if (!job->refused)
               job->parked = content_load_parked_new(job);
#endif
         }
         job->stage = CONTENT_LOAD_STAGE_CORE;
         break;
      case CONTENT_LOAD_STAGE_CORE:
         if (cancelled)
         {
            content_load_cancel_before_core(job, p_content, NULL);
            break;
         }
         if (     (job->after & CONTENT_LOAD_AFTER_SESSION_UNLOAD)
               && !job->fell_back)
         {
#ifdef HAVE_CORE_LOAD_CHECK
            core_load_check_forget(path_get(RARCH_PATH_CORE));
#endif
            path_clear(RARCH_PATH_CORE);
            /* The cancelled core's type has not been consumed yet. */
            runloop_state_get_ptr()->flags &= ~RUNLOOP_FLAG_HAS_SET_CORE;
            content_load_job_fall_back(job);
         }
         job->ok = content_load_stage_core(job);
#ifdef HAVE_CORE_LOAD_CHECK
         /* Refused: this load ends as a failed one does, and runs again
          * once the user answers the Security Warning. Whatever job->ok
          * says: a menu load's init falls back to the dummy core itself
          * and succeeds. */
         if (!job->session_cancelled)
            content_load_park(job);
#endif
         if (!job->ok)
         {
            if (     !job->fell_back
                  && runloop_state_get_ptr()->current_core_type
                        != CORE_TYPE_DUMMY)
            {
               /* The stage runs again, for the dummy core. */
               content_load_job_fall_back(job);
               break;
            }
            /* Not even the dummy core: no session to build drivers
             * for, and the previous session's are freed as an
             * unstaged failure leaves them. */
            if (job->staged)
               driver_uninit(DRIVERS_CMD_ALL, (enum driver_lifetime_flags)0);
#ifdef HAVE_WAYLAND
            /* Nothing is coming for the window kept across the
             * reinit: hand it back, and webOS returns to its
             * dashboard rather than a window nothing draws into. */
            gfx_ctx_wl_release_kept();
#endif
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
            /* nor for a Windows one */
            win32_window_release_kept();
#endif
            /* nor for screen windows */
            video_driver_release_kept_windows();
            content_load_finish(job, p_content, NULL);
            break;
         }
         job->stage = CONTENT_LOAD_STAGE_DRIVERS;
         break;
      case CONTENT_LOAD_STAGE_DRIVERS:
         job->ok = content_load_stage_drivers(job);
         if (job->ok && job->session_count && core_session_pending())
         {
            /* The runloop advances the remaining consoles with the
             * drivers up, even while the menu is open. */
            job->stage = CONTENT_LOAD_STAGE_SESSION;
            if (job->session_cancelled)
               task_content_session_finished(false);
            break;
         }
         content_load_finish(job, p_content, NULL);
         break;
      case CONTENT_LOAD_STAGE_SESSION:
      case CONTENT_LOAD_STAGE_NONE:
         break;
   }
}

/* ---- the stages as tasks ----
 *
 * Staged, each stage is a task of the frontend's queue with
 * RETRO_TASK_FLG_MAIN_THREAD: its handler runs on the main thread from
 * task_queue_check(), once per check, and returns unfinished while the
 * stage waits (the close, for a state task inside the core).  Its
 * callback pushes the next stage's task, so one stage runs per frame
 * and the frame loop presents between them.  The task's state is the
 * stage it carries; the job is the file-scope one.
 *
 * Ordinary loads run to their end. A cancelled session must still
 * finish any close it already began before dropping its replacement. */

static bool content_load_push_stage(struct content_load_job *job);

static void content_load_task_handler(retro_task_t *task)
{
   struct content_load_job *job = (struct content_load_job*)task->user_data;
   enum content_load_stage stage = (enum content_load_stage)(uintptr_t)task->state;

   if (job->stage == stage)
      content_load_step(job, content_state_get_ptr());

   /* Moved on, or done: this stage's task is through. */
   if (job->stage != stage)
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void content_load_task_callback(retro_task_t *task,
      void *task_data, void *user_data, const char *err)
{
   struct content_load_job *job = (struct content_load_job*)user_data;
   (void)task_data; (void)err;

   /* The final task can retire after the runloop completes the launch
    * and its callback starts another job. */
   if ((enum content_load_stage)(uintptr_t)task->state == CONTENT_LOAD_STAGE_DRIVERS)
      return;

   if (     job->stage != CONTENT_LOAD_STAGE_NONE
         && job->stage != CONTENT_LOAD_STAGE_SESSION)
      if (!content_load_push_stage(job))
      {
         /* No memory for the next stage: the session cannot be left
          * half switched, so finish the stages here, in one go. */
         while (     job->stage != CONTENT_LOAD_STAGE_NONE
                  && job->stage != CONTENT_LOAD_STAGE_SESSION)
            content_load_step(job, content_state_get_ptr());
      }
}

bool task_content_is_load_stage(const retro_task_t *task)
{
   return task && task->handler == content_load_task_handler
       && (enum content_load_stage)(uintptr_t)task->state
          != CONTENT_LOAD_STAGE_CLOSE_WAIT
       && (enum content_load_stage)(uintptr_t)task->state
          != CONTENT_LOAD_STAGE_SHARE
       && (enum content_load_stage)(uintptr_t)task->state
          != CONTENT_LOAD_STAGE_FIRMWARE;
}

static bool content_load_push_stage(struct content_load_job *job)
{
   static const char *titles[] = {
      NULL, "Closing content", "Closing content",
      "Loading core", "Loading core", "Starting drivers" };
   retro_task_t *task = task_init();
   if (!task)
      return false;
   if (     (unsigned)job->stage < sizeof(titles) / sizeof(titles[0])
         && titles[job->stage])
      task->title  = strdup(titles[job->stage]);
   task->handler   = content_load_task_handler;
   task->callback  = content_load_task_callback;
   task->user_data = job;
   task->state     = (void*)(uintptr_t)job->stage;
   task->flags    |= RETRO_TASK_FLG_MAIN_THREAD | RETRO_TASK_FLG_MUTE;
   if (task_queue_push(task))
      return true;
   free(task->title);
   free(task);
   return false;
}

#ifdef HAVE_MENU
/* Whether the load runs a built-in core or the menu's media viewer
 * instead of RARCH_PATH_CORE: retroarch_main_init()'s tests.  Its
 * LIBRETRO override comes only from the -L the deinit stage passes,
 * and that stage passes one only while the override is unset. */
static bool content_firmware_builtin_core(const char *session_core)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   const char *fullpath        = path_get(RARCH_PATH_CONTENT);

   if (session_core)
      return false;
   if (runloop_st->flags & RUNLOOP_FLAG_HAS_SET_CORE)
      return runloop_st->explicit_current_core_type != CORE_TYPE_PLAIN;
   if (string_is_empty(fullpath))
      return false;
   if (
#if defined(HAVE_DYNAMIC) && !defined(__HAIKU__)
            retroarch_override_setting_is_set(
               RARCH_OVERRIDE_SETTING_LIBRETRO, NULL) &&
#endif
            menu_driver_media_can_open(fullpath))
      return true;
   return retroarch_builtin_core_type(fullpath) != CORE_TYPE_PLAIN;
}
#endif

/**
 * content_load:
 *
 * Starts loading the content file and bringing the session up on
 * it - or on the dummy core, if no content can be loaded.
 *
 * Staged, the stages are tasks (above) and the after-work runs when
 * the last is through.  Unstaged (startup), the whole load runs here.
 *
 * Returns: false (0) if the load could not be started - another is
 * in flight, or no memory - otherwise true (1).  Unstaged, false
 * also reports a failed retroarch_main_init.
 **/
static bool content_load_session(content_ctx_info_t *info,
      content_state_t *p_content, unsigned after, bool staged,
      const char *session_core, char **session_roms, unsigned session_count,
      char **session_block, retro_task_callback_t cb, void *user_data)
{
   struct content_load_job *job      = &content_load_job;
   if (content_load_in_flight())
      return false;

   memset(job, 0, sizeof(*job));
   job->info      = *info;
   job->cb        = cb;
   job->user_data = user_data;
   job->argv_ptr  = (char**)info->argv;
   job->argc_ptr  = (int*)&job->info.argc;
   job->after     = after;
   job->staged    = staged;
   job->stage     = CONTENT_LOAD_STAGE_DEINIT;
#ifdef HAVE_MENU
   /* Unstaged, the core and the config are not read yet: the tell
    * checks them when the load is through */
   if (!staged)
      job->firmware_tell = true;
   else if (     config_get_ptr()->bools.core_firmware_notification_enable
            && !(after & CONTENT_LOAD_AFTER_FIRMWARE_ASKED))
   {
      if (     !content_firmware_builtin_core(session_core)
            && content_firmware_find_core(session_core ? session_core
                  : path_get(RARCH_PATH_CORE), session_core != NULL))
      {
         if (menu_core_warning_can_open())
            job->stage = CONTENT_LOAD_STAGE_FIRMWARE;
         else
            job->firmware_tell = true;
      }
   }
#endif

   if (staged)
   {
#ifdef CONTENT_LOAD_HAS_SNAPSHOT
      if (!session_core && content_load_share_path(job, p_content))
      {
         job->share_next = job->stage;
         job->stage      = CONTENT_LOAD_STAGE_SHARE;
      }
#endif
      if (!content_load_push_stage(job))
      {
         content_load_job_free(job);
         return false;
      }
      if (session_core)
      {
         unsigned s;
         /* The first main-thread stage is queued; it cannot run here. */
         job->session_reserved = true;
#ifdef CONTENT_LOAD_HAS_SNAPSHOT
         content_load_prev_save();
#endif
         runloop_state_get_ptr()->name.label[0] = '\0';
         path_set(RARCH_PATH_CORE, session_core);
         path_set(RARCH_PATH_CONTENT, session_roms[0]);
         runloop_state_get_ptr()->flags &= ~RUNLOOP_FLAG_HAS_SET_CORE;
         runloop_set_current_core_type(CORE_TYPE_PLAIN, true);
         for (s = 0; s < session_count; s++)
         {
            job->session_roms[s] = session_roms[s];
            session_roms[s]      = NULL;
         }
         if (session_block)
         {
            job->session_block = *session_block;
            *session_block     = NULL;
         }
         job->session_count = session_count;
      }
#ifdef HAVE_MENU
      /* The core title the menu holds while the load runs: the one
       * this load is for, when its library is already open. */
      {
         char title[NAME_MAX_LENGTH + 64];
         menu_entries_get_core_title(title, sizeof(title));
      }
#endif
      runloop_state_get_ptr()->content_switching = true;
      return true;
   }

#ifdef HAVE_CORE_LOAD_CHECK
   core_load_check_set_startup(true);
#endif
   while (job->stage != CONTENT_LOAD_STAGE_NONE)
      content_load_step(job, p_content);
#ifdef HAVE_CORE_LOAD_CHECK
   core_load_check_set_startup(false);
#endif
   return content_load_job_result;
}

static bool content_load(content_ctx_info_t *info,
      content_state_t *p_content, unsigned after, bool staged)
{
   return content_load_session(info, p_content, after, staged,
         NULL, NULL, 0, NULL, NULL, NULL);
}

void menu_content_environment_get(int *argc, char *argv[],
      void *args, void *params_data)
{
   const char *a = NULL;
   struct rarch_main_wrap *wrap_args = (struct rarch_main_wrap*)params_data;
   runloop_state_t       *runloop_st = runloop_state_get_ptr();
   rarch_system_info_t   *sys_info   = &runloop_st->system;

   if (!wrap_args)
      return;

   if (sys_info->load_no_content)
      wrap_args->flags        |= RARCH_MAIN_WRAP_FLAG_NO_CONTENT;

   if (!retroarch_override_setting_is_set(
            RARCH_OVERRIDE_SETTING_VERBOSITY, NULL))
   {
      if (verbosity_is_enabled())
         wrap_args->flags     |= RARCH_MAIN_WRAP_FLAG_VERBOSE;
   }

   wrap_args->flags           |= RARCH_MAIN_WRAP_FLAG_TOUCHED;
   wrap_args->config_path      = NULL;
   wrap_args->sram_path        = NULL;
   wrap_args->state_path       = NULL;
   wrap_args->content_path     = NULL;

   if (!path_is_empty(RARCH_PATH_CONFIG))
      wrap_args->config_path   = path_get(RARCH_PATH_CONFIG);
   a = dir_get_ptr(RARCH_DIR_SAVEFILE);
   if (a && *a)
      wrap_args->sram_path     = dir_get_ptr(RARCH_DIR_SAVEFILE);
   a = dir_get_ptr(RARCH_DIR_SAVESTATE);
   if (a && *a)
      wrap_args->state_path    = dir_get_ptr(RARCH_DIR_SAVESTATE);
   if (!path_is_empty(RARCH_PATH_CONTENT))
      wrap_args->content_path  = path_get(RARCH_PATH_CONTENT);
   if (!retroarch_override_setting_is_set(
            RARCH_OVERRIDE_SETTING_LIBRETRO, NULL))
   {
      a = path_get(RARCH_PATH_CORE);
      wrap_args->libretro_path = (a && *a) ? a : NULL;
   }
}

/**
 * task_push_to_history_list:
 *
 * Will push the content entry to the history playlist.
 **/
static void task_push_to_history_list(
      content_state_t *p_content,
      bool launched_from_menu,
      bool launched_from_cli,
      bool launched_from_companion_ui)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   uint8_t flags               = content_get_flags();

   /* Push entry to top of history playlist */
   if (     (flags & CONTENT_ST_FLAG_IS_INITED)
         || (flags & CONTENT_ST_FLAG_CORE_DOES_NOT_NEED_CONTENT))
   {
      char tmp[PATH_MAX_LENGTH];
      const char *path_content          = path_get(RARCH_PATH_CONTENT);
      struct retro_system_info *sysinfo = &runloop_st->system.info;

      if (path_content && *path_content)
      {
         strlcpy(tmp, path_content, sizeof(tmp));
         /* Path can be relative here.
          * Ensure we're pushing absolute path. */
         if (!launched_from_menu)
            path_resolve_realpath(tmp, sizeof(tmp), true);
      }
      else
         tmp[0] = '\0';

#ifdef HAVE_MENU
      /* Push Quick Menu onto menu stack */
      if (launched_from_cli)
         menu_driver_ctl(RARCH_MENU_CTL_SET_PENDING_QUICK_MENU, NULL);
#endif

      if (sysinfo && *tmp && core_session_pending() < 2)
      {
         const char *core_path      = NULL;
         const char *core_name      = NULL;
         const char *label          = NULL;
         const char *crc32          = NULL;
         const char *db_name        = NULL;
         playlist_t *playlist_hist  = g_defaults.content_history;
         settings_t *settings       = config_get_ptr();

         switch (path_is_media_type(tmp))
         {
            case RARCH_CONTENT_MOVIE:
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV) || defined(HAVE_WEBMPLAYER)
               playlist_hist        = g_defaults.video_history;
               core_name            = "movieplayer";
               core_path            = "builtin";
#endif
               break;
            case RARCH_CONTENT_MUSIC:
               playlist_hist        = g_defaults.music_history;
               core_name            = "musicplayer";
               core_path            = "builtin";
               break;
            case RARCH_CONTENT_IMAGE:
#ifdef HAVE_IMAGEVIEWER
               playlist_hist        = g_defaults.image_history;
               core_name            = "imageviewer";
               core_path            = "builtin";
#endif
               break;
            default:
            {
               core_info_t *core_info = NULL;
               /* Set core display name
                * (As far as I can tell, core_info_get_current_core()
                * should always provide a valid pointer here...) */
               core_info_get_current_core(&core_info);

               /* Set core path */
               core_path            = path_get(RARCH_PATH_CORE);

               if (core_info)
                  core_name         = core_info->display_name;

               if (!core_name || !*core_name)
                  core_name         = sysinfo->library_name;

               if (launched_from_companion_ui)
               {
                  /* Database name + checksum are supplied
                   * by the companion UI itself */
                  if (*p_content->companion_ui_crc32)
                     crc32 = p_content->companion_ui_crc32;
                  if (*p_content->companion_ui_db_name)
                     db_name = p_content->companion_ui_db_name;
               }
#ifdef HAVE_MENU
               else
               {
                  menu_handle_t *menu = menu_state_get_ptr()->driver_data;
                  /* Set database name + checksum */
                  if (menu)
                  {
                     playlist_t *playlist_curr = playlist_get_cached();

                     if (playlist_index_is_valid(playlist_curr, menu->rpl_entry_selection_ptr, tmp, core_path))
                     {
                        playlist_get_crc32(playlist_curr, menu->rpl_entry_selection_ptr,   &crc32);
                        playlist_get_db_name(playlist_curr, menu->rpl_entry_selection_ptr, &db_name);
                     }
                  }
               }
#endif
               break;
            }
         }

         if (*runloop_st->name.label)
            label = runloop_st->name.label;

         if (
                  settings
               && settings->bools.history_list_enable
               && playlist_hist)
         {
            char subsystem_name[PATH_MAX_LENGTH];
            struct playlist_entry entry = {0};

            subsystem_name[0] = '\0';

            content_get_subsystem_friendly_name(path_get(RARCH_PATH_SUBSYSTEM), subsystem_name, sizeof(subsystem_name));
            /* The push function reads our entry as const,
             * so these casts are safe */
            entry.path            = (char*)tmp;
            entry.label           = (char*)label;
            entry.core_path       = (char*)core_path;
            entry.core_name       = (char*)core_name;
            entry.crc32           = (char*)crc32;
            entry.db_name         = (char*)db_name;
            entry.subsystem_ident = (char*)path_get(RARCH_PATH_SUBSYSTEM);
            entry.subsystem_name  = (char*)subsystem_name;
            entry.subsystem_roms  = path_get_subsystem_list();
            PLAYLIST_SET_ENTRY_SLOT(&entry, runloop_st->entry_state_slot);

            command_playlist_push_write(playlist_hist, &entry);
#if TARGET_OS_TV
            update_topshelf();
#endif
         }
      }
   }
}

#ifndef HAVE_DYNAMIC
/**
 * task_push_to_history_list_from_playlist_pre_load_static:
 *
 * Will push content from the currently selected playlist
 * to the history playlist before loading content. Required
 * on static platforms, where essential playlist information
 * (label, db_name, etc.) would otherwise be lost when the
 * core is forked.
 **/
static bool task_push_to_history_list_from_playlist_pre_load_static(
      const char *content_path,
      const char *core)
{
   const char *core_path     = NULL;
   const char *core_name     = NULL;
   const char *label         = NULL;
   const char *crc32         = NULL;
   const char *db_name       = NULL;
   unsigned ss_entry_slot    = 0;
   playlist_t *playlist_hist = g_defaults.content_history;
   settings_t *settings      = config_get_ptr();
#ifdef HAVE_MENU
   menu_handle_t *menu       = menu_state_get_ptr()->driver_data;
#endif

   if (   !settings
       || !settings->bools.history_list_enable
       || (!content_path || !*content_path))
      return false;

   switch (path_is_media_type(content_path))
   {
      case RARCH_CONTENT_MOVIE:
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV) || defined(HAVE_WEBMPLAYER)
         playlist_hist       = g_defaults.video_history;
         core_name           = "movieplayer";
         core_path           = "builtin";
#endif
         break;
      case RARCH_CONTENT_MUSIC:
         playlist_hist       = g_defaults.music_history;
         core_name           = "musicplayer";
         core_path           = "builtin";
         break;
      case RARCH_CONTENT_IMAGE:
#ifdef HAVE_IMAGEVIEWER
         playlist_hist       = g_defaults.image_history;
         core_name           = "imageviewer";
         core_path           = "builtin";
#endif
         break;
      default:
      {
         core_info_t *core_info = NULL;

         if (  (core && *core)
             && core_info_find(core, &core_info))
         {
            /* Set core path and core display name */
            core_path = core_info->path;
            core_name = core_info->display_name;

#ifdef HAVE_MENU
            /* Read remaining information from currently selected
             * playlist entry (label, database name, checksum,
             * save state slot) */
            if (menu)
            {
               playlist_t *playlist_curr = playlist_get_cached();

               if (playlist_index_is_valid(playlist_curr,
                     menu->rpl_entry_selection_ptr,
                     content_path, core_path))
               {
                  const struct playlist_entry *pl_entry = NULL;

                  playlist_get_index(playlist_curr,
                        menu->rpl_entry_selection_ptr,
                        &pl_entry);

                  if (pl_entry)
                  {
                     label         = pl_entry->label;
                     crc32         = pl_entry->crc32;
                     ss_entry_slot = PLAYLIST_ENTRY_SLOT(pl_entry);
                  }

                  playlist_get_db_name(playlist_curr,
                        menu->rpl_entry_selection_ptr,
                        &db_name);
               }
            }
#endif
         }

         break;
      }
   }

   if (  (core_path && *core_path)
       && playlist_hist)
   {
      struct playlist_entry new_entry = {0};

      /* The push function reads our entry as const,
       * so these casts are safe */
      new_entry.path       = (char*)content_path;
      new_entry.label      = (char*)label;
      new_entry.core_path  = (char*)core_path;
      new_entry.core_name  = (char*)core_name;
      new_entry.crc32      = (char*)crc32;
      new_entry.db_name    = (char*)db_name;
      PLAYLIST_SET_ENTRY_SLOT(&new_entry, ss_entry_slot);

      /* TODO/FIXME: Subsystems are not properly supported
       * on static platforms, so exclude the following:
       * - subsystem_ident
       * - subsystem_name
       * - subsystem_roms */

      command_playlist_push_write(playlist_hist, &new_entry);
      return true;
   }

   return false;
}
#endif

#ifdef HAVE_MENU
static bool command_event_cmd_exec(
      content_state_t *p_content,
      const char *data,
      bool launched_from_cli,
      unsigned after
      )
{
   if (path_get(RARCH_PATH_CONTENT) != data)
   {
      path_clear(RARCH_PATH_CONTENT);
      if (data && *data)
         path_set(RARCH_PATH_CONTENT, data);
   }

#if defined(HAVE_DYNAMIC)
   {
      content_ctx_info_t content_info;

      content_info.argc        = 0;
      content_info.argv        = NULL;
      content_info.args        = NULL;
      content_info.environ_get = menu_content_environment_get;

      /* Loads content into currently selected core. */
      if (!content_load(&content_info, p_content,
              CONTENT_LOAD_AFTER_HISTORY
            | CONTENT_LOAD_AFTER_HISTORY_MENU
            | (launched_from_cli ? CONTENT_LOAD_AFTER_HISTORY_CLI : 0)
            | after,
            true))
         return false;
   }
#else
   /* Static build: the only way to run a different core is to
    * fork/exec its executable. On platforms without fork support
    * (GameCube, ...) report failure so the caller keeps the menu
    * alive instead of shutting down as if a new instance had been
    * started; the old behaviour was a silent exit/reboot. */
   if (!frontend_driver_set_fork(FRONTEND_FORK_CORE_WITH_ARGS))
   {
      const char *_msg = msg_hash_to_str(MSG_FAILED_TO_LOAD_CONTENT);
      RARCH_ERR("[Content] Core \"%s\" is not the running core and "
            "this platform cannot switch cores at runtime.\n",
            path_get(RARCH_PATH_CORE));
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
      return false;
   }
#endif

   return true;
}
#endif

static bool task_push_dummy_core(content_ctx_info_t *content_info, unsigned after)
{
   content_state_t              *p_content = content_state_get_ptr();
   bool ret                                = true;
   runloop_state_t *runloop_st             = runloop_state_get_ptr();
   rarch_system_info_t *sys_info           = &runloop_st->system;

   if (!content_info || content_load_in_flight())
      return false;

   if (!content_info->environ_get)
      content_info->environ_get            = menu_content_environment_get;

   /* Clear content path */
   path_clear(RARCH_PATH_CONTENT);

   /* Preliminary stuff that has to be done before we
    * load the actual content. Can differ per mode. */
   sys_info->load_no_content = false;
   retroarch_ctl(RARCH_CTL_STATE_FREE, NULL);

   /* Loads content into currently selected core. */
   ret = content_load(content_info, p_content,
         CONTENT_LOAD_AFTER_HISTORY | after, true);

   return ret;
}

bool task_push_start_dummy_core(content_ctx_info_t *content_info)
{
   return task_push_dummy_core(content_info, 0);
}

bool task_push_unload_dummy_core(content_ctx_info_t *content_info)
{
   return task_push_dummy_core(content_info, CONTENT_LOAD_AFTER_UNLOAD);
}

#ifdef HAVE_MENU
bool task_push_load_content_from_playlist_from_menu(
      const char *core_path,
      const char *fullpath,
      const char *label,
      content_ctx_info_t *content_info,
      retro_task_callback_t cb,
      void *user_data)
{
   content_state_t                 *p_content = content_state_get_ptr();
   bool ret                                   = true;
   runloop_state_t *runloop_st                = runloop_state_get_ptr();
   rarch_system_info_t *sys_info              = &runloop_st->system;
#ifndef HAVE_DYNAMIC
   settings_t *settings                       = config_get_ptr();
   bool force_core_reload                     = settings->bools.always_reload_core_on_run_content;
#endif

   if (content_load_refused())
      return false;
   content_load_prev_save();

   if (label)
      strlcpy(runloop_st->name.label, label, sizeof(runloop_st->name.label));
   else
      runloop_st->name.label[0] = '\0';

   /* Is content required by this core? */
   sys_info->load_no_content = fullpath ? false : true;

#ifndef HAVE_DYNAMIC
   /* Check whether specified core is already loaded
    * > If so, content can be launched directly with
    *   the currently loaded core */
   if ((!force_core_reload || !frontend_driver_has_fork()) &&
       retroarch_ctl(RARCH_CTL_IS_CORE_LOADED, (void*)core_path))
   {
      if (!content_info->environ_get)
         content_info->environ_get = menu_content_environment_get;

      /* Register content path */
      path_clear(RARCH_PATH_CONTENT);
      if (fullpath && *fullpath)
         path_set(RARCH_PATH_CONTENT, fullpath);

      /* Load content and update content history */
      ret = content_load(content_info, p_content,
              CONTENT_LOAD_AFTER_HISTORY
            | CONTENT_LOAD_AFTER_HISTORY_MENU
            | CONTENT_LOAD_AFTER_MENU_ON_FAIL, true);

      goto end;
   }
#endif

   /* Specified core is not loaded
    * > Load it
    * > Forget manually loaded core */
   path_set(RARCH_PATH_CORE, core_path);
   path_clear(RARCH_PATH_CORE_LAST);

#ifdef HAVE_DYNAMIC
   command_event(CMD_EVENT_LOAD_CORE, NULL);
#else
   /* On targets that do not support dynamic core loading,
    * must push content to the history list before calling
    * command_event_cmd_exec() or playlist metadata will
    * be lost */
   task_push_to_history_list_from_playlist_pre_load_static(
         fullpath, core_path);
#endif

   /* Load content
    * > On targets that do not support dynamic core loading,
    *   command_event_cmd_exec() will fork a new instance */
   if ((ret = command_event_cmd_exec(p_content,
         fullpath, false,
         CONTENT_LOAD_AFTER_MENU_ON_FAIL)))
   {
#ifndef HAVE_DYNAMIC
      /* No dynamic core loading support: if we reach
       * this point then a new instance has been
       * forked - have to shut down this one */
      retroarch_ctl(RARCH_CTL_SET_SHUTDOWN, NULL);
      retroarch_menu_running_finished(true);
#endif
   }

#ifndef HAVE_DYNAMIC
end:
#endif
   /* Handle load content failure */
   if (!ret)
      retroarch_menu_running();

   return ret;
}
#endif

bool task_push_start_current_core(content_ctx_info_t *content_info)
{
   bool ret                           = true;
   content_state_t *p_content         = content_state_get_ptr();

   if (!content_info || content_load_refused())
      return false;

#ifdef HAVE_MENU
   content_load_prev_save();
#endif

   if (!content_info->environ_get)
      content_info->environ_get            = menu_content_environment_get;

   /* Clear content path */
   path_clear(RARCH_PATH_CONTENT);

   /* Preliminary stuff that has to be done before we
    * load the actual content. Can differ per mode. */
   runloop_set_current_core_type(CORE_TYPE_PLAIN, true);

   /* Loads content into currently selected core.  A load that falls
    * back to the dummy core did not start this one: the menu comes
    * back instead of the history entry and the Quick Menu. */
   if (!(ret = content_load(content_info, p_content,
           CONTENT_LOAD_AFTER_HISTORY
         | CONTENT_LOAD_AFTER_HISTORY_MENU
         | CONTENT_LOAD_AFTER_QUICK_MENU
         | CONTENT_LOAD_AFTER_MENU_ON_FAIL
         | CONTENT_LOAD_AFTER_DUMMY_IS_FAIL, true)))
   {
#ifdef HAVE_MENU
      retroarch_menu_running();
#endif
   }

   return ret;
}

bool task_push_load_new_core(
      const char *core_path,
      const char *fullpath,
      content_ctx_info_t *content_info,
      enum rarch_core_type type,
      retro_task_callback_t cb,
      void *user_data)
{
   bool ret;
#if defined(HAVE_MENU) && defined(HAVE_CORE_LOAD_CHECK)
   bool saved;
#endif

   if (task_content_session_load_pending())
      return false;

#if defined(HAVE_MENU) && defined(HAVE_CORE_LOAD_CHECK)
   saved = !task_content_load_pending();
   if (saved)
      content_load_prev_save();
#endif

   /* Set core path */
   path_set(RARCH_PATH_CORE, core_path);

   /* Remember core path for reloading */
   if (!string_is_equal(core_path, path_get(RARCH_PATH_CORE_LAST)))
      path_set(RARCH_PATH_CORE_LAST, core_path);

   /* Load core */
   ret = command_event(CMD_EVENT_LOAD_CORE, NULL);

#ifndef HAVE_DYNAMIC
   /* Fork core? */
   if (!frontend_driver_set_fork(FRONTEND_FORK_CORE))
      return false;
#endif

   /* Preliminary stuff that has to be done before we
    * load the actual content. Can differ per mode. */
   runloop_set_current_core_type(type, true);

#if defined(HAVE_MENU) && defined(HAVE_CORE_LOAD_CHECK)
   /* Refused: the caller may park it, for a Cancel to put this back */
   if (saved && !core_load_check_refused(core_path))
      content_load_prev.valid = false;
#endif

   return ret;
}

#ifdef HAVE_MENU
bool task_push_load_contentless_core_from_menu(
      const char *core_path)
{
#if defined(HAVE_DYNAMIC)
   content_ctx_info_t content_info       = {0};
#endif
   content_state_t *p_content            = content_state_get_ptr();
   bool ret                              = true;
   bool flush_menu                       = true;
   const char *menu_label                = NULL;

   if (!core_path || !*core_path || content_load_refused())
      return false;

   content_load_prev_save();

   /* Set core path */
   path_set(RARCH_PATH_CORE, core_path);

   /* Clear content path */
   path_clear(RARCH_PATH_CONTENT);

#if defined(HAVE_DYNAMIC)
   content_info.environ_get              = menu_content_environment_get;

   /* Load core */
   command_event(CMD_EVENT_LOAD_CORE, NULL);
   runloop_set_current_core_type(CORE_TYPE_PLAIN, true);

   menu_entries_get_last_stack(NULL, &menu_label, NULL, NULL, NULL);

   if (   string_is_equal(menu_label, MENU_ENUM_LABEL_CONTENTLESS_CORES_TAB_STR)
       || string_is_equal(menu_label, MENU_ENUM_LABEL_DEFERRED_CONTENTLESS_CORES_LIST_STR))
      flush_menu = false;

   /* Loads content into currently selected core.  A load that falls
    * back to the dummy core did not start this one: the menu comes
    * back instead of the Quick Menu. */
   if (!(ret = content_load(&content_info, p_content,
           CONTENT_LOAD_AFTER_QUICK_MENU
         | (flush_menu ? 0 : CONTENT_LOAD_AFTER_QUICK_MENU_KEEP)
         | CONTENT_LOAD_AFTER_MENU_ON_FAIL
         | CONTENT_LOAD_AFTER_DUMMY_IS_FAIL, true)))
      retroarch_menu_running();
#else
   /* TODO/FIXME: Static builds do not support running
    * a core directly from the 'command line' without
    * supplying a content path, so this *will not work*.
    * In order to support this functionality, the '-L'
    * command line argument must be enabled for static
    * builds to inform the frontend that the core should
    * run automatically on launch. We will leave this
    * non-functional code here as a place-marker for
    * future devs who may wish to implement this... */
   if (!(ret = command_event_cmd_exec(p_content,
         path_get(RARCH_PATH_CONTENT),
         false, 0)))
   {
      retroarch_menu_running();
      goto end;
   }
   command_event(CMD_EVENT_QUIT, NULL);

   menu_entries_get_last_stack(NULL, &menu_label, NULL, NULL, NULL);

   if (   string_is_equal(menu_label, MENU_ENUM_LABEL_CONTENTLESS_CORES_TAB_STR)
       || string_is_equal(menu_label, MENU_ENUM_LABEL_DEFERRED_CONTENTLESS_CORES_LIST_STR))
      flush_menu = false;

   /* Push Quick Menu onto menu stack */
   menu_driver_ctl(RARCH_MENU_CTL_SET_PENDING_QUICK_MENU, &flush_menu);

end:
#endif

   return ret;
}

#if defined(HAVE_DYNAMIC) && defined(HAVE_MENU)
/* ---- deferred menu load: prefetch, then the identical remainder ---- */

static void task_content_deferred_menu_load_done(void *ud, bool all_ok);

/* Drop whatever the load did not consume. */
static void content_file_prefetch_free(content_state_t *p_content)
{
   size_t i;
   for (i = 0; i < p_content->prefetch_count; i++)
   {
      struct content_deferred_menu_load *d = p_content->prefetch[i];
      if (d)
      {
         free(d->data);
         free(d);
         p_content->prefetch[i] = NULL;
      }
   }
   p_content->prefetch_count = 0;
}


/* Fires when the prefetch task completes - on the main thread, from
 * the queue's retire - and starts the remainder of
 * task_push_load_content_with_new_core_from_menu: the load, then
 * history and the Quick Menu once it is through.  A prefetch that
 * skipped files changed nothing; the load's ordinary reads cover
 * whatever is not in the cache. */
static void task_content_deferred_menu_load_done(void *ud, bool all_ok)
{
   struct content_deferred_menu_load *d = (struct content_deferred_menu_load*)ud;
   content_state_t *p_content           = content_state_get_ptr();
   content_ctx_info_t info;
   unsigned after;
   (void)all_ok;

   p_content->flags &= ~CONTENT_ST_FLAG_DEFERRED_LOAD_PENDING;

   /* A competing load may have replaced the world this continuation
    * was parked for; the stamps say which one it belongs to.  On a
    * mismatch, discard only this continuation and its buffer and
    * leave the current content alone. */
   if (   !string_is_equal(path_get(RARCH_PATH_CONTENT), d->fullpath)
       || !string_is_equal(path_get(RARCH_PATH_CORE),    d->core_path))
   {
      RARCH_LOG("[Content] Dropping a deferred load superseded by "
            "another: \"%s\".\n", d->fullpath);
      free(d->data);
      free(d);
      return;
   }

#if defined(HAVE_GFX_WIDGETS)
   content_load_animation_showing = d->showed_animation;
#endif
   /* A synchronous load can consume and free the entry before it
    * returns. Finish reading the continuation before publishing it. */
   info  = d->info;
   after = CONTENT_LOAD_AFTER_HISTORY
         | CONTENT_LOAD_AFTER_HISTORY_MENU
         | (d->type != CORE_TYPE_DUMMY ? CONTENT_LOAD_AFTER_QUICK_MENU : 0)
         | CONTENT_LOAD_AFTER_MENU_ON_FAIL;
   if (d->data && p_content->prefetch_count < ARRAY_SIZE(p_content->prefetch))
      p_content->prefetch[p_content->prefetch_count++] = d;
   else
   {
      free(d->data);
      free(d);
   }

   if (!content_load(&info, p_content, after, true))
   {
      content_file_prefetch_free(p_content);
      retroarch_menu_running();
   }
}

#if defined(HAVE_GFX_WIDGETS)
/* Feeds the read percentage to the "Load Content" startup
 * notification.  Delivered on the thread that pumps the queue -
 * the thread that drives the frame and owns widget state. */
static void content_file_prefetch_progress(void *ud, int8_t progress)
{
   gfx_widget_set_load_content_progress(progress);
}
#endif

/* The single borrowed path is d->fullpath. Keep the buffer private
 * until done verifies that this load still owns the launch. */
static void content_file_prefetch_deposit(void *ud, const char *path,
      uint8_t *data, size_t size)
{
   struct content_deferred_menu_load *d = (struct content_deferred_menu_load*)ud;
   (void)path;
   d->data = data;
   d->size = size;
}


/* Returns true when the load was taken over by the deferred path. */
static bool task_content_defer_menu_load(content_state_t *p_content,
      runloop_state_t *runloop_st,
      const char *fullpath, enum rarch_core_type type,
      content_ctx_info_t *content_info)
{
   struct content_deferred_menu_load *d = NULL;
   const char *core_path;
   size_t path_size, core_size;

   if (type != CORE_TYPE_PLAIN)
      return false;
   if (!fullpath || !*fullpath)
      return false;                /* contentless: nothing to read */
   if (content_info->argc || content_info->argv || content_info->args)
      return false;                /* only the plain menu shape     */
   if (p_content->flags & CONTENT_ST_FLAG_DEFERRED_LOAD_PENDING)
      return false;                /* one deferral at a time        */
   /* The cache's only consumer is content_file_load_into_memory(),
    * reached only for a file the load reads into memory.  A
    * need_fullpath core is handed the path instead, so a prefetch
    * would fill an allocation nothing takes.  Mirror the load's own
    * BLCK_NEED_FULLPATH decision for the core being loaded: its
    * need_fullpath and its own per-extension overrides, as it
    * declared them when LOAD_CORE asked it.  The override list held
    * here is still the running core's. */
   {
      bool need_fullpath = runloop_st->system.info.need_fullpath;
      if (!runloop_core_probe_need_fullpath(path_get(RARCH_PATH_CORE),
               path_get_extension(fullpath), &need_fullpath))
         return false;             /* its overrides are not known   */
      if (need_fullpath)
         return false;             /* the load hands the core a path */
   }
   /* The prefetch keys on this exact path, but the load rewrites
    * some paths before reading them: a content:// SAF URI becomes a
    * VFS path, and a bare archive ("foo.zip") becomes an explicit
    * entry ("foo.zip#first").  Deferring either would prefetch under
    * a key the load never looks up - a silent miss and a wasted
    * read.  Decline them; they take the synchronous path, exactly as
    * before this feature existed.  A path already carrying its entry
    * ("foo.zip#rom") is stable and may defer. */
   if (!strncmp(fullpath, "content://", STRLEN_CONST("content://")))
      return false;
   if (       path_is_compressed_file(fullpath)
       && !path_contains_compressed_file(fullpath))
      return false;                /* bare archive: load picks entry */

   /* Keep both snapshots until the continuation checks for a
    * competing load. They always retire with the continuation. */
   core_path = path_get(RARCH_PATH_CORE);
   path_size = strlen(fullpath) + 1;
   core_size = strlen(core_path) + 1;
   if (   path_size > SIZE_MAX - sizeof(*d)
       || core_size > SIZE_MAX - sizeof(*d) - path_size)
      return false;
   if (!(d = (struct content_deferred_menu_load*)malloc(
               sizeof(*d) + path_size + core_size)))
      return false;
   d->data      = NULL;
   d->fullpath  = (char*)(d + 1);
   d->core_path = d->fullpath + path_size;
   memcpy(d->fullpath, fullpath, path_size);
   memcpy(d->core_path, core_path, core_size);
   d->showed_animation = false;
   d->type = type;
   d->info = *content_info;        /* argv-free: shallow is whole   */

#if defined(HAVE_GFX_WIDGETS)
   /* Start the launch notification here rather than after the load,
    * so it can carry the read percentage while the content streams
    * in.  Gated on the same setting as before: with the notification
    * off, nothing is shown and no progress is reported.
    *
    * Widgets persist across the driver reinit the load performs
    * (dispgfx_widget_t.persisting), so the card started here
    * survives into the loaded core. */
   {
      settings_t *settings = config_get_ptr();
      if (     settings
            && settings->bools.menu_show_load_content_animation
            && gfx_widgets_ready())
      {
         gfx_widget_set_load_content_progress(-1);
         if (gfx_widget_start_load_content_animation())
            d->showed_animation = true;
      }
   }
#endif

   /* The continuation owns this snapshot through the last deposit. */
   if (!task_push_content_prefetch_borrowed(d->fullpath,
         content_file_prefetch_deposit,
         task_content_deferred_menu_load_done,
#if defined(HAVE_GFX_WIDGETS)
         d->showed_animation ? content_file_prefetch_progress : NULL,
#else
         NULL,
#endif
         d))
   {
      free(d);
      return false;
   }
   p_content->flags |= CONTENT_ST_FLAG_DEFERRED_LOAD_PENDING;
   return true;
}
#endif

bool task_push_load_content_with_new_core_from_menu(
      const char *core_path,
      const char *fullpath,
      content_ctx_info_t *content_info,
      enum rarch_core_type type,
      retro_task_callback_t cb,
      void *user_data)
{
   content_state_t                 *p_content = content_state_get_ptr();
   bool ret                                   = true;
   runloop_state_t *runloop_st                = runloop_state_get_ptr();
#ifndef HAVE_DYNAMIC
   settings_t *settings                       = config_get_ptr();
   bool force_core_reload                     = settings->bools.always_reload_core_on_run_content;
   /* Check whether specified core is already loaded
    * > If so, we can skip loading the core and
    *   just load the content directly */
   /* Forced reload needs fork support; without it the running
    * core is all there is, so load in-process when it matches. */
   if (   (!force_core_reload || !frontend_driver_has_fork())
       && (type == CORE_TYPE_PLAIN)
       && retroarch_ctl(RARCH_CTL_IS_CORE_LOADED, (void*)core_path))
      return task_push_load_content_with_core(fullpath, content_info,
            type, cb, user_data);
#endif

   if (content_load_refused())
      return false;
   content_load_prev_save();

   runloop_st->name.label[0]               = '\0';

   path_set(RARCH_PATH_CONTENT, fullpath);
   path_set(RARCH_PATH_CORE, core_path);

#ifdef HAVE_DYNAMIC
   /* Load core */
   command_event(CMD_EVENT_LOAD_CORE, NULL);

   /* Load content */
   if (!content_info->environ_get)
      content_info->environ_get = menu_content_environment_get;

   /* Stream the content's bytes in ahead of the load, a budgeted
    * slice per task tick, so the menu keeps running instead of
    * freezing for one long read.  The deferral is taken only in the
    * exact shape this menu path produces (no argv, plain core type,
    * no deferral already in flight); anything else starts the load
    * right away, and if the prefetch cannot even be pushed, so does
    * everything.  The continuation starts the identical job. */
   if (task_content_defer_menu_load(p_content, runloop_st,
         fullpath, type, content_info))
      return true;

   /* Loads content into currently selected core. */
   if (!(ret = content_load(content_info, p_content,
           CONTENT_LOAD_AFTER_HISTORY
         | CONTENT_LOAD_AFTER_HISTORY_MENU
         | (type != CORE_TYPE_DUMMY ? CONTENT_LOAD_AFTER_QUICK_MENU : 0)
         | CONTENT_LOAD_AFTER_MENU_ON_FAIL, true)))
      retroarch_menu_running();
#else
   if (!(ret = command_event_cmd_exec(p_content,
         path_get(RARCH_PATH_CONTENT),
         false, 0)))
   {
      retroarch_menu_running();
      goto end;
   }
   command_event(CMD_EVENT_QUIT, NULL);

   /* Push Quick Menu onto menu stack */
   if (type != CORE_TYPE_DUMMY)
      menu_driver_ctl(RARCH_MENU_CTL_SET_PENDING_QUICK_MENU, NULL);

end:
#endif

   return ret;
}
#endif

static bool task_load_content_internal_session(
      content_ctx_info_t *content_info,
      bool loading_from_menu,
      bool loading_from_cli,
      bool loading_from_companion_ui,
      unsigned after,
      const char *session_core,
      char **session_roms,
      unsigned session_count,
      char **session_block,
      retro_task_callback_t cb,
      void *user_data)
{
   content_state_t *p_content              = content_state_get_ptr();
   bool ret                                = false;

   content_prepare_cache_directory(config_get_ptr());

   if (!content_info->environ_get)
      content_info->environ_get            = menu_content_environment_get;

#ifdef HAVE_PRESENCE
   {
      presence_userdata_t userdata;
      userdata.status = PRESENCE_NETPLAY_NETPLAY_STOPPED;
      command_event(CMD_EVENT_PRESENCE_UPDATE, &userdata);
      userdata.status = PRESENCE_MENU;
      command_event(CMD_EVENT_PRESENCE_UPDATE, &userdata);
   }
#endif

   /* Loads content into currently selected core.  From the command
    * line this is startup itself: no frame loop runs yet to advance
    * a staged load, so it runs in one go. */
   if (session_core)
      /* The reservation passes to the staged job on this thread. */
      content_load_validation = NULL;
   ret = content_load_session(content_info, p_content,
           CONTENT_LOAD_AFTER_HISTORY
         | CONTENT_LOAD_AFTER_HISTORY_MENU
         | (loading_from_cli          ? CONTENT_LOAD_AFTER_HISTORY_CLI : 0)
         | (loading_from_companion_ui ? CONTENT_LOAD_AFTER_HISTORY_UI  : 0)
         | after,
          !loading_from_cli, session_core, session_roms, session_count,
          session_block, cb, user_data);

   return ret;
}

static bool task_load_content_internal(
      content_ctx_info_t *content_info,
      bool loading_from_menu,
      bool loading_from_cli,
      bool loading_from_companion_ui,
      unsigned after)
{
   return task_load_content_internal_session(content_info,
         loading_from_menu, loading_from_cli, loading_from_companion_ui,
          after, NULL, NULL, 0, NULL, NULL, NULL);
}

static bool task_load_content_internal_wrap(
      content_ctx_info_t *content_info,
      enum rarch_core_type type,
      bool load_from_companion_ui)
{
   unsigned after = (type != CORE_TYPE_DUMMY ? CONTENT_LOAD_AFTER_QUICK_MENU : 0)
                  | CONTENT_LOAD_AFTER_MENU_ON_FAIL;

   /* Load content; the Quick Menu once it is through. */
   if (task_load_content_internal(content_info, true, false,
             load_from_companion_ui, after))
      return true;

#ifdef HAVE_MENU
   retroarch_menu_running();
#endif
   return false;
}

#ifdef HAVE_CORE_LOAD_CHECK
/* The Security Warning is answered from the menu only: a load from
 * outside would take its place and drop the core it asks about */
bool task_content_warning_waits(const char *path)
{
   const char *msg;
   if (!core_warning_pending(NULL, NULL))
      return false;
   RARCH_WARN("[Core] Not loading \"%s\": answer the Security Warning first.\n",
         path);
   msg = msg_hash_to_str(MSG_CORE_WARNING_ANSWER_FIRST);
   runloop_msg_queue_push(msg, strlen(msg), 2, 360, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
   return true;
}
#endif

bool task_push_load_content_with_new_core_from_companion_ui(
      const char *core_path,
      const char *fullpath,
      const char *label,
      const char *db_name,
      const char *crc32,
      content_ctx_info_t *content_info,
      retro_task_callback_t cb,
      void *user_data)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   content_state_t  *p_content = content_state_get_ptr();

#ifdef HAVE_CORE_LOAD_CHECK
   if (task_content_warning_waits(core_path))
      return false;
#endif
   if (content_load_refused())
      return false;
#ifdef HAVE_MENU
   content_load_prev_save();
#endif
   p_content->companion_ui_db_name[0] = '\0';
   p_content->companion_ui_crc32[0]   = '\0';

   path_set(RARCH_PATH_CONTENT, fullpath);
   path_set(RARCH_PATH_CORE,    core_path);

   if (db_name && *db_name)
      strlcpy(p_content->companion_ui_db_name,
            db_name, sizeof(p_content->companion_ui_db_name));

   if (crc32 && *crc32)
      strlcpy(p_content->companion_ui_crc32,
            crc32, sizeof(p_content->companion_ui_crc32));

#ifdef HAVE_DYNAMIC
   command_event(CMD_EVENT_LOAD_CORE, NULL);
#endif

   retroarch_ctl(RARCH_CTL_UNSET_LAUNCHED_FROM_CLI, NULL);

   if (label)
      strlcpy(runloop_st->name.label, label, sizeof(runloop_st->name.label));
   else
      runloop_st->name.label[0] = '\0';

   return task_load_content_internal_wrap(content_info, CORE_TYPE_PLAIN, true);
}

bool task_push_load_content_from_cli(
      const char *core_path,
      const char *fullpath,
      content_ctx_info_t *content_info,
      enum rarch_core_type type,
      retro_task_callback_t cb,
      void *user_data)
{
   return task_load_content_internal(content_info, true, true, false, 0);
}

bool task_push_start_builtin_core(
      content_ctx_info_t *content_info,
      enum rarch_core_type type,
      retro_task_callback_t cb,
      void *user_data)
{
   if (content_load_refused())
      return false;

   /* Over the type a Load Core latched, whatever became of that core */
   runloop_state_get_ptr()->flags &= ~RUNLOOP_FLAG_HAS_SET_CORE;

   /* Clear content path */
   path_clear(RARCH_PATH_CONTENT);

   /* Preliminary stuff that has to be done before we
    * load the actual content. Can differ per mode. */
   runloop_set_current_core_type(type, true);

   return task_load_content_internal_wrap(content_info, type, false);
}


#ifdef HAVE_IMAGEVIEWER
struct clipboard_image *task_content_pending_image(void)
{
   return content_load_job.image.pixels ? &content_load_job.image : NULL;
}

bool task_push_clipboard_image(struct clipboard_image *image)
{
   content_ctx_info_t info = {0};
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   if (!image->pixels || content_load_refused())
      return false;
   info.environ_get = menu_content_environment_get;
   /* The queued stage runs on the main thread after this call returns.
    * With no filesystem content there is no history entry to record. */
   if (!content_load_session(&info, content_state_get_ptr(),
            CONTENT_LOAD_AFTER_MENU_ON_FAIL | CONTENT_LOAD_AFTER_FIRMWARE_ASKED, true, NULL, NULL, 0,
            NULL, NULL, NULL))
      return false;
#ifdef HAVE_MENU
   content_load_prev_save();
#endif
   path_clear(RARCH_PATH_CONTENT);
   runloop_st->flags &= ~RUNLOOP_FLAG_HAS_SET_CORE;
   runloop_set_current_core_type(CORE_TYPE_IMAGEVIEWER, true);
   content_load_job.image = *image;
   image->pixels = NULL;
   return true;
}
#endif

bool task_push_load_content_with_core(
      const char *fullpath,
      content_ctx_info_t *content_info,
      enum rarch_core_type type,
      retro_task_callback_t cb,
      void *user_data)
{
   if (content_load_refused())
      return false;
#ifdef HAVE_MENU
   content_load_prev_save();
#endif
   path_set(RARCH_PATH_CONTENT, fullpath);
   return task_load_content_internal_wrap(content_info, type, false);
}

bool task_push_load_content_with_current_core_from_companion_ui(
      const char *fullpath,
      content_ctx_info_t *content_info,
      enum rarch_core_type type,
      retro_task_callback_t cb,
      void *user_data)
{
   content_state_t  *p_content = content_state_get_ptr();

#ifdef HAVE_CORE_LOAD_CHECK
   if (task_content_warning_waits(
            fullpath ? fullpath : path_get(RARCH_PATH_CORE)))
      return false;
#endif
   if (content_load_refused())
      return false;
#ifdef HAVE_MENU
   content_load_prev_save();
#endif
   /* TODO/FIXME: Enable setting of these values
    * via function arguments */
   p_content->companion_ui_db_name[0] = '\0';
   p_content->companion_ui_crc32[0]   = '\0';

   /* Load content
    * > TODO/FIXME: Set loading_from_companion_ui 'false' for
    *   now, until someone can implement the required higher
    *   level functionality in 'win32_common.c' and 'ui_cocoa.m' */
   path_set(RARCH_PATH_CONTENT, fullpath);
   return task_load_content_internal_wrap(content_info, type, false);
}


bool task_push_load_subsystem_with_core(
      const char *fullpath,
      const char *label,
      content_ctx_info_t *content_info,
      enum rarch_core_type type,
      retro_task_callback_t cb,
      void *user_data)
{
   content_state_t  *p_content = content_state_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();

   if (content_load_refused())
      return false;
#ifdef HAVE_MENU
   content_load_prev_save();
#endif
   /* The content label is global state that survives until
    * the next content load overwrites it, and it is what
    * task_push_to_history_list() writes into the history
    * playlist entry. Every other load path either sets it
    * or clears it; this one did neither, so a subsystem
    * launch inherited - and recorded - the label belonging
    * to whatever content was loaded before it. */
   if (label && *label)
      strlcpy(runloop_st->name.label, label,
            sizeof(runloop_st->name.label));
   else
      runloop_st->name.label[0] = '\0';

   p_content->flags |= CONTENT_ST_FLAG_PENDING_SUBSYSTEM_INIT;
   return task_load_content_internal_wrap(content_info, type, false);
}

static void content_session_validation_cleanup(retro_task_t *task)
{
   struct content_session_validation *load =
      (struct content_session_validation*)task->state;
   free(load->core_path);
}

bool task_content_explicit_core_exists(const char *path)
{
   int flags;
#if TARGET_OS_IPHONE || TARGET_OS_OSX
   if (string_ends_with(path, ".framework"))
   {
      char binary[PATH_MAX_LENGTH];
      size_t len = fill_pathname_join(binary, path, path_basename(path), sizeof(binary));
      if (len >= sizeof(binary))
         return false;
      /* Match the executable name the dylib loader uses inside the bundle. */
      binary[len - STRLEN_CONST(".framework")] = '\0';
      flags = path_stat(binary);
   }
   else
#endif
      flags = path_stat(path);
   return (flags & (RETRO_VFS_STAT_IS_VALID | RETRO_VFS_STAT_IS_DIRECTORY
                  | RETRO_VFS_STAT_IS_CHARACTER_SPECIAL)) == RETRO_VFS_STAT_IS_VALID;
}

static void content_session_validation_handler(retro_task_t *task)
{
   struct content_session_validation *load =
      (struct content_session_validation*)task->state;
   nbio_budget_t budget;
   bool invalid = false;
   if (!(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
   {
      task_nbio_slice_open(&budget);
      while (  load->checked <= load->count
            && !(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
            && task_nbio_slice_within_budget(&budget, 0, 0))
      {
         if (load->checked == load->count)
         {
            const char *path = load->core_path;
            /* Unqualified library names may be resolved by the platform loader. */
            load->core_missing = (find_last_slash(path)
#ifdef _WIN32
                  || path[1] == ':'
#endif
#if TARGET_OS_IPHONE || TARGET_OS_OSX
                  || string_ends_with(path, ".framework")
#endif
                  ) && !task_content_explicit_core_exists(path);
            if (!load->core_missing)
               load->checked++;
            break;
         }
         else
         {
            const char *rom = load->roms[load->checked];
            if (path_contains_compressed_file(rom))
               invalid = !playlist_content_path_is_valid(rom);
            else
            {
               int stat_flags = path_stat(rom);
               invalid = !(stat_flags & RETRO_VFS_STAT_IS_VALID)
                      || (stat_flags & RETRO_VFS_STAT_IS_DIRECTORY);
            }
         }
         if (invalid)
            break;
         load->checked++;
      }
      task_nbio_slice_close(&budget);
   }
   if (     invalid
         || load->core_missing
         || load->checked > load->count
         || (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void content_session_validation_done(retro_task_t *task,
      void *task_data, void *user_data, const char *err)
{
   struct content_session_validation *load =
      (struct content_session_validation*)task->state;
   enum msg_hash_enums refusal = MSG_UNKNOWN;
   bool reserved = content_load_validation == task;
   (void)task_data;
   (void)user_data;

   if (     reserved && !err
         && !(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
#ifdef HAVE_MENU
         /* The queue can retire this task ahead of the pending close. */
         && !(menu_state_get_ptr()->flags & MENU_ST_FLAG_PENDING_CLOSE_CONTENT)
#endif
      )
   {
      refusal = load->core_missing ? MSG_FAILED_TO_OPEN_LIBRETRO_CORE
                                  : MSG_SESSION_INVALID_CONTENT;
      if (load->checked > load->count)
         refusal = content_load_session_refusal(load->core_path,
               (const char *const*)load->roms, load->count);
      if (refusal == MSG_UNKNOWN)
      {
         if (task_load_content_internal_session(&load->info,
                  true, false, false, CONTENT_LOAD_AFTER_QUICK_MENU
                  | CONTENT_LOAD_AFTER_MENU_ON_FAIL
                  | CONTENT_LOAD_AFTER_DUMMY_IS_FAIL,
                  load->core_path, load->roms, load->count,
                  &load->core_path, load->cb, load->user_data))
            return;
         refusal = MSG_FAILED_TO_LOAD_CONTENT;
      }
   }
   if (reserved)
   {
      content_load_validation = NULL;
      content_load_release_session();
   }
   if (refusal != MSG_UNKNOWN)
      err = content_load_session_error(refusal);
   if (load->cb)
      load->cb(NULL, NULL, load->user_data, err ? err : "cancelled");
}

bool task_push_load_session_with_core(
      const char *core_path,
      const char *const *roms,
      unsigned count,
      content_ctx_info_t *content_info,
      retro_task_callback_t cb,
      void *user_data)
{
   struct content_session_validation *load;
   retro_task_t *task;
   enum msg_hash_enums refusal;

   if (!content_load_try_session())
      return false;
   if (     content_load_in_flight()
#ifdef HAVE_CORE_LOAD_CHECK
          || content_load_session_park
#endif
          || (content_state_get_ptr()->flags
                & CONTENT_ST_FLAG_DEFERRED_LOAD_PENDING))
      goto release;

   refusal = content_load_session_refusal(core_path, roms, count);
   if (refusal != MSG_UNKNOWN)
   {
      content_load_session_error(refusal);
      goto release;
   }

   if (!(task = task_init_with_state(sizeof(*load))))
      goto release;
   load = (struct content_session_validation*)task->state;
   memset(load, 0, sizeof(*load));
   load->count = count;
   load->cb = cb;
   load->user_data = user_data;
   if (content_info)
      load->info.environ_get = content_info->environ_get;
   load->core_path = content_session_pack(load->roms, roms, count, core_path);
   if (!load->core_path)
      goto error;

   task->handler  = content_session_validation_handler;
   task->callback = content_session_validation_done;
   task->cleanup  = content_session_validation_cleanup;
   task->flags   |= RETRO_TASK_FLG_MUTE;
   content_load_validation = task;
   if (task_queue_push(task))
      return true;
   content_load_validation = NULL;

error:
   content_session_validation_cleanup(task);
   free(task);
release:
   content_load_release_session();
   return false;
}

uint8_t content_get_flags(void)
{
   content_state_t  *p_content = content_state_get_ptr();
   return p_content->flags;
}

/* Appending a path must keep paths already lent to a caller valid. */
struct subsystem_content_path_block
{
   struct subsystem_content_path_block *previous;
   size_t used;
   size_t capacity;
};

/* Clear the pending subsystem content paths. */
void content_clear_subsystem(void)
{
   content_state_t *p_content = content_state_get_ptr();
   struct subsystem_content_path_block *block = p_content->pending_path_block;
   unsigned i;

   p_content->pending_subsystem_rom_id  = 0;
   p_content->flags                    &= ~CONTENT_ST_FLAG_PENDING_SUBSYSTEM_INIT;
   for (i = 0; i < RARCH_MAX_SUBSYSTEM_ROMS; i++)
      p_content->pending_subsystem_content_paths[i] = NULL;
   p_content->pending_path_block = NULL;
   while (block)
   {
      struct subsystem_content_path_block *previous = block->previous;
      free(block);
      block = previous;
   }
#ifdef HAVE_CORE_LOAD_CHECK
   if (content_pending_subsystem_park)
   {
      content_load_parked_release(content_pending_subsystem_park);
      content_pending_subsystem_park = NULL;
   }
#endif
}

/* Set the current subsystem*/
void content_set_subsystem(unsigned idx)
{
   const struct retro_subsystem_info *subsystem = NULL;
   runloop_state_t                  *runloop_st = runloop_state_get_ptr();
   content_state_t  *p_content                  = content_state_get_ptr();
   rarch_system_info_t                *sys_info = &runloop_st->system;

   /* Core fully loaded, use the subsystem data */
   if (sys_info->subsystem.data)
      subsystem                                 = sys_info->subsystem.data + idx;
   /* Core not loaded completely, use the data we peeked on load core */
   else
      subsystem                                 = runloop_st->subsystem_data + idx;

   p_content->pending_subsystem_id              = idx;

   if (      subsystem
         && (runloop_st->subsystem_current_count > 0))
   {
      strlcpy(p_content->pending_subsystem_ident,
         subsystem->ident, sizeof(p_content->pending_subsystem_ident));

      p_content->pending_subsystem_rom_num = subsystem->num_roms;
   }

   RARCH_LOG("[Subsystem] Setting current subsystem to: %d(%s) Content amount: %d.\n",
      p_content->pending_subsystem_id,
      p_content->pending_subsystem_ident,
      p_content->pending_subsystem_rom_num);
}

/* Sets the subsystem by name */
bool content_set_subsystem_by_name(const char* subsystem_name)
{
   unsigned i;
   runloop_state_t         *runloop_st = runloop_state_get_ptr();
   rarch_system_info_t       *sys_info = &runloop_st->system;
   /* Core not loaded completely, use the data we peeked on load core */
   const struct retro_subsystem_info
      *subsystem                       = runloop_st->subsystem_data;

   /* Core fully loaded, use the subsystem data */
   if (sys_info->subsystem.data)
      subsystem                        = sys_info->subsystem.data;

   for (i = 0; i < runloop_st->subsystem_current_count; i++, subsystem++)
   {
      if (string_is_equal(subsystem_name, subsystem->ident))
      {
         content_set_subsystem(i);
         return true;
      }
   }

   return false;
}

size_t content_get_subsystem_friendly_name(const char* subsystem_name, char *s, size_t len)
{
   size_t i;
   runloop_state_t *runloop_st                  = runloop_state_get_ptr();
   rarch_system_info_t                *sys_info = &runloop_st->system;
   /* Core not loaded completely, use the data we peeked on load core */
   const struct retro_subsystem_info *subsystem = runloop_st->subsystem_data;
   /* Core fully loaded, use the subsystem data */
   if (sys_info->subsystem.data)
      subsystem = sys_info->subsystem.data;
   for (i = 0; i < runloop_st->subsystem_current_count; i++, subsystem++)
   {
      if (string_is_equal(subsystem_name, subsystem->ident))
         return strlcpy(s, subsystem->desc, len);
   }
   return 0;
}

static const char *content_store_subsystem_path(content_state_t *p_content,
      unsigned index, const char *path)
{
   struct subsystem_content_path_block *block = p_content->pending_path_block;
   size_t len;
   char *dest;

   if (!*path)
      return "";
   len = strlen(path);
   if (len >= PATH_MAX_LENGTH)
      len = PATH_MAX_LENGTH - 1;
   if (!block || block->capacity - block->used < len + 1)
   {
      /* Reserve for the expected slots at the current path length. */
      unsigned slots = 1;
      size_t capacity;
      if (p_content->pending_subsystem_rom_num > (int)index)
      {
         unsigned total = (unsigned)p_content->pending_subsystem_rom_num;
         slots = (total > RARCH_MAX_SUBSYSTEM_ROMS
               ? RARCH_MAX_SUBSYSTEM_ROMS : total) - index;
      }
      capacity = slots * (len + 1);
      block = (struct subsystem_content_path_block*)malloc(sizeof(*block) + capacity);
      if (!block)
      {
         RARCH_ERR("[Subsystem] Failed to allocate pending subsystem content paths.\n");
         return NULL;
      }
      block->previous = p_content->pending_path_block;
      block->used = 0;
      block->capacity = capacity;
      p_content->pending_path_block = block;
   }
   dest = (char*)(block + 1) + block->used;
   block->used += len + 1;
   memcpy(dest, path, len);
   dest[len] = '\0';
   return dest;
}

/* Append a pending subsystem content path. */
void content_add_subsystem(const char* path)
{
   content_state_t *p_content = content_state_get_ptr();
   unsigned index = p_content->pending_subsystem_rom_id;

   if (index >= RARCH_MAX_SUBSYSTEM_ROMS)
   {
      RARCH_ERR("[Subsystem] Cannot add content - maximum subsystem content count reached.\n");
      return;
   }
   if (!(path = content_store_subsystem_path(p_content, index, path)))
      return;
   p_content->pending_subsystem_content_paths[index] = path;
   RARCH_LOG("[Subsystem] Subsystem id: %d Subsystem ident:"
         " %s Content ID: %d, Content Path: \"%s\".\n",
         p_content->pending_subsystem_id,
         p_content->pending_subsystem_ident,
         index, path);
   p_content->pending_subsystem_rom_id++;
}

void content_set_does_not_need_content(void)
{
   content_state_t *p_content = content_state_get_ptr();
   p_content->flags |= CONTENT_ST_FLAG_CORE_DOES_NOT_NEED_CONTENT;
}

void content_unset_does_not_need_content(void)
{
   content_state_t *p_content = content_state_get_ptr();
   p_content->flags &= ~CONTENT_ST_FLAG_CORE_DOES_NOT_NEED_CONTENT;
}




const char *content_get_subsystem_rom(unsigned index)
{
   content_state_t *p_content = content_state_get_ptr();
   return p_content->pending_subsystem_content_paths[index];
}

bool content_is_inited(void)
{
   content_state_t *p_content = content_state_get_ptr();
   return ((p_content->flags & CONTENT_ST_FLAG_IS_INITED) > 0);
}

void content_session_cheevos_load(void)
{
#ifdef HAVE_CHEEVOS
   content_state_t *p_content = content_state_get_ptr();
   if (!(p_content->flags & CONTENT_ST_FLAG_SESSION_CHEEVOS_PENDING))
      return;
   p_content->flags &= ~CONTENT_ST_FLAG_SESSION_CHEEVOS_PENDING;
   if (p_content->content_list && p_content->content_list->game_info)
      rcheevos_load(p_content->content_list->game_info);
   else
      rcheevos_pause_hardcore();
#endif
}

void content_session_cheevos_clear(void)
{
   content_state_t *p_content = content_state_get_ptr();
   p_content->flags &= ~CONTENT_ST_FLAG_SESSION_CHEEVOS_PENDING;
}

void content_deinit(void)
{
   content_state_t *p_content = content_state_get_ptr();

   content_file_override_free(p_content);
#ifdef HAVE_RUNAHEAD
   runloop_state_get_ptr()->secondary_game_info = NULL;
#endif
   content_file_list_free(p_content->content_list);

   p_content->content_list = NULL;
   p_content->flags       &= ~(CONTENT_ST_FLAG_CORE_DOES_NOT_NEED_CONTENT
                             | CONTENT_ST_FLAG_IS_INITED
                             | CONTENT_ST_FLAG_SESSION_CHEEVOS_PENDING);
}

/* Set environment variables before a subsystem load */
void content_set_subsystem_info(void)
{
   content_state_t *p_content = content_state_get_ptr();
   if (!(p_content->flags & CONTENT_ST_FLAG_PENDING_SUBSYSTEM_INIT))
      return;

   path_set(RARCH_PATH_SUBSYSTEM, p_content->pending_subsystem_ident);
   runloop_path_set_special(p_content->pending_subsystem_content_paths,
         p_content->pending_subsystem_rom_num);
}

/* A load that failed as its file is not there says so, and which one: the
 * core could only say that it failed */
static void content_file_tell_missing(const struct content_load_paths *content,
      enum msg_hash_enums *error_enum, char **err_string)
{
   size_t i;
   for (i = 0; i < content->size; i++)
   {
      const char *why;
      const char *path = content->elems[i].path;
      size_t _len;
      char *msg;
      if (     !path || !*path || strstr(path, "://")
            || playlist_content_path_is_valid(path))
         continue;
      why  = msg_hash_to_str(MSG_NOT_FOUND_OR_DRIVE_AWAY);
      _len = strlen(why) + strlen(path) + 4;
      if (!(msg = (char*)malloc(_len)))
         return;
      snprintf(msg, _len, "%s \"%s\"", why, path);
      free(*err_string);
      *err_string = msg;
      *error_enum = MSG_UNKNOWN;
      return;
   }
}

/* Initializes and loads a content file for the currently
 * selected libretro core. */
bool content_init(void)
{
   struct content_load_paths content;
   content_information_ctx_t content_ctx;
   enum msg_hash_enums error_enum     = MSG_UNKNOWN;
   content_state_t *p_content         = content_state_get_ptr();
   bool ret                           = true;
   char *err_string                   = NULL;
   runloop_state_t *runloop_st        = runloop_state_get_ptr();
   settings_t *settings               = config_get_ptr();

#ifdef HAVE_RUNAHEAD
   runloop_state_get_ptr()->secondary_game_info = NULL;
#endif
   content_file_list_free(p_content->content_list);
   p_content->content_list            = NULL;
   p_content->flags                  &= ~CONTENT_ST_FLAG_SESSION_CHEEVOS_PENDING;

   content_information_ctx_init(&content_ctx, settings, runloop_st);

   p_content->flags |= CONTENT_ST_FLAG_IS_INITED;

#ifdef HAVE_IMAGEVIEWER
   if (runloop_st->current_core_type == CORE_TYPE_IMAGEVIEWER && task_content_pending_image())
   {
      ret = core_load_game(NULL);
      if (!ret)
      {
         error_enum = MSG_FAILED_TO_LOAD_CONTENT;
         content_deinit();
      }
   }
   else
#endif
   {
      struct content_load_path local[4] = {{0}};
      size_t i;
      content.elems = local;
      content.size  = 0;
      content.cap   = sizeof(local) / sizeof(local[0]);
      if (!content_file_init(&content_ctx, p_content,
            &content, &error_enum, &err_string))
      {
         content_file_tell_missing(&content, &error_enum, &err_string);
         content_deinit();
         ret = false;
      }
      /* Archive and SAF resolution may replace individual paths. */
      for (i = 0; i < content.size; i++)
         free(content.elems[i].replacement);
      if (content.elems != local)
         free(content.elems);
   }

   if (error_enum != MSG_UNKNOWN)
   {
      switch (error_enum)
      {
         case MSG_ERROR_LIBRETRO_CORE_REQUIRES_SPECIAL_CONTENT:
         case MSG_ERROR_LIBRETRO_CORE_REQUIRES_VFS:
         case MSG_FAILED_TO_LOAD_CONTENT:
         case MSG_ERROR_LIBRETRO_CORE_REQUIRES_CONTENT:
            {
               const char *_msg = msg_hash_to_str(error_enum);
               RARCH_ERR("[Content] %s\n", _msg);
               runloop_msg_queue_push(_msg, strlen(_msg), 2, ret ? 1 : 180, false, NULL,
                     MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
            }
            break;
         case MSG_UNKNOWN:
         default:
            break;
      }
   }

   if (err_string)
   {
      /* Trim ending newline */
      size_t err_len = strlen(err_string);

      if (err_string[err_len - 1] == '\n')
         err_string[err_len - 1] = '\0';

      if (ret)
         RARCH_LOG("[Content] %s\n", err_string);
      else
         RARCH_ERR("[Content] %s\n", err_string);

      /* Do not flush the message queue here
       * > This allows any core-generated error messages
       *   to propagate through to the frontend */
      runloop_msg_queue_push(err_string, strlen(err_string), 2, ret ? 1 : 180, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
      free(err_string);
   }

   return ret;
}
