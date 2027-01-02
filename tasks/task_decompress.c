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

static int file_decompressed_target_file(const char *name,
      const char *valid_exts, const uint8_t *cdata,
      unsigned cmode, uint64_t csize, uint64_t size,
      uint32_t crc32, struct archive_extract_userdata *userdata)
{
   return 0;
}

/* Rejects archive member names that could escape the intended
 * extraction directory ("Zip Slip"). Returns true if the name is
 * safe to concatenate onto a target-directory prefix. */
static bool archive_name_is_safe(const char *name, size_t *len)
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
   *len = (size_t)(p - name);
   return true;
}

/* The destination prefix is fixed for this task. Pack up to four
 * confirmed parent suffixes in last_dir, newest last. Equal offsets
 * represent the extraction root. */
struct task_decompress_dirs
{
   size_t prefix_len;
   unsigned offsets[5]; /* offsets[0] stays zero */
   unsigned count;
};

/* The state is first so task->state remains a decompress_state_t.
 * The context and all request strings live until the last finder leaves. */
struct task_decompress_storage
{
   decompress_state_t state;
   struct archive_extract_userdata userdata;
   /* No further member callbacks run after the iterator finishes. */
   union
   {
      struct task_decompress_dirs dirs;
      decompress_task_data_t result;
   } phase;
};

static bool task_decompress_mkdir_parent(struct task_decompress_storage *storage,
      char *path)
{
   static const char here[] = { '.', PATH_DEFAULT_SLASH_C(), '\0' };
   struct task_decompress_dirs *dirs = &storage->phase.dirs;
   char *cache = storage->state.last_dir;
   char *suffix = path + dirs->prefix_len;
   char *slash = find_last_slash(path);
   size_t len, used;
   unsigned i;
   bool ok;
   char saved;

   if (!slash)
      return path_mkdir(here);
   if (slash + 1 < suffix)
      suffix = path; /* truncated destination prefix */
   len = (size_t)(slash + 1 - suffix);
   for (i = dirs->count; i; i--)
   {
      size_t start = dirs->offsets[i - 1];
      if (dirs->offsets[i] - start == len
            && !memcmp(cache + start, suffix, len))
         return true;
   }

   saved    = slash[1];
   slash[1] = '\0';
   ok       = path_mkdir(path);
   slash[1] = saved;
   if (!ok)
      return false;

   /* A long suffix can use the whole existing buffer. A miss after
    * filling it starts a new group without moving any older names. */
   used = dirs->offsets[dirs->count];
   if (dirs->count + 1 == ARRAY_SIZE(dirs->offsets)
         || len > sizeof(storage->state.last_dir) - used)
   {
      dirs->count = 0;
      used = 0;
   }
   memcpy(cache + used, suffix, len);
   dirs->offsets[++dirs->count] = (unsigned)(used + len);
   return true;
}

/* A single directory is stripped. A list keeps the matching path
 * intact so the selected trees remain separate. */
static const char *task_decompress_filter(const char *name,
      size_t *name_len, const char *subdir)
{
   const char *end = strchr(subdir, '|');
   if (!end)
   {
      size_t len = strlen(subdir);
      if (len >= *name_len || (name[len] != '/' && name[len] != '\\')
            || memcmp(name, subdir, len))
         return NULL;
      *name_len -= len + 1;
      return name + len + 1;
   }

   for (;;)
   {
      size_t len = end ? (size_t)(end - subdir) : strlen(subdir);
      if (len <= *name_len
            && (name[len] == '/' || name[len] == '\\' || !name[len])
            && !memcmp(name, subdir, len))
         return name;
      if (!end || !end[1])
         return NULL;
      subdir = end + 1;
      end    = strchr(subdir, '|');
   }
}

/* Names the member at pending_path, and whether it is the archive or the
 * disk that it failed on. Without the memory for that, the caller's. */
static void task_decompress_member_error(decompress_state_t *dec,
      bool write_failed)
{
   const char *why  = msg_hash_to_str(write_failed
         ? MSG_EXTRACTION_WRITE_FAILED : MSG_DECOMPRESSION_FAILED);
   const char *path = dec->archive.pending_path;
   size_t len;
   if (dec->callback_error || !why)
      return;
   len = strlen(why) + strlen(path) + sizeof(" \"\"");
   if ((dec->callback_error = (char*)malloc(len)))
      snprintf(dec->callback_error, len, "%s \"%s\"", why, path);
}

static int file_decompressed(const char *name, const char *valid_exts,
   const uint8_t *cdata, unsigned cmode, uint64_t csize, uint64_t size,
   uint32_t crc32, struct archive_extract_userdata *userdata)
{
   decompress_state_t *dec = userdata->dec;
   struct task_decompress_storage *storage =
         (struct task_decompress_storage*)dec;
   decompress_manifest_t *m = (decompress_manifest_t*)userdata->cb_data;
   char *path = dec->archive.pending_path;
   bool truncated;
   size_t prefix = storage->phase.dirs.prefix_len;
   size_t len;
   bool made;

   if (!archive_name_is_safe(name, &len))
      return 1;
   if (name[len - 1] == '/' || name[len - 1] == '\\')
      return 1;
   if (dec->subdir && !(name = task_decompress_filter(name, &len, dec->subdir)))
      return 1;

   /* The iterator drains a parked member before dispatching another.
    * Write only the suffix and let the backend keep this same path. */
   if (m)
      decompress_manifest_commit(m);
   truncated = len >= sizeof(dec->archive.pending_path) - prefix;
   if (truncated)
      len = sizeof(dec->archive.pending_path) - prefix - 1;
   memcpy(path + prefix, name, len);
   path[prefix + len] = '\0';

   /* A matching member already exists. Only prepare the parent on
    * a miss. The manifest borrows pending_path through the decode. */
   if (m && decompress_manifest_prepare(m, truncated ? name : path + prefix,
            truncated ? 0 : len, path, size, crc32))
      return 1;

   made = task_decompress_mkdir_parent(storage, path);
   if (     made
         && file_archive_perform_mode_start(path, valid_exts,
               cdata, cmode, csize, size, crc32, userdata) != -1)
   {
      if (m && truncated)
         decompress_manifest_begin(m, name, path, size, crc32);
      return 1;
   }
   decompress_manifest_abort(m);
   task_decompress_member_error(dec, !made || dec->archive.write_failed);
   return 0;
}

static void task_decompress_handler_finished(retro_task_t *task,
      struct task_decompress_storage *storage)
{
   decompress_state_t *dec = &storage->state;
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

   /* The callback borrows the same path the finder reads. Neither
    * the result nor the path needs a separate allocation. */
   if (!task_get_error(task))
   {
      storage->phase.result.source_file = dec->source_file;
      task_set_data(task, &storage->phase.result);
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
      if (dec->archive.write_failed)
         task_decompress_member_error(dec, true);
      if (!dec->callback_error)
         dec->callback_error = strdup(
               msg_hash_to_str(MSG_DECOMPRESSION_FAILED));
   }

   return ret;
}

static void task_decompress_handler(retro_task_t *task)
{
   struct task_decompress_storage *storage =
         (struct task_decompress_storage*)task->state;
   decompress_state_t *dec = &storage->state;
   int ret;
   uint8_t flg;

   /* The archive iterator initializes userdata->archive_path once. */
   ret = task_decompress_iterate(dec, dec->target_file
         ? file_decompressed_target_file : file_decompressed);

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

      task_decompress_handler_finished(task, storage);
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
   const char *args[3];
   char *copies[3];
   size_t lengths[3];
   size_t bytes = sizeof(*storage);
   char *dst;
   unsigned i;

   args[0] = source;
   args[1] = filter;
   args[2] = subdir ? subdir : target;
   for (i = 0; i < ARRAY_SIZE(args); i++)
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
   for (i = 0; i < ARRAY_SIZE(args); i++)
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
   dec->valid_ext   = copies[1];
   if (subdir)
      dec->subdir = copies[2];
   else
      dec->target_file = copies[2];
   storage->phase.dirs.prefix_len = fill_pathname_join_special(
         dec->archive.pending_path, dir, "", sizeof(dec->archive.pending_path));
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
