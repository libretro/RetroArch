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


RETRO_BEGIN_DECLS

struct dir_listing_entry
{
   char *name;
   int type;
   bool has_stat;
   int64_t stat_value;
};

struct dir_listing
{
   struct dir_listing_entry *entries;
   size_t size, capacity;
   struct dir_listing_block *blocks;
   char *next_name;
   size_t available;
};

void dir_listing_clear(struct dir_listing *list);
void dir_listing_free(struct dir_listing *list);
bool dir_listing_add(struct dir_listing *list, const char *path,
      size_t len, int type);

/**
 * dir_paths_append:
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
bool dir_paths_append(struct dir_listing *list, const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed, bool recursive);

/* True if an unfiltered, nonrecursive listing with directories included
 * and hidden entries excluded would yield a row. Stops at the first one.
 * An inaccessible directory has no visible entries. */
bool dir_list_has_visible_entry(const char *dir);

/**
 * dir_paths_new:
 * @dir                : directory path.
 * @ext                : allowed extensions of file directory entries to include.
 * @include_dirs       : include directories as part of the finished directory listing?
 * @include_hidden     : include hidden files and directories as part of the finished directory listing?
 * @include_compressed : include compressed files, even when not part of ext.
 * @recursive          : list directory contents recursively
 *
 * Create a directory listing.
 *
 * @return pointer to a directory listing of type 'struct dir_listing *' on success,
 * NULL in case of error. Has to be freed manually.
 **/
struct dir_listing *dir_paths_new(const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed, bool recursive);

/* Resumable directory walk.
 *
 * Produces, incrementally, exactly the listing dir_paths_new() builds
 * in one blocking call: same entries, same filters, same order,
 * including the post-order append of directories when @include_dirs
 * is set and the silent skip of subdirectories that do not open.  It exists
 * so a task handler can spread a large recursive walk across gathers
 * under a time budget instead of freezing the frame that starts it -
 * and it is the only walk: entries land in the caller's list as they
 * are read, nothing is enumerated twice.  See dir_list_iter_step()
 * for the yielding contract. */
typedef struct dir_list_iter dir_list_iter_t;

/**
 * dir_paths_iter_new:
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
 * dir_paths_append(list, dir, ...).
 *
 * @return iterator on success, NULL if @dir cannot be opened (the
 * same condition under which dir_paths_new() returns NULL) or on
 * allocation failure.  Has to be freed with dir_list_iter_free().
 **/
dir_list_iter_t *dir_paths_iter_new(const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed,
      bool recursive, struct dir_listing *list);

/* Flat owned names with the same full-path length limit and optional
 * stat keys as dir_paths_iter_new(). The directory stays with the caller. */
dir_list_iter_t *dir_paths_iter_new_names(const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed,
      struct dir_listing *list);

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

/* Like dir_list_iter_new_entries, also lending the byte length without
 * the NUL and any known extension offset. Zero means unknown, len means
 * no extension. The path and stat key expire on return. */
typedef bool (*dir_list_entry_span_cb)(void *ctx, const char *path, size_t len,
      int type, const int64_t *key, size_t ext_offset);
dir_list_iter_t *dir_list_iter_new_entry_spans(const char *dir, const char *ext,
      bool dirs, bool hidden, bool compressed, bool names_only,
      dir_list_entry_span_cb emit, void *ctx);

/* Visit one directory's files and subdirectories in enumeration order.
 * Close the VFS directory before invoking any callback, so visitors may
 * recurse without holding parent directory handles. The full path is
 * borrowed until the callback returns. False stops the visit. Returns
 * false then, and after visiting what it could when the directory
 * could not be read to its end. */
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

/* Collect size or modification time with each directory row. */
void dir_list_iter_collect_stat(dir_list_iter_t *iter, bool mtime);
void dir_list_iter_collect_name_stat(dir_list_iter_t *iter, bool mtime);

static INLINE bool dir_paths_name_stat(const struct dir_listing_entry *entry, int64_t *key)
{
   if (!entry->has_stat)
      return false;
   *key = entry->stat_value;
   return true;
}

/**
 * dir_list_iter_step:
 * @iter          : iterator from dir_paths_iter_new().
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
 * dir_paths_new() would have produced, pre-sort; see
 * dir_list_iter_incomplete()), 0 when yielding with work remaining, -1
 * on allocation failure (the walk is abandoned; free the iterator).
 **/
int dir_list_iter_step(dir_list_iter_t *iter,
      bool (*within_budget)(void *userdata), void *userdata);

/* True once a completed walk could not read @dir, or a subfolder of it,
 * to its end, where dir_paths_new() fails: a file missing from the list
 * may still be there, so a caller must not drop or delete anything for
 * it. A subfolder that cannot be opened is skipped and does not count. */
bool dir_list_iter_incomplete(const dir_list_iter_t *iter);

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
 * dir_paths_initialize:
 *
 * Initialize a fresh header. Release earlier contents with
 * dir_listing_clear() before reusing a header.
 **/
bool dir_paths_initialize(struct dir_listing *list,
      const char *dir,
      const char *ext, bool include_dirs,
      bool include_hidden, bool include_compressed,
      bool recursive);

/* The comparator type dir_list orders listings with (qsort
 * signature over struct dir_listing_entry). */
typedef int (*dir_list_sort_cmp_t)(const void *a, const void *b);

/* Compare borrowed paths in directory-list order. */
int dir_list_compare_paths(const char *a, const char *b, bool ignore_ext);

/* Compare two path_entry names including their extensions. */
int dir_paths_compare_name(const void *a, const void *b);

/**
 * dir_paths_sort_cmp:
 * @dir_first  : sort directories before files?
 * @ignore_ext : ignore file extensions when comparing?
 *
 * The exact comparator dir_paths_sort() / dir_paths_sort_ignore_ext()
 * use, for callers that need the same ordering through a different
 * sorting strategy (e.g. an incremental sort under a time budget).
 * Two listings sorted with the same comparator agree everywhere
 * except among entries that compare equal, whose relative order was
 * never specified (qsort is not stable).
 **/
dir_list_sort_cmp_t dir_paths_sort_cmp(bool dir_first, bool ignore_ext);

/**
 * dir_paths_sort_shift:
 * @list : the directory listing.
 *
 * Every entry of a folder's listing starts with the folder's path, so
 * sorting what follows it gives the same order. Moves every entry's
 * string past the folder path all of them share (up to and including
 * a separator), for a sort through dir_paths_sort_cmp() that then
 * need not compare it again and again. dir_paths_sort() does this
 * itself.
 *
 * Returns: how far the strings were moved, for
 * dir_paths_sort_unshift() to move them back before anything else
 * reads or frees them. 0 when they share none.
 **/
size_t dir_paths_sort_shift(struct dir_listing *list);

void dir_paths_sort_unshift(struct dir_listing *list, size_t shift);

/**
 * dir_paths_sort_keys_new:
 *
 * Case-folded copies of the entries' names (folded as
 * dir_paths_sort_cmp() compares, each extension's place noted), so that
 * a sort through dir_paths_sort_keys_cmp() compares bytes with
 * strcmp()/memcmp() rather than folding both names at every compare.
 * The same order as dir_paths_sort_cmp(). Room for them is had here;
 * dir_paths_sort_keys_fill() makes them, pointing each entry's name at
 * its key, with @budget_cb asked between batches whether to go on
 * (NULL: all at once), and is true once every entry is keyed: sort
 * only then. Folds the current name, so after dir_paths_sort_shift()
 * if that is used.
 *
 * dir_paths_sort_keys_free() points each keyed entry back at its name,
 * in whatever order the sort has left the entries, and frees the
 * keys; nothing may read or change the entries' names in between but
 * the sort. dir_paths_sort_keys_new() gives NULL (the list untouched)
 * when the keys could not be had: sort with dir_paths_sort_cmp() then.
 **/
typedef struct dir_list_sort_keys dir_list_sort_keys_t;
dir_list_sort_keys_t *dir_paths_sort_keys_new(struct dir_listing *list);
/* When the order is known up front, store only the folded name or
 * stem. Compare either form with dir_paths_sort_keys_cmp(dir_first, false)
 * since the key itself already excludes any ignored extension. */
dir_list_sort_keys_t *dir_paths_sort_keys_new_for_sort(struct dir_listing *list,
      bool ignore_ext);
bool dir_paths_sort_keys_fill(struct dir_listing *list,
      dir_list_sort_keys_t *keys, bool (*budget_cb)(void *ud), void *ud);
void dir_paths_sort_keys_free(struct dir_listing *list,
      dir_list_sort_keys_t *keys);
dir_list_sort_cmp_t dir_paths_sort_keys_cmp(bool dir_first, bool ignore_ext);

/**
 * dir_paths_sort:
 * @list      : pointer to the directory listing.
 * @dir_first : move the directories in the listing to the top?
 *
 * Sorts a directory listing.
 **/
void dir_paths_sort(struct dir_listing *list, bool dir_first);

/**
 * dir_paths_sort_ignore_ext:
 * @list      : pointer to the directory listing.
 * @dir_first : move the directories in the listing to the top?
 *
 * Sorts a directory listing. File extensions are ignored.
 **/
void dir_paths_sort_ignore_ext(struct dir_listing *list, bool dir_first);

RETRO_END_DECLS

#endif
