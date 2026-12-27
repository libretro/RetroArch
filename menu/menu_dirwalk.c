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
#include "menu_rows.h"
#include "menu_entries.h"
#include <compat/strcasestr.h>
#include <retro_miscellaneous.h>
#include <lists/retro_msort.h>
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
 * copied elements. Directory and stem sorts compare the same path keys
 * as the blocking directory listing.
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
   const uint8_t *search;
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
   char *request_ext;
#endif
   char *request_dir;
   struct menu_dirwalk_list *list;
   struct menu_dirwalk_names *names;
#ifdef RETRO_ATOMIC_HAS_PTR
   retro_atomic_ptr_t preview;
#endif
   dir_list_sort_cmp_t cmp;         /* NULL when sort_mode is NONE */
   retro_msort_t *sort;             /* the stepped sort, once the walk ends */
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
   struct menu_dirwalk_list *done_list;   /* completed, awaiting pickup */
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

static void menu_dirwalk_collect_stat(dir_list_iter_t *iter, unsigned mode)
{
   bool date = mode == MENU_DIRWALK_SORT_DATE || mode == MENU_DIRWALK_SORT_DATE_DESC;
   if (!date && mode != MENU_DIRWALK_SORT_SIZE && mode != MENU_DIRWALK_SORT_SIZE_DESC)
      return;
   dir_list_iter_collect_stat(iter, date);
}

static void menu_dirwalk_list_clear(struct menu_dirwalk_list *list)
{
   menu_string_store_release(list->strings);
   free(list->rows);
   memset(list, 0, sizeof(*list));
}

void menu_dirwalk_list_free(struct menu_dirwalk_list *list)
{
   if (list)
   {
      menu_dirwalk_list_clear(list);
      free(list);
   }
}

static size_t menu_dirwalk_search_size(const menu_search_terms_t *search)
{
   size_t bytes = 1;
   unsigned i;
   if (!search || !search->size)
      return 0;
   for (i = 0; i < search->size; i++)
      bytes += 1 + search->term_bytes[i];
   return bytes;
}

static const uint8_t *menu_dirwalk_pack_search(uint8_t *dst,
      const menu_search_terms_t *search)
{
   uint8_t *start = dst;
   unsigned i;
   *dst++ = search->size;
   for (i = 0; i < search->size; i++)
   {
      unsigned len = search->term_bytes[i];
      *dst++ = (uint8_t)len;
      memcpy(dst, search->terms[i], len);
      dst += len;
   }
   return start;
}

/* An unfiltered walk can serve any subsequent search. Once names have
 * been discarded, only the same terms can consume the result. */
static bool menu_dirwalk_search_matches(const uint8_t *packed,
      const menu_search_terms_t *search)
{
   unsigned i;
   if (!packed)
      return true;
   if (!search || *packed++ != search->size)
      return false;
   for (i = 0; i < search->size; i++)
   {
      unsigned len = *packed++;
      if (len != search->term_bytes[i] || memcmp(packed, search->terms[i], len))
         return false;
      packed += len;
   }
   return true;
}

static bool menu_dirwalk_entry_emit(void *ctx, const char *name, size_t name_len,
      int type, const int64_t *key, size_t ext_offset)
{
   struct menu_dirwalk_list *list = (struct menu_dirwalk_list*)ctx;
   struct menu_dirwalk_entry *row;
   if (list->search)
   {
      const uint8_t *term = list->search;
      unsigned count = *term++;
      while (count--)
      {
         unsigned len = *term++;
         if (len && !compat_strcasestr_span(name, name_len, (const char*)term, len))
         {
            /* Preserve the original preview window even for sparse hits. */
            if (list->size + list->preview_skipped < MENU_DIRWALK_PREVIEW_ENTRIES)
               list->preview_skipped++;
            return true;
         }
         term += len;
      }
   }
   if (list->size == list->capacity)
   {
      size_t cap = list->capacity ? list->capacity * 2 : 32;
      if (cap < list->capacity || cap > SIZE_MAX / sizeof(*row))
         return false;
      if (!(row = (struct menu_dirwalk_entry*)realloc(list->rows, cap * sizeof(*row))))
         return false;
      list->rows = row;
      list->capacity = cap;
   }
   row = &list->rows[list->size];
   if (!list->strings && !(list->strings = menu_string_store_new_limited(4096, 64 * 1024)))
      return false;
   {
      size_t off = key && (uint64_t)*key > UINT32_MAX ? sizeof(*key) : 0;
      char *stored;
      if (name_len >= SIZE_MAX - off ||
            !(stored = menu_string_store_alloc(list->strings, off + name_len + 1)))
         return false;
      if (off)
         memcpy(stored, key, sizeof(*key));
      row->name = stored + off;
      memcpy(row->name, name, name_len + 1);
      row->type = type;
      row->prefix = list->prefix;
      row->has_stat = key != NULL;
      row->wide_stat = off != 0;
      row->key = key ? (uint32_t)*key : (uint32_t)ext_offset;
      if (list->by_extension && !ext_offset && type != RARCH_DIRECTORY)
      {
         const char *ext = path_get_extension(name);
         row->key = (uint32_t)(*ext ? (size_t)(ext - name) : name_len);
      }
   }
   list->size++;
   return true;
}

bool menu_dirwalk_list_add(struct menu_dirwalk_list *list, const char *name, int type)
{
   return menu_dirwalk_entry_emit(list, name, strlen(name), type, NULL, 0);
}

static int menu_dirwalk_compare(const struct menu_dirwalk_entry *a,
      const struct menu_dirwalk_entry *b, unsigned mode)
{
   bool desc = mode == MENU_DIRWALK_SORT_NAME_DESC || mode == MENU_DIRWALK_SORT_DATE_DESC
         || mode == MENU_DIRWALK_SORT_SIZE_DESC || mode == MENU_DIRWALK_SORT_TYPE_DESC;
   bool folder = a->type == RARCH_DIRECTORY;
   int order = 0;
   if (mode == MENU_DIRWALK_SORT_DIR_FIRST || mode == MENU_DIRWALK_SORT_IGNORE_EXT)
   {
      if (a->type != b->type)
         return b->type - a->type;
   }
   else if (folder != (b->type == RARCH_DIRECTORY))
      return folder ? -1 : 1;
   else if (mode == MENU_DIRWALK_SORT_SIZE || mode == MENU_DIRWALK_SORT_SIZE_DESC
         || mode == MENU_DIRWALK_SORT_DATE || mode == MENU_DIRWALK_SORT_DATE_DESC)
   {
      if (a->has_stat != b->has_stat)
         return a->has_stat ? -1 : 1;
      if (a->has_stat && !(a->wide_stat | b->wide_stat))
         order = (a->key > b->key) - (a->key < b->key);
      else if (a->has_stat)
      {
         int64_t x = menu_dirwalk_stat(a);
         int64_t y = menu_dirwalk_stat(b);
         order = (x > y) - (x < y);
      }
   }
   else if (!folder && (mode == MENU_DIRWALK_SORT_TYPE || mode == MENU_DIRWALK_SORT_TYPE_DESC))
      order = strcasecmp(a->name + a->key, b->name + b->key);
   if (order)
      return desc ? (order > 0 ? -1 : 1) : order;
   order = dir_list_compare_paths(a->name + a->prefix, b->name + b->prefix,
         mode == MENU_DIRWALK_SORT_IGNORE_EXT);
   return mode == MENU_DIRWALK_SORT_NAME_DESC ? -order : order;
}

#define WALK_COMPARE(name, mode) \
   static int menu_dirwalk_##name(const void *a, const void *b) \
   { return menu_dirwalk_compare((const struct menu_dirwalk_entry*)a, \
         (const struct menu_dirwalk_entry*)b, mode); }
WALK_COMPARE(dir_first, MENU_DIRWALK_SORT_DIR_FIRST)
WALK_COMPARE(ignore_ext, MENU_DIRWALK_SORT_IGNORE_EXT)
WALK_COMPARE(name_desc, MENU_DIRWALK_SORT_NAME_DESC)
WALK_COMPARE(stat_asc, MENU_DIRWALK_SORT_SIZE)
WALK_COMPARE(stat_desc, MENU_DIRWALK_SORT_SIZE_DESC)
WALK_COMPARE(type_asc, MENU_DIRWALK_SORT_TYPE)
WALK_COMPARE(type_desc, MENU_DIRWALK_SORT_TYPE_DESC)
#undef WALK_COMPARE

static dir_list_sort_cmp_t menu_dirwalk_cmp(unsigned mode)
{
   switch (mode)
   {
      case MENU_DIRWALK_SORT_DIR_FIRST: return menu_dirwalk_dir_first;
      case MENU_DIRWALK_SORT_IGNORE_EXT: return menu_dirwalk_ignore_ext;
      case MENU_DIRWALK_SORT_NAME_DESC: return menu_dirwalk_name_desc;
      case MENU_DIRWALK_SORT_SIZE:
      case MENU_DIRWALK_SORT_DATE: return menu_dirwalk_stat_asc;
      case MENU_DIRWALK_SORT_DATE_DESC:
      case MENU_DIRWALK_SORT_SIZE_DESC: return menu_dirwalk_stat_desc;
      case MENU_DIRWALK_SORT_TYPE: return menu_dirwalk_type_asc;
      case MENU_DIRWALK_SORT_TYPE_DESC: return menu_dirwalk_type_desc;
      default: return NULL;
   }
}

static void menu_dirwalk_sort(struct menu_dirwalk_list *list, unsigned mode)
{
   dir_list_sort_cmp_t cmp = menu_dirwalk_cmp(mode);
   if (cmp && list->size > 1)
      qsort(list->rows, list->size, sizeof(*list->rows), cmp);
}

static bool menu_dirwalk_within_budget(void *ud)
{
   return task_nbio_slice_within_budget(ud, 0, 0);
}

static void menu_dirwalk_names_free(struct menu_dirwalk_names *names)
{
   if (names)
   {
      menu_string_store_release(names->strings);
      free(names->rows);
      free(names);
   }
}

/* Borrow the directory during enumeration. A deferred walk switches
 * to its own request string before the worker can run. */
static bool menu_dirwalk_prefix(struct menu_dirwalk_names *names,
      const char *dir)
{
   size_t len = strlen(dir);
   names->prefix = dir;
   names->prefix_slash = dir[len - 1] != '/' && dir[len - 1] != '\\';
   names->prefix_len = len + names->prefix_slash;
   return names->prefix_len < PATH_MAX_LENGTH;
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
   if (!names->strings && !(names->strings = menu_string_store_new(4096)))
      return false;
   if (!(stored = menu_string_store_alloc(names->strings, off + len + 1)))
      return false;
   if (off)
   {
      memcpy(stored, names->prefix, off - names->prefix_slash);
      if (names->prefix_slash)
         stored[off - 1] = '/';
   }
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

static void menu_dirwalk_sort_result(struct menu_dirwalk_list *list,
      struct menu_dirwalk_names *names, unsigned mode)
{
   if (!names)
      menu_dirwalk_sort(list, mode);
   else if (names->size > 1)
      qsort(names->rows, names->size, sizeof(*names->rows),
            mode == MENU_DIRWALK_SORT_IGNORE_EXT ? menu_dirwalk_compare_stems : menu_dirwalk_compare_names);
}

/* A directory picker never shows files. Drop them before growing the
 * row array, storing names or scheduling a sort for the result. */
static bool menu_dirwalk_directory_emit(void *ctx, const char *name, size_t name_len,
      int type, const int64_t *key, size_t ext_offset)
{
   return type != RARCH_DIRECTORY
      || menu_dirwalk_entry_emit(ctx, name, name_len, type, key, ext_offset);
}

static dir_list_iter_t *menu_dirwalk_open(const char *dir, const char *ext,
      bool dirs, bool hidden, bool compressed, struct menu_dirwalk_list *list,
      struct menu_dirwalk_names *names, unsigned tag)
{
   if (names)
      return dir_list_iter_new_sink(dir, ext, dirs, hidden, compressed,
            menu_dirwalk_name_emit, names);
   if (!menu_dirwalk_progressive(tag))
   {
      size_t len = strlen(dir);
      list->prefix = len < (1u << 26) ? (unsigned)len : 0;
   }
   return dir_list_iter_new_entry_spans(dir, ext, dirs, hidden, compressed,
         menu_dirwalk_progressive(tag), tag == MENU_DIRWALK_TAG_DIRECTORIES
            ? menu_dirwalk_directory_emit : menu_dirwalk_entry_emit, list);
}

/* Enter the budgeted sort.  Allocation failure falls back to the
 * one-shot qsort - a stall is a lesser evil than a lost listing -
 * and reports the phase complete. */
static bool menu_dirwalk_sort_begin(menu_dirwalk_task_state_t *state)
{
   size_t n = state->names ? state->names->size : state->list->size;
   void *rows = state->names ? (void*)state->names->rows : (void*)state->list->rows;
   size_t width = state->names ? sizeof(*state->names->rows) : sizeof(*state->list->rows);

   if (!state->cmp || n <= 1)
      return true;   /* nothing to do */

   if (!(state->sort = retro_msort_new(rows, n, width, state->cmp,
         MENU_DIRWALK_SORT_RUN, MENU_DIRWALK_SORT_BATCH)))
   {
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
      free(state->list->rows);
      state->list->rows = (struct menu_dirwalk_entry*)rows;
      state->list->capacity = state->list->size;
   }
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
      if (state->list && menu_dirwalk_progressive(state->tag)
            && !state->preview_sent
            && state->list->size + state->list->preview_skipped >= MENU_DIRWALK_PREVIEW_ENTRIES)
      {
         struct menu_dirwalk_list *preview;
         size_t count = MENU_DIRWALK_PREVIEW_ENTRIES - state->list->preview_skipped;
         state->preview_sent = true;
         preview = (struct menu_dirwalk_list*)malloc(sizeof(*preview)
               + count * sizeof(*preview->rows));
         if (preview)
         {
            preview->strings = menu_string_store_freeze_prefix(
                  &state->list->strings);
            preview->search = state->list->search;
            preview->rows = (struct menu_dirwalk_entry*)(preview + 1);
            preview->size = count;
            preview->capacity = 0;
            /* Strings belong to the task until its main-thread callback.
             * Elements need a snapshot: the worker reallocates and sorts. */
            if (count)
               memcpy(preview->rows, state->list->rows,
                     count * sizeof(*preview->rows));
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
      menu_dirwalk_collect_stat(state->iter, state->sort_mode);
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
         state->ok = true;
         for (i = 0; i < count; i++)
         {
            char path[64];
            strlcpy_lit(path, "smb://", sizeof(path));
            strlcat(path, smb_discovery_host(state->discovery, i), sizeof(path));
            if (!(state->names
                     ? menu_dirwalk_name_emit(state->names,
                           state->names->prefix ? path + STRLEN_CONST("smb://") : path,
                           RARCH_DIRECTORY)
                     : menu_dirwalk_list_add(state->list, path, RARCH_DIRECTORY)))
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

      if (!state->sort)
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
   smb_cancel_t scope;
   smb_cancel_t *previous;
   scope.cancelled = menu_dirwalk_io_cancelled;
   scope.userdata  = task;
   previous        = smb_cancel_scope(&scope);
#endif
   menu_dirwalk_task_run(task);
#ifdef HAVE_RETROSMB
   smb_cancel_scope(previous);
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

   state->request_dir = NULL; /* The slot owns the completed request. */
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
      dirwalk_st.ident.search = NULL; /* The failed task releases its list. */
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
#endif
   free(state->request_dir);
   /* The pools own all names. Neither discarded array needs restoring. */
   retro_msort_discard(state->sort);
   menu_dirwalk_names_free(state->names);
   menu_dirwalk_list_free(state->list);
#ifdef RETRO_ATOMIC_HAS_PTR
   free(retro_atomic_load_acquire_ptr(&state->preview));
#endif
   free(state);
}

static bool menu_dirwalk_task_push(dir_list_iter_t *iter,
      struct menu_dirwalk_list *list, struct menu_dirwalk_names *names,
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
   /* The slot borrows these strings until the main-thread callback
    * takes ownership back. A cancelled worker can finish opening the
    * share after the slot has moved on. */
   state->request_dir = dirwalk_st.ident.dir;
   if (names && names->prefix)
      names->prefix = state->request_dir;
#ifdef HAVE_SMBCLIENT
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
      dirwalk_st.ident.dir = NULL; /* Task cleanup owns the strings. */
      task_set_flags(dirwalk_st.task, RETRO_TASK_FLG_CANCELLED, true);
      dirwalk_st.task = NULL;
   }

   menu_dirwalk_names_free(dirwalk_st.done_names);
   dirwalk_st.done_names = NULL;
   if (dirwalk_st.done_list)
   {
      menu_dirwalk_list_free(dirwalk_st.done_list);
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
      struct menu_dirwalk_list **out_list, struct menu_dirwalk_names **out_names,
      struct menu_string_store **strings,
      const menu_search_terms_t *search)
{
   dir_list_iter_t *iter    = NULL;
   struct menu_dirwalk_list *list = NULL;
   struct menu_dirwalk_names *names = NULL;
   nbio_budget_t b;
   int r;

   if (!dir || !*dir || (!out_list && !out_names))
      return MENU_DIRWALK_FAILED;

   if (   dirwalk_st.have_ident
       && dirwalk_st.ident.name_rows == (out_names != NULL)
       && menu_dirwalk_search_matches(dirwalk_st.ident.search, search)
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
         struct menu_dirwalk_list *preview = (struct menu_dirwalk_list*)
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
      names->strings = *strings;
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
   /* Allocate row storage on the first accepted entry. */
   else
   {
      size_t bytes = menu_dirwalk_search_size(search);
      if (!(list = (struct menu_dirwalk_list*)calloc(1, sizeof(*list) + bytes)))
         return MENU_DIRWALK_FAILED;
      if (bytes)
         list->search = menu_dirwalk_pack_search((uint8_t*)(list + 1), search);
   }

   if (list)
   {
      list->by_extension = sort_mode == MENU_DIRWALK_SORT_TYPE || sort_mode == MENU_DIRWALK_SORT_TYPE_DESC;
   }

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
      menu_dirwalk_list_free(list);
      return MENU_DIRWALK_FAILED;
   }

   menu_dirwalk_collect_stat(iter, sort_mode);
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
      menu_dirwalk_list_free(list);
      return MENU_DIRWALK_FAILED;
   }

#ifdef HAVE_SMBCLIENT
defer:
#endif
   /* Too large for the window: record the identity and hand the
    * remaining work (walk and/or sort) to a task. */
   dirwalk_st.ident.dir = menu_dirwalk_copy_request(dir, ext,
         &dirwalk_st.ident.ext);
   dirwalk_st.ident.search             = list ? list->search : NULL;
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
      menu_dirwalk_list_free(list);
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
      struct menu_dirwalk_list **out_list)
{
   return menu_dirwalk_request_search(dir, ext, include_dirs, include_hidden,
         include_compressed, sort_mode, tag, out_list, NULL);
}

enum menu_dirwalk_status menu_dirwalk_request_search(
      const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed,
      enum menu_dirwalk_sort sort_mode, unsigned tag,
      struct menu_dirwalk_list **out_list,
      const menu_search_terms_t *search)
{
   return menu_dirwalk_request_internal(dir, ext, include_dirs,
         include_hidden, include_compressed, sort_mode, tag,
         out_list, NULL, NULL, search);
}

enum menu_dirwalk_status menu_dirwalk_request_names(const char *dir,
      const char *ext, bool include_dirs, bool include_hidden, unsigned tag,
      struct menu_string_store **strings, struct menu_dirwalk_names *out)
{
   struct menu_dirwalk_names *names = NULL;
   enum menu_dirwalk_status status;
   if (!strings || !out)
      return MENU_DIRWALK_FAILED;
   status = menu_dirwalk_request_internal(dir, ext, include_dirs, include_hidden,
         false, tag == MENU_DIRWALK_TAG_PLAYLISTS
               ? MENU_DIRWALK_SORT_IGNORE_EXT : MENU_DIRWALK_SORT_DIR_FIRST,
         tag, NULL, &names, strings, NULL);
   if (status == MENU_DIRWALK_DONE)
   {
      menu_string_store_release(*strings);
      *strings = names->strings;
      names->prefix = NULL;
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

bool menu_dirwalk_read_core_packages(const char *dir, const char *ext, bool hidden,
      void (*packages)(void (*visit)(const char*, void*), void*),
      struct menu_string_store **strings, struct menu_dirwalk_names *out)
{
   bool ok;
   struct menu_core_package_listing listing;
   out->strings = *strings;
   listing.names = out;
   listing.ext = ext;
   listing.hidden = hidden;
   ok = menu_dirwalk_append_names(out, dir, ext, hidden, false);
   packages(menu_dirwalk_append_core_package, &listing);
   *strings = out->strings;
   out->prefix = NULL;
   if (out->size > 1)
      qsort(out->rows, out->size, sizeof(*out->rows), menu_dirwalk_compare_full_paths);
   return ok || out->size > 0;
}

bool menu_dirwalk_read_names(const char *dir, bool include_hidden,
      bool horizontal_playlists, struct menu_string_store **strings,
      struct menu_dirwalk_names *out)
{
   bool ok;
   if (!dir || !*dir || !strings || !out)
      return false;
   memset(out, 0, sizeof(*out));
   out->strings    = *strings;
   out->playlists  = horizontal_playlists;
   out->horizontal = horizontal_playlists;
   ok = menu_dirwalk_append_names(out, dir, NULL, include_hidden, true);
   *strings = out->strings;
   out->prefix = NULL;
   if (!ok)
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
      bool (*read_list)(struct menu_dirwalk_list*, const char*, const char*),
      struct menu_dirwalk_list *out, const menu_search_terms_t *search)
{
   struct menu_dirwalk_list *pending;
   size_t bytes;
   if (!dir || !*dir || !read_list || !out)
      return MENU_DIRWALK_FAILED;

   if (dirwalk_st.have_ident && !dirwalk_st.ident.name_rows
         && menu_dirwalk_search_matches(dirwalk_st.ident.search, search)
         && menu_dirwalk_ident_matches(&dirwalk_st.ident, dir, ext,
               false, false, false, (unsigned)sort_mode, tag))
   {
      if (dirwalk_st.ready)
      {
         pending = dirwalk_st.done_list;
         dirwalk_st.done_list = NULL;
         dirwalk_st.ready = false;
         menu_dirwalk_ident_clear(&dirwalk_st.ident);
         dirwalk_st.have_ident = false;
         if (!pending)
            return MENU_DIRWALK_FAILED;
         *out = *pending;
         free(pending);
         return MENU_DIRWALK_DONE;
      }
      if (dirwalk_st.task)
         return MENU_DIRWALK_PENDING;
   }

   /* Archive headers move from the stack to the sort task and back.
    * Keep the search snapshot in the same store as the accepted names. */
   bytes = menu_dirwalk_search_size(search);
   if (bytes)
   {
      uint8_t *dst;
      out->strings = menu_string_store_new_limited(4096, 64 * 1024);
      if (!(dst = (uint8_t*)menu_string_store_alloc(out->strings, bytes)))
      {
         menu_dirwalk_list_clear(out);
         return MENU_DIRWALK_FAILED;
      }
      out->search = menu_dirwalk_pack_search(dst, search);
   }
   out->by_extension = sort_mode == MENU_DIRWALK_SORT_TYPE || sort_mode == MENU_DIRWALK_SORT_TYPE_DESC;
   if (!read_list(out, dir, ext))
   {
      menu_dirwalk_list_clear(out);
      return MENU_DIRWALK_FAILED;
   }
   menu_dirwalk_cancel();

   /* Inline reads and sorts use the caller's header. Move the array
    * to a task only when the sort exceeds the frame's inline limit. */
   if (sort_mode != MENU_DIRWALK_SORT_NONE
         && out->size > MENU_DIRWALK_SORT_SYNC_MAX
         && (pending = (struct menu_dirwalk_list*)malloc(sizeof(*pending))))
   {
      *pending = *out;
      dirwalk_st.ident.search = out->search;
      dirwalk_st.ident.dir = menu_dirwalk_copy_request(dir, ext,
            &dirwalk_st.ident.ext);
      dirwalk_st.ident.sort_mode = (unsigned)sort_mode;
      dirwalk_st.ident.tag = tag;
      dirwalk_st.have_ident = true;
      if (dirwalk_st.ident.dir
            && menu_dirwalk_task_push(NULL, pending, NULL, (unsigned)sort_mode, tag))
      {
         memset(out, 0, sizeof(*out));
         return MENU_DIRWALK_PENDING;
      }
      menu_dirwalk_ident_clear(&dirwalk_st.ident);
      dirwalk_st.have_ident = false;
      free(pending);
   }
   menu_dirwalk_sort(out, (unsigned)sort_mode);
   return MENU_DIRWALK_DONE;
}
