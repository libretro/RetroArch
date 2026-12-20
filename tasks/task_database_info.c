/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2021 - Daniel De Matteis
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
#include <string.h>

#include <compat/posix_string.h>
#include <lists/retro_msort.h>
#include <string/stdstring.h>

#include "tasks_internal.h"

#include "../database_info.h"
#include "../menu/menu_driver.h"

/* Loading a database view means walking every record of the .rdb
 * sequentially (libretrodb queries scan the whole file), which for
 * large databases is many megabytes of IO - far too much to run on
 * the menu thread during displaylist building. The displaylist
 * parsers instead consult a one-slot result cache; on a miss they
 * push this task, display a 'initialising list' placeholder, and
 * get refreshed by the task callback once the scan (performed on
 * the task queue) has finished and populated the cache.
 *
 * The cache retains ownership of the list. It holds the most
 * recently requested {path, query} result, so refresh-driven
 * rebuilds of the same view (and re-entering it) are free, and is
 * replaced when a different view is requested. */

typedef struct db_info_handle
{
   database_info_list_t *db_list;
   database_info_names_t *names;
   /* The read in flight, a share of the frame's window a step, when
    * the task queue runs on the main thread */
   database_info_list_read_t *db_read;
   /* Then the sort by name, a share of the window a step */
   database_info_name_t *db_keys;
   retro_msort_t *db_sort;
   /* Then the records moved into the sorted order, a share of the
    * window a step */
   database_info_reorder_t db_reorder;
   bool db_read_done;
   bool db_sort_begun;
   char *path;
   char *query;   /* NULL = unfiltered */
   unsigned generation;   /* stale-completion guard */
} db_info_handle_t;

static database_info_names_t *db_info_cache_names;
static database_info_list_t *db_info_cache_list = NULL;
static char *db_info_cache_path                 = NULL;
static char *db_info_cache_query                = NULL;
/* True from task push until the task's main-thread callback has
 * run. Deliberately NOT derived from task_queue_find(): the
 * threaded queue has a window where the worker has finished (task
 * no longer in the running list) but the callback has not yet
 * executed. A find-based in-progress check reports false there,
 * which lets a displaylist rebuild push a duplicate scan. The flag
 * transitions strictly on the main thread (push / callback), so no
 * such window exists. (Teardown no longer depends on this flag at
 * all: it abandons the scan outright - see
 * menu_dbinfo_cancel_task.) */
static bool  db_info_task_pending               = false;

/* Bumped whenever an in-flight scan is abandoned (menu teardown).
 * A completion carrying an older generation hands nothing to the
 * cache: the menu it was scanning for is gone.  This is what lets
 * teardown abandon the task rather than block the main thread until
 * the scan finishes - the hazard the pending flag above describes
 * (a callback repopulating the cache after deinit freed it) is
 * closed by the generation, not by waiting. */
static unsigned db_info_generation;
static retro_task_t *db_info_task;

static bool db_info_key_equal(const char *a, const char *b)
{
   return string_is_equal(a ? a : "", b ? b : "");
}

/* True while the cache slot holds a result - including a NULL
 * result from a failed scan - for this exact {path, query}. Lets
 * the displaylist parsers distinguish 'scan failed' (show the
 * empty fallback, do NOT re-push) from 'never scanned' (push). */
static bool db_info_cache_occupied = false;

bool menu_dbinfo_cache_has(const char *path, const char *query)
{
   if (!db_info_cache_occupied)
      return false;
   if (!db_info_key_equal(path,  db_info_cache_path))
      return false;
   if (!db_info_key_equal(query, db_info_cache_query))
      return false;
   return true;
}

const database_info_names_t *menu_dbinfo_cache_names(const char *path)
{
   return menu_dbinfo_cache_has(path, NULL) ? db_info_cache_names : NULL;
}

database_info_list_t *menu_dbinfo_cache_get(const char *path,
      const char *query)
{
   if (!menu_dbinfo_cache_has(path, query))
      return NULL;
   return db_info_cache_list;
}

void menu_dbinfo_cache_free(void)
{
   database_info_names_free(db_info_cache_names);
   db_info_cache_names = NULL;
   if (db_info_cache_list)
   {
      database_info_list_free(db_info_cache_list);
      free(db_info_cache_list);
      db_info_cache_list = NULL;
   }
   if (db_info_cache_path)
   {
      free(db_info_cache_path);
      db_info_cache_path = NULL;
   }
   if (db_info_cache_query)
   {
      free(db_info_cache_query);
      db_info_cache_query = NULL;
   }
   db_info_cache_occupied = false;
}

static void free_db_info_handle(db_info_handle_t *db)
{
   if (!db)
      return;
   if (db->path)
   {
      free(db->path);
      db->path = NULL;
   }
   if (db->query)
   {
      free(db->query);
      db->query = NULL;
   }
   /* Moves stopped part way: each record back in the list once */
   database_info_list_reorder_abort(db->db_list, &db->db_reorder);
   if (db->db_list)
   {
      database_info_list_free(db->db_list);
      free(db->db_list);
      db->db_list = NULL;
   }
   database_info_list_read_abort(db->db_read);
   db->db_read = NULL;
   retro_msort_free(db->db_sort);
   database_info_names_free(db->names);
   free(db->db_keys);
   free(db);
}

static void task_database_info_free(retro_task_t *task)
{
   if (!task)
      return;
   free_db_info_handle((db_info_handle_t*)task->state);
}

/* The order the menu's sort on the row label left the list in
 * (case-insensitive), with ties kept in database order. */
static int db_info_sort_cmp(const void *a_, const void *b_)
{
   const database_info_name_t *a = (const database_info_name_t*)a_;
   const database_info_name_t *b = (const database_info_name_t*)b_;
   int ret = strcasecmp(a->name, b->name);
   if (ret)
      return ret;
   return a->index < b->index ? -1 : (a->index > b->index);
}

static char *db_info_sort_name(const database_info_t *record)
{
   static char empty[1];
   return record->name ? record->name : empty;
}

/* The sort keys of the records, in database order. NULL when nothing
 * needs to move: under two records, out of memory (the list stays in
 * database order), or a database in name order already, which one
 * pass says. */
static database_info_name_t *db_info_sort_keys(database_info_list_t *db_list)
{
   size_t i, n;
   database_info_name_t *keys;
   const char *prev;
   if (!db_list || (n = db_list->count) < 2 || n > (size_t)-1 / sizeof(*keys))
      return NULL;
   /* Equal names are already in index order. Check the last pair
    * first to catch an out-of-order append before scanning the list. */
   if (strcasecmp(db_info_sort_name(&db_list->list[n - 2]),
                  db_info_sort_name(&db_list->list[n - 1])) <= 0)
   {
      prev = db_info_sort_name(db_list->list);
      for (i = 1; i < n - 1; i++)
      {
         const char *name = db_info_sort_name(&db_list->list[i]);
         if (strcasecmp(prev, name) > 0)
            break;
         prev = name;
      }
      if (i == n - 1)
         return NULL;
   }
   if (!(keys = (database_info_name_t*)malloc(n * sizeof(*keys))))
      return NULL;
   for (i = 0; i < n; i++)
   {
      keys[i].name  = db_info_sort_name(&db_list->list[i]);
      keys[i].index = i;
   }
   return keys;
}

/* Puts the records in the order of the sorted keys and frees them,
 * @budget_cb (NULL: no budget) asked between batches of moves: true
 * once done. */
static bool db_info_sort_apply_step(db_info_handle_t *db,
      bool (*budget_cb)(void *ud), void *ud)
{
   if (!database_info_list_reorder_step(db->db_list, &db->db_reorder,
            &db->db_keys[0].index, sizeof(*db->db_keys), budget_cb, ud))
      return false;
   free(db->db_keys);
   db->db_keys = NULL;
   return true;
}

/* Sorts the records by name here, on the task thread, so the menu
 * appends rows in order rather than sorting them on the main thread. */
static void db_info_sort_by_name(db_info_handle_t *db)
{
   if (!(db->db_keys = db_info_sort_keys(db->db_list)))
      return;
   qsort(db->db_keys, db->db_list->count, sizeof(*db->db_keys),
         db_info_sort_cmp);
   db_info_sort_apply_step(db, NULL, NULL);
}

static bool db_info_within_budget(void *ud)
{
   return task_nbio_slice_within_budget(ud, 0, 0);
}

/* Browse rows are already sort keys. Keep the original index for
 * case-insensitive ties and never build or permute full records. */
static bool db_info_browse_step(db_info_handle_t *db, nbio_budget_t *budget)
{
   bool (*within)(void*) = budget ? db_info_within_budget : NULL;
   database_info_names_t *names;
   void *sorted;
   if (!db->names)
   {
      int ret;
      if (!db->db_read && !(db->db_read = database_info_names_read_begin(db->path)))
         return true;
      ret = database_info_list_read_step(db->db_read, within, budget);
      if (!ret)
         return false;
      db->names = database_info_names_read_end(db->db_read);
      db->db_read = NULL;
      if (!db->names || !db->names->needs_sort)
         return true;
      if (within && !within(budget))
         return false;
   }
   names = db->names;
   if (!db->db_sort)
   {
      if (!budget || !(db->db_sort = retro_msort_new(names->list,
               names->count, sizeof(*names->list), db_info_sort_cmp, 0, 0)))
      {
         qsort(names->list, names->count, sizeof(*names->list), db_info_sort_cmp);
         names->needs_sort = false;
         return true;
      }
      if (!within(budget))
         return false;
   }
   if (!retro_msort_step_take(&db->db_sort, &sorted, within, budget))
      return false;
   if (sorted)
   {
      free(names->list);
      names->list = (database_info_name_t*)sorted;
   }
   names->needs_sort = false;
   return true;
}

/* The read, the sort and the moves into order on the main thread,
 * in one share of the frame's window for whatever phases this frame
 * reaches: a phase that ends with the window spent leaves the next to
 * the next frame. 0 to come back, 1 when done, -1 when the read could
 * not begin. */
static int db_info_step_main(db_info_handle_t *db, const char *query)
{
   nbio_budget_t b;
   int r = 0;
   task_nbio_slice_open(&b);
   if (!db->db_read_done)
   {
      if (     !db->db_read
            && !(db->db_read = database_info_list_read_begin(
                  db->path, query, 0)))
      {
         r = -1;
         goto end;
      }
      if (!(r = database_info_list_read_step(db->db_read,
               db_info_within_budget, &b)))
         goto end;
      if (r < 0)
         database_info_list_read_abort(db->db_read);
      else
         db->db_list = database_info_list_read_end(db->db_read);
      db->db_read      = NULL;
      db->db_read_done = true;
      r                = 0;
      if (!db_info_within_budget(&b))
         goto end;
   }
   if (!db->db_sort_begun)
   {
      /* The sort too goes a share of the window at a time; without
       * memory for it, qsort() in one go */
      db->db_sort_begun = true;
      if (     (db->db_keys = db_info_sort_keys(db->db_list))
            && !(db->db_sort = retro_msort_new(db->db_keys,
                  db->db_list->count, sizeof(*db->db_keys),
                  db_info_sort_cmp, 0, 0)))
         qsort(db->db_keys, db->db_list->count,
               sizeof(*db->db_keys), db_info_sort_cmp);
      if (!db_info_within_budget(&b))
         goto end;
   }
   if (db->db_sort)
   {
      void *sorted;
      if (!retro_msort_step_take(&db->db_sort, &sorted, db_info_within_budget, &b))
         goto end;
      if (sorted)
      {
         free(db->db_keys);
         db->db_keys = (database_info_name_t*)sorted;
      }
      if (!db_info_within_budget(&b))
         goto end;
   }
   if (     db->db_keys
         && !db_info_sort_apply_step(db, db_info_within_budget, &b))
      goto end;
   r = 1;
end:
   task_nbio_slice_close(&b);
   return r;
}

static void task_database_info_handler(retro_task_t *task)
{
   if (task)
   {
      db_info_handle_t *db = NULL;
      if ((db = (db_info_handle_t*)task->state))
      {
         uint8_t flg = task_get_flags(task);

         if (!((flg & RETRO_TASK_FLG_CANCELLED) > 0))
         {
            const char *query = (db->query && *db->query)
               ? db->query : NULL;
            /* On the worker the read runs to the end, as before. On
             * the main thread it is read a share of the frame's
             * window at a time, rather than every record of the
             * database in one frame. */
            if (!query)
            {
               if (task_queue_is_threaded())
                  db_info_browse_step(db, NULL);
               else
               {
                  nbio_budget_t b;
                  bool done;
                  task_nbio_slice_open(&b);
                  done = db_info_browse_step(db, &b);
                  task_nbio_slice_close(&b);
                  if (!done)
                     return;
               }
            }
            else if (task_queue_is_threaded())
            {
               db->db_list = database_info_list_new(db->path, query);
               db_info_sort_by_name(db);
            }
            else
            {
               int r = db_info_step_main(db, query);
               if (!r)
                  return;
               if (r < 0)
                  goto finished;
            }
            task_set_progress(task, 100);
         }
      }

finished:
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
   }
}

static void cb_task_database_info(
      retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   const char *stack_path     = NULL;
   db_info_handle_t *db       = NULL;
   struct menu_state *menu_st = menu_state_get_ptr();

   if (!task)
      return;

   /* The pipeline is free again - but only if this callback belongs
    * to the scan currently occupying it.  A stale completion
    * arriving after teardown pushed a newer scan must not clear the
    * newer scan's pending flag, which would let a second concurrent
    * scan start and fight over the single cache slot. */
   if (db_info_task == task)
   {
      db_info_task         = NULL;
      db_info_task_pending = false;
   }

   if (!(db = (db_info_handle_t*)task->state))
      return;

   /* A scan that outlived the menu it was for: hand nothing over.
    * The result stays on the handle and the task's own cleanup
    * frees it. */
   if (db->generation != db_info_generation ||
         (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
      return;

   /* Hand the result (which may be NULL on scan failure - cached
    * anyway, so the displaylist shows its empty-list fallback
    * instead of re-pushing the task forever) over to the cache. */
   menu_dbinfo_cache_free();
   db_info_cache_names    = db->names;
   db->names              = NULL;
   db_info_cache_list     = db->db_list;
   db_info_cache_path     = db->path;
   db_info_cache_query    = db->query;
   db_info_cache_occupied = true;
   db->db_list            = NULL;
   db->path               = NULL;
   db->query              = NULL;

   /* If a database view for this path is currently displayed, it
    * must be refreshed so it rebuilds and consumes the cache. If
    * the user has already navigated elsewhere, leave the result
    * cached for when they return. */
   menu_entries_get_last_stack(&stack_path, NULL, NULL, NULL, NULL);

   if (   stack_path && db_info_cache_path
       && string_is_equal(stack_path, db_info_cache_path))
      menu_st->flags |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                      |  MENU_ST_FLAG_PREVENT_POPULATE;
}

bool menu_dbinfo_load_in_progress(void *data)
{
   return db_info_task_pending;
}

/* Abandon any in-flight database info scan.
 *
 * Replaces waiting for it: the handler builds its result into the
 * task's own handle and touches no menu state, so nothing needs the
 * worker to have stopped before the cache is freed.  The generation
 * bump makes a completion already in flight hand nothing over. */
void menu_dbinfo_cancel_task(void)
{
   db_info_generation++;

   if (db_info_task)
   {
      task_set_flags(db_info_task, RETRO_TASK_FLG_CANCELLED, true);
      db_info_task = NULL;
   }

   /* The pipeline is free again: a later request must be able to
    * push a fresh scan. */
   db_info_task_pending = false;
}

bool task_push_dbinfo_load(const char *path, const char *query)
{
   retro_task_t *task   = NULL;
   db_info_handle_t *db = NULL;

   if (!path || !*path)
      goto error;

   task = task_init();
   db   = (db_info_handle_t*)calloc(1, sizeof(db_info_handle_t));

   if (!task || !db)
      goto error;

   /* One database scan at a time - the cache has a single slot,
    * and a second concurrent scan would just fight over it. */
   if (db_info_task_pending)
      goto error;

   db->db_list    = NULL;
   db->path       = strdup(path);
   db->query      = (query && *query) ? strdup(query) : NULL;
   db->generation = db_info_generation;

   /* Silent task: no title, no notifications */
   task->handler  = task_database_info_handler;
   task->state    = db;
   task->title    = NULL;
   task->progress = 0;
   task->callback = cb_task_database_info;
   task->cleanup  = task_database_info_free;
   task->flags   |= RETRO_TASK_FLG_MUTE;

   db_info_task_pending = true;
   db_info_task         = task;
   task_queue_push(task);

   return true;

error:
   if (task)
   {
      free(task);
      task = NULL;
   }
   free_db_info_handle(db);
   return false;
}
