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

#include <file/file_path.h>
#include <file/archive_file.h>
#include <retro_miscellaneous.h>
#include <compat/strl.h>
#include <string/stdstring.h>

#include "tasks_internal.h"
#include "../file_path_special.h"
#include "../msg_hash.h"

#define CALLBACK_ERROR_SIZE 4200

static int file_decompressed_target_file(const char *name,
      const char *valid_exts, const uint8_t *cdata,
      unsigned cmode, uint64_t csize, uint64_t size,
      uint32_t crc32, struct archive_extract_userdata *userdata)
{
   return 0;
}

/* path_mkdir() for an extraction target, remembering the last
 * directory it confirmed so a run of members in the same directory
 * costs one probe instead of one per member. */
static bool task_decompress_mkdir(decompress_state_t *dec, const char *dir)
{
   if (string_is_equal(dec->last_dir, dir))
      return true;
   if (!path_mkdir(dir))
      return false;
   strlcpy(dec->last_dir, dir, sizeof(dec->last_dir));
   return true;
}

/* task_decompress_mkdir() for the folder of @path, cut off at its last
 * separator in place and put back, as path_basedir() would leave it */
static bool task_decompress_mkdir_parent(decompress_state_t *dec,
      char *path)
{
   static const char here[] = { '.', PATH_DEFAULT_SLASH_C(), '\0' };
   bool ok;
   char saved;
   char *slash = find_last_slash(path);

   if (!slash)
      return task_decompress_mkdir(dec, here);
   saved    = slash[1];
   slash[1] = '\0';
   ok       = task_decompress_mkdir(dec, path);
   slash[1] = saved;
   return ok;
}

/* Rejects archive member names that could escape the intended
 * extraction directory ("Zip Slip"). Returns true if the name is
 * safe to concatenate onto a target-directory prefix. */
static bool archive_name_is_safe(const char *name)
{
   const char *p;
   const char *seg_start;

   if (!name || !*name)
      return false;

   /* Reject absolute paths in either Unix or Windows form. */
   if (name[0] == '/' || name[0] == '\\')
      return false;
   /* Reject drive-letter prefix e.g. "C:..." */
   if (name[1] == ':')
      return false;

   /* Reject any ".." path segment.  Treat both '/' and '\\' as
    * separators so Windows-authored archives can't traverse when
    * extracted on a POSIX host. */
   p = seg_start = name;
   for (;;)
   {
      char c = *p;
      if (c == '/' || c == '\\' || c == '\0')
      {
         if ((size_t)(p - seg_start) == 2
               && seg_start[0] == '.' && seg_start[1] == '.')
            return false;
         if (c == '\0')
            break;
         seg_start = p + 1;
      }
      p++;
   }
   return true;
}

static int file_decompressed_subdir(const char *name,
      const char *valid_exts,
      const uint8_t *cdata,
      unsigned cmode, uint64_t csize, uint64_t size,
      uint32_t crc32, struct archive_extract_userdata *userdata)
{
   char path[PATH_MAX_LENGTH];
   size_t _len;
   /* Reject empty names (strlen-1 OOB) and traversal attempts. */
   if (!archive_name_is_safe(name))
      return 1;
   _len = strlen(name);

   /* Look at last character. Ignore directories, go to next file. */
   if (name[_len - 1] == '/' || name[_len - 1] == '\\')
      return 1;

   /* Loop multiple subdirs */
   if (strchr(userdata->dec->subdir, '|'))
   {
      const char *subdir = userdata->dec->subdir;
      bool found         = false;

      while (*subdir)
      {
         const char *end = strchr(subdir, '|');
         size_t len      = end ? (size_t)(end - subdir) : strlen(subdir);

         if (strncmp(name, subdir, len) == 0
               && (name[len] == '/' || name[len] == '\\' || name[len] == '\0'))
         {
            found = true;
            break;
         }

         if (end)
            subdir = end + 1;
         else
            break;
      }

      if (!found)
         return 1;
   }
   else if (strstr(name, userdata->dec->subdir) != name)
      return 1;

   /* Remove desired subdir from the file path
    * if not extracting multiple subdirs */
   if (!strchr(userdata->dec->subdir, '|'))
      name += strlen(userdata->dec->subdir) + 1;

   fill_pathname_join_special(path,
         userdata->dec->target_dir, name, sizeof(path));

   /* Make directory */
   if (task_decompress_mkdir_parent(userdata->dec, path))
   {
      decompress_manifest_t *m = (decompress_manifest_t*)userdata->cb_data;

      if (m && decompress_manifest_unchanged(m, name, path, size, crc32))
         return 1;

      /* Start the decode rather than driving it to completion here.
       * Whatever is left is parked in the transfer and finished by
       * file_archive_parse_file_iterate() on later ticks, one slice
       * per tick, so a large member no longer holds the frame. */
      if (file_archive_perform_mode_start(path, valid_exts,
               cdata, cmode, csize, size, crc32, userdata) != -1)
      {
         if (m)
            decompress_manifest_begin(m, name, path, size, crc32);
         return 1;
      }
   }

   userdata->dec->callback_error = (char*)malloc(CALLBACK_ERROR_SIZE);
   /* NULL-check: the strlcpy below NULL-derefs on OOM.  The
    * downstream task_set_error calls (lines 246, 274, 304) accept
    * NULL, so skipping the error-string population leaves the task
    * with a NULL error and the user sees no 'Failed to deflate'
    * message - which is strictly better than segfaulting.  Any
    * subsequent 'if (dec->callback_error)' downstream is already
    * NULL-safe. */
   if (userdata->dec->callback_error)
   {
      _len  = strlcpy_lit(userdata->dec->callback_error,
            "Failed to deflate ",
            CALLBACK_ERROR_SIZE);
      _len += strlcpy(
            userdata->dec->callback_error + _len,
            path,
            CALLBACK_ERROR_SIZE - _len);
      userdata->dec->callback_error[  _len] = '.';
      userdata->dec->callback_error[++_len] = '\n';
      userdata->dec->callback_error[++_len] = '\0';
   }

   return 0;
}

static int file_decompressed(const char *name, const char *valid_exts,
   const uint8_t *cdata, unsigned cmode, uint64_t csize, uint64_t size,
   uint32_t crc32, struct archive_extract_userdata *userdata)
{
   char path[PATH_MAX_LENGTH];
   decompress_state_t *dec = userdata->dec;
   size_t _len;
   /* Reject empty names (strlen-1 OOB) and traversal attempts. */
   if (!archive_name_is_safe(name))
      return 1;
   _len = strlen(name);
   /* Look at last character. Ignore directories, go to next file. */
   if (name[_len - 1] == '/' || name[_len - 1] == '\\')
      return 1;
   fill_pathname_join_special(path, dec->target_dir, name, sizeof(path));

   /* Make directory */
   if (task_decompress_mkdir_parent(dec, path))
   {
      decompress_manifest_t *m = (decompress_manifest_t*)userdata->cb_data;

      if (m && decompress_manifest_unchanged(m, name, path, size, crc32))
         return 1;

      /* Started, not completed; see the twin in file_archived. */
      if (file_archive_perform_mode_start(path, valid_exts,
               cdata, cmode, csize, size, crc32, userdata) != -1)
      {
         if (m)
            decompress_manifest_begin(m, name, path, size, crc32);
         return 1;
      }
   }

   dec->callback_error = (char*)malloc(CALLBACK_ERROR_SIZE);
   /* NULL-check: see twin in file_archived for reasoning. */
   if (dec->callback_error)
   {
      _len  = strlcpy_lit(dec->callback_error, "Failed to deflate ",
              CALLBACK_ERROR_SIZE);
      _len += strlcpy(dec->callback_error + _len,
              path, CALLBACK_ERROR_SIZE     - _len);
      dec->callback_error[  _len] = '.';
      dec->callback_error[++_len] = '\n';
      dec->callback_error[++_len] = '\0';
   }

   return 0;
}

static void task_decompress_handler_finished(retro_task_t *task,
      decompress_state_t *dec)
{
   uint8_t flg;
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
   flg = task_get_flags(task);

   if (!task_get_error(task) && ((flg & RETRO_TASK_FLG_CANCELLED) > 0))
      task_set_error(task, strdup("Task canceled"));

   /* On a cancel or failure too, so the next run resumes after the
    * members this one finished */
   decompress_manifest_save(
         (decompress_manifest_t*)dec->userdata->cb_data,
         !task_get_error(task));

   if (!task_get_error(task))
   {
      decompress_task_data_t *data =
         (decompress_task_data_t*)calloc(1, sizeof(*data));

      /* The completion callback owns 'data' and frees both it and
       * data->source_file, so it is handed a copy of the path
       * rather than the state's own buffer: dec->source_file must
       * stay live until the task is fully retired (see the note
       * below).  On allocation failure a task error is set instead,
       * so downstream consumers see a clean error state (a NULL
       * task_data, which they all check) rather than partial
       * success. */
      if (data)
         data->source_file = strdup(dec->source_file);
      if (data && data->source_file)
         task_set_data(task, data);
      else
      {
         free(data);
         task_set_error(task, strdup("Out of memory"));
      }
   }

   /* Deliberately NOT freeing 'dec' (task->state) here.
    *
    * This runs on the worker thread, inside the task handler, with
    * no queue lock held: the task is still sitting in the running
    * queue at this point, and after the handler returns it stays
    * reachable through the finished and retiring lists until the
    * main thread fully retires it - many frames later.
    * task_decompress_finder() dereferences task->state->source_file
    * on every candidate whose handler matches, so freeing the state
    * here left it dangling for that entire window, and any
    * task_push_decompress() racing a finishing extraction - e.g.
    * cb_generic_download pushing the next archive from within
    * task_queue gather while the previous one retires - called
    * strcmp() on freed memory: a hard SIGSEGV.  (Same bug and same
    * fix as task_http.c's finder; see the note at the end of
    * task_http_transfer_handler().)
    *
    * Teardown now happens in task_decompress_cleanup(), which the
    * task queue calls during retirement, after the task has been
    * pruned from every list and is no longer findable. */
}

static void task_decompress_cleanup(retro_task_t *task)
{
   decompress_state_t *dec = (decompress_state_t*)task->state;

   if (!dec)
      return;
   /* Cleared first so that a finder which somehow still reaches
    * this task sees no state rather than a stale pointer. */
   task->state = NULL;

   free(dec->callback_error);
   decompress_manifest_free(
         (decompress_manifest_t*)dec->userdata->cb_data);
}

/* Steps the archive under the shared per-frame I/O window: as many
 * members as fit, at least one.  A walk that ends on a failure the
 * member callback did not report - a member that fails to decode or
 * to write after it was started - is reported here. */
static int task_decompress_iterate(decompress_state_t *dec,
      file_archive_file_cb file_cb)
{
   nbio_budget_t b;
   int ret = 0;
   bool ok = true;

   task_nbio_slice_open(&b);
   while (task_nbio_slice_within_budget(&b, 0, 0))
   {
      if ((ret = file_archive_parse_file_iterate(&dec->archive,
               &ok, dec->source_file,
               dec->valid_ext, file_cb, dec->userdata)) != 0)
         break;
   }
   task_nbio_slice_close(&b);

   if (!ok)
   {
      /* Told here, as the task reports the failure only when it has
       * the memory for the message */
      decompress_manifest_abort(
            (decompress_manifest_t*)dec->userdata->cb_data);
      if (!dec->callback_error)
         dec->callback_error = strdup(
               msg_hash_to_str(MSG_DECOMPRESSION_FAILED));
   }

   return ret;
}

/* The state is first so task->state remains a decompress_state_t.
 * The context and all request strings live until the last finder leaves. */
struct task_decompress_storage
{
   decompress_state_t state;
   struct archive_extract_userdata userdata;
   file_archive_file_cb member_cb;
};

static void task_decompress_handler(retro_task_t *task)
{
   struct task_decompress_storage *storage =
         (struct task_decompress_storage*)task->state;
   decompress_state_t *dec = &storage->state;
   int ret;
   uint8_t flg;

   /* The archive iterator initializes userdata->archive_path once. */
   ret = task_decompress_iterate(dec, storage->member_cb);

   task_set_progress(task,
         file_archive_parse_file_progress(&dec->archive));

   flg = task_get_flags(task);

   if (((flg & RETRO_TASK_FLG_CANCELLED) > 0) || ret != 0)
   {
      task_set_error(task, dec->callback_error);
      /* Ownership of the buffer moved to task->error (freed at
       * retirement); cleared so task_decompress_cleanup() does
       * not free it a second time. */
      dec->callback_error = NULL;
      file_archive_parse_file_iterate_stop(&dec->archive);

      task_decompress_handler_finished(task, dec);
   }
}

static bool task_decompress_finder(
      retro_task_t *task, void *user_data)
{
   decompress_state_t *dec = (decompress_state_t*)task->state;
   if (task->handler != task_decompress_handler)
      return false;
   /* The state stays attached until the queue retires the task
    * (task_decompress_cleanup), so a finished-but-not-yet-retired
    * extraction still matches here.  That is deliberate: find()
    * must stay truthful for the whole window or a duplicate
    * extraction could be pushed against the same destination.  The
    * NULL checks are belt-and-braces for a task whose cleanup has
    * already run. */
   if (!dec || !dec->source_file)
      return false;
   return !strcmp(dec->source_file, (const char*)user_data);
}

bool task_check_decompress(const char *source_file)
{
   task_finder_data_t find_data;

   /* Prepare find parameters */
   find_data.func     = task_decompress_finder;
   find_data.userdata = (void *)source_file;

   /* Return whether decompressing is in progress or not */
   return task_queue_find(&find_data);
}

static retro_task_t *task_decompress_alloc(const char *source,
      const char *dir, const char *filter, const char *subdir,
      const char *target)
{
   retro_task_t *task;
   struct task_decompress_storage *storage;
   decompress_state_t *dec;
   const char *args[4];
   char *copies[4];
   size_t lengths[4];
   size_t bytes = sizeof(*storage);
   char *dst;
   unsigned i;

   args[0] = source;
   args[1] = dir;
   args[2] = filter;
   args[3] = subdir ? subdir : target;
   for (i = 0; i < 4; i++)
   {
      size_t len = args[i] ? strlen(args[i]) + 1 : 0;
      if (len > (size_t)-1 - bytes)
         return NULL;
      lengths[i] = len;
      bytes += len;
   }

   if (!(task = task_init_with_state(bytes)))
      return NULL;
   storage = (struct task_decompress_storage*)task->state;
   memset(storage, 0, sizeof(*storage));
   dec = &storage->state;
   dec->userdata = &storage->userdata;
   dec->userdata->dec = dec;
   dec->archive.type = ARCHIVE_TRANSFER_INIT;

   dst = (char*)(storage + 1);
   for (i = 0; i < 4; i++)
   {
      copies[i] = NULL;
      if (lengths[i])
      {
         copies[i] = dst;
         memcpy(dst, args[i], lengths[i]);
         dst += lengths[i];
      }
   }
   dec->source_file = copies[0];
   dec->target_dir  = copies[1];
   dec->valid_ext   = copies[2];
   if (subdir)
      dec->subdir = copies[3];
   else
      dec->target_file = copies[3];
   storage->member_cb = subdir ? file_decompressed_subdir
         : target ? file_decompressed_target_file : file_decompressed;
   return task;
}

static void *task_push_decompress_internal(
      const char *source_file,
      const char *target_dir,
      const char *target_file,
      const char *subdir,
      const char *valid_ext,
      retro_task_callback_t cb,
      void *user_data,
      void *frontend_userdata,
      bool mute,
      bool skip_unchanged)
{
   const char *label, *base;
   size_t label_len, base_len;
   const char *ext            = NULL;
   decompress_state_t *s      = NULL;
   retro_task_t *t            = NULL;
   if (!target_dir || !*target_dir || !source_file || !*source_file)
      return NULL;
   ext = path_get_extension(source_file);
   /* ZIP or APK only */
   if (
         !path_is_valid(source_file) ||
         (
             strcasecmp(ext, "zip") != 0
          && strcasecmp(ext, "apk") != 0
#ifdef HAVE_7ZIP
          && strcasecmp(ext, "7z")  != 0
#endif
#ifdef HAVE_RZSTD
          && strcasecmp(ext, "zst") != 0
#endif
#ifdef HAVE_RBZIP2
          && strcasecmp(ext, "bz2") != 0
#endif
#ifdef HAVE_RRAR
          && strcasecmp(ext, "rar") != 0
#endif
         )
      )
      return NULL;
   if (!valid_ext || !valid_ext[0])
      valid_ext   = NULL;
   if (task_check_decompress(source_file))
      return NULL;
   if (!(t = task_decompress_alloc(source_file, target_dir, valid_ext,
            subdir && *subdir ? subdir : NULL,
            target_file && *target_file ? target_file : NULL)))
      return NULL;
   s = (decompress_state_t*)t->state;
   /* Only ZIP members are sure to come with a CRC */
   if (     skip_unchanged
         && (!target_file || !*target_file)
         && (  strcasecmp(ext, "zip") == 0
            || strcasecmp(ext, "apk") == 0))
      s->userdata->cb_data = decompress_manifest_new(target_dir,
            source_file);
   t->frontend_userdata= frontend_userdata;
   t->handler          = task_decompress_handler;
   /* Releases resources in t->state; must run at retirement, not at FINISHED
    * time - see the note in task_decompress_handler_finished(). */
   t->cleanup          = task_decompress_cleanup;
   t->callback         = cb;
   t->user_data        = user_data;
   /* Build the separately owned title once, retaining the old limit. */
   label     = msg_hash_to_str(MSG_EXTRACTING);
   base      = path_basename(source_file);
   label_len = strlen(label);
   base_len  = strlen(base);
   if (label_len > PATH_MAX_LENGTH - 3)
      label_len = PATH_MAX_LENGTH - 3;
   if (base_len > PATH_MAX_LENGTH - 3 - label_len)
      base_len = PATH_MAX_LENGTH - 3 - label_len;
   if (!(t->title = (char*)malloc(label_len + base_len + 3)))
      goto error;
   memcpy(t->title, label, label_len);
   memcpy(t->title + label_len, ": ", 2);
   memcpy(t->title + label_len + 2, base, base_len);
   t->title[label_len + 2 + base_len] = '\0';
   t->flags           |=  RETRO_TASK_FLG_ALTERNATIVE_LOOK;
   if (mute)
      t->flags        |=  RETRO_TASK_FLG_MUTE;
   else
      t->flags        &= ~RETRO_TASK_FLG_MUTE;
   task_queue_push(t);
   return t;
error:
   task_decompress_cleanup(t);
   free(t);
   return NULL;
}

void *task_push_decompress(
      const char *source_file,
      const char *target_dir,
      const char *target_file,
      const char *subdir,
      const char *valid_ext,
      retro_task_callback_t cb,
      void *user_data,
      void *frontend_userdata,
      bool mute)
{
   return task_push_decompress_internal(source_file, target_dir,
         target_file, subdir, valid_ext, cb, user_data,
         frontend_userdata, mute, false);
}

void *task_push_decompress_skip_unchanged(
      const char *source_file,
      const char *target_dir,
      const char *target_file,
      const char *subdir,
      const char *valid_ext,
      retro_task_callback_t cb,
      void *user_data,
      void *frontend_userdata,
      bool mute)
{
   return task_push_decompress_internal(source_file, target_dir,
         target_file, subdir, valid_ext, cb, user_data,
         frontend_userdata, mute, true);
}
