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
#include <retro_atomic.h>

#include <compat/strl.h>
#include <compat/posix_string.h>
#include <file/file_path.h>
#ifdef HAVE_SMBCLIENT
#include <features/features_cpu.h>
#include "../libretro-common/vfs/vfs_implementation_smb.h"
#endif
#include <lists/dir_list.h>
#include <lists/file_list.h>
#include <retro_miscellaneous.h>
#include <lists/retro_msort.h>
#include <lists/string_list.h>
#include <queues/task_queue.h>
#include <string/stdstring.h>

#include "menu_dirwalk.h"

#include "../tasks/tasks_internal.h"

/* Sorting a large completed listing is itself a stall: qsort of a
 * 40k-entry directory costs ~15ms of main-thread time, well past the
 * shared window.  Above the synchronous threshold the sort runs as a
 * resumable bottom-up mergesort on the task (libretro-common's
 * retro_msort): fixed-size runs are qsorted one or more per window,
 * then merge passes proceed with the budget consulted every batch of
 * copied elements.  The comparator comes from dir_list_sort_cmp(), so
 * the ordering is exactly the one dir_list_sort() produces
 * (equal-comparing entries excepted, whose relative order qsort never
 * specified).
 *
 * The constants are compile-overridable so the oracle can drive the
 * machinery deterministically with tiny values; production defaults
 * below. */
#ifndef MENU_DIRWALK_SORT_SYNC_MAX
#define MENU_DIRWALK_SORT_SYNC_MAX 8192   /* fast path sorts inline up to this */
#endif
#ifndef MENU_DIRWALK_SORT_RUN
#define MENU_DIRWALK_SORT_RUN      2048   /* qsorted run length */
#endif
#ifndef MENU_DIRWALK_SORT_BATCH
#define MENU_DIRWALK_SORT_BATCH    1024   /* merged elements between budget checks */
#endif
#ifndef MENU_DIRWALK_PREVIEW_ENTRIES
#define MENU_DIRWALK_PREVIEW_ENTRIES 256
#endif

/* Identity of a request.  Strings are owned copies. */
typedef struct
{
   char *dir;
   char *ext;   /* NULL when the request had none */
   unsigned sort_mode;
   unsigned tag;
   bool include_dirs;
   bool include_hidden;
   bool include_compressed;
   bool name_rows;
} menu_dirwalk_ident_t;

/* The handler owns enumeration. An immutable preview is published
 * atomically; retirement follows the main-thread completion callback. */
typedef struct
{
   dir_list_iter_t *iter;           /* NULL for a sort-only task */
#ifdef HAVE_SMBCLIENT
   struct smb_discovery *discovery;
   char *request_dir, *request_ext;
#endif
   struct string_list *list;
   struct menu_dirwalk_names *names;
#ifdef RETRO_ATOMIC_HAS_PTR
   retro_atomic_ptr_t preview;
#endif
   dir_list_sort_cmp_t cmp;         /* NULL when sort_mode is NONE */
   retro_msort_t *sort;             /* the stepped sort, once the walk ends */
   size_t ext_count;                /* rows borrowing extensions */
   size_t sort_shift;               /* dir_list_sort_shift() while sorting */
   dir_list_sort_keys_t *sort_keys; /* folded names while sorting, or NULL */
   bool sort_keyed;                 /* sort_keys made: the sort may run */
   unsigned sort_mode;
   unsigned tag;
   unsigned generation;
#ifdef RETRO_ATOMIC_HAS_PTR
   bool preview_sent;              /* worker only */
   bool preview_notified;          /* main thread only */
#endif
#ifdef HAVE_SMBCLIENT
   bool discover;
   bool open_pending;
   bool include_dirs, include_hidden, include_compressed;
#endif
   bool ok;
} menu_dirwalk_task_state_t;

/* The single slot.  Main-thread only. */
static struct
{
   menu_dirwalk_ident_t ident;
   retro_task_t *task;              /* in-flight walk, if any */
   struct menu_dirwalk_names *done_names;
   struct string_list *done_list;   /* completed, awaiting pickup */
   void (*refresh_cb)(unsigned tag);
   unsigned generation;             /* stale-completion guard */
   bool have_ident;
   bool ready;
   bool preview_active;
} dirwalk_st;

/* Keep both strings in one allocation. An empty filter matches NULL. */
static char *menu_dirwalk_copy_request(const char *dir, const char *ext,
      char **filter)
{
   size_t dir_len = strlen(dir) + 1;
   size_t ext_len = (ext && *ext) ? strlen(ext) + 1 : 0;
   char *copy;

   *filter = NULL;
   if (dir_len > (size_t)-1 - ext_len ||
         !(copy = (char*)malloc(dir_len + ext_len)))
      return NULL;
   memcpy(copy, dir, dir_len);
   if (ext_len)
   {
      *filter = copy + dir_len;
      memcpy(*filter, ext, ext_len);
   }
   return copy;
}

static void menu_dirwalk_ident_clear(menu_dirwalk_ident_t *ident)
{
   free(ident->dir);
   memset(ident, 0, sizeof(*ident));
}

static bool menu_dirwalk_ident_matches(const menu_dirwalk_ident_t *ident,
      const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed,
      unsigned sort_mode, unsigned tag)
{
   if (   !string_is_equal(ident->dir, dir)
       || (ident->include_dirs       != include_dirs)
       || (ident->include_hidden     != include_hidden)
       || (ident->include_compressed != include_compressed)
       || (ident->sort_mode          != sort_mode)
       || (ident->tag                != tag))
      return false;
   if (!ident->ext)
      return (!ext || !*ext);
   if (!ext)
      return false;
   return string_is_equal(ident->ext, ext);
}

static void menu_dirwalk_collect_stat(dir_list_iter_t *iter, unsigned mode, unsigned tag)
{
   bool date = mode == MENU_DIRWALK_SORT_DATE || mode == MENU_DIRWALK_SORT_DATE_DESC;
   if (!date && mode != MENU_DIRWALK_SORT_SIZE && mode != MENU_DIRWALK_SORT_SIZE_DESC)
      return;
   if (tag == MENU_DIRWALK_TAG_FILEBROWSER_PROGRESSIVE)
      dir_list_iter_collect_name_stat(iter, date);
   else
      dir_list_iter_collect_stat(iter, date);
}

/* The comparator travels with the walk. Never read live menu settings
 * on a worker or issue filesystem requests from inside a comparison. */
static int menu_dirwalk_compare(const struct string_list_elem *a,
      const struct string_list_elem *b, bool metadata, bool extension, bool desc, bool cached)
{
   int type_a = metadata ? dir_list_name_type(a->attr.i) : a->attr.i;
   int type_b = metadata ? dir_list_name_type(b->attr.i) : b->attr.i;
   bool folder = type_a == RARCH_DIRECTORY;
   int order = 0;
   if (folder != (type_b == RARCH_DIRECTORY))
      return folder ? -1 : 1;
   if (metadata)
   {
      int64_t x, y;
      bool have_a = dir_list_name_stat(a, &x);
      bool have_b = dir_list_name_stat(b, &y);
      if (have_a != have_b)
         return have_a ? -1 : 1;
      if (have_a)
         order = (x > y) - (x < y);
   }
   else if (extension && !folder)
      order = cached
            ? strcasecmp((const char*)a->userdata, (const char*)b->userdata)
            : strcasecmp(path_get_extension(a->data), path_get_extension(b->data));
   if (!order)
   {
      if (!metadata && !extension && desc)
         return dir_list_compare_name(b, a);
      return dir_list_compare_name(a, b);
   }
   return desc ? (order > 0 ? -1 : 1) : order;
}

#define WALK_COMPARE(name, stat, ext, desc, cached) \
   static int menu_dirwalk_##name(const void *a, const void *b) \
   { return menu_dirwalk_compare((const struct string_list_elem*)a, \
         (const struct string_list_elem*)b, stat, ext, desc, cached); }
WALK_COMPARE(name_desc, false, false, true, false)
WALK_COMPARE(stat_asc, true, false, false, false)
WALK_COMPARE(stat_desc, true, false, true, false)
WALK_COMPARE(type_asc, false, true, false, false)
WALK_COMPARE(type_desc, false, true, true, false)
WALK_COMPARE(cached_type_asc, false, true, false, true)
WALK_COMPARE(cached_type_desc, false, true, true, true)
#undef WALK_COMPARE

static dir_list_sort_cmp_t menu_dirwalk_cmp(unsigned sort_mode);

static dir_list_sort_cmp_t menu_dirwalk_extension_cmp(unsigned mode)
{
   if (mode == MENU_DIRWALK_SORT_TYPE)
      return menu_dirwalk_cached_type_asc;
   if (mode == MENU_DIRWALK_SORT_TYPE_DESC)
      return menu_dirwalk_cached_type_desc;
   return NULL;
}

static void menu_dirwalk_cache_extension(struct string_list_elem *row)
{
   if (row->attr.i != RARCH_DIRECTORY)
      row->userdata = (void*)path_get_extension(row->data);
}

static void menu_dirwalk_sort(struct string_list *list, unsigned sort_mode)
{
   switch (sort_mode)
   {
      case MENU_DIRWALK_SORT_DIR_FIRST:
         dir_list_sort(list, true);
         break;
      case MENU_DIRWALK_SORT_IGNORE_EXT:
         dir_list_sort_ignore_ext(list, true);
         break;
      default:
      {
         dir_list_sort_cmp_t cmp = menu_dirwalk_cmp(sort_mode);
         if (cmp && list->size > 1)
         {
            size_t count = 0;
            dir_list_sort_cmp_t cached = menu_dirwalk_extension_cmp(sort_mode);
            /* Sort-only requests may already own userdata. */
            if (cached)
            {
               for (; count < list->size; count++)
               {
                  struct string_list_elem *row = &list->elems[count];
                  if (row->userdata)
                     break;
                  menu_dirwalk_cache_extension(row);
               }
               if (count == list->size)
                  cmp = cached;
               else
                  while (count)
                     list->elems[--count].userdata = NULL;
            }
            qsort(list->elems, list->size, sizeof(*list->elems), cmp);
            while (count)
               list->elems[--count].userdata = NULL;
         }
         break;
      }
   }
}

static dir_list_sort_cmp_t menu_dirwalk_cmp(unsigned sort_mode)
{
   switch (sort_mode)
   {
      case MENU_DIRWALK_SORT_DIR_FIRST:
         return dir_list_sort_cmp(true, false);
      case MENU_DIRWALK_SORT_IGNORE_EXT:
         return dir_list_sort_cmp(true, true);
      case MENU_DIRWALK_SORT_NAME_DESC: return menu_dirwalk_name_desc;
      case MENU_DIRWALK_SORT_SIZE:
      case MENU_DIRWALK_SORT_DATE: return menu_dirwalk_stat_asc;
      case MENU_DIRWALK_SORT_SIZE_DESC:
      case MENU_DIRWALK_SORT_DATE_DESC: return menu_dirwalk_stat_desc;
      case MENU_DIRWALK_SORT_TYPE: return menu_dirwalk_type_asc;
      case MENU_DIRWALK_SORT_TYPE_DESC: return menu_dirwalk_type_desc;
      default:
         break;
   }
   return NULL;
}

/* menu_dirwalk_cmp() over folded sort keys */
static dir_list_sort_cmp_t menu_dirwalk_keys_cmp(unsigned sort_mode)
{
   return dir_list_sort_keys_cmp(true,
         sort_mode == MENU_DIRWALK_SORT_IGNORE_EXT);
}

static bool menu_dirwalk_within_budget(void *ud)
{
   return task_nbio_slice_within_budget(ud, 0, 0);
}

static void menu_dirwalk_names_free(struct menu_dirwalk_names *names)
{
   if (names)
   {
      file_list_strings_release(names->strings);
      free(names->rows);
      free(names);
   }
}

/* Keep the directory prefix across yields without borrowing menu state.
 * Match the directory iterator's separator rule. */
static bool menu_dirwalk_prefix(struct menu_dirwalk_names *names,
      const char *dir)
{
   size_t len = strlen(dir);
   bool slash = dir[len - 1] != '/' && dir[len - 1] != '\\';
   char *prefix;
   if (len + slash >= PATH_MAX_LENGTH)
      return false;
   prefix = file_list_strings_alloc(names->strings, len + slash + 1);
   if (!prefix)
      return false;
   memcpy(prefix, dir, len);
   if (slash)
      prefix[len++] = '/';
   prefix[len] = '\0';
   names->prefix = prefix;
   names->prefix_len = len;
   return true;
}

/* Sort by basename without comparing the common directory prefix. */
static bool menu_dirwalk_name_emit(void *ctx, const char *path, int type)
{
   struct menu_dirwalk_names *names = (struct menu_dirwalk_names*)ctx;
   struct menu_dirwalk_name *row;
   size_t len = strlen(path);
   size_t off = names->prefix_len;
   char *stored;
   if (names->playlists)
   {
      /* Ignore unrelated files before allocating any row storage.
       * Explore views need the full action path even on horizontal tabs. */
      if (len < 4 || path[len - 4] != '.' || TOLOWER(path[len - 3]) != 'l')
         return true;
      if (TOLOWER(path[len - 2]) == 'p' && TOLOWER(path[len - 1]) == 'l')
      {
         if (type == RARCH_DIRECTORY)
            return true;
         if (names->horizontal)
            off = 0;
      }
      else if (TOLOWER(path[len - 2]) != 'v' || TOLOWER(path[len - 1]) != 'w')
         return true;
   }
   /* Never publish an action path that points to a truncated name. */
   if (off)
   {
      if (len >= PATH_MAX_LENGTH - off)
         return true;
   }
   else
   {
      const char *base = path_basename_nocompression(path);
      len -= (size_t)(base - path);
      path = base;
   }
   if (names->size == names->capacity)
   {
      size_t cap = names->capacity ? names->capacity * 2 : 32;
      if (cap <= names->capacity || cap > (size_t)-1 / sizeof(*row))
         return false;
      if (!(row = (struct menu_dirwalk_name*)realloc(names->rows,
                  cap * sizeof(*row))))
         return false;
      names->rows     = row;
      names->capacity = cap;
   }
   row = &names->rows[names->size];
   row->type   = type;
   if (!(stored = file_list_strings_alloc(names->strings, off + len + 1)))
      return false;
   if (off)
      memcpy(stored, names->prefix, off);
   row->prefix_len = (unsigned)off;
   row->name     = stored + off;
   memcpy(row->name, path, len + 1);
   names->size++;
   return true;
}

static int menu_dirwalk_compare_rows(const void *x, const void *y, bool ignore_ext)
{
   const struct menu_dirwalk_name *a = (const struct menu_dirwalk_name*)x;
   const struct menu_dirwalk_name *b = (const struct menu_dirwalk_name*)y;
   if (a->type != b->type)
      return b->type - a->type;
   return dir_list_compare_paths(a->name, b->name, ignore_ext);
}

static int menu_dirwalk_compare_names(const void *x, const void *y)
{
   return menu_dirwalk_compare_rows(x, y, false);
}

static int menu_dirwalk_compare_stems(const void *x, const void *y)
{
   return menu_dirwalk_compare_rows(x, y, true);
}

static void menu_dirwalk_sort_result(struct string_list *list,
      struct menu_dirwalk_names *names, unsigned mode)
{
   if (!names)
      menu_dirwalk_sort(list, mode);
   else if (names->size > 1)
      qsort(names->rows, names->size, sizeof(*names->rows),
            mode == MENU_DIRWALK_SORT_IGNORE_EXT ? menu_dirwalk_compare_stems : menu_dirwalk_compare_names);
}

static dir_list_iter_t *menu_dirwalk_open(const char *dir, const char *ext,
      bool dirs, bool hidden, bool compressed, struct string_list *list,
      struct menu_dirwalk_names *names, unsigned tag)
{
   if (names)
      return dir_list_iter_new_sink(dir, ext, dirs, hidden, compressed,
            menu_dirwalk_name_emit, names);
   if (tag == MENU_DIRWALK_TAG_FILEBROWSER_PROGRESSIVE)
      return dir_list_iter_new_names(dir, ext, dirs, hidden, compressed, list);
   return dir_list_iter_new(dir, ext, dirs, hidden, compressed, false, list);
}

/* Enter the budgeted sort.  Allocation failure falls back to the
 * one-shot qsort - a stall is a lesser evil than a lost listing -
 * and reports the phase complete. */
static bool menu_dirwalk_sort_begin(menu_dirwalk_task_state_t *state)
{
   unsigned key_mode = state->sort_mode;
   size_t n = state->names ? state->names->size : state->list->size;
   void *rows = state->names ? (void*)state->names->rows : (void*)state->list->elems;
   size_t width = state->names ? sizeof(*state->names->rows) : sizeof(*state->list->elems);

   if (!state->cmp || n <= 1)
      return true;   /* nothing to do */

   /* The folder path every entry shares is left out of the compares
    * until the sort ends, and the rest is folded once into keys (made
    * by the first steps), not at every compare */
   if (state->list)
   {
      /* Progressive names have no prefix. Their stat offsets are
       * relative to the allocation base throughout the merge. */
      if (state->tag != MENU_DIRWALK_TAG_FILEBROWSER_PROGRESSIVE)
         state->sort_shift = dir_list_sort_shift(state->list);
      if (state->sort_mode <= MENU_DIRWALK_SORT_IGNORE_EXT)
      {
         /* A single run needs no merge scratch. Keep the existing
          * dual-purpose keys for larger multi-run sorts. */
         if (n <= MENU_DIRWALK_SORT_RUN)
         {
            key_mode = MENU_DIRWALK_SORT_DIR_FIRST;
            state->sort_keys = dir_list_sort_keys_new_for_sort(state->list,
                  state->sort_mode == MENU_DIRWALK_SORT_IGNORE_EXT);
         }
         else
            state->sort_keys = dir_list_sort_keys_new(state->list);
      }
   }
   state->sort_keyed = !state->sort_keys;
   /* The directory iterator leaves userdata empty for type sorts.
    * Keep caller-supplied sort-only lists on their original comparator. */
   if (state->iter && state->list)
   {
      dir_list_sort_cmp_t cached = menu_dirwalk_extension_cmp(state->sort_mode);
      if (cached)
      {
         state->cmp = cached;
         state->sort_keyed = false;
      }
   }

   if (!(state->sort = retro_msort_new(rows, n,
         width, state->sort_keys
         ? menu_dirwalk_keys_cmp(key_mode) : state->cmp,
         MENU_DIRWALK_SORT_RUN, MENU_DIRWALK_SORT_BATCH)))
   {
      dir_list_sort_keys_free(state->list, state->sort_keys);
      state->sort_keys  = NULL;
      dir_list_sort_unshift(state->list, state->sort_shift);
      state->sort_shift = 0;
      menu_dirwalk_sort_result(state->list, state->names, state->sort_mode);
      return true;
   }
   return false;      /* phases remain */
}

/* One budgeted slice of the sort.  Returns true when the listing is
 * fully ordered.  @b NULL removes the budget (threaded queue). */
static bool menu_dirwalk_sort_step(menu_dirwalk_task_state_t *state,
      nbio_budget_t *b)
{
   /* The keys first, under the same budget */
   if (!state->sort_keyed)
   {
      if (!state->sort_keys)
      {
         while (state->ext_count < state->list->size)
         {
            menu_dirwalk_cache_extension(&state->list->elems[state->ext_count++]);
            if (b && !(state->ext_count & 63) && !menu_dirwalk_within_budget(b))
               return false;
         }
      }
      else if (!dir_list_sort_keys_fill(state->list, state->sort_keys,
               b ? menu_dirwalk_within_budget : NULL, b))
         return false;
      state->sort_keyed = true;
   }
   if (state->names || (state->iter && state->list && state->list->cap))
   {
      void *rows;
      if (!retro_msort_step_take(&state->sort, &rows,
               b ? menu_dirwalk_within_budget : NULL, b))
         return false;
      if (rows && state->names)
      {
         free(state->names->rows);
         state->names->rows = (struct menu_dirwalk_name*)rows;
         state->names->capacity = state->names->size;
      }
      else if (rows)
      {
         free(state->list->elems);
         state->list->elems = (struct string_list_elem*)rows;
         state->list->cap   = state->list->size;
      }
   }
   else if (!retro_msort_step(state->sort, b ? menu_dirwalk_within_budget : NULL, b))
      return false;
   /* A completed merge stays complete while cleanup yields. */
   while (state->ext_count)
   {
      state->list->elems[--state->ext_count].userdata = NULL;
      if (b && !(state->ext_count & 63) && !menu_dirwalk_within_budget(b))
         return false;
   }
   retro_msort_free(state->sort);
   state->sort = NULL;
   dir_list_sort_keys_free(state->list, state->sort_keys);
   state->sort_keys  = NULL;
   state->sort_keyed = false;
   dir_list_sort_unshift(state->list, state->sort_shift);
   state->sort_shift = 0;
   return true;
}

/* ------------------------------------------------------------------ */
/* Background walk task                                               */
/* ------------------------------------------------------------------ */

static bool menu_dirwalk_task_alive(void *userdata)
{
   retro_task_t *task = (retro_task_t*)userdata;
   if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
      return false;
#ifdef RETRO_ATOMIC_HAS_PTR
   {
      menu_dirwalk_task_state_t *state = (menu_dirwalk_task_state_t*)task->state;
      if (state->list && state->tag == MENU_DIRWALK_TAG_FILEBROWSER_PROGRESSIVE
            && !state->preview_sent
            && state->list->size >= MENU_DIRWALK_PREVIEW_ENTRIES)
      {
         struct string_list *preview;
         size_t count = MENU_DIRWALK_PREVIEW_ENTRIES;
         state->preview_sent = true;
         preview = (struct string_list*)malloc(sizeof(*preview)
               + count * sizeof(*preview->elems));
         if (preview)
         {
            preview->elems = (struct string_list_elem*)(preview + 1);
            preview->size = count;
            preview->cap = 0;
            /* Strings belong to the task until its main-thread callback.
             * Elements need a snapshot: the worker reallocates and sorts. */
            memcpy(preview->elems, state->list->elems,
                  count * sizeof(*preview->elems));
            menu_dirwalk_sort(preview, state->sort_mode);
            retro_atomic_store_release_ptr(&state->preview, preview);
         }
      }
   }
#endif
   return true;
}

static void menu_dirwalk_task_run(retro_task_t *task)
{
   menu_dirwalk_task_state_t *state = NULL;
   int r;

   if (!task)
      return;
   if (!(state = (menu_dirwalk_task_state_t*)task->state))
      return;

   if ((task_get_flags(task) & RETRO_TASK_FLG_CANCELLED) > 0)
   {
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }

#ifdef HAVE_SMBCLIENT
   if (state->open_pending)
   {
      state->open_pending = false;
      state->iter = menu_dirwalk_open(state->request_dir, state->request_ext,
            state->include_dirs, state->include_hidden, state->include_compressed,
            state->list, state->names, state->tag);
      if (!state->iter)
      {
         task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
         return;
      }
      menu_dirwalk_collect_stat(state->iter, state->sort_mode, state->tag);
   }
   if (state->discover)
   {
      /* External discovery has a protocol deadline; sample it on this
       * scheduled task, never wait on the menu's request/render path. */
      retro_time_t now = cpu_features_get_time_usec();
      if (!state->discovery)
         state->discovery = smb_discovery_new();
      if (!state->discovery)
      {
         task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
         return;
      }
      if (!smb_discovery_poll(state->discovery, (uint64_t)now))
      {
         task->when = now + 10000;
         return;
      }
      {
         unsigned i, count = smb_discovery_count(state->discovery);
         union string_list_elem_attr attr;
         attr.i = RARCH_DIRECTORY;
         state->ok = true;
         for (i = 0; i < count; i++)
         {
            char path[64];
            strlcpy_lit(path, "smb://", sizeof(path));
            strlcat(path, smb_discovery_host(state->discovery, i), sizeof(path));
            if (!(state->names
                     ? menu_dirwalk_name_emit(state->names,
                           state->names->prefix ? path + STRLEN_CONST("smb://") : path,
                           attr.i)
                     : string_list_append(state->list, path, attr)))
            {
               state->ok = false;
               break;
            }
         }
         menu_dirwalk_sort_result(state->list, state->names, state->sort_mode);
      }
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }
#endif

   if (task_queue_is_threaded())
   {
      /* Off the main thread: the shared window exists to protect
       * frame pacing, which a worker cannot hurt.  Run to the end,
       * one-shot sort included. */
      r = state->iter ? dir_list_iter_step(state->iter,
            menu_dirwalk_task_alive, task) : 1;
      if (r > 0 && menu_dirwalk_task_alive(task))
      {
         menu_dirwalk_sort_result(state->list, state->names, state->sort_mode);
         state->ok = true;
      }
      else
      {
         /* Closing an unfinished SMB directory can itself wait for a
          * reply. Keep that cleanup on the worker, not the UI callback. */
         dir_list_iter_free(state->iter);
         state->iter = NULL;
      }
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }

   {
      nbio_budget_t b;
      task_nbio_slice_open(&b);

      /* A completed sort may still be clearing borrowed extensions. */
      if (!state->sort && !state->sort_keyed)
      {
         r = state->iter
               ? dir_list_iter_step(state->iter, menu_dirwalk_within_budget, &b)
               : 1;
         if (r == 0)
         {
            task_nbio_slice_close(&b);
            return;   /* yielded; the queue calls the handler again */
         }
         if (r < 0)
         {
            task_nbio_slice_close(&b);
            task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
            return;   /* ok stays false */
         }
         /* Walk complete: the sort may span further invocations. */
         if (menu_dirwalk_sort_begin(state))
         {
            state->ok = true;
            task_nbio_slice_close(&b);
            task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
            return;
         }
      }

      if (menu_dirwalk_sort_step(state, &b))
      {
         state->ok = true;
         task_nbio_slice_close(&b);
         task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
         return;
      }
      task_nbio_slice_close(&b);
   }
}

#ifdef HAVE_RETROSMB
static bool menu_dirwalk_io_cancelled(void *userdata)
{
   return (task_get_flags((retro_task_t*)userdata)
         & RETRO_TASK_FLG_CANCELLED) != 0;
}
#endif

static void menu_dirwalk_task_handler(retro_task_t *task)
{
#ifdef HAVE_RETROSMB
   smb_cancel_scope(menu_dirwalk_io_cancelled, task);
#endif
   menu_dirwalk_task_run(task);
#ifdef HAVE_RETROSMB
   smb_cancel_scope(NULL, NULL);
#endif
}

/* Main thread (task_queue_check runs callbacks there for both queue
 * implementations). */
static void menu_dirwalk_task_callback(retro_task_t *task,
      void *task_data, void *user_data, const char *err)
{
   menu_dirwalk_task_state_t *state = NULL;

   (void)task_data;
   (void)user_data;
   (void)err;

   if (!task)
      return;
   if (!(state = (menu_dirwalk_task_state_t*)task->state))
      return;

   /* A cancelled or superseded walk: the cleanup that follows this
    * callback releases everything; the slot moved on. */
   if (state->generation != dirwalk_st.generation)
      return;

#ifdef HAVE_SMBCLIENT
   state->request_dir = NULL; /* The slot owns the completed request. */
#endif
   dirwalk_st.task = NULL;

   if (state->ok)
   {
      dirwalk_st.done_names = state->names;
      state->names          = NULL;
      dirwalk_st.done_list = state->list;   /* hand-off */
      state->list          = NULL;
      dirwalk_st.ready     = true;
   }
   else
   {
      /* Publish the failure for the refresh-triggered request to consume.
       * Restarting here would loop forever on an unreachable SMB server. */
      dirwalk_st.done_list = NULL;
      dirwalk_st.ready = true;
   }

   if (dirwalk_st.refresh_cb)
      dirwalk_st.refresh_cb(state->tag);
}

static void menu_dirwalk_task_free(retro_task_t *task)
{
   menu_dirwalk_task_state_t *state = NULL;

   if (!task)
      return;
   if (!(state = (menu_dirwalk_task_state_t*)task->state))
      return;

   dir_list_iter_free(state->iter);
#ifdef HAVE_SMBCLIENT
   smb_discovery_free(state->discovery);
   free(state->request_dir);
#endif
   /* A sort stopped part way: retro_msort_free() leaves every string
    * in the listing exactly once, then they move back from their keys
    * and from past the folder path */
   retro_msort_free(state->sort);
   dir_list_sort_keys_free(state->list, state->sort_keys);
   menu_dirwalk_names_free(state->names);
   if (state->list)
   {
      while (state->ext_count)
         state->list->elems[--state->ext_count].userdata = NULL;
      dir_list_sort_unshift(state->list, state->sort_shift);
      string_list_free(state->list);
   }
#ifdef RETRO_ATOMIC_HAS_PTR
   free(retro_atomic_load_acquire_ptr(&state->preview));
#endif
   free(state);
}

static bool menu_dirwalk_task_push(dir_list_iter_t *iter,
      struct string_list *list, struct menu_dirwalk_names *names,
      unsigned sort_mode, unsigned tag)
{
   retro_task_t *task               = NULL;
   menu_dirwalk_task_state_t *state = NULL;

   task  = task_init();
   state = (menu_dirwalk_task_state_t*)calloc(1, sizeof(*state));

   if (!task || !state)
   {
      if (task)
         free(task);
      if (state)
         free(state);
      return false;
   }

   state->iter       = iter;   /* NULL: sort-only task */
#ifdef HAVE_SMBCLIENT
   /* The slot borrows these strings until the main-thread callback
    * takes ownership back. A cancelled worker can finish opening the
    * share after the slot has moved on. */
   state->request_dir = dirwalk_st.ident.dir;
   state->request_ext = dirwalk_st.ident.ext;
   state->discover   = string_is_equal(dirwalk_st.ident.dir, "smb://");
   /* A listing handed over to be sorted is not a share to open. */
   if (!iter && !state->discover && !(names ? names->size : list->size)
         && task_queue_is_threaded()
         && string_starts_with(dirwalk_st.ident.dir, "smb://"))
   {
      state->include_dirs = dirwalk_st.ident.include_dirs;
      state->include_hidden = dirwalk_st.ident.include_hidden;
      state->include_compressed = dirwalk_st.ident.include_compressed;
      state->open_pending = true;
   }
#endif
   state->names      = names;
   state->list       = list;
   state->cmp        = names ? (sort_mode == MENU_DIRWALK_SORT_IGNORE_EXT
         ? menu_dirwalk_compare_stems : menu_dirwalk_compare_names)
         : menu_dirwalk_cmp(sort_mode);
   state->sort_mode  = sort_mode;
   state->tag        = tag;
   state->generation = dirwalk_st.generation;

   /* Silent task: no title, no notifications. */
   task->handler     = menu_dirwalk_task_handler;
   task->state       = state;
   task->title       = NULL;
   task->callback    = menu_dirwalk_task_callback;
   task->cleanup     = menu_dirwalk_task_free;

   task_queue_push(task);

   dirwalk_st.task = task;
   return true;
}

/* ------------------------------------------------------------------ */
/* Public API (main thread)                                           */
/* ------------------------------------------------------------------ */

void menu_dirwalk_cancel(void)
{
   /* New generation: a completion already in flight becomes stale
    * and its callback leaves the slot alone. */
   dirwalk_st.generation++;

   if (dirwalk_st.task)
   {
      /* Thread-safe under the threaded queue; the handler notices on
       * its next invocation and finishes, and the task's own cleanup
       * releases the iterator and partial list. */
#ifdef HAVE_SMBCLIENT
      dirwalk_st.ident.dir = NULL; /* Task cleanup owns the strings. */
#endif
      task_set_flags(dirwalk_st.task, RETRO_TASK_FLG_CANCELLED, true);
      dirwalk_st.task = NULL;
   }

   menu_dirwalk_names_free(dirwalk_st.done_names);
   dirwalk_st.done_names = NULL;
   if (dirwalk_st.done_list)
   {
      string_list_free(dirwalk_st.done_list);
      dirwalk_st.done_list = NULL;
   }
   dirwalk_st.ready = false;
   dirwalk_st.preview_active = false;

   menu_dirwalk_ident_clear(&dirwalk_st.ident);
   dirwalk_st.have_ident = false;
}

bool menu_dirwalk_pending(void)
{
   return (dirwalk_st.task != NULL) || dirwalk_st.ready;
}

void menu_dirwalk_poll(void)
{
#ifdef RETRO_ATOMIC_HAS_PTR
   menu_dirwalk_task_state_t *state = dirwalk_st.task
         ? (menu_dirwalk_task_state_t*)dirwalk_st.task->state : NULL;
   if (state && !state->preview_notified
         && retro_atomic_load_acquire_ptr(&state->preview))
   {
      state->preview_notified = true;
      if (dirwalk_st.refresh_cb)
         dirwalk_st.refresh_cb(state->tag);
   }
#endif
}

bool menu_dirwalk_preview_active(void)
{
   return dirwalk_st.preview_active;
}

size_t menu_dirwalk_result_size(void)
{
   if (dirwalk_st.ready && dirwalk_st.done_names)
      return dirwalk_st.done_names->size;
   return dirwalk_st.ready && dirwalk_st.done_list
      ? dirwalk_st.done_list->size : 0;
}

void menu_dirwalk_set_refresh_cb(void (*cb)(unsigned tag))
{
   dirwalk_st.refresh_cb = cb;
}

static enum menu_dirwalk_status menu_dirwalk_request_internal(
      const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed,
      enum menu_dirwalk_sort sort_mode, unsigned tag,
      struct string_list **out_list, struct menu_dirwalk_names **out_names,
      struct file_list_strings **strings)
{
   dir_list_iter_t *iter    = NULL;
   struct string_list *list = NULL;
   struct menu_dirwalk_names *names = NULL;
   nbio_budget_t b;
   int r;

   if (!dir || !*dir || (!out_list && !out_names))
      return MENU_DIRWALK_FAILED;

   if (   dirwalk_st.have_ident
       && dirwalk_st.ident.name_rows == (out_names != NULL)
       && menu_dirwalk_ident_matches(&dirwalk_st.ident, dir, ext,
            include_dirs, include_hidden, include_compressed,
            (unsigned)sort_mode, tag))
   {
      if (dirwalk_st.ready)
      {
         /* Consume: the identity is spent, so a later visit to the
          * same directory enumerates afresh, exactly as every visit
          * does today. */
         if (out_names)
            *out_names = dirwalk_st.done_names;
         else
            *out_list = dirwalk_st.done_list;
         dirwalk_st.done_names = NULL;
         dirwalk_st.done_list = NULL;
         dirwalk_st.ready     = false;
         dirwalk_st.preview_active = false;
         menu_dirwalk_ident_clear(&dirwalk_st.ident);
         dirwalk_st.have_ident = false;
         return (out_names ? *out_names != NULL : *out_list != NULL)
               ? MENU_DIRWALK_DONE : MENU_DIRWALK_FAILED;
      }
      if (dirwalk_st.task)
      {
#ifdef RETRO_ATOMIC_HAS_PTR
         menu_dirwalk_task_state_t *state =
               (menu_dirwalk_task_state_t*)dirwalk_st.task->state;
         struct string_list *preview = (struct string_list*)
               retro_atomic_load_acquire_ptr(&state->preview);
         if (out_list && preview)
         {
            state->preview_notified = true;
            dirwalk_st.preview_active = true;
            *out_list = preview;
            return MENU_DIRWALK_PREVIEW;
         }
#endif
         return MENU_DIRWALK_PENDING;
      }
      /* Identity recorded but neither pending nor ready: the task
       * push failed last time.  Fall through and start over. */
   }

   /* Different request (or restart): supersede whatever is there. */
   menu_dirwalk_cancel();

   if (out_names)
   {
      if (!(names = (struct menu_dirwalk_names*)calloc(1, sizeof(*names))))
         return MENU_DIRWALK_FAILED;
      names->strings = *strings ? *strings : file_list_strings_new(4096);
      if (!names->strings)
      {
         free(names);
         return MENU_DIRWALK_FAILED;
      }
      *strings = NULL;
      names->playlists = tag == MENU_DIRWALK_TAG_PLAYLISTS;
      if ((names->playlists || tag == MENU_DIRWALK_TAG_ADD_TO_PLAYLIST ||
           tag == MENU_DIRWALK_TAG_PLAYLIST_MANAGER) &&
          !menu_dirwalk_prefix(names, dir))
      {
         menu_dirwalk_names_free(names);
         return MENU_DIRWALK_FAILED;
      }
   }
   else if (!(list = string_list_new()))
      return MENU_DIRWALK_FAILED;

#ifdef HAVE_SMBCLIENT
   /* Even opendir waits for network replies. Discovery must start on
    * the scheduled task, including with the non-threaded task queue. */
   if (string_is_equal(dir, "smb://")
         || (task_queue_is_threaded() && string_starts_with(dir, "smb://")))
      goto defer;
#endif

   /* NULL under the same condition dir_list_new() returns NULL:
    * unreadable directory (or allocation failure).  The caller's
    * existing error entry covers it. */
   if (!(iter = menu_dirwalk_open(dir, ext, include_dirs,
         include_hidden, include_compressed, list, names, tag)))
   {
      menu_dirwalk_names_free(names);
      string_list_free(list);
      return MENU_DIRWALK_FAILED;
   }

   menu_dirwalk_collect_stat(iter, sort_mode, tag);
   /* Fast path: one budgeted pass, synchronously.  The iterator
    * consults the window between entries with a one-entry floor, so
    * this single call walks as much as the shared window allows -
    * for small and medium directories, all of it. */
   task_nbio_slice_open(&b);
   r = dir_list_iter_step(iter, menu_dirwalk_within_budget, &b);
   task_nbio_slice_close(&b);

   if (r > 0)
   {
      dir_list_iter_free(iter);
      iter = NULL;
      if (   sort_mode == MENU_DIRWALK_SORT_NONE
          || (names ? names->size : list->size) <= MENU_DIRWALK_SORT_SYNC_MAX)
      {
         menu_dirwalk_sort_result(list, names, (unsigned)sort_mode);
         if (out_names)
            *out_names = names;
         else
            *out_list = list;
         return MENU_DIRWALK_DONE;
      }
      /* The walk fit the window but the listing is too large to
       * sort inside it: defer just the sort.  Falls through to the
       * task push below with no iterator. */
   }
   else if (r < 0)
   {
      dir_list_iter_free(iter);
      menu_dirwalk_names_free(names);
      string_list_free(list);
      return MENU_DIRWALK_FAILED;
   }

#ifdef HAVE_SMBCLIENT
defer:
#endif
   /* Too large for the window: record the identity and hand the
    * remaining work (walk and/or sort) to a task. */
   dirwalk_st.ident.dir = menu_dirwalk_copy_request(dir, ext,
         &dirwalk_st.ident.ext);
   dirwalk_st.ident.name_rows          = out_names != NULL;
   dirwalk_st.ident.include_dirs       = include_dirs;
   dirwalk_st.ident.include_hidden     = include_hidden;
   dirwalk_st.ident.include_compressed = include_compressed;
   dirwalk_st.ident.sort_mode          = (unsigned)sort_mode;
   dirwalk_st.ident.tag                = tag;
   dirwalk_st.have_ident               = true;

   if (   !dirwalk_st.ident.dir
       || !menu_dirwalk_task_push(iter, list, names, (unsigned)sort_mode, tag))
   {
      dir_list_iter_free(iter);
      menu_dirwalk_names_free(names);
      string_list_free(list);
      menu_dirwalk_ident_clear(&dirwalk_st.ident);
      dirwalk_st.have_ident = false;
      return MENU_DIRWALK_FAILED;
   }

   return MENU_DIRWALK_PENDING;
}

enum menu_dirwalk_status menu_dirwalk_request(
      const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed,
      enum menu_dirwalk_sort sort_mode, unsigned tag,
      struct string_list **out_list)
{
   return menu_dirwalk_request_internal(dir, ext, include_dirs,
         include_hidden, include_compressed, sort_mode, tag,
         out_list, NULL, NULL);
}

enum menu_dirwalk_status menu_dirwalk_request_names(const char *dir,
      const char *ext, bool include_dirs, bool include_hidden, unsigned tag,
      struct file_list_strings **strings, struct menu_dirwalk_names *out)
{
   struct menu_dirwalk_names *names = NULL;
   enum menu_dirwalk_status status;
   if (!strings || !out)
      return MENU_DIRWALK_FAILED;
   status = menu_dirwalk_request_internal(dir, ext, include_dirs, include_hidden,
         false, tag == MENU_DIRWALK_TAG_PLAYLISTS
               ? MENU_DIRWALK_SORT_IGNORE_EXT : MENU_DIRWALK_SORT_DIR_FIRST,
         tag, NULL, &names, strings);
   if (status == MENU_DIRWALK_DONE)
   {
      file_list_strings_release(*strings);
      *strings = names->strings;
      *out = *names;
      free(names);
   }
   return status;
}

/* Append in enumeration order. The caller chooses the sort once all
 * contributing directories have been visited. */
static bool menu_dirwalk_append_names(struct menu_dirwalk_names *out,
      const char *dir, const char *ext, bool hidden, bool compressed)
{
   dir_list_iter_t *iter;
   int result;
   if (!dir || !*dir || !menu_dirwalk_prefix(out, dir))
      return false;
   iter = menu_dirwalk_open(dir, ext, true, hidden, compressed, NULL, out,
         MENU_DIRWALK_TAG_NONE);
   if (!iter)
      return false;
   result = dir_list_iter_step(iter, NULL, NULL);
   dir_list_iter_free(iter);
   return result > 0;
}

struct menu_core_package_listing
{
   struct menu_dirwalk_names *names;
   const char *ext;
   bool hidden;
};

static void menu_dirwalk_append_core_package(const char *dir, void *ctx)
{
   struct menu_core_package_listing *packages = (struct menu_core_package_listing*)ctx;
   menu_dirwalk_append_names(packages->names, dir, packages->ext, packages->hidden, true);
}

static int menu_dirwalk_compare_full_paths(const void *x, const void *y)
{
   const struct menu_dirwalk_name *a = (const struct menu_dirwalk_name*)x;
   const struct menu_dirwalk_name *b = (const struct menu_dirwalk_name*)y;
   const char *apath = menu_dirwalk_full_path(a);
   const char *bpath = menu_dirwalk_full_path(b);
   if (a->type != b->type)
      return b->type - a->type;
   if (a->prefix_len == b->prefix_len && !memcmp(apath, bpath, a->prefix_len))
      return dir_list_compare_paths(a->name, b->name, false);
   return dir_list_compare_paths(apath, bpath, false);
}

void menu_dirwalk_read_core_packages(const char *dir, const char *ext, bool hidden,
      void (*packages)(void (*visit)(const char*, void*), void*),
      struct file_list_strings **strings, struct menu_dirwalk_names *out)
{
   struct menu_core_package_listing listing;
   if (!*strings && !(*strings = file_list_strings_new(4096)))
      return;
   out->strings = *strings;
   listing.names = out;
   listing.ext = ext;
   listing.hidden = hidden;
   menu_dirwalk_append_names(out, dir, ext, hidden, false);
   packages(menu_dirwalk_append_core_package, &listing);
   if (out->size > 1)
      qsort(out->rows, out->size, sizeof(*out->rows), menu_dirwalk_compare_full_paths);
}

bool menu_dirwalk_read_names(const char *dir, bool include_hidden,
      bool horizontal_playlists, struct file_list_strings **strings,
      struct menu_dirwalk_names *out)
{
   if (!dir || !*dir || !strings || !out)
      return false;
   if (!*strings && !(*strings = file_list_strings_new(4096)))
      return false;
   memset(out, 0, sizeof(*out));
   out->strings    = *strings;
   out->playlists  = horizontal_playlists;
   out->horizontal = horizontal_playlists;
   if (!menu_dirwalk_append_names(out, dir, NULL, include_hidden, true))
   {
      free(out->rows);
      memset(out, 0, sizeof(*out));
      return false;
   }
   menu_dirwalk_sort_result(NULL, out, horizontal_playlists
         ? MENU_DIRWALK_SORT_IGNORE_EXT : MENU_DIRWALK_SORT_DIR_FIRST);
   return true;
}

enum menu_dirwalk_status menu_dirwalk_request_listing(
      const char *dir, const char *ext,
      enum menu_dirwalk_sort sort_mode, unsigned tag,
      struct string_list *list, struct string_list **out_list)
{
   if (!dir || !*dir || !out_list)
   {
      if (list)
         string_list_free(list);
      return MENU_DIRWALK_FAILED;
   }

   if (   dirwalk_st.have_ident
       && menu_dirwalk_ident_matches(&dirwalk_st.ident, dir, ext,
            false, false, false, (unsigned)sort_mode, tag))
   {
      if (list)
         string_list_free(list);
      if (dirwalk_st.ready)
      {
         *out_list            = dirwalk_st.done_list;
         dirwalk_st.done_list = NULL;
         dirwalk_st.ready     = false;
         menu_dirwalk_ident_clear(&dirwalk_st.ident);
         dirwalk_st.have_ident = false;
         return *out_list ? MENU_DIRWALK_DONE : MENU_DIRWALK_FAILED;
      }
      if (dirwalk_st.task)
         return MENU_DIRWALK_PENDING;
      /* The task push failed last time: the caller lists again. */
      menu_dirwalk_ident_clear(&dirwalk_st.ident);
      dirwalk_st.have_ident = false;
      return MENU_DIRWALK_FAILED;
   }

   /* A probe for a listing nobody handed over: the caller reads it. */
   if (!list)
      return MENU_DIRWALK_FAILED;

   menu_dirwalk_cancel();

   /* The same split as a walk that fit its window: sorted on the spot
    * up to the inline limit, the rest by the budgeted sort. */
   if (   sort_mode == MENU_DIRWALK_SORT_NONE
       || list->size <= MENU_DIRWALK_SORT_SYNC_MAX)
   {
      menu_dirwalk_sort(list, (unsigned)sort_mode);
      *out_list = list;
      return MENU_DIRWALK_DONE;
   }

   dirwalk_st.ident.dir = menu_dirwalk_copy_request(dir, ext,
         &dirwalk_st.ident.ext);
   dirwalk_st.ident.include_dirs       = false;
   dirwalk_st.ident.include_hidden     = false;
   dirwalk_st.ident.include_compressed = false;
   dirwalk_st.ident.sort_mode          = (unsigned)sort_mode;
   dirwalk_st.ident.tag                = tag;
   dirwalk_st.have_ident               = true;

   if (   !dirwalk_st.ident.dir
       || !menu_dirwalk_task_push(NULL, list, NULL, (unsigned)sort_mode, tag))
   {
      menu_dirwalk_ident_clear(&dirwalk_st.ident);
      dirwalk_st.have_ident = false;
      /* Sorted here after all: a stall beats a lost listing. */
      menu_dirwalk_sort(list, (unsigned)sort_mode);
      *out_list = list;
      return MENU_DIRWALK_DONE;
   }

   return MENU_DIRWALK_PENDING;
}
