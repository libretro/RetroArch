/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------
 * The following license statement only applies to this file (task_content_prefetch.c).
 * ---------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <streams/file_stream.h>
#include <file/file_path.h>
#include <formats/data_transfer.h>
#ifdef HAVE_COMPRESSION
#include <file/archive_file.h>
#endif

#include <queues/task_queue.h>

#include "task_content_prefetch.h"
#include "tasks_internal.h"

/* Bytes pumped per task tick, per file.  Sized so a frame's tick
 * costs a few milliseconds of read+inflate, keeping the frontend
 * responsive while a large ROM streams in over a second or two. */
#define CONTENT_PREFETCH_TICK_BYTES (4 * 1024 * 1024)

struct content_prefetch_item
{
   const char *path;
   uint8_t *out;                       /* completed buffer, held   */
   size_t   out_len;                   /* until the task callback  */
};

struct content_prefetch_state
{
   struct content_prefetch_item *items;
   size_t count;
   size_t cursor;                      /* one file at a time       */
   /* Only the current file needs a reader. Earlier items retain
    * their output until the pump delivers the batch in order. */
   data_transfer_t *dt;
   RFILE *file;                        /* plain-file source        */
#ifdef HAVE_COMPRESSION
   file_archive_entry_source_t *src;   /* archive-entry source     */
#endif
   size_t item_done;
   content_prefetch_deposit_t deposit;
   content_prefetch_done_t done;
   content_prefetch_progress_t progress_cb;
   void *ud;
   size_t bytes_total;                 /* across items, once opened  */
   size_t bytes_done;
   int8_t progress;                    /* last value computed        */
   int8_t reported;                    /* last delivered; pump-thread
                                        * only                       */
   uint8_t all_ok;
};

/* Report read progress as a whole-number percentage of the bytes
 * this task will move.
 *
 * Sizes are learned per item as each is opened, not up front - an
 * archive entry's uncompressed size is only known once its header is
 * read - so the denominator grows as the run proceeds.  For the
 * single-file case the frontend actually defers (see
 * task_content_defer_menu_load), it is exact from the first tick.
 *
 * The value is pushed only when the integer percentage changes: the
 * task queue wakes a progress callback on every update, and a 4 MiB
 * tick against a large ROM would otherwise report the same number
 * many times over. */
static void content_prefetch_update_progress(retro_task_t *task,
      struct content_prefetch_state *st)
{
   int8_t pct;

   if (!st->bytes_total)
      return;

   pct = (int8_t)((st->bytes_done * 100) / st->bytes_total);

   if (pct == st->progress)
      return;

   st->progress = pct;
   task_set_progress(task, pct);

   /* On the threaded queue this runs on the worker; delivery there
    * is content_prefetch_task_progress' job, on the pumping thread.
    * The regular queue's handler IS the pump, so deliver directly;
    * reported suppresses the queue's duplicate progress callback. */
   if (st->progress_cb && !task_queue_is_threaded())
   {
      st->reported = pct;
      st->progress_cb(st->ud, pct);
   }
}

/* Fired by task_queue_push_progress() on the thread that pumps the
 * queue, under the property lock.  With the direct path above, the
 * consumer's callback always lands on the pumping thread. */
static void content_prefetch_task_progress(retro_task_t *task)
{
   struct content_prefetch_state *st =
         (struct content_prefetch_state*)task->state;
   int progress = task_get_progress(task);
   if (     st && st->progress_cb && progress >= 0
         && progress != st->reported)
   {
      /* The queue pushes every pump; the contract is per change.
       * 'reported' is only touched on the pumping thread. */
      st->reported = progress;
      st->progress_cb(st->ud, progress);
   }
}

static int64_t content_prefetch_file_read(void *ud, uint8_t *dst,
      size_t n)
{
   return filestream_read((RFILE*)ud, dst, (int64_t)n);
}

#ifdef HAVE_COMPRESSION
static int64_t content_prefetch_entry_read(void *ud, uint8_t *dst,
      size_t n)
{
   return file_archive_entry_source_read(
         (file_archive_entry_source_t*)ud, dst, (int64_t)n);
}
#endif

static void content_prefetch_item_close(struct content_prefetch_state *st)
{
   if (st->dt)
   {
      data_transfer_free(st->dt);
      st->dt = NULL;
   }
   if (st->file)
   {
      filestream_close(st->file);
      st->file = NULL;
   }
#ifdef HAVE_COMPRESSION
   if (st->src)
   {
      file_archive_entry_source_close(st->src);
      st->src = NULL;
   }
#endif
}

/* Open the item's source lazily, on the tick that reaches it. */
static bool content_prefetch_item_open(struct content_prefetch_state *st)
{
   const char *path = st->items[st->cursor].path;
   /* Only items before cursor can reach deposit or cleanup. */
   st->items[st->cursor].out = NULL;
   st->item_done = 0;

#ifdef HAVE_COMPRESSION
   if (path_contains_compressed_file(path))
   {
      int64_t usize = 0;
      if (!(st->src = file_archive_entry_source_open(path, &usize)))
         return false;                 /* 7z etc.: skip, not fail */
      if (usize <= 0
            || !(st->dt = data_transfer_open_source((size_t)usize,
                  content_prefetch_entry_read, st->src)))
         return false;
      st->bytes_total += (size_t)usize;
      return true;
   }
#endif
   {
      int64_t sz = path_get_size(path);
      if (sz <= 0)
         return false;
      if (!(st->file = filestream_open(path,
            RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE)))
         return false;
      if (!(st->dt = data_transfer_open_source((size_t)sz,
            content_prefetch_file_read, st->file)))
         return false;
      st->bytes_total += (size_t)sz;
   }
   return true;
}

/* The handler runs wherever the task queue runs it - the worker
 * thread, under the threaded queue - so it only reads and stores.
 * Deposits and done are delivered by content_prefetch_task_callback,
 * which the queue invokes from task_queue_check() on the thread
 * that pumps it. */
static void content_prefetch_handler(retro_task_t *task)
{
   struct content_prefetch_state *st =
         (struct content_prefetch_state*)task->state;
   struct content_prefetch_item *it;

   if ((task_get_flags(task) & RETRO_TASK_FLG_CANCELLED) > 0)
   {
      st->all_ok = 0;
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }

   if (st->cursor >= st->count)
   {
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }

   it = &st->items[st->cursor];

   if (!st->dt && !content_prefetch_item_open(st))
   {
      /* The ordinary load covers a skipped or unopened item. */
      st->all_ok = 0;
      content_prefetch_item_close(st);
      st->cursor++;
      return;
   }

   data_transfer_iterate(st->dt, CONTENT_PREFETCH_TICK_BYTES);

   {
      /* Charge the delta rather than the absolute, so the running
       * total stays right across several items. */
      size_t avail = data_transfer_avail(st->dt);
      if (avail > st->item_done)
      {
         st->bytes_done += avail - st->item_done;
         st->item_done   = avail;
      }
      content_prefetch_update_progress(task, st);
   }

   if (data_transfer_failed(st->dt))
      st->all_ok = 0;
   else if (data_transfer_complete(st->dt))
   {
      size_t len   = 0;
      uint8_t *out = data_transfer_source_detach(st->dt, &len);
      st->dt       = NULL;
      if (out)
      {
         it->out     = out;
         it->out_len = len;
      }
      else
         st->all_ok = 0;
   }
   else
      return;

   content_prefetch_item_close(st);
   st->cursor++;
}

/* Invoked by the task queue from task_queue_check(), on the thread
 * that pumps the queue, after the handler set FINISHED: hand every
 * held buffer to the deposit callback (ownership transfers), then
 * fire done exactly once.  Cleanup runs right after this and frees
 * whatever was not handed off. */
static void content_prefetch_task_callback(retro_task_t *task,
      void *task_data, void *user_data, const char *error)
{
   struct content_prefetch_state *st =
         (struct content_prefetch_state*)task->state;
   size_t i;

   if (!st)
      return;
   for (i = 0; i < st->cursor; i++)
   {
      struct content_prefetch_item *it = &st->items[i];
      if (it->out)
         st->deposit(st->ud, it->path, it->out, it->out_len);
   }
   /* Every completed output now belongs to the recipient. */
   st->cursor = 0;
   if (st->done)
      st->done(st->ud, st->all_ok ? true : false);
}

static void content_prefetch_cleanup(retro_task_t *task)
{
   struct content_prefetch_state *st =
         (struct content_prefetch_state*)task->state;
   size_t i;
   if (!st)
      return;
   if (st->dt)
      content_prefetch_item_close(st);
   for (i = 0; i < st->cursor; i++)
      free(st->items[i].out);          /* not handed off, if any */
   free(st);
}

/* Use the compiler's item alignment without a flexible array member.
 * Only the state, item records and path snapshots share the allocation.
 * The deposit callback takes ownership of each completed buffer. */
struct content_prefetch_layout
{
   struct content_prefetch_state state;
   struct content_prefetch_item first;
};

static struct content_prefetch_state *content_prefetch_alloc(
      const char **paths, size_t count)
{
   struct content_prefetch_state *st;
   size_t offset = offsetof(struct content_prefetch_layout, first);
   size_t records, total, i;
   char *dst;

   if (count > (SIZE_MAX - offset) / sizeof(*st->items))
      return NULL;
   records = offset + count * sizeof(*st->items);
   total   = records;
   for (i = 0; i < count; i++)
   {
      size_t len;
      if (!paths[i])
         return NULL;
      len = strlen(paths[i]);
      if (len >= SIZE_MAX - total)
         return NULL;
      total += len + 1;
   }

   if (!(st = (struct content_prefetch_state*)malloc(total)))
      return NULL;
   st->items = (struct content_prefetch_item*)((char*)st + offset);
   st->count = count;
   dst       = (char*)st + records;
   for (i = 0; i < count; i++)
   {
      /* The remaining size is exact for the common single-file load. */
      size_t bytes = i + 1 == count ? total - records : strlen(paths[i]) + 1;
      st->items[i].path = dst;
      memcpy(dst, paths[i], bytes);
      dst     += bytes;
      records += bytes;
   }
   return st;
}

static bool content_prefetch_submit(struct content_prefetch_state *st,
      content_prefetch_deposit_t deposit, content_prefetch_done_t done,
      content_prefetch_progress_t progress, void *ud)
{
   retro_task_t *t;

   if (!(t = task_init()))
   {
      free(st);
      return false;
   }
   /* -1 so the first real value - including a 0%% at the start of a
    * large read - is reported rather than matching the initial. */
   st->dt          = NULL;
   st->file        = NULL;
#ifdef HAVE_COMPRESSION
   st->src         = NULL;
#endif
   st->cursor      = 0;
   st->bytes_total = 0;
   st->bytes_done  = 0;
   st->progress    = -1;
   st->reported    = -1;
   st->deposit     = deposit;
   st->progress_cb = progress;
   st->done    = done;
   st->ud      = ud;
   st->all_ok  = 1;

   t->state    = st;
   t->handler  = content_prefetch_handler;
   t->callback = content_prefetch_task_callback;
   t->cleanup  = content_prefetch_cleanup;
   /* No mute: it would suppress the progress trampoline.  No title
    * means no OSD messages either way. */
   if (progress)
      t->progress_cb = content_prefetch_task_progress;
   task_queue_push(t);
   return true;
}

bool task_push_content_prefetch(const char **paths, size_t count,
      content_prefetch_deposit_t deposit, content_prefetch_done_t done,
      void *ud)
{
   return task_push_content_prefetch_progress(paths, count, deposit,
         done, NULL, ud);
}

bool task_push_content_prefetch_progress(const char **paths,
      size_t count, content_prefetch_deposit_t deposit,
      content_prefetch_done_t done,
      content_prefetch_progress_t progress, void *ud)
{
   struct content_prefetch_state *st;

   if (!paths || !count || !deposit)
      return false;
   if (!(st = content_prefetch_alloc(paths, count)))
      return false;
   return content_prefetch_submit(st, deposit, done, progress, ud);
}

bool task_push_content_prefetch_borrowed(const char *path,
      content_prefetch_deposit_t deposit, content_prefetch_done_t done,
      content_prefetch_progress_t progress, void *ud)
{
   struct content_prefetch_layout *load;

   if (!path || !deposit || !done)
      return false;
   if (!(load = (struct content_prefetch_layout*)malloc(sizeof(*load))))
      return false;
   load->first.path  = path;
   load->state.items = &load->first;
   load->state.count = 1;
   return content_prefetch_submit(&load->state, deposit, done, progress, ud);
}
