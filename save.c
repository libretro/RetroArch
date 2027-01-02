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
#include <encodings/crc32.h>
#include <rthreads/rthreads.h>
#ifdef HAVE_THREADS
#include <rthreads/retro_eventcount.h>
#endif
#include <retro_atomic.h>
#include <file/file_path.h>
#include <retro_dirent.h>
#include <string/stdstring.h>
#include <time/rtime.h>
#include <features/features_cpu.h>

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "configuration.h"
#include "content.h"
#include "core.h"
#include "core_info.h"
#include "core_instance.h"
#include "defaults.h"
#include "file_path_special.h"
#include "msg_hash.h"
#include "paths.h"
#include "runloop.h"
#include "runtime_file.h"
#include "share_cancel.h"
#include "verbosity.h"
#ifdef HAVE_CHEATS
#include "cheat_manager.h"
#endif
#include <compat/strl.h>

struct ram_type
{
   const char *path;
   int type;
};

/* The recovery file of a save that could not be written, as noted for
 * the next time the save is loaded */
struct savefile_note
{
   struct savefile_file file; /* what the save itself held meanwhile */
   char path[PATH_MAX_LENGTH];
   char save[PATH_MAX_LENGTH];
   char recovery[PATH_MAX_LENGTH];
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
   struct savefile_file file; /* what the worker last wrote; under io_lock */
   /* Only the main thread reads live SRAM. The worker requests a copy
    * and waits until autosave_check() has made it and cleared this. */
   retro_atomic_int_t snapshot_requested;
   retro_atomic_int_t quit;
   /* Set as the first of a run of writes fails, until the player is told */
   retro_atomic_int_t failed;
   bool compress;
   bool write_due;      /* the file may not hold buffer; under io_lock */
   bool superseded;     /* the file is newer than snapshot; under io_lock,
                         * but for the main thread as it makes a copy */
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

#ifdef HAVE_THREADS
enum kept_kind
{
   KEPT_SAVES = 0,
   KEPT_STATES,
   KEPT_PLAY_TIME,
   KEPT_KINDS
};

/* The thread that gives what is kept here to its share. All but the
 * eventcount and quit are its own while it runs. */
struct kept_sender
{
   sthread_t *thread;
   retro_eventcount_t ec;
   retro_atomic_int_t quit;
   unsigned max_keep;
   bool show_hidden;
   bool compress;
   char dirs[KEPT_KINDS][PATH_MAX_LENGTH];
};

static struct kept_sender *kept_sender_st;
#endif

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

static void savefile_file_set(struct savefile_file *file,
      const void *data, size_t len)
{
   file->state = SAVEFILE_FILE_HELD;
   file->size  = (uint32_t)len;
   file->crc   = encoding_crc32(0, (const uint8_t*)data, len);
}

static bool savefile_file_is(const struct savefile_file *a,
      const struct savefile_file *b)
{
   return   a->state == b->state && a->state != SAVEFILE_FILE_UNKNOWN
         && a->size  == b->size  && a->crc   == b->crc;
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
      int there;
      if (i)
         snprintf(s + _len, len - _len, "%u", i);
      if ((there = path_presence(s)) <= 0)
         return !there;
   }
   return false;
}

/* Moves a save that could not be read out of the way of the one to be
 * written. False when it is still there. */
static bool savefile_keep_unread(const char *path)
{
   char kept[PATH_MAX_LENGTH];
   int there = path_presence(path);

   if (!there)
      return true;

   /* One on a share stays: it may only have been out of reach */
   if (     there > 0
         && !path_is_share(path)
         && !path_is_directory(path)
         && savefile_free_name(kept, sizeof(kept), path, ".unreadable", 100)
         && filestream_rename(path, kept) == 0)
   {
      RARCH_WARN("[SRAM] \"%s\" could not be read, and is kept as \"%s\".\n",
            path, kept);
      return true;
   }

   RARCH_ERR("[SRAM] \"%s\" could not be read, and is left as it is.\n",
         path);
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
 * 1 when that start is still @data, and the file is best left as it is.
 * Otherwise 0, and what @data is about to cut off is kept in a copy. -1
 * when its share does not say: it is not to be written over. */
static int savefile_larger_holds(const char *path, const void *data,
      size_t len)
{
   uint8_t buf[1024];
   char kept[PATH_MAX_LENGTH];
   const uint8_t *mem = (const uint8_t*)data;
   size_t left        = len;
   int there          = path_presence(path);
   savefile_t *file   = there > 0 ? savefile_open(path) : NULL;
   bool larger        = file && savefile_size(file) > (int64_t)len;

   if (there < 0 || (there && !file && path_is_share(path)))
      return -1;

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
      return 0;
   if (!left)
      return 1;

   /* Playing on matters more than the copy: without it the save is cut
    * as its load said */
   if (savefile_free_name(kept, sizeof(kept), path, ".larger", 10))
   {
      if (filestream_copy(path, kept) == 0)
      {
         RARCH_WARN("[SRAM] \"%s\" is larger than the core's, and is kept as \"%s\".\n",
               path, kept);
         return 0;
      }
      filestream_delete(kept);
   }
   RARCH_WARN("[SRAM] \"%s\" is larger than the core's, and could not be kept.\n",
         path);
   return 0;
}

#ifdef HAVE_THREADS
static bool autosave_quitting(autosave_t *save)
{
   return retro_atomic_load_acquire_int(&save->quit) != 0;
}

static void autosave_thread(void *data)
{
   autosave_t *save = (autosave_t*)data;
   /* Until its own is there, the save may be another's */
   bool own_save    = false;
   bool failing     = false;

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
         int holds          = own_save ? 0 : savefile_larger_holds(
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
            if (written)
               written = path_sync(save->temp_path);
            ret = filestream_finish_atomic_temp(save->path,
                  save->temp_path, written);
            if (ret == 0)
            {
               holds    = 1;
               own_save = true;
               savefile_file_set(&save->file, save->snapshot,
                     save->bufsize);
            }
            else if (ret == 1)
               filestream_delete(save->temp_path);
         }

         if (holds > 0)
         {
            /* The next request lends the old image back for capture. */
            void *previous  = save->buffer;
            save->buffer    = save->snapshot;
            save->snapshot  = previous;
            save->write_due = false;
         }
         if (holds <= 0 && !failing)
            retro_atomic_store_release_int(&save->failed, 1);
         failing            = holds <= 0;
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
   handle->file.state   = SAVEFILE_FILE_UNKNOWN;
   handle->buffer       = handle + 1;
   handle->snapshot     = (char*)handle->buffer + len;
   /* The worker can outlive the savefile list that supplied this path. */
   handle->path         = (char*)handle->snapshot + len;
   memcpy(handle->path, path, path_bytes);
   handle->temp_path    = handle->path + path_bytes;
   filestream_atomic_temp_name(handle->temp_path, temp_bytes, path);
   memcpy(handle->buffer, data, len);
   retro_atomic_int_init(&handle->quit, 0);
   retro_atomic_int_init(&handle->failed, 0);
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

/* Ends the worker, once what it is writing is out */
static void autosave_stop(autosave_t *handle)
{
   if (!handle->thread)
      return;
   retro_atomic_store_release_int(&handle->quit, 1);
   retro_eventcount_notify(&handle->ec);
   sthread_join(handle->thread);
   handle->thread = NULL;
}

/**
 * autosave_free:
 * @handle          : pointer to autosave object
 *
 * Frees autosave object and all associated resources.
 **/
static void autosave_free(autosave_t *handle)
{
   autosave_stop(handle);

   retro_eventcount_free(&handle->ec);
   slock_free(handle->io_lock);
   free(handle);
}

/* The worker's word on what the file of slot @i holds, which is gone with
 * it. It is held, or has ended. */
static void autosave_tell(struct savefile_list *files, unsigned i,
      autosave_t *handle)
{
   if (     files && i < files->count
         && handle->file.state != SAVEFILE_FILE_UNKNOWN)
      ((struct savefile_slot*)(files + 1))[i].file = handle->file;
   handle->file.state = SAVEFILE_FILE_UNKNOWN;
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

      /* Not over a save that could not be read: the close tries again
       * to move it, or saves elsewhere */
      if (savefile_list_slots(files)[i].unread)
         continue;

      mem_info.id         = type;

      core_get_memory_console(console, &mem_info);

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

static void autosave_deinit_console(struct autosave_st *st,
      struct savefile_list *files)
{
   unsigned i;

   for (i = 0; i < st->num; i++)
   {
      autosave_t *handle = st->list[i];
      if (handle)
      {
         autosave_stop(handle);
         autosave_tell(files, i, handle);
         autosave_free(handle);
      }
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
         autosave_deinit_console(save->autosave, *save->files);
}

void autosave_lock(void)
{
   unsigned console;
   struct save_console *save;

   for (console = 0; console < save_console_end(); console++)
      if ((save = save_console_get(console)))
         save->autosave->depth++;
}

/* The copy the worker of @slot asked for. The core is asked where its
 * memory is each time: it may have moved it, or changed its size, since
 * the last. */
static void autosave_capture(unsigned console, autosave_t **slot)
{
   retro_ctx_memory_info_t mem_info;
   autosave_t *handle = *slot;

   mem_info.id        = handle->type;
   core_get_memory_console(console, &mem_info);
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
         autosave_stop(handle);
         autosave_tell(*save_console_files(console),
               (unsigned)(slot - save_console_get(console)->autosave->list),
               handle);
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

static void autosave_failed(autosave_t *handle)
{
   char msg[NAME_MAX_LENGTH + 128];
   size_t _len = snprintf(msg, sizeof(msg),
         msg_hash_to_str(MSG_AUTOSAVE_NOT_WRITTEN),
         path_basename_nocompression(handle->path));
   if (_len >= sizeof(msg))
      _len = sizeof(msg) - 1;
   retro_atomic_store_release_int(&handle->failed, 0);
   RARCH_ERR("[SRAM] Autosave could not write \"%s\".\n", handle->path);
   runloop_msg_queue_push(msg, _len, 2, 360, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
}

static void autosave_check_console(unsigned console, struct autosave_st *st)
{
   unsigned i;
   struct savefile_list *files = *save_console_files(console);

   if (st->depth)
      return;

   for (i = 0; i < st->num; i++)
   {
      autosave_t *handle = st->list[i];
      if (!handle)
         continue;
      if (retro_atomic_load_acquire_int(&handle->failed))
         autosave_failed(handle);
      /* The load that found the save unread came after the worker, which
       * has no copy to put in its place until the close has dealt with it */
      if (     files && i < files->count
            && savefile_list_slots(files)[i].unread)
         continue;
      /* The worker asked and is waiting: the snapshot is ours to fill
       * until the flag clears. */
      if (retro_atomic_load_acquire_int(&handle->snapshot_requested))
         autosave_capture(console, &st->list[i]);
   }
}

void autosave_check(void)
{
   unsigned console;
   struct save_console *save;

   for (console = 0; console < save_console_end(); console++)
      if ((save = save_console_get(console)))
         autosave_check_console(console, save->autosave);
}

void autosave_unlock(void)
{
   unsigned console;
   struct save_console *save;

   for (console = 0; console < save_console_end(); console++)
      if (     (save = save_console_get(console))
            && save->autosave->depth && !--save->autosave->depth)
         autosave_check_console(console, save->autosave);
}

/* Keeps the slot's autosave, where there is one, off its file, and tells
 * it that a copy it holds is now the older. */
static autosave_t *autosave_hold(unsigned console, unsigned slot)
{
   struct autosave_st *st = save_console_get(console)->autosave;
   autosave_t *handle     = slot < st->num ? st->list[slot] : NULL;
   if (handle)
   {
      slock_lock(handle->io_lock);
      handle->superseded = true;
      handle->write_due  = true;
      autosave_tell(*save_console_files(console), slot, handle);
   }
   return handle;
}

static void autosave_release(autosave_t *handle)
{
   if (handle)
      slock_unlock(handle->io_lock);
}

#endif

static struct savefile_slot *savefile_slot_get(unsigned console,
      unsigned slot)
{
   return (struct savefile_slot*)(*save_console_files(console) + 1) + slot;
}

/* The save at @path is there but cannot be read, or its share did not
 * say whether it is there (@there). The game starts with none, and what
 * it saves must not take that one's place. */
static void savefile_unread(unsigned console, unsigned slot,
      const char *path, int there)
{
   char msg[NAME_MAX_LENGTH + 64];
   size_t _len;
   struct savefile_slot *s;
#ifdef HAVE_THREADS
   autosave_t *autosave = autosave_hold(console, slot);
#endif
   s         = savefile_slot_get(console, slot);
   s->unread = there < 0 || !savefile_keep_unread(path);
   s->file.state = s->unread ? SAVEFILE_FILE_UNKNOWN : SAVEFILE_FILE_NONE;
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

static bool savefile_note_path(char *s, size_t len, const char *path)
{
   return fill_pathname_local_note(s, len, path_get(RARCH_PATH_CONFIG),
         "saves_unsaved", path, ".txt");
}

/* Reads the note at @note->path. The recovery file it names is there. */
static bool savefile_note_parse(struct savefile_note *note)
{
   unsigned state;
   char *at, *end;
   int64_t len = 0;
   void *buf   = NULL;
   bool ret    = false;

   if (     path_is_valid(note->path)
         && filestream_read_file(note->path, &buf, &len))
   {
      /* What the save held, then its path and the file's, a line each */
      at              = (char*)buf;
      state           = (unsigned)strtoul(at, &at, 10);
      note->file.crc  = (uint32_t)strtoul(at, &at, 16);
      note->file.size = (uint32_t)strtoul(at, &at, 10);
      if (     *at++ == '\n' && state <= SAVEFILE_FILE_HELD
            && (end = strchr(at, '\n')))
      {
         note->file.state = (enum savefile_file_state)state;
         *end++           = '\0';
         ret = strlcpy(note->save, at, sizeof(note->save))
            < sizeof(note->save);
         if ((at = strchr(end, '\n')))
            *at = '\0';
         ret = ret && at
            && strlcpy(note->recovery, end, sizeof(note->recovery))
               < sizeof(note->recovery)
            && path_is_valid(note->recovery);
      }
   }
   free(buf);
   return ret;
}

/* The note for the save at @path, or NULL */
static struct savefile_note *savefile_note_read(const char *path)
{
   struct savefile_note *note = (struct savefile_note*)calloc(1, sizeof(*note));
   if (     note
         && savefile_note_path(note->path, sizeof(note->path), path)
         && savefile_note_parse(note)
         && string_is_equal(note->save, path))
      return note;
   free(note);
   return NULL;
}

/* Notes that @recovery has what the save at @path was to hold */
static void savefile_note_write(struct savefile_slot *slot,
      const char *path, const char *recovery)
{
   size_t size = strlen(path) + strlen(recovery) + 64;
   char *text  = (char*)malloc(size);
   char *name  = (char*)malloc(PATH_MAX_LENGTH);

   slot->noted = false;
   if (text && name && savefile_note_path(name, PATH_MAX_LENGTH, path))
   {
      char *dir_end = find_last_slash(name);
      int _len      = snprintf(text, size, "%u %08x %u\n%s\n%s\n",
            (unsigned)slot->file.state, (unsigned)slot->file.crc,
            (unsigned)slot->file.size, path, recovery);
      if (dir_end)
      {
         char c   = *dir_end;
         *dir_end = '\0';
         if (!path_is_directory(name))
            path_mkdir(name);
         *dir_end = c;
      }
      slot->noted = filestream_write_file_atomic(name, text, _len);
   }
   free(name);
   free(text);
}

/* The save at @path has all there is: @note and the file it names, where
 * @used, are done with. */
static void savefile_note_drop(struct savefile_note *note, bool used)
{
   if (used)
      filestream_delete(note->recovery);
   filestream_delete(note->path);
}

/* The save at @path was written, or holds what the core has */
static void savefile_saved(struct savefile_slot *slot, const char *path)
{
   struct savefile_note *note = slot->noted ? savefile_note_read(path) : NULL;
   if (note)
      savefile_note_drop(note, true);
   free(note);
   slot->noted  = false;
   slot->unread = false;
}

/* The save at @path could not be written last time, and what it was to
 * hold is in the file of @note. That is loaded when the save is still
 * the one that game went on from, or cannot be seen; a save that has
 * changed since is another game's, and stays. */
static bool savefile_note_load(struct savefile_slot *slot, const char *path,
      struct savefile_note *note, const retro_ctx_memory_info_t *mem_info)
{
   char msg[1024];
   size_t _len;
   int64_t len = 0;
   void *buf   = NULL;
   bool apply  = slot->unread || savefile_file_is(&slot->file, &note->file);
   bool ret    = false;

   if (filestream_read_file(note->recovery, &buf, &len))
   {
      struct savefile_file file;
      savefile_file_set(&file, buf, (size_t)len);
      /* It was written after all, and only the answer lost */
      if (savefile_file_is(&slot->file, &file))
      {
         savefile_note_drop(note, true);
         free(buf);
         return false;
      }
      if ((ret = apply && len > 0 && (size_t)len == mem_info->size))
         memcpy(mem_info->data, buf, (size_t)len);
   }
   free(buf);

   if (ret)
   {
      /* An unread save is only written over as the one it was */
      slot->file  = note->file;
      slot->noted = true;
      RARCH_LOG("[SRAM] \"%s\" is loaded from its recovery file \"%s\".\n",
            path, note->recovery);
      _len = snprintf(msg, sizeof(msg),
            msg_hash_to_str(MSG_SAVE_RECOVERED_FROM), path_basename(path));
   }
   else
   {
      /* Told once: from here the save goes its own way */
      if (!slot->unread)
         savefile_note_drop(note, false);
      RARCH_WARN("[SRAM] \"%s\" has changed, and does not take its recovery file \"%s\".\n",
            path, note->recovery);
      _len = snprintf(msg, sizeof(msg),
            msg_hash_to_str(MSG_SAVE_RECOVERED_NOT_USED),
            path_basename(path), note->recovery);
   }
   if (_len >= sizeof(msg))
      _len = sizeof(msg) - 1;
   runloop_msg_queue_push(msg, _len, 2, 360, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, ret ? MESSAGE_QUEUE_CATEGORY_INFO
         : MESSAGE_QUEUE_CATEGORY_WARNING);
   return ret;
}

/* Whether the save at @path, not read when it was loaded, is the one
 * that what the core has came from */
static bool savefile_is_expected(const struct savefile_slot *slot,
      const char *path)
{
   int64_t len = 0;
   void *buf   = NULL;
   bool ret    = false;
   if (slot->file.state != SAVEFILE_FILE_HELD)
      return false;
#if defined(HAVE_COMPRESSION)
   if (rzipstream_read_file(path, &buf, &len))
#else
   if (filestream_read_file(path, &buf, &len))
#endif
   {
      struct savefile_file file;
      savefile_file_set(&file, buf, (size_t)len);
      ret = savefile_file_is(&file, &slot->file);
   }
   free(buf);
   return ret;
}

/**
 * content_load_ram_file:
 * @console          : session console, 0 without a session
 * @slot             : index into its save list
 * @asked            : whether the share was asked for one before, which
 *                     each start of a game does once, silent or not
 *
 * Load a RAM state from disk to memory.
 */
static bool content_load_ram_file(unsigned console, unsigned slot,
      bool *asked)
{
   int64_t rc;
   int there;
   struct ram_type ram;
   retro_ctx_memory_info_t mem_info;
   struct savefile_slot *s;
   struct savefile_note *note;
   void *buf        = NULL;
   bool success     = false;

   if (!content_get_memory(console, &mem_info, &ram, slot))
      return false;

   /* On first run of content, SRAM file will
    * not exist. This is a common enough occurrence
    * that we should check before attempting to
    * invoke the relevant read_file() function */
   if (!ram.path || !*ram.path)
      return false;
   s        = savefile_slot_get(console, slot);
   s->noted = false;
   there    = *asked ? path_presence_soon(ram.path) : path_presence(ram.path);
   *asked   = true;
   if (there <= 0)
   {
      if (there < 0)
         savefile_unread(console, slot, ram.path, there);
      else
      {
         s->unread     = false;
         s->file.crc   = 0;
         s->file.size  = 0;
         s->file.state = SAVEFILE_FILE_NONE;
      }
      goto end;
   }

#if defined(HAVE_COMPRESSION)
   /* Always use RZIP interface when reading SRAM
    * files - this will automatically handle uncompressed
    * data */
   if (!rzipstream_read_file(ram.path, &buf, &rc))
#else
   if (!filestream_read_file(ram.path, &buf, &rc))
#endif
   {
      savefile_unread(console, slot, ram.path, there);
      goto end;
   }
   s->unread = false;
   savefile_file_set(&s->file, buf, rc > 0 ? (size_t)rc : 0);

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

end:
   if ((note = savefile_note_read(ram.path)))
   {
      success |= savefile_note_load(s, ram.path, note, &mem_info);
      free(note);
   }
   return success;
}

static void savefile_recovered(const char *save, const char *path)
{
   char msg[1024];
   size_t _len = snprintf(msg, sizeof(msg),
         msg_hash_to_str(MSG_SAVE_WRITE_RECOVERED_TO),
         path_basename(save), path);
   if (_len >= sizeof(msg))
      _len = sizeof(msg) - 1;
   runloop_msg_queue_push(msg, _len, 2, 360, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
}

/* Writes a save beside the one before it, and only when it is whole and
 * on the disk in its place: a crash or a power loss leaves the old one */
static bool savefile_write(const char *path, const void *data, int64_t len,
      bool compress)
{
   char tmp_path[PATH_MAX_LENGTH];
   bool ok;
   if (!filestream_atomic_temp_name(tmp_path, sizeof(tmp_path), path))
      return false;
#if defined(HAVE_COMPRESSION)
   if (compress)
      ok = rzipstream_write_file(tmp_path, data, len);
   else
#else
   (void)compress;
#endif
      ok = filestream_write_file(tmp_path, data, len);
   return content_finish_tmp(path, ok && path_sync(tmp_path));
}

/**
 * dump_to_file_desperate:
 * @save         : the save that could not be written, to tell the player.
 * @console      : session console of the data, 0 without a session
 * @data         : pointer to data buffer.
 * @size         : size of @data.
 * @type         : type of file to be saved.
 * @slot         : the save's record, to note the file for its next load
 *
 * Attempt to save valuable RAM data somewhere: beside the config file,
 * which a player can reach on every system, or else in the application's
 * data folder.
 **/
static bool dump_to_file_desperate(const char *save, unsigned console,
      const void *data, size_t len, unsigned type,
      struct savefile_slot *slot)
{
   char name[80];
   char path[PATH_MAX_LENGTH + 256 + 32];
   unsigned i, n;
   size_t _len;
   time_t time_;
   struct tm tm_;
   const char *config = path_get(RARCH_PATH_CONFIG);

   /* rtime_localtime leaves tm_ unwritten when localtime() fails */
   memset(&tm_, 0, sizeof(tm_));
   time(&time_);
   rtime_localtime(&time_, &tm_);
   _len     = strlcpy_lit(name, "RetroArch-recovery-", sizeof(name));
   if (console)
      _len += snprintf(name + _len, sizeof(name) - _len, "P%u-", console + 1);
   _len    += snprintf(name + _len, sizeof(name) - _len, "%u-", type);
   strftime(name + _len, sizeof(name) - _len, "%Y-%m-%d-%H-%M-%S", &tm_);

   for (i = 0; i < 2; i++)
   {
      if (i)
      {
         if (!fill_pathname_application_data(path, sizeof(path)))
            break;
      }
      else if (config && *config && !path_is_share(config))
         fill_pathname_basedir(path, config, sizeof(path));
      else
         continue;

      _len  = fill_pathname_slash(path, sizeof(path));
      _len += strlcpy(path + _len, name, sizeof(path) - _len);
      for (n = 2; n < 100 && path_is_valid(path); n++)
         snprintf(path + _len, sizeof(path) - _len, "-%u", n);
      if (n == 100)
         continue;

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
         if (save && *save)
         {
            savefile_note_write(slot, save, path);
            savefile_recovered(save, path);
         }
         return true;
      }
      /* what a full disk took of it */
      filestream_delete(path);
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
   struct savefile_slot *s;
   int there = 0;

   if (!content_get_memory(console, &mem_info, &ram, slot))
      return false;
   s         = savefile_slot_get(console, slot);

   /* A share that is away is not asked again for each step below */
   if (ram.path && *ram.path && (there = path_presence(ram.path)) < 0)
      goto fail;

   /* Quick check: if the file already exists and matches
    * current memory contents, skip the write entirely.
    * This is the common case when autosave has been running. */
   if (there)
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
         savefile_file_set(&s->file, mem_info.data, mem_info.size);
         savefile_saved(s, ram.path);
         return true;
      }
   }

   /* Not read as it was loaded, but the one the game went on from */
   if (there && s->unread && savefile_is_expected(s, ram.path))
      s->unread = false;

   /* An unread one on a share stays, whatever its size */
   if (there && !(s->unread && path_is_share(ram.path)))
   {
      if ((there = savefile_larger_holds(ram.path, mem_info.data,
                  mem_info.size)) < 0)
         goto fail;
      if (there)
      {
         RARCH_LOG("[SRAM] \"%s\" is larger, and starts with the same (unchanged, skipping write).\n",
               ram.path);
         return true;
      }
   }

   RARCH_LOG("[SRAM] %s #%u %s \"%s\".\n",
         msg_hash_to_str(MSG_SAVING_RAM_TYPE),
         ram.type,
         msg_hash_to_str(MSG_TO),
         ram.path);

   if (s->unread)
   {
      if (!savefile_keep_unread(ram.path))
         goto fail;
      s->unread = false;
   }

   if (!savefile_write(ram.path, mem_info.data, mem_info.size, compress))
      goto fail;

   RARCH_LOG("[SRAM] %s \"%s\".\n",
         msg_hash_to_str(MSG_SAVED_SUCCESSFULLY_TO),
         ram.path);
   savefile_file_set(&s->file, mem_info.data, mem_info.size);
   savefile_saved(s, ram.path);

   return true;

fail:
   RARCH_ERR("[SRAM] %s.\n",
         msg_hash_to_str(MSG_FAILED_TO_SAVE_SRAM));
   RARCH_WARN("[SRAM] Attempting to recover...\n");

   /* In case the file could not be written to,
    * the fallback function 'dump_to_file_desperate'
    * will be called. */
   if (!dump_to_file_desperate(ram.path, console,
            mem_info.data, mem_info.size, ram.type, s))
   {
      const char *msg = msg_hash_to_str(MSG_FAILED_TO_SAVE_SRAM);
      RARCH_WARN("[SRAM] Failed. Cannot recover save file.\n");
      runloop_msg_queue_push(msg, strlen(msg), 2, 360, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   }
   return false;
}

/* content_save_ram_file() with the slot's autosave kept off the file */
static bool content_save_ram_file_locked(unsigned console, unsigned slot,
      bool compress)
{
#ifdef HAVE_THREADS
   autosave_t *autosave = autosave_hold(console, slot);
#endif
   bool ret             = content_save_ram_file(console, slot, compress);
#ifdef HAVE_THREADS
   autosave_release(autosave);
#endif
   return ret;
}

bool event_save_files(bool is_sram_used, bool compress_files,
      const char *path_cheat_database, const char *path_cheat_user)
{
   unsigned i;
   unsigned console;
   struct savefile_list **files;
   bool saved = true;
   bool ret   = task_save_files && is_sram_used;
   for (console = 0; console < save_console_end(); console++)
      if (     ret
            && (files = save_console_files(console))
            && *files)
         for (i = 0; i < (*files)->count; i++)
            if (!content_save_ram_file_locked(console, i, compress_files))
               saved = false;
#ifdef HAVE_CHEATS
   /* Last: they can do without a wait for a share that is gone */
   cheat_manager_save_game_specific_cheats(path_cheat_database,
         path_cheat_user);
#endif
   return ret && saved;
}

bool event_load_save_files_console(unsigned console,
      bool is_sram_load_disabled)
{
   unsigned i;
   bool ret                   = false;
   bool asked                 = false;
   struct savefile_list **files = save_console_files(console);

   if (!files || !*files || is_sram_load_disabled)
      return false;

   for (i = 0; i < (*files)->count; i++)
      ret |= content_load_ram_file(console, i, &asked);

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

/* Whether @name is a state of @base: its slots, and the automatic one */
static bool savestate_name_is_of(const char *name, const char *base, size_t len)
{
   if (strncmp(name, base, len))
      return false;
   name += len;
   if (string_is_equal(name, ".auto"))
      return true;
   while (*name >= '0' && *name <= '9')
      name++;
   return !*name;
}

/* Puts the newest state of the one at @path, in the same folder, there
 * instead. False when there is none. */
static bool savestate_newest(char *path, size_t len, int64_t *date)
{
   char base[NAME_MAX_LENGTH];
   char best[NAME_MAX_LENGTH];
   char slash;
   struct RDIR *dir;
   char *name      = (char*)path_basename_nocompression(path);
   size_t base_len = strlcpy(base, name, sizeof(base));

   *date   = 0;
   *best   = '\0';
   if (base_len >= sizeof(base) || name == path)
      return false;
   slash    = name[-1];
   name[-1] = '\0';
   dir      = retro_opendir_include_hidden(path, true);
   name[-1] = slash;
   if (!dir)
      return false;
   while (retro_readdir(dir))
   {
      int64_t     when;
      const char *entry = retro_dirent_get_name(dir);
      if (     savestate_name_is_of(entry, base, base_len)
            && strlcpy(name, entry, len - (name - path)) < len - (name - path)
            && path_get_mtime(path, &when) && when > *date)
      {
         *date = when;
         strlcpy(best, entry, sizeof(best));
      }
   }
   retro_closedir(dir);
   strlcpy(name, best, len - (name - path));
   return *best != '\0';
}

void content_saves_elsewhere_check(void)
{
   unsigned i;
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   size_t size                 = PATH_MAX_LENGTH;
   char *paths                 = (char*)malloc(3 * PATH_MAX_LENGTH);
   if (!paths)
      return;

   for (i = 0; i < 2; i++)
   {
      int64_t date, used_date;
      size_t _len;
      int there;
      char *other           = paths;
      char *used            = paths + size;
      char *msg             = paths + 2 * size;
      const char *path      = i ? runloop_st->name.savestate
                                : runloop_st->name.savefile;
      const char *dir       = dir_get_ptr(i ? RARCH_DIR_SAVESTATE
                                            : RARCH_DIR_SAVEFILE);
      const char *def       = g_defaults.dirs[i ? DEFAULT_DIR_SAVESTATE
                                                : DEFAULT_DIR_SRAM];
      size_t dir_len        = dir ? strlen(dir) : 0;

      while (dir_len && PATH_CHAR_IS_SLASH(dir[dir_len - 1]))
         dir_len--;
      if (     !dir_len || strncmp(path, dir, dir_len)
            || !PATH_CHAR_IS_SLASH(path[dir_len]))
         continue;

      /* Without a default they are with the content */
      if (def && *def)
         strlcpy(other, def, size);
      else
         fill_pathname_basedir(other,
               runloop_st->runtime_content_path_basename, size);
      if (!*other || path_is_share(other))
         continue;
      _len = strlen(other);
      while (_len && PATH_CHAR_IS_SLASH(other[_len - 1]))
         _len--;
      if (_len == dir_len && !strncmp(other, dir, _len))
         continue;
      if (_len + strlen(path + dir_len) >= size)
         continue;
      strlcpy(other + _len, path + dir_len, size - _len);

      if (i ? !savestate_newest(other, size, &date)
            : !path_get_mtime(other, &date))
         continue;

      /* The one of that name in the folder in use */
      fill_pathname_basedir(used, path, size);
      _len  = strlen(used);
      strlcpy(used + _len, path_basename_nocompression(other), size - _len);
      there = path_presence_soon(used);
      if (     there < 0
            || (there && (!path_get_mtime(used, &used_date)
                  || date <= used_date)))
         continue;

      RARCH_WARN("[Content] \"%s\" is newer than \"%s\", which is used.\n",
            other, used);
      strlcpy(msg, msg_hash_to_str(i ? MSG_SAVESTATE_NEWER_ELSEWHERE
               : MSG_SAVEFILE_NEWER_ELSEWHERE), size);
      strlcat(msg, " \"", size);
      strlcat(msg, other, size);
      strlcat(msg, "\"", size);
      _len = strlen(msg);
      runloop_msg_queue_push(msg, _len, 2, 360, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
   }
   free(paths);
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
 * The comparison ignores case on every platform, and which separator
 * a path has on Windows. A false positive
 * costs nothing beyond leaving a file alone for one more round, while
 * a false negative is the data loss this exists to prevent.
 *
 * The content's auto state is owned as long: the one saved at the close
 * replaces it.
 *
 * Returns: true if a loaded core owns @path.
 **/
bool content_savefile_is_live(const char *path)
{
   size_t i;
   unsigned console;
   const char *state, *rest;
   struct savefile_list **files;

   if (!task_save_files || string_is_empty(path))
      return false;

   for (console = 0; console < save_console_end(); console++)
      if ((files = save_console_files(console)) && *files)
         for (i = 0; i < (*files)->count; i++)
            if (     (rest = savefile_path_after(path, savefile_list_path(*files, i)))
                  && !*rest)
               return true;

   state = runloop_state_get_ptr()->name.savestate;
   return   *state
         && (rest = savefile_path_after(path, state))
         && string_is_equal_noncase(rest, ".auto");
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
   autosave_deinit_console(save->autosave, *save->files);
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


#ifdef HAVE_THREADS
/* Gives the recovery file of the note at @path to its save, when that is
 * still the one the session went on from. One that has changed is for
 * the next start of its game to tell of. */
static enum kept_result savefile_send_kept(const char *path, bool compress)
{
   int there;
   struct savefile_file now, file;
   int64_t len                = 0;
   void *buf                  = NULL;
   bool ok                    = false;
   enum kept_result ret       = KEPT_LEFT;
   struct savefile_note *note = (struct savefile_note*)calloc(1, sizeof(*note));

   if (!note)
      return ret;
   strlcpy(note->path, path, sizeof(note->path));
   if (!savefile_note_parse(note) || !path_is_share(note->save))
      goto end;

   ret       = KEPT_NO_ANSWER;
   now.crc   = 0;
   now.size  = 0;
   now.state = SAVEFILE_FILE_NONE;
   if ((there = path_presence(note->save)) < 0)
      goto end;
   if (there)
   {
#if defined(HAVE_COMPRESSION)
      ok = rzipstream_read_file(note->save, &buf, &len);
#else
      ok = filestream_read_file(note->save, &buf, &len);
#endif
      if (!ok)
         goto end;
      savefile_file_set(&now, buf, (size_t)len);
      free(buf);
      buf = NULL;
   }

   ret = KEPT_LEFT;
   if (!filestream_read_file(note->recovery, &buf, &len) || len <= 0)
      goto end;
   savefile_file_set(&file, buf, (size_t)len);
   if (!(ok = savefile_file_is(&now, &file)))
   {
      if (!savefile_file_is(&now, &note->file))
         goto end;
      ok = savefile_write(note->save, buf, len, compress);
   }
   ret = KEPT_NO_ANSWER;
   if (ok)
   {
      RARCH_LOG("[SRAM] \"%s\" now has what was in \"%s\".\n",
            note->save, note->recovery);
      savefile_note_drop(note, true);
      ret = KEPT_SENT;
   }

end:
   free(buf);
   free(note);
   return ret;
}

static bool kept_sender_quitting(void *data)
{
   return retro_atomic_load_acquire_int(
         &((struct kept_sender*)data)->quit) != 0;
}

/* One round. False when something is left that is to go to its share. */
static bool kept_sender_round(struct kept_sender *st)
{
   unsigned kind;
   bool ret   = true;
   char *path = (char*)malloc(PATH_MAX_LENGTH);

   for (kind = 0; path && ret && kind < KEPT_KINDS; kind++)
   {
      size_t dir_len   = strlcpy(path, st->dirs[kind], PATH_MAX_LENGTH);
      const char *ext  = kind == KEPT_PLAY_TIME
            ? FILE_PATH_RUNTIME_EXTENSION : ".txt";
      struct RDIR *dir = dir_len && path_is_directory(path)
            ? retro_opendir(path) : NULL;
      while (     dir && ret && !kept_sender_quitting(st)
               && retro_readdir(dir))
      {
         enum kept_result sent;
         const char *name = retro_dirent_get_name(dir);
         size_t _len      = strlen(name);
         if (     !string_ends_with(name, ext)
               || strlcpy(path + dir_len, name, PATH_MAX_LENGTH - dir_len)
                  >= PATH_MAX_LENGTH - dir_len)
            continue;
         if (kind == KEPT_SAVES)
            sent = savefile_send_kept(path, st->compress);
         else if (kind == KEPT_PLAY_TIME)
            sent = runtime_log_send_aside(path);
         else
         {
            path[dir_len + _len - STRLEN_CONST(".txt")] = '\0';
            sent = content_send_kept_state(path, st->show_hidden,
                  st->max_keep);
         }
         /* The others would wait for the same share */
         ret = sent != KEPT_NO_ANSWER;
      }
      if (dir)
         retro_closedir(dir);
   }
   free(path);
   return ret;
}

static void kept_sender_thread(void *data)
{
   struct kept_sender *st = (struct kept_sender*)data;
   unsigned secs          = 30;
   /* A game that starts does not wait for a share that is silent */
   vfs_cancel_t scope;

   share_cancel_begin(&scope, kept_sender_quitting, st);

   while (!kept_sender_quitting(st) && !kept_sender_round(st))
   {
      int key = retro_eventcount_prepare_wait(&st->ec);
      if (kept_sender_quitting(st))
         retro_eventcount_cancel_wait(&st->ec);
      else
         retro_eventcount_commit_wait_timeout(&st->ec, key,
#if defined(_MSC_VER) && _MSC_VER <= 1200
               secs * 1000000
#else
               secs * 1000000LL
#endif
               );
      /* A share that is off for the night is not asked twice a minute */
      if (secs < 480)
         secs *= 2;
   }
   share_cancel_end();
}

void kept_sender_start(void)
{
   static const char *const names[KEPT_KINDS] = {
      "saves_unsaved", "states_unsaved", "runtime_unsaved"
   };
   unsigned i;
   bool any               = false;
   settings_t *settings   = config_get_ptr();
   struct kept_sender *st;

   kept_sender_stop();
   if (!(st = (struct kept_sender*)calloc(1, sizeof(*st))))
      return;
   for (i = 0; i < KEPT_KINDS; i++)
   {
      if (fill_pathname_local_note(st->dirs[i], sizeof(st->dirs[i]),
               path_get(RARCH_PATH_CONFIG), names[i], "", ""))
         path_basedir(st->dirs[i]);
      else
         st->dirs[i][0] = '\0';
      any = any || (*st->dirs[i] && path_is_directory(st->dirs[i])
            && !path_is_empty_directory(st->dirs[i]));
   }
   /* The usual case: nothing is kept */
   if (any)
   {
#if defined(HAVE_COMPRESSION)
      st->compress    = settings->bools.save_file_compression;
#endif
      st->show_hidden = settings->bools.show_hidden_files;
      st->max_keep    = settings->uints.savestate_max_keep;
      retro_atomic_int_init(&st->quit, 0);
      if (retro_eventcount_init(&st->ec))
      {
         if ((st->thread = sthread_create(kept_sender_thread, st)))
         {
            kept_sender_st = st;
            return;
         }
         retro_eventcount_free(&st->ec);
      }
   }
   free(st);
}

void kept_sender_stop(void)
{
   struct kept_sender *st = kept_sender_st;
   if (!st)
      return;
   kept_sender_st = NULL;
   retro_atomic_store_release_int(&st->quit, 1);
   retro_eventcount_notify(&st->ec);
   sthread_join(st->thread);
   retro_eventcount_free(&st->ec);
   free(st);
}
#else
/* Without threads each goes as its game is next started */
void kept_sender_start(void) { }
void kept_sender_stop(void)  { }
#endif

#ifdef PATH_CAN_SYNC
/* Folders under folders, and the time it may all take */
#define SYNC_WRITTEN_DEPTH 8
#define SYNC_WRITTEN_USEC  500000

/* @path is the folder's, in a buffer of PATH_MAX_LENGTH, and is that again
 * after it */
static unsigned sync_written_in(char *path, int64_t since,
      retro_time_t until, unsigned depth)
{
   unsigned     synced = 0;
   size_t       _len   = strlen(path);
   struct RDIR *dir    = retro_opendir(path);

   if (!dir)
      return 0;
   if (!retro_dirent_error(dir))
      while (cpu_features_get_time_usec() < until && retro_readdir(dir))
      {
         int64_t     mtime = 0;
         const char *name  = retro_dirent_get_name(dir);
         bool        sub   = retro_dirent_is_dir(dir, NULL);
         if (     !strcmp(name, ".") || !strcmp(name, "..")
               || _len + strlen(name) + 2 > PATH_MAX_LENGTH
               || (sub && !depth))
            continue;
         path[_len] = PATH_DEFAULT_SLASH_C();
         strlcpy(path + _len + 1, name, PATH_MAX_LENGTH - _len - 1);
         if (sub)
            synced += sync_written_in(path, since, until, depth - 1);
         else if (   (  retro_dirent_stat(dir, NULL, &mtime)
                     || path_get_mtime(path, &mtime))
                  && mtime >= since)
         {
            if (!path_sync(path))
               RARCH_ERR("[Save] The disk did not take all of \"%s\".\n", path);
            synced++;
         }
         path[_len] = '\0';
      }
   retro_closedir(dir);
   return synced;
}
#endif

void savefile_sync_written(const char * const *dirs, size_t num, int64_t since)
{
#ifdef PATH_CAN_SYNC
   size_t       i, j;
   retro_time_t start = cpu_features_get_time_usec();
   char        *path  = (char*)malloc(PATH_MAX_LENGTH);
   if (!path)
      return;
   for (i = 0; i < num; i++)
   {
      unsigned synced;
      if (!dirs[i] || !*dirs[i] || path_is_share(dirs[i]))
         continue;
      for (j = 0; j < i && !(dirs[j] && string_is_equal(dirs[i], dirs[j])); j++);
      if (j < i || strlcpy(path, dirs[i], PATH_MAX_LENGTH) >= PATH_MAX_LENGTH)
         continue;
      /* dates are of two seconds on some disks */
      if ((synced = sync_written_in(path, since - 2,
                  start + SYNC_WRITTEN_USEC, SYNC_WRITTEN_DEPTH)))
         RARCH_LOG("[Save] Files of this session now on the disk, in \"%s\": %u.\n",
               dirs[i], synced);
   }
   free(path);
#else
   (void)dirs;
   (void)num;
   (void)since;
#endif
}
