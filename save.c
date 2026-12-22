/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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
#include <stdint.h>
#include <stdlib.h>
#include <sys/types.h>
#include <string.h>
#include <time.h>

#include "savefile_list.h"
#include "autosave.h"
#include <streams/interface_stream.h>
#include <streams/file_stream.h>
#include <streams/rzip_stream.h>
#include <rthreads/rthreads.h>
#ifdef HAVE_THREADS
#include <rthreads/retro_eventcount.h>
#endif
#include <retro_atomic.h>
#include <file/file_path.h>
#include <string/stdstring.h>
#include <time/rtime.h>

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "content.h"
#include "core.h"
#include "core_info.h"
#include "core_instance.h"
#include "file_path_special.h"
#include "msg_hash.h"
#include "runloop.h"
#include "verbosity.h"
#ifdef HAVE_CHEATS
#include "cheat_manager.h"
#include <compat/strl.h>
#endif

struct ram_type
{
   const char *path;
   int type;
};

static struct savefile_list *task_save_files = NULL;

#ifdef HAVE_THREADS
typedef struct autosave autosave_t;

/* Autosave support. */
struct autosave_st
{
   autosave_t **list;
   unsigned num;
   unsigned depth;
};

struct autosave
{
   void *buffer;
   void *snapshot;
   const void *retro_buffer;
   char *path;
   sthread_t *thread;
   size_t bufsize;
   /* What the worker sleeps on: the copy it asked for, the end of its
    * interval, or quit. */
   retro_eventcount_t ec;
   unsigned interval;
   /* Only the main thread reads live SRAM. The worker requests a copy
    * and waits until autosave_check() has made it and cleared this. */
   retro_atomic_int_t snapshot_requested;
   retro_atomic_int_t quit;
   bool compress;
   bool ec_inited;
};

static struct autosave_st autosave_state;
#endif

/* A console's saves: console 0's are the statics */
struct save_console
{
   struct savefile_list **files;
#ifdef HAVE_THREADS
   struct autosave_st *autosave;
#endif
};

/* Consoles 1+: the record and what it points at */
struct save_console_own
{
   struct save_console save;
   struct savefile_list *files;
#ifdef HAVE_THREADS
   struct autosave_st autosave;
#endif
};

static struct save_console save_console_main = {
   &task_save_files
#ifdef HAVE_THREADS
   , &autosave_state
#endif
};

/* Records of consoles 1+: none outside a session */
static unsigned save_console_records;

/* The loops' end: console 0 alone outside a session */
static unsigned save_console_end(void)
{
   return save_console_records ? RUNLOOP_CONSOLES : 1;
}

/* NULL for a console that is not up */
static struct save_console *save_console_get(unsigned console)
{
   if (!console)
      return &save_console_main;
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   if (console < RUNLOOP_CONSOLES)
      return runloop_state_get_ptr()->consoles[console].save;
#endif
   return NULL;
}

static struct savefile_list **save_console_files(unsigned console)
{
   struct save_console *save = save_console_get(console);
   return save ? save->files : NULL;
}

#ifdef HAVE_THREADS
static bool autosave_quitting(autosave_t *save)
{
   return retro_atomic_load_acquire_int(&save->quit) != 0;
}

static void autosave_thread(void *data)
{
   autosave_t *save = (autosave_t*)data;
   bool retry_write = false;

   while (!autosave_quitting(save))
   {
      /* Ask for a copy and wait until the main thread has made it. */
      retro_atomic_store_release_int(&save->snapshot_requested, 1);
      for (;;)
      {
         int key;
         if (     autosave_quitting(save)
               || !retro_atomic_load_acquire_int(&save->snapshot_requested))
            break;
         key = retro_eventcount_prepare_wait(&save->ec);
         if (     autosave_quitting(save)
               || !retro_atomic_load_acquire_int(&save->snapshot_requested))
         {
            retro_eventcount_cancel_wait(&save->ec);
            break;
         }
         retro_eventcount_commit_wait(&save->ec, key);
      }

      if (autosave_quitting(save))
         break;

      /* The snapshot remains ours until the next request. Keep the
       * last written image unchanged if opening or writing fails. */
      if (retry_write ||
            memcmp(save->buffer, save->snapshot, save->bufsize) != 0)
      {
         intfstream_t *file = NULL;
         retry_write = true;

         if (save->compress)
            file = intfstream_open_rzip_file(save->path,
                  RETRO_VFS_FILE_ACCESS_WRITE);
         else
            file = intfstream_open_file(save->path,
                  RETRO_VFS_FILE_ACCESS_WRITE, RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);

         if (file)
         {
            bool written = intfstream_write(file, save->snapshot,
                  save->bufsize) == (int64_t)save->bufsize;
            if (intfstream_flush(file) != 0)
               written = false;
            if (intfstream_close(file) != 0)
               written = false;
            free(file);
            if (written)
            {
               memcpy(save->buffer, save->snapshot, save->bufsize);
               retry_write = false;
            }
         }
      }

      /* Rest an interval. Nothing but quit notifies while no copy is
       * asked for, so a wake before it runs out is quit's. */
      if (save->interval)
      {
         int key = retro_eventcount_prepare_wait(&save->ec);
         if (autosave_quitting(save))
            retro_eventcount_cancel_wait(&save->ec);
         else
            retro_eventcount_commit_wait_timeout(&save->ec, key,
#if defined(_MSC_VER) && _MSC_VER <= 1200
                  save->interval * 1000000
#else
                  save->interval * 1000000LL
#endif
                  );
      }
   }
}

/**
 * autosave_new:
 * @path            : path to autosave file
 * @data            : pointer to buffer
 * @len             : size of @data buffer
 * @interval        : interval at which saves should be performed.
 *
 * Create and initialize autosave object.
 *
 * @return Pointer to new autosave_t object if successful, otherwise
 * NULL.
 **/
static autosave_t *autosave_new(const char *path,
      const void *data, size_t len,
      unsigned interval, bool compress)
{
   void       *buf               = NULL;
   autosave_t *handle            = (autosave_t*)malloc(sizeof(*handle));
   if (!handle)
      return NULL;

   handle->compress              = compress;
   handle->ec_inited             = false;
   retro_atomic_int_init(&handle->quit, 0);
   retro_atomic_int_init(&handle->snapshot_requested, 0);
   handle->bufsize               = len;
   handle->interval              = interval;
   handle->buffer                = NULL;
   handle->snapshot              = NULL;
   handle->thread                = NULL;

   handle->retro_buffer          = data;
   /* Own the path string rather than borrowing it. The caller's
    * path comes from the savefile list, freed by
    * path_deinit_savefile() during the deinit chain. The worker
    * thread reads handle->path via intfstream_open_*(). Owning
    * the string keeps the lifetime contract local to
    * autosave_new/autosave_free rather than depending on top-
    * level deinit ordering at every call site. */
   if (!(handle->path = strdup(path)))
   {
      free(handle);
      return NULL;
   }

   if (!(buf = malloc(len)))
   {
      free(handle->path);
      free(handle);
      return NULL;
   }

   handle->buffer                = buf;

   memcpy(handle->buffer, handle->retro_buffer, handle->bufsize);

   handle->snapshot              = malloc(len);
   if (handle->snapshot)
      handle->ec_inited          = retro_eventcount_init(&handle->ec);

   if (!handle->snapshot || !handle->ec_inited)
   {
      RARCH_ERR("[SRAM] Failed to initialize autosave synchronization primitives.\n");
      free(handle->snapshot);
      if (handle->ec_inited)
         retro_eventcount_free(&handle->ec);
      free(handle->path);
      free(handle->buffer);
      free(handle);
      return NULL;
   }

   handle->thread                = sthread_create(autosave_thread, handle);

   if (!handle->thread)
   {
      RARCH_ERR("[SRAM] Failed to create autosave thread.\n");
      free(handle->snapshot);
      retro_eventcount_free(&handle->ec);
      free(handle->path);
      free(handle->buffer);
      free(handle);
      return NULL;
   }

   return handle;
}

/**
 * autosave_free:
 * @handle          : pointer to autosave object
 *
 * Frees autosave object and all associated resources.
 **/
static void autosave_free(autosave_t *handle)
{
   retro_atomic_store_release_int(&handle->quit, 1);
   retro_eventcount_notify(&handle->ec);
   sthread_join(handle->thread);

   free(handle->snapshot);
   retro_eventcount_free(&handle->ec);

   if (handle->buffer)
      free(handle->buffer);
   handle->buffer = NULL;

   if (handle->path)
      free(handle->path);
   handle->path = NULL;

   free(handle);
}

static bool autosave_init_console(unsigned console,
      struct save_console *save,
      bool compress_files, unsigned autosave_interval)
{
   unsigned i;
   autosave_t **list          = NULL;
   struct savefile_list *files  = *save->files;
   struct autosave_st *st     = save->autosave;

   if (autosave_interval < 1 || !files)
      return false;

   if (!(list = (autosave_t**)
      calloc(files->count,
            sizeof(*st->list))))
      return false;

   st->list = list;
   st->num  = (unsigned)files->count;

   for (i = 0; i < files->count; i++)
   {
      retro_ctx_memory_info_t mem_info;
      autosave_t *auto_st = NULL;
      const char *path    = savefile_list_path(files, i);
      unsigned    type    = savefile_list_slots(files)[i].type;

      mem_info.id         = type;

      core_get_memory_console(console, &mem_info);

      if (mem_info.size == 0)
         continue;

      if (!(auto_st = autosave_new(path,
            mem_info.data,
            mem_info.size,
            autosave_interval,
            compress_files)))
      {
         RARCH_WARN("[SRAM] %s\n", msg_hash_to_str(MSG_AUTOSAVE_FAILED));
         continue;
      }

      st->list[i] = auto_st;
   }

   return true;
}

bool autosave_init(bool compress_files, unsigned autosave_interval)
{
   unsigned console;
   struct save_console *save;
   bool ret = autosave_init_console(0, &save_console_main,
         compress_files, autosave_interval);

   for (console = 1; ret && console < save_console_end(); console++)
      if ((save = save_console_get(console)))
         autosave_init_console(console, save, compress_files,
               autosave_interval);
   return ret;
}

static void autosave_deinit_console(struct autosave_st *st)
{
   unsigned i;

   for (i = 0; i < st->num; i++)
   {
      autosave_t *handle = st->list[i];
      if (handle)
         autosave_free(handle);
      st->list[i] = NULL;
   }

   free(st->list);

   st->list     = NULL;
   st->num      = 0;
}

void autosave_deinit(void)
{
   unsigned console;
   struct save_console *save;

   for (console = 0; console < save_console_end(); console++)
      if ((save = save_console_get(console)))
         autosave_deinit_console(save->autosave);
}

void autosave_lock(void)
{
   unsigned console;
   struct save_console *save;

   for (console = 0; console < save_console_end(); console++)
      if ((save = save_console_get(console)))
         save->autosave->depth++;
}

static void autosave_check_console(struct autosave_st *st)
{
   unsigned i;

   if (st->depth)
      return;

   for (i = 0; i < st->num; i++)
   {
      autosave_t *handle = st->list[i];
      if (!handle)
         continue;
      /* The worker asked and is waiting: the snapshot is ours to fill
       * until the flag clears. */
      if (!retro_atomic_load_acquire_int(&handle->snapshot_requested))
         continue;
      memcpy(handle->snapshot, handle->retro_buffer, handle->bufsize);
      retro_atomic_store_release_int(&handle->snapshot_requested, 0);
      retro_eventcount_notify(&handle->ec);
   }
}

void autosave_check(void)
{
   unsigned console;
   struct save_console *save;

   for (console = 0; console < save_console_end(); console++)
      if ((save = save_console_get(console)))
         autosave_check_console(save->autosave);
}

void autosave_unlock(void)
{
   unsigned console;
   struct save_console *save;

   for (console = 0; console < save_console_end(); console++)
      if (     (save = save_console_get(console))
            && save->autosave->depth && !--save->autosave->depth)
         autosave_check_console(save->autosave);
}

#endif

static bool content_get_memory(unsigned console,
      retro_ctx_memory_info_t *mem_info, struct ram_type *ram, unsigned slot)
{
   struct savefile_list *files = *save_console_files(console);

   ram->type     = savefile_list_slots(files)[slot].type;
   ram->path     = savefile_list_path(files, slot);
   mem_info->id  = ram->type;

   core_get_memory_console(console, mem_info);

   if (!mem_info->data || mem_info->size == 0)
      return false;

   return true;
}

/**
 * content_load_ram_file:
 * @console          : session console, 0 without a session
 * @slot             : index into its save list
 *
 * Load a RAM state from disk to memory.
 */
static bool content_load_ram_file(unsigned console, unsigned slot)
{
   int64_t rc;
   struct ram_type ram;
   retro_ctx_memory_info_t mem_info;
   void *buf        = NULL;
   bool success     = false;

   if (!content_get_memory(console, &mem_info, &ram, slot))
      return false;

   /* On first run of content, SRAM file will
    * not exist. This is a common enough occurrence
    * that we should check before attempting to
    * invoke the relevant read_file() function */
   if (    (!ram.path || !*ram.path)
       || !path_is_valid(ram.path))
      return false;

#if defined(HAVE_COMPRESSION)
   /* Always use RZIP interface when reading SRAM
    * files - this will automatically handle uncompressed
    * data */
   if (!rzipstream_read_file(ram.path, &buf, &rc))
#else
   if (!filestream_read_file(ram.path, &buf, &rc))
#endif
      return false;

   if (rc > 0)
   {
      if (rc > (ssize_t)mem_info.size)
      {
         RARCH_WARN("[SRAM] SRAM is larger than implementation expects, "
               "doing partial load (truncating %u %s %s %u).\n",
               (unsigned)rc,
               msg_hash_to_str(MSG_BYTES),
               msg_hash_to_str(MSG_TO),
               (unsigned)mem_info.size);
         rc = mem_info.size;
      }
      memcpy(mem_info.data, buf, (size_t)rc);
      success = true;
   }

   if (buf)
      free(buf);

   return success;
}

/**
 * dump_to_file_desperate:
 * @data         : pointer to data buffer.
 * @size         : size of @data.
 * @type         : type of file to be saved.
 *
 * Attempt to save valuable RAM data somewhere.
 **/
static bool dump_to_file_desperate(const void *data,
      size_t len, unsigned type)
{
   size_t _len;
   char path[PATH_MAX_LENGTH + 256 + 32];
   path[0] = '\0';
   _len    = fill_pathname_application_data(path,
            sizeof(path));

   if (_len)
   {
      time_t time_;
      struct tm tm_;

      /* rtime_localtime leaves tm_ unwritten when localtime() fails */
      memset(&tm_, 0, sizeof(tm_));
      time(&time_);
      rtime_localtime(&time_, &tm_);
      _len += strlcpy_lit(path  + _len, "/RetroArch-recovery-", sizeof(path) - _len);
      _len += snprintf(path + _len, sizeof(path) - _len, "%u-", type);
      strftime(path + _len, sizeof(path) - _len,
            "%Y-%m-%d-%H-%M-%S", &tm_);

      /* Fallback (emergency) saves are always
       * uncompressed
       * > If a regular save fails, then the host
       *   system is experiencing serious technical
       *   difficulties (most likely some kind of
       *   hardware failure)
       * > In this case, we don't want to further
       *   complicate matters by introducing zlib
       *   compression overheads */
      if (filestream_write_file(path, data, len))
      {
         RARCH_WARN("[SRAM] Succeeded in saving RAM data to \"%s\".\n", path);
         return true;
      }
   }

   return false;
}

/**
 * content_save_ram_file:
 * @console          : session console, 0 without a session
 * @slot             : index into its save list
 * @compress         : whether to use rzip compression
 *
 * Save a RAM state from memory to disk.
 * Skips the write if the on-disk content already
 * matches memory (common when autosave has been active).
 */
static bool content_save_ram_file(unsigned console, unsigned slot,
      bool compress)
{
   struct ram_type ram;
   retro_ctx_memory_info_t mem_info;

   if (!content_get_memory(console, &mem_info, &ram, slot))
      return false;

   /* Quick check: if the file already exists and matches
    * current memory contents, skip the write entirely.
    * This is the common case when autosave has been running. */
   if (   ram.path && *ram.path
       &&  path_is_valid(ram.path))
   {
      /* Compared in place rather than slurped, in both lanes.  The
       * old path allocated a second copy of the whole save file
       * purely to memcmp it and free it, and checked the size only
       * after the read had already happened - so a save that had
       * changed size, the one case where the answer is knowable for
       * free, still paid a full-size allocation and a full-file read
       * (a full decompress, in the compressed lane).  Cores with
       * megabytes of save RAM paid that on every save, against a
       * memory budget that on the handheld targets is the scarce
       * resource.
       *
       * Size first, then compare without owning a copy, stopping at
       * the first differing byte - which is the case that goes on to
       * write. */
#if defined(HAVE_COMPRESSION)
      if (rzipstream_matches_buf(ram.path, mem_info.data,
               mem_info.size))
#else
      if (filestream_matches_buf(ram.path, mem_info.data,
               mem_info.size))
#endif
      {
         RARCH_LOG("[SRAM] %s \"%s\" (unchanged, skipping write).\n",
               msg_hash_to_str(MSG_SAVED_SUCCESSFULLY_TO),
               ram.path);
         return true;
      }
   }

   RARCH_LOG("[SRAM] %s #%u %s \"%s\".\n",
         msg_hash_to_str(MSG_SAVING_RAM_TYPE),
         ram.type,
         msg_hash_to_str(MSG_TO),
         ram.path);

   /* Write via a temporary file, so a crash or power loss mid-save
    * leaves the previous save intact instead of a truncated one. */
#if defined(HAVE_COMPRESSION)
   if (compress)
   {
      char tmp_path[PATH_MAX_LENGTH];
      if (     !filestream_atomic_temp_name(tmp_path, sizeof(tmp_path), ram.path)
            || !content_finish_tmp(ram.path, rzipstream_write_file(
                  tmp_path, mem_info.data, mem_info.size)))
         goto fail;
   }
   else
#endif
   {
      if (!filestream_write_file_atomic(
            ram.path, mem_info.data, mem_info.size))
         goto fail;
   }

   RARCH_LOG("[SRAM] %s \"%s\".\n",
         msg_hash_to_str(MSG_SAVED_SUCCESSFULLY_TO),
         ram.path);

   return true;

fail:
   RARCH_ERR("[SRAM] %s.\n",
         msg_hash_to_str(MSG_FAILED_TO_SAVE_SRAM));
   RARCH_WARN("[SRAM] Attempting to recover...\n");

   /* In case the file could not be written to,
    * the fallback function 'dump_to_file_desperate'
    * will be called. */
   if (!dump_to_file_desperate(
            mem_info.data, mem_info.size, ram.type))
      RARCH_WARN("[SRAM] Failed. Cannot recover save file.\n");
   return false;
}

bool event_save_files(bool is_sram_used, bool compress_files,
      const char *path_cheat_database, const char *path_cheat_user)
{
   unsigned i;
   unsigned console;
   struct savefile_list **files;
   bool ret = true;
#ifdef HAVE_CHEATS
   cheat_manager_save_game_specific_cheats(path_cheat_database,
         path_cheat_user);
#endif
   if (!task_save_files || !is_sram_used)
      return false;
   for (console = 0; console < save_console_end(); console++)
      if ((files = save_console_files(console)) && *files)
         for (i = 0; i < (*files)->count; i++)
            if (!content_save_ram_file(console, i, compress_files))
               ret = false;
   return ret;
}

bool event_load_save_files_console(unsigned console,
      bool is_sram_load_disabled)
{
   unsigned i;
   bool ret                   = false;
   struct savefile_list **files = save_console_files(console);

   if (!files || !*files || is_sram_load_disabled)
      return false;

   for (i = 0; i < (*files)->count; i++)
      ret |= content_load_ram_file(console, i);

   return ret;
}

bool event_load_save_files(bool is_sram_load_disabled)
{
   unsigned console;
   bool ret = false;

   if (!task_save_files || is_sram_load_disabled)
      return false;

   /* Report a successful load operation if
    * any type of RAM file is found and
    * processed correctly */
   for (console = 0; console < save_console_end(); console++)
      ret |= event_load_save_files_console(console, false);

   return ret;
}

/**
 * content_savefile_is_live:
 * @path             : absolute path to a file on disk
 *
 * Answers whether a loaded core owns @path. Ownership runs from the
 * point the save file list is built for the content up to the point
 * the deinit chain has written save RAM back out and torn the list
 * down again, and it is the window in which core memory rather than
 * the file on disk holds the authoritative copy.
 *
 * Anything that would replace or remove such a file needs to ask:
 * whatever it puts on disk is overwritten from core memory when the
 * content closes.
 *
 * The comparison ignores case on every platform. A false positive
 * costs nothing beyond leaving a file alone for one more round, while
 * a false negative is the data loss this exists to prevent.
 *
 * Returns: true if a loaded core owns @path.
 **/
bool content_savefile_is_live(const char *path)
{
   size_t i;
   unsigned console;
   struct savefile_list **files;

   if (!task_save_files || string_is_empty(path))
      return false;

   for (console = 0; console < save_console_end(); console++)
      if ((files = save_console_files(console)) && *files)
         for (i = 0; i < (*files)->count; i++)
            if (string_is_equal_noncase(savefile_list_path(*files, i), path))
               return true;

   return false;
}

void path_init_savefile_rtc(const char *savefile_path)
{
   path_init_savefile_rtc_console(0, savefile_path);
}

void path_deinit_savefile(void)
{
   path_deinit_savefile_console(0);
}

void path_init_savefile_new(void)
{
   path_init_savefile_new_console(0);
}

void savefile_add(const char *path, unsigned type)
{
   if (task_save_files)
      savefile_list_append(&task_save_files, path, type);
}

struct save_console *save_console_new(void)
{
   struct save_console_own *own = (struct save_console_own*)
      calloc(1, sizeof(*own));

   if (!own)
      return NULL;
   own->save.files    = &own->files;
#ifdef HAVE_THREADS
   own->save.autosave = &own->autosave;
#endif
   save_console_records++;
   return &own->save;
}

void save_console_free(struct save_console *save)
{
   if (!save)
      return;
#ifdef HAVE_THREADS
   autosave_deinit_console(save->autosave);
#endif
   free(*save->files);
   save_console_records--;
   /* the first member of its save_console_own */
   free(save);
}

size_t savefile_count_console(unsigned console)
{
   struct savefile_list **files = save_console_files(console);
   return files && *files ? (*files)->count : 0;
}

unsigned savefile_memory_type(unsigned console, size_t index)
{
   return savefile_list_slots(*save_console_files(console))[index].type;
}

void path_init_savefile_new_console(unsigned console)
{
   struct savefile_list **files = save_console_files(console);
   if (files)
      *files = (struct savefile_list*)calloc(1, sizeof(**files));
}

void path_init_savefile_rtc_console(unsigned console,
      const char *savefile_path)
{
   struct savefile_list **files = save_console_files(console);
   size_t bytes, rtc_capacity, rtc_bytes;
   char *rtc;
   if (!files || !savefile_path)
      return;

   bytes = strlen(savefile_path) + 1;
   if (bytes > UINT32_MAX - sizeof(".rtc"))
      return;
   rtc_capacity = bytes + sizeof(".rtc") - 1;
   if (rtc_capacity > PATH_MAX_LENGTH)
      rtc_capacity = PATH_MAX_LENGTH;
   if (bytes > UINT32_MAX - rtc_capacity ||
         !savefile_list_reserve(files, 2, bytes + rtc_capacity))
      return;
   memcpy(savefile_list_push(*files, RETRO_MEMORY_SAVE_RAM, bytes),
         savefile_path, bytes);
   rtc = savefile_list_push(*files, RETRO_MEMORY_RTC, rtc_capacity);
   rtc_bytes = fill_pathname(rtc, savefile_path, ".rtc", rtc_capacity);
   if (rtc_bytes < rtc_capacity)
      (*files)->bytes -= rtc_capacity - rtc_bytes - 1;
}

void path_deinit_savefile_console(unsigned console)
{
   struct savefile_list **files = save_console_files(console);
   if (files)
   {
      free(*files);
      *files = NULL;
   }
}

