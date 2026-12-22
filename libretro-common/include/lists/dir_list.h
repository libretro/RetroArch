/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (dir_list.h).
 * ---------------------------------------------------------------------------------------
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
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#ifndef __LIBRETRO_SDK_DIR_LIST_H
#define __LIBRETRO_SDK_DIR_LIST_H

#include <retro_common_api.h>
#include <retro_inline.h>
#include <boolean.h>
#include <stdint.h>
#include <string.h>

#include <lists/string_list.h>

RETRO_BEGIN_DECLS

/**
 * dir_list_append:
 * @list               : existing list to append to.
 * @dir                : directory path.
 * @ext                : allowed extensions of file directory entries to include.
 * @include_dirs       : include directories as part of the finished directory listing?
 * @include_hidden     : include hidden files and directories as part of the finished directory listing?
 * @include_compressed : Only include files which match ext. Do not try to match compressed files, etc.
 * @recursive          : list directory contents recursively
 *
 * Create a directory listing, appending to an existing list
 *
 * @return Returns true on success, otherwise false.
 **/
bool dir_list_append(struct string_list *list, const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed, bool recursive);

/* True if an unfiltered, nonrecursive listing with directories included
 * and hidden entries excluded would yield a row. Stops at the first one.
 * An inaccessible directory has no visible entries. */
bool dir_list_has_visible_entry(const char *dir);

/**
 * dir_list_new:
 * @dir                : directory path.
 * @ext                : allowed extensions of file directory entries to include.
 * @include_dirs       : include directories as part of the finished directory listing?
 * @include_hidden     : include hidden files and directories as part of the finished directory listing?
 * @include_compressed : include compressed files, even when not part of ext.
 * @recursive          : list directory contents recursively
 *
 * Create a directory listing.
 *
 * @return pointer to a directory listing of type 'struct string_list *' on success,
 * NULL in case of error. Has to be freed manually.
 **/
struct string_list *dir_list_new(const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed, bool recursive);

/* Resumable directory walk.
 *
 * Produces, incrementally, exactly the listing dir_list_new() builds
 * in one blocking call: same entries, same filters, same order,
 * including the post-order append of directories when @include_dirs
 * is set and the silent skip of unreadable subdirectories.  It exists
 * so a task handler can spread a large recursive walk across gathers
 * under a time budget instead of freezing the frame that starts it -
 * and it is the only walk: entries land in the caller's list as they
 * are read, nothing is enumerated twice.  See dir_list_iter_step()
 * for the yielding contract. */
typedef struct dir_list_iter dir_list_iter_t;

/**
 * dir_list_iter_new:
 * @dir                : directory path.
 * @ext                : allowed extensions of file directory entries to include.
 * @include_dirs       : include directories as part of the finished directory listing?
 * @include_hidden     : include hidden files and directories as part of the finished directory listing?
 * @include_compressed : include compressed files, even when not part of ext.
 * @recursive          : list directory contents recursively
 * @list               : the string list entries are appended to.  Borrowed:
 *                       the caller keeps ownership and must keep it alive
 *                       until the iterator is freed.
 *
 * Begin a resumable directory walk equivalent to
 * dir_list_append(list, dir, ...).
 *
 * @return iterator on success, NULL if @dir cannot be opened (the
 * same condition under which dir_list_new() returns NULL) or on
 * allocation failure.  Has to be freed with dir_list_iter_free().
 **/
dir_list_iter_t *dir_list_iter_new(const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed,
      bool recursive, struct string_list *list);

/* Flat owned names with the same full-path length limit and optional
 * stat keys as dir_list_iter_new(). The directory stays with the caller. */
dir_list_iter_t *dir_list_iter_new_names(const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed,
      struct string_list *list);

/* Non-recursive walk with a caller-owned destination. The name is valid
 * only during emit(). Returning false fails the walk. No stat userdata. */
typedef bool (*dir_list_emit_t)(void *ctx, const char *name, int type);
dir_list_iter_t *dir_list_iter_new_sink(const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed,
      dir_list_emit_t emit, void *ctx);

/* As above, but emit the full path, borrowed until the callback returns. */
dir_list_iter_t *dir_list_iter_new_path_sink(const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed,
      dir_list_emit_t emit, void *ctx);

/* Full-path sink with optional recursive descent. */
dir_list_iter_t *dir_list_iter_new_path_walk(const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed, bool recursive,
      dir_list_emit_t emit, void *ctx);

/* Borrow an entry and, when available, its requested size or modification
 * time. Basenames obey the same full path limit as full-path results. */
typedef bool (*dir_list_entry_cb)(void *ctx, const char *path, int type,
      const int64_t *key);
dir_list_iter_t *dir_list_iter_new_entries(const char *dir, const char *ext,
      bool dirs, bool hidden, bool compressed, bool names_only,
      dir_list_entry_cb emit, void *ctx);

/* Visit one directory's files and subdirectories in enumeration order.
 * Close the VFS directory before invoking any callback, so visitors may
 * recurse without holding parent directory handles. The full path is
 * borrowed until the callback returns. False stops the visit. */
typedef bool (*dir_list_child_cb)(void *ctx, const char *path, bool is_dir);
bool dir_list_visit_children(const char *dir, bool include_hidden,
      dir_list_child_cb visit, void *ctx);

/* Flat, case-insensitively sorted paths without directory grouping.
 * Each lookup borrows the same full-path buffer until the next lookup.
 * A successful empty listing has count zero. */
typedef struct dir_list_sorted_paths dir_list_sorted_paths_t;
dir_list_sorted_paths_t *dir_list_sorted_paths_new(const char *dir,
      const char *ext, bool include_dirs, bool include_hidden, size_t *count);
const char *dir_list_sorted_path_at(dir_list_sorted_paths_t *paths, size_t index);
void dir_list_sorted_paths_free(dir_list_sorted_paths_t *paths);

/* Optionally attach an owned int64_t to each entry's userdata during
 * enumeration. Missing metadata leaves userdata NULL. */
void dir_list_iter_collect_stat(dir_list_iter_t *iter, bool mtime);

/* Opt-in flat name walks only. Successful stat keys follow the NUL in
 * the name allocation. Use these accessors instead of reading attr.i
 * directly. A negative attribute encodes the byte offset and file type
 * without growing string_list_elem, including on 32-bit targets. */
void dir_list_iter_collect_name_stat(dir_list_iter_t *iter, bool mtime);

static INLINE int dir_list_name_type(int attr)
{
   return attr < 0 ? ((-1 - attr) & 7) : attr;
}

static INLINE bool dir_list_name_stat(const struct string_list_elem *elem, int64_t *key)
{
   int attr = elem->attr.i;
   if (attr < 0)
   {
      /* The filename need not end on an aligned address. */
      memcpy(key, elem->data + ((-1 - attr) >> 3), sizeof(*key));
      return true;
   }
   if (!elem->userdata)
      return false;
   *key = *(const int64_t*)elem->userdata;
   return true;
}

/**
 * dir_list_iter_step:
 * @iter          : iterator from dir_list_iter_new().
 * @within_budget : optional; consulted between entries, return false
 *                  to make the step yield.  NULL runs to completion.
 * @userdata      : passed to @within_budget.
 *
 * Advance the walk, appending entries to the list given at creation.
 * At least one entry is always processed per call (the floor: a queue
 * whose budget is already spent still makes progress), after which
 * @within_budget is consulted before each further entry.
 *
 * @return 1 when the walk has completed (the list now equals what
 * dir_list_new() would have produced, pre-sort), 0 when yielding with
 * work remaining, -1 on allocation failure (the walk is abandoned;
 * free the iterator).
 **/
int dir_list_iter_step(dir_list_iter_t *iter,
      bool (*within_budget)(void *userdata), void *userdata);

/**
 * dir_list_iter_free:
 * @iter : iterator, may be NULL.
 *
 * Release the iterator, closing any directory handles still open.
 * Safe to call at any point of the walk; the entries already appended
 * to the caller's list remain valid.
 **/
void dir_list_iter_free(dir_list_iter_t *iter);

/**
 * dir_list_initialize:
 *
 * NOTE: @list must zero initialised before
 * calling this function, otherwise UB.
 **/
bool dir_list_initialize(struct string_list *list,
      const char *dir,
      const char *ext, bool include_dirs,
      bool include_hidden, bool include_compressed,
      bool recursive);

/* The comparator type dir_list orders listings with (qsort
 * signature over struct string_list_elem). */
typedef int (*dir_list_sort_cmp_t)(const void *a, const void *b);

/* Compare borrowed paths in directory-list order. */
int dir_list_compare_paths(const char *a, const char *b, bool ignore_ext);

/* Compare two string_list_elem names including their extensions. */
int dir_list_compare_name(const void *a, const void *b);

/**
 * dir_list_sort_cmp:
 * @dir_first  : sort directories before files?
 * @ignore_ext : ignore file extensions when comparing?
 *
 * The exact comparator dir_list_sort() / dir_list_sort_ignore_ext()
 * use, for callers that need the same ordering through a different
 * sorting strategy (e.g. an incremental sort under a time budget).
 * Two listings sorted with the same comparator agree everywhere
 * except among entries that compare equal, whose relative order was
 * never specified (qsort is not stable).
 **/
dir_list_sort_cmp_t dir_list_sort_cmp(bool dir_first, bool ignore_ext);

/**
 * dir_list_sort_shift:
 * @list : the directory listing.
 *
 * Every entry of a folder's listing starts with the folder's path, so
 * sorting what follows it gives the same order. Moves every entry's
 * string past the folder path all of them share (up to and including
 * a separator), for a sort through dir_list_sort_cmp() that then
 * need not compare it again and again. dir_list_sort() does this
 * itself.
 *
 * Returns: how far the strings were moved, for
 * dir_list_sort_unshift() to move them back before anything else
 * reads or frees them. 0 when they share none.
 **/
size_t dir_list_sort_shift(struct string_list *list);

void dir_list_sort_unshift(struct string_list *list, size_t shift);

/**
 * dir_list_sort_keys_new:
 *
 * Case-folded copies of the entries' names (folded as
 * dir_list_sort_cmp() compares, each extension's place noted), so that
 * a sort through dir_list_sort_keys_cmp() compares bytes with
 * strcmp()/memcmp() rather than folding both names at every compare.
 * The same order as dir_list_sort_cmp(). Room for them is had here;
 * dir_list_sort_keys_fill() makes them, pointing each entry's data at
 * its key, with @budget_cb asked between batches whether to go on
 * (NULL: all at once), and is true once every entry is keyed: sort
 * only then. Folds what data points at, so after dir_list_sort_shift()
 * if that is used.
 *
 * dir_list_sort_keys_free() points each keyed entry back at its name,
 * in whatever order the sort has left the entries, and frees the
 * keys; nothing may read or change the entries' data in between but
 * the sort. dir_list_sort_keys_new() gives NULL (the list untouched)
 * when the keys could not be had: sort with dir_list_sort_cmp() then.
 **/
typedef struct dir_list_sort_keys dir_list_sort_keys_t;
dir_list_sort_keys_t *dir_list_sort_keys_new(struct string_list *list);
/* When the order is known up front, store only the folded name or
 * stem. Compare either form with dir_list_sort_keys_cmp(dir_first, false)
 * since the key itself already excludes any ignored extension. */
dir_list_sort_keys_t *dir_list_sort_keys_new_for_sort(struct string_list *list,
      bool ignore_ext);
bool dir_list_sort_keys_fill(struct string_list *list,
      dir_list_sort_keys_t *keys, bool (*budget_cb)(void *ud), void *ud);
void dir_list_sort_keys_free(struct string_list *list,
      dir_list_sort_keys_t *keys);
dir_list_sort_cmp_t dir_list_sort_keys_cmp(bool dir_first, bool ignore_ext);

/**
 * dir_list_sort:
 * @list      : pointer to the directory listing.
 * @dir_first : move the directories in the listing to the top?
 *
 * Sorts a directory listing.
 **/
void dir_list_sort(struct string_list *list, bool dir_first);

/**
 * dir_list_sort_ignore_ext:
 * @list      : pointer to the directory listing.
 * @dir_first : move the directories in the listing to the top?
 *
 * Sorts a directory listing. File extensions are ignored.
 **/
void dir_list_sort_ignore_ext(struct string_list *list, bool dir_first);

/**
 * dir_list_free:
 * @list : pointer to the directory listing
 *
 * Frees a directory listing.
 **/
void dir_list_free(struct string_list *list);

bool dir_list_deinitialize(struct string_list *list);

RETRO_END_DECLS

#endif
