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

#include <lists/string_list.h>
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

static struct string_list *task_save_files = NULL;

/* What is known of an entry's save: its userdata points at the byte its
 * marks count to */
enum savefile_marks
{
   SAVEFILE_UNREAD = (1 << 0) /* there, but could not be read */
};
static const char savefile_marks[SAVEFILE_UNREAD << 1];

static int savefile_marked(unsigned slot)
{
   const char *mark = (const char*)task_save_files->elems[slot].userdata;
   return mark ? (int)(mark - savefile_marks) : 0;
}

static void savefile_mark(unsigned slot, int mark, bool on)
{
   int marks = savefile_marked(slot);
   marks     = on ? (marks | mark) : (marks & ~mark);
   task_save_files->elems[slot].userdata = marks
      ? (void*)&savefile_marks[marks] : NULL;
}

/* @path with @suffix, and a number below @tries where that is taken: a
 * name no file has. */
static bool savefile_free_name(char *s, size_t len, const char *path,
      const char *suffix, unsigned tries)
{
   unsigned i;
   size_t _len = strlcpy(s, path, len);
   if (_len + strlen(suffix) + STRLEN_CONST("99") >= len)
      return false;
   _len += strlcpy(s + _len, suffix, len - _len);
   for (i = 0; i < tries; i++)
   {
      if (i)
         snprintf(s + _len, len - _len, "%u", i);
      if (!path_is_valid(s))
         return true;
   }
   return false;
}

/* Moves a save that could not be read out of the way of the one to be
 * written. False when it is still there. */
static bool savefile_keep_unread(const char *path)
{
   char kept[PATH_MAX_LENGTH];

   if (!path_is_valid(path))
      return true;

   if (     !path_is_directory(path)
         && savefile_free_name(kept, sizeof(kept), path, ".unreadable", 100)
         && filestream_rename(path, kept) == 0)
   {
      RARCH_WARN("[SRAM] \"%s\" could not be read, and is kept as \"%s\".\n",
            path, kept);
      return true;
   }

   RARCH_ERR("[SRAM] \"%s\" could not be read, nor moved.\n", path);
   return false;
}

#if defined(HAVE_COMPRESSION)
#define savefile_open(path)       rzipstream_open(path, RETRO_VFS_FILE_ACCESS_READ)
#define savefile_size(file)       rzipstream_get_size(file)
#define savefile_read(file, s, n) rzipstream_read(file, s, n)
#define savefile_close(file)      rzipstream_close(file)
typedef rzipstream_t savefile_t;
#else
#define savefile_open(path)       filestream_open(path, \
      RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE)
#define savefile_size(file)       filestream_get_size(file)
#define savefile_read(file, s, n) filestream_read(file, s, n)
#define savefile_close(file)      filestream_close(file)
typedef RFILE savefile_t;
#endif

/* The save at @path may be larger than the @len bytes the core has for
 * it, as another core's or emulator's is: the core was given its start.
 * True when that start is still @data, and the file is best left as it
 * is. Otherwise what @data is about to cut off is kept in a copy. */
static bool savefile_larger_holds(const char *path, const void *data,
      size_t len)
{
   uint8_t buf[1024];
   char kept[PATH_MAX_LENGTH];
   const uint8_t *mem = (const uint8_t*)data;
   size_t left        = len;
   savefile_t *file   = path_is_valid(path) ? savefile_open(path) : NULL;
   bool larger        = file && savefile_size(file) > (int64_t)len;

   while (larger && left)
   {
      size_t n = left < sizeof(buf) ? left : sizeof(buf);
      if (     savefile_read(file, buf, n) != (int64_t)n
            || memcmp(buf, mem, n))
         break;
      mem  += n;
      left -= n;
   }
   if (file)
      savefile_close(file);
   if (!larger)
      return false;
   if (!left)
      return true;

   /* Playing on matters more than the copy: without it the save is cut
    * as its load said */
   if (savefile_free_name(kept, sizeof(kept), path, ".larger", 10))
   {
      if (filestream_copy(path, kept) == 0)
      {
         RARCH_WARN("[SRAM] \"%s\" is larger than the core's, and is kept as \"%s\".\n",
               path, kept);
         return false;
      }
      filestream_delete(kept);
   }
   RARCH_WARN("[SRAM] \"%s\" is larger than the core's, and could not be kept.\n",
         path);
   return false;
}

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
   char *path;
   char *temp_path;     /* renamed over path once it is whole */
   sthread_t *thread;
   /* Held around the file: event_save_files() writes the same one */
   slock_t *io_lock;
   size_t bufsize;
   /* What the worker sleeps on: the copy it asked for, the end of its
    * interval, or quit. */
   retro_eventcount_t ec;
   unsigned interval;
   unsigned type;       /* RETRO_MEMORY_* */
   /* Only the main thread reads live SRAM. The worker requests a copy
    * and waits until autosave_check() has made it and cleared this. */
   retro_atomic_int_t snapshot_requested;
   retro_atomic_int_t quit;
   bool compress;
   bool write_due;      /* the file may not hold buffer; under io_lock */
   bool superseded;     /* the file is newer than snapshot; under io_lock,
                         * but for the main thread as it makes a copy */
};

static struct autosave_st autosave_state;

static bool autosave_quitting(autosave_t *save)
{
   return retro_atomic_load_acquire_int(&save->quit) != 0;
}

static void autosave_thread(void *data)
{
   autosave_t *save = (autosave_t*)data;
   /* Until its own is there, the save may be another's */
   bool own_save    = false;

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
      slock_lock(save->io_lock);
      if (     !save->superseded
            && (save->write_due
            || memcmp(save->buffer, save->snapshot, save->bufsize) != 0))
      {
         intfstream_t *file = NULL;
         bool holds         = !own_save && savefile_larger_holds(
               save->path, save->snapshot, save->bufsize);
         save->write_due    = true;

         /* Written beside the save, so a crash or power loss part way
          * leaves the save before it */
         if (!holds)
            file = save->compress
                  ? intfstream_open_rzip_file(save->temp_path,
                        RETRO_VFS_FILE_ACCESS_WRITE)
                  : intfstream_open_file(save->temp_path,
                        RETRO_VFS_FILE_ACCESS_WRITE,
                        RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);

         if (file)
         {
            int ret;
            bool written = intfstream_write(file, save->snapshot,
                  save->bufsize) == (int64_t)save->bufsize;
            if (intfstream_flush(file) != 0)
               written = false;
            if (intfstream_close(file) != 0)
               written = false;
            free(file);
            ret = filestream_finish_atomic_temp(save->path,
                  save->temp_path, written);
            if (ret == 0)
               holds = own_save = true;
            else if (ret == 1)
               filestream_delete(save->temp_path);
         }

         if (holds)
         {
            /* The next request lends the old image back for capture. */
            void *previous  = save->buffer;
            save->buffer    = save->snapshot;
            save->snapshot  = previous;
            save->write_due = false;
         }
      }
      slock_unlock(save->io_lock);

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
 * @type            : RETRO_MEMORY_* @data is
 * @interval        : interval at which saves should be performed.
 * @write_due       : the file does not hold @data yet
 *
 * Create and initialize autosave object.
 *
 * @return Pointer to new autosave_t object if successful, otherwise
 * NULL.
 **/
static autosave_t *autosave_new(const char *path,
      const void *data, size_t len, unsigned type,
      unsigned interval, bool compress, bool write_due)
{
   size_t path_bytes = strlen(path) + 1;
   size_t temp_bytes = path_bytes + STRLEN_CONST(".tmp");
   autosave_t *handle;
   if (path_bytes > SIZE_MAX / 4 ||
         len > (SIZE_MAX - sizeof(*handle) - path_bytes - temp_bytes) / 2)
      return NULL;
   handle = (autosave_t*)malloc(sizeof(*handle) + 2 * len
         + path_bytes + temp_bytes);
   if (!handle)
      return NULL;

   handle->compress     = compress;
   handle->bufsize      = len;
   handle->interval     = interval;
   handle->type         = type;
   handle->write_due    = write_due;
   handle->superseded   = false;
   handle->buffer       = handle + 1;
   handle->snapshot     = (char*)handle->buffer + len;
   /* The worker can outlive the savefile list that supplied this path. */
   handle->path         = (char*)handle->snapshot + len;
   memcpy(handle->path, path, path_bytes);
   handle->temp_path    = handle->path + path_bytes;
   filestream_atomic_temp_name(handle->temp_path, temp_bytes, path);
   memcpy(handle->buffer, data, len);
   retro_atomic_int_init(&handle->quit, 0);
   retro_atomic_int_init(&handle->snapshot_requested, 0);

   if (!(handle->io_lock = slock_new()))
   {
      free(handle);
      return NULL;
   }

   if (!retro_eventcount_init(&handle->ec))
   {
      RARCH_ERR("[SRAM] Failed to initialize autosave synchronization primitives.\n");
      slock_free(handle->io_lock);
      free(handle);
      return NULL;
   }

   handle->thread                = sthread_create(autosave_thread, handle);

   if (!handle->thread)
   {
      RARCH_ERR("[SRAM] Failed to create autosave thread.\n");
      retro_eventcount_free(&handle->ec);
      slock_free(handle->io_lock);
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

   retro_eventcount_free(&handle->ec);
   slock_free(handle->io_lock);
   free(handle);
}

bool autosave_init(bool compress_files, unsigned autosave_interval)
{
   unsigned i;
   autosave_t **list          = NULL;

   if (autosave_interval < 1 || !task_save_files)
      return false;

   if (!(list = (autosave_t**)
      calloc(task_save_files->size,
            sizeof(*autosave_state.list))))
      return false;

   autosave_state.list = list;
   autosave_state.num  = (unsigned)task_save_files->size;

   for (i = 0; i < task_save_files->size; i++)
   {
      retro_ctx_memory_info_t mem_info;
      autosave_t *auto_st = NULL;
      const char *path    = task_save_files->elems[i].data;
      unsigned    type    = task_save_files->elems[i].attr.i;

      /* Not over a save that could not be read: the close tries again
       * to move it, or saves elsewhere */
      if (savefile_marked(i) & SAVEFILE_UNREAD)
         continue;

      mem_info.id         = type;

      core_get_memory(&mem_info);

      if (!mem_info.data || mem_info.size == 0)
         continue;

      if (!(auto_st = autosave_new(path,
            mem_info.data,
            mem_info.size,
            type,
            autosave_interval,
            compress_files,
            false)))
      {
         RARCH_WARN("[SRAM] %s\n", msg_hash_to_str(MSG_AUTOSAVE_FAILED));
         continue;
      }

      autosave_state.list[i] = auto_st;
   }

   return true;
}

void autosave_deinit(void)
{
   unsigned i;

   for (i = 0; i < autosave_state.num; i++)
   {
      autosave_t *handle = autosave_state.list[i];
      if (handle)
         autosave_free(handle);
      autosave_state.list[i] = NULL;
   }

   free(autosave_state.list);

   autosave_state.list     = NULL;
   autosave_state.num      = 0;
}

void autosave_lock(void)
{
   autosave_state.depth++;
}

/* The copy the worker of @slot asked for. The core is asked where its
 * memory is each time: it may have moved it, or changed its size, since
 * the last. */
static void autosave_capture(autosave_t **slot)
{
   retro_ctx_memory_info_t mem_info;
   autosave_t *handle = *slot;

   mem_info.id        = handle->type;
   core_get_memory(&mem_info);
   /* None at the moment: the worker goes on waiting */
   if (!mem_info.data || mem_info.size == 0)
      return;

   if (mem_info.size != handle->bufsize)
   {
      /* The old worker is parked, waiting for a copy, until it is freed */
      autosave_t *resized = autosave_new(handle->path, mem_info.data,
            mem_info.size, handle->type, handle->interval,
            handle->compress, true);
      if (resized)
      {
         autosave_free(handle);
         *slot = resized;
      }
      return;
   }

   memcpy(handle->snapshot, mem_info.data, handle->bufsize);
   handle->superseded = false;
   retro_atomic_store_release_int(&handle->snapshot_requested, 0);
   retro_eventcount_notify(&handle->ec);
}

void autosave_check(void)
{
   unsigned i;

   if (autosave_state.depth)
      return;

   for (i = 0; i < autosave_state.num; i++)
   {
      autosave_t *handle = autosave_state.list[i];
      if (!handle)
         continue;
      /* The worker asked and is waiting: the snapshot is ours to fill
       * until the flag clears. */
      if (retro_atomic_load_acquire_int(&handle->snapshot_requested))
         autosave_capture(&autosave_state.list[i]);
   }
}

void autosave_unlock(void)
{
   if (autosave_state.depth && !--autosave_state.depth)
      autosave_check();
}

/* Keeps the slot's autosave, where there is one, off its file, and tells
 * it that a copy it holds is now the older. */
static autosave_t *autosave_hold(unsigned slot)
{
   autosave_t *handle = slot < autosave_state.num
      ? autosave_state.list[slot] : NULL;
   if (handle)
   {
      slock_lock(handle->io_lock);
      handle->superseded = true;
      handle->write_due  = true;
   }
   return handle;
}

static void autosave_release(autosave_t *handle)
{
   if (handle)
      slock_unlock(handle->io_lock);
}

#endif

/* The save at @path is there but cannot be read. The game starts with
 * none, and what it saves must not take that one's place. */
static void savefile_unread(unsigned slot, const char *path)
{
   char msg[NAME_MAX_LENGTH + 64];
   size_t _len;
#ifdef HAVE_THREADS
   autosave_t *autosave = autosave_hold(slot);
#endif
   savefile_mark(slot, SAVEFILE_UNREAD, !savefile_keep_unread(path));
#ifdef HAVE_THREADS
   autosave_release(autosave);
#endif
   _len = snprintf(msg, sizeof(msg), "%s: \"%s\"",
         msg_hash_to_str(MSG_FAILED_TO_LOAD_SRAM), path_basename(path));
   if (_len >= sizeof(msg))
      _len = sizeof(msg) - 1;
   runloop_msg_queue_push(msg, _len, 2, 360, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
}

static bool content_get_memory(retro_ctx_memory_info_t *mem_info,
      struct ram_type *ram, unsigned slot)
{
   ram->type     = task_save_files->elems[slot].attr.i;
   ram->path     = task_save_files->elems[slot].data;
   mem_info->id  = ram->type;

   core_get_memory(mem_info);

   if (!mem_info->data || mem_info->size == 0)
      return false;

   return true;
}

/**
 * content_load_ram_file:
 * @slot             : index into task_save_files
 *
 * Load a RAM state from disk to memory.
 */
static bool content_load_ram_file(unsigned slot)
{
   int64_t rc;
   struct ram_type ram;
   retro_ctx_memory_info_t mem_info;
   void *buf        = NULL;
   bool success     = false;

   if (!content_get_memory(&mem_info, &ram, slot))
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
   {
      savefile_unread(slot, ram.path);
      return false;
   }
   savefile_mark(slot, SAVEFILE_UNREAD, false);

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
 * @slot             : index into task_save_files
 * @compress         : whether to use rzip compression
 * @sync             : wait for the disk before replacing
 *
 * Save a RAM state from memory to disk.
 * Skips the write if the on-disk content already
 * matches memory (common when autosave has been active).
 */
static bool content_save_ram_file(unsigned slot, bool compress, bool sync)
{
   struct ram_type ram;
   retro_ctx_memory_info_t mem_info;

   if (!content_get_memory(&mem_info, &ram, slot))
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
         savefile_mark(slot, SAVEFILE_UNREAD, false);
         return true;
      }
   }

   if (     ram.path && *ram.path
         && savefile_larger_holds(ram.path, mem_info.data, mem_info.size))
   {
      RARCH_LOG("[SRAM] \"%s\" is larger, and starts with the same (unchanged, skipping write).\n",
            ram.path);
      return true;
   }

   RARCH_LOG("[SRAM] %s #%u %s \"%s\".\n",
         msg_hash_to_str(MSG_SAVING_RAM_TYPE),
         RUNLOOP_MEMORY_TYPE(ram.type),
         msg_hash_to_str(MSG_TO),
         ram.path);

   if (savefile_marked(slot) & SAVEFILE_UNREAD)
   {
      if (!savefile_keep_unread(ram.path))
         goto fail;
      savefile_mark(slot, SAVEFILE_UNREAD, false);
   }

   /* Write via a temporary file, so a crash or power loss mid-save
    * leaves the previous save intact instead of a truncated one. */
#if defined(HAVE_COMPRESSION)
   if (compress)
   {
      char tmp_path[PATH_MAX_LENGTH];
      if (     !filestream_atomic_temp_name(tmp_path, sizeof(tmp_path), ram.path)
            || !content_finish_tmp(ram.path, rzipstream_write_file(
                  tmp_path, mem_info.data, mem_info.size), sync))
         goto fail;
   }
   else
#endif
   {
      if (!(sync
            ? filestream_write_file_atomic_synced(
                  ram.path, mem_info.data, mem_info.size)
            : filestream_write_file_atomic(
                  ram.path, mem_info.data, mem_info.size)))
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

/* content_save_ram_file() with the slot's autosave kept off the file */
static bool content_save_ram_file_locked(unsigned slot, bool compress,
      bool sync)
{
#ifdef HAVE_THREADS
   autosave_t *autosave = autosave_hold(slot);
#endif
   bool ret             = content_save_ram_file(slot, compress, sync);
#ifdef HAVE_THREADS
   autosave_release(autosave);
#endif
   return ret;
}

bool event_save_files(bool is_sram_used, bool compress_files, bool sync,
      const char *path_cheat_database, const char *path_cheat_user)
{
   unsigned i;
   bool ret = true;
#ifdef HAVE_CHEATS
   cheat_manager_save_game_specific_cheats(path_cheat_database,
         path_cheat_user);
#endif
   if (!task_save_files || !is_sram_used)
      return false;
   for (i = 0; i < task_save_files->size; i++)
      if (!content_save_ram_file_locked(i, compress_files, sync))
         ret = false;
   return ret;
}

bool event_load_save_files(bool is_sram_load_disabled)
{
   unsigned i;
   bool ret = false;

   if (!task_save_files || is_sram_load_disabled)
      return false;

   /* Report a successful load operation if
    * any type of RAM file is found and
    * processed correctly */
   for (i = 0; i < task_save_files->size; i++)
      ret |= content_load_ram_file(i);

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

   if (!task_save_files || string_is_empty(path))
      return false;

   for (i = 0; i < task_save_files->size; i++)
      if (string_is_equal_noncase(task_save_files->elems[i].data, path))
         return true;

   return false;
}

void path_init_savefile_rtc(const char *savefile_path)
{
   union string_list_elem_attr attr;
   char savefile_name_rtc[PATH_MAX_LENGTH];

   attr.i = RETRO_MEMORY_SAVE_RAM;
   string_list_append(task_save_files, savefile_path, attr);

   /* Infer .rtc save path from save RAM path. */
   attr.i = RETRO_MEMORY_RTC;
   fill_pathname(savefile_name_rtc,
         savefile_path, ".rtc",
         sizeof(savefile_name_rtc));
   string_list_append(task_save_files, savefile_name_rtc, attr);
}

void path_deinit_savefile(void)
{
   runloop_state_get_ptr()->savefile_consoles = false;
   if (task_save_files)
   {
      size_t i;
      /* not the list's to free */
      for (i = 0; i < task_save_files->size; i++)
         task_save_files->elems[i].userdata = NULL;
      string_list_free(task_save_files);
   }
   task_save_files = NULL;
}

void path_init_savefile_new(void)
{
   task_save_files = string_list_new();
}

void savefile_add(const char *path, unsigned type)
{
   union string_list_elem_attr attr;
   attr.i = type;
   if (task_save_files)
      string_list_append(task_save_files, path, attr);
}

size_t savefile_count_console(unsigned console)
{
   size_t i;
   size_t n = 0;
   for (i = 0; task_save_files && i < task_save_files->size; i++)
      if (RUNLOOP_MEMORY_CONSOLE(task_save_files->elems[i].attr.i) == console)
         n++;
   return n;
}

unsigned savefile_memory_type(unsigned console, size_t index)
{
   size_t i;
   for (i = 0; i < task_save_files->size; i++)
      if (     RUNLOOP_MEMORY_CONSOLE(task_save_files->elems[i].attr.i) == console
            && !index--)
         break;
   return (unsigned)task_save_files->elems[i].attr.i;
}

void path_init_savefile_rtc_console(unsigned console,
      const char *savefile_path)
{
   size_t i;

   if (!task_save_files)
      return;

   i = task_save_files->size;
   path_init_savefile_rtc(savefile_path);
   for (; i < task_save_files->size; i++)
      task_save_files->elems[i].attr.i = RUNLOOP_CONSOLE_MEMORY(console,
            task_save_files->elems[i].attr.i);
   runloop_state_get_ptr()->savefile_consoles = true;
}

bool event_load_save_files_console(unsigned console,
      bool is_sram_load_disabled)
{
   unsigned i;
   bool ret = false;

   if (!task_save_files || is_sram_load_disabled)
      return false;

   for (i = 0; i < task_save_files->size; i++)
      if (RUNLOOP_MEMORY_CONSOLE(task_save_files->elems[i].attr.i) == console)
         ret |= content_load_ram_file(i);

   return ret;
}

