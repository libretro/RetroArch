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

#ifndef __MENU_DIRWALK_H
#define __MENU_DIRWALK_H

#include <stdlib.h>
#include <string.h>
#include <boolean.h>

#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Budgeted, cancellable directory enumeration for interactive list
 * building.
 *
 * The displaylist walk sites all share one shape: enumerate a single
 * directory, sort, append to the menu list - and all of them do it
 * blocking on the thread that drives the UI.  This module gives that
 * shape a budget without changing its result:
 *
 *  - A request first runs the walk synchronously under one shared
 *    I/O window (task_nbio_slice_*).  Small and medium directories -
 *    the overwhelming case - complete on the spot and the caller
 *    proceeds exactly as before: same single enumeration, same
 *    single sort, cost merely capped.
 *  - A directory too large for the window continues on a task
 *    (moving off the UI thread entirely when Threaded Tasks is on).
 *    On completion the registered refresh callback fires; the
 *    repopulation it triggers re-issues the same request and
 *    receives the finished, sorted list.  Nothing is enumerated or
 *    sorted twice.
 *
 * One pending walk exists at a time (the menu shows one list at a
 * time); a request with a different identity cancels the previous
 * walk.  All entry points below are main-thread only - the same
 * thread that builds displaylists and runs task callbacks - which is
 * what makes the module lock-free: the task handler owns its walk
 * state exclusively while running, and hand-off happens in the
 * task's main-thread completion callback. */

enum menu_dirwalk_status
{
   MENU_DIRWALK_FAILED  = -1,   /* directory unreadable or allocation
                                   failure: show the existing error
                                   entry, nothing is pending */
   MENU_DIRWALK_PENDING =  0,   /* walk continues in the background:
                                   show a placeholder; the refresh
                                   callback fires on completion */
   MENU_DIRWALK_DONE    =  1,   /* *out_list holds the completed,
                                   sorted list; ownership transfers
                                   to the caller (menu_dirwalk_list_free) */
   MENU_DIRWALK_PREVIEW =  2    /* borrowed initial sorted batch; valid
                                   until cancel or task_queue_check,
                                   never freed by the caller */
};

/* Consumer tags: which displaylist a completed walk belongs to.
 * Part of the request identity and handed to the refresh callback. */
enum menu_dirwalk_tag
{
   MENU_DIRWALK_TAG_NONE = 0,
   MENU_DIRWALK_TAG_FILEBROWSER,
   MENU_DIRWALK_TAG_PLAYLISTS,
   MENU_DIRWALK_TAG_ADD_TO_PLAYLIST,
   MENU_DIRWALK_TAG_PLAYLIST_MANAGER,
   MENU_DIRWALK_TAG_PL_THUMBNAILS,
   MENU_DIRWALK_TAG_CORES,
   MENU_DIRWALK_TAG_FILEBROWSER_PROGRESSIVE, /* accepts one borrowed preview */
   MENU_DIRWALK_TAG_DIRECTORIES /* progressive directory picker or scan */
};

static INLINE bool menu_dirwalk_progressive(unsigned tag)
{
   return tag == MENU_DIRWALK_TAG_FILEBROWSER_PROGRESSIVE
         || tag == MENU_DIRWALK_TAG_DIRECTORIES;
}

enum menu_dirwalk_sort
{
   MENU_DIRWALK_SORT_NONE = 0,
   MENU_DIRWALK_SORT_DIR_FIRST,    /* dir_list_sort(list, true) */
   MENU_DIRWALK_SORT_IGNORE_EXT,   /* dir_list_sort_ignore_ext(list, true) */
   MENU_DIRWALK_SORT_NAME_DESC,
   MENU_DIRWALK_SORT_DATE,
   MENU_DIRWALK_SORT_DATE_DESC,
   MENU_DIRWALK_SORT_SIZE,
   MENU_DIRWALK_SORT_SIZE_DESC,
   MENU_DIRWALK_SORT_TYPE,
   MENU_DIRWALK_SORT_TYPE_DESC
};

/* Sorted basenames. Only the sort records are temporary. The
 * destination takes the name store on DONE and frees the rows array.
 * Pass the string store of a cleared menu list for reuse. */
struct menu_string_store;
struct menu_dirwalk_name
{
   char *name;
   unsigned prefix_len;
   int type;
};

static INLINE char *menu_dirwalk_full_path(const struct menu_dirwalk_name *row)
{
   return row->prefix_len ? row->name - row->prefix_len : NULL;
}

struct menu_dirwalk_names
{
   struct menu_dirwalk_name *rows;
   size_t size;
   size_t capacity;
   struct menu_string_store *strings;
   const char *prefix;
   size_t prefix_len;
   bool prefix_slash;
   bool playlists;
   bool horizontal;
};

enum menu_dirwalk_status menu_dirwalk_request_names(const char *dir,
      const char *ext, bool include_dirs, bool include_hidden, unsigned tag,
      struct menu_string_store **strings, struct menu_dirwalk_names *out);

/* Merge the core directory and optional package directories into a
 * zero-initialized result. Sort by type and full path across packages. */
bool menu_dirwalk_read_core_packages(const char *dir, const char *ext, bool hidden,
      void (*packages)(void (*visit)(const char*, void*), void*),
      struct menu_string_store **strings, struct menu_dirwalk_names *out);

/* Synchronous walk into the destination list's string store. Horizontal
 * tabs keep playlist/view names only. Other listings keep full paths. */
bool menu_dirwalk_read_names(const char *dir, bool include_hidden,
      bool horizontal_playlists, struct menu_string_store **strings,
      struct menu_dirwalk_names *out);

/* Names live in the list store. Preview
 * rows borrow the worker's immutable names until the task completes. */
struct menu_dirwalk_entry
{
   char *name;
   uint32_t key; /* extension offset or inline file size/timestamp */
   unsigned prefix : 26;
   unsigned wide_stat : 1;
   unsigned type : 4;
   unsigned has_stat : 1;
};

/* Only out-of-range keys need extra storage immediately before the name.
 * Pool addresses need not be aligned. Only call when has_stat is set. */
static INLINE int64_t menu_dirwalk_stat(const struct menu_dirwalk_entry *row)
{
   int64_t key;
   if (!row->wide_stat)
      return row->key;
   memcpy(&key, row->name - sizeof(key), sizeof(key));
   return key;
}

struct menu_dirwalk_list
{
   struct menu_string_store *strings;
   struct menu_dirwalk_entry *rows;
   size_t size, capacity;
   unsigned prefix;
   bool by_extension;
   unsigned preview_skipped;
   const uint8_t *search; /* packed term lengths and bytes */
};

void menu_dirwalk_list_free(struct menu_dirwalk_list *list);
bool menu_dirwalk_list_add(struct menu_dirwalk_list *list, const char *name, int type);

/**
 * menu_dirwalk_request:
 * @dir                : directory to enumerate (must be non-NULL).
 * @ext                : extension filter as dir_list_new() takes it,
 *                       or NULL.
 * @include_dirs       : include directories in the listing.
 * @include_hidden     : include hidden files and directories.
 * @include_compressed : include compressed files even when not in @ext.
 * @sort_mode          : sort applied once, on completion.
 * @tag                : caller-chosen consumer tag, passed to the
 *                       refresh callback so the repopulation path can
 *                       tell which list finished.
 * @out_list           : on DONE receives an owned, completed list;
 *                       on PREVIEW borrows an initial sorted batch.
 *
 * Identity is the full parameter set (@dir, @ext, flags, @sort_mode,
 * @tag).  Re-issuing the identical request while its walk is pending
 * returns MENU_DIRWALK_PENDING without restarting; issuing it after
 * the walk completed returns MENU_DIRWALK_DONE exactly once and
 * consumes the result.  A request with any other identity cancels
 * whatever was pending first.
 * FILEBROWSER_PROGRESSIVE returns basenames for direct row adoption
 * on both DONE and PREVIEW. Types and optional size/date keys live in the rows.
 * It permits a PREVIEW while a threaded task
 * continues; the same batch can be borrowed again on refresh.
 * Its strings belong to that task: consume them before
 * task_queue_check() or cancel, and do not free the borrowed list.
 **/
enum menu_dirwalk_status menu_dirwalk_request(
      const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed,
      enum menu_dirwalk_sort sort_mode, unsigned tag,
      struct menu_dirwalk_list **out_list);

/* Filter before allocating rows. A pending unfiltered walk remains
 * usable when search terms are added during enumeration. */
struct menu_search_terms;
enum menu_dirwalk_status menu_dirwalk_request_search(
      const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed,
      enum menu_dirwalk_sort sort_mode, unsigned tag,
      struct menu_dirwalk_list **out_list,
      const struct menu_search_terms *search);

/* Read an archive listing into the caller's empty header. Larger
 * sorts move to a task. Repeating a pending request polls or consumes
 * its result without reading the archive again. DONE transfers the
 * entries to the caller. FAILED and PENDING leave no owned entries. */
enum menu_dirwalk_status menu_dirwalk_request_listing(
      const char *dir, const char *ext,
      enum menu_dirwalk_sort sort_mode, unsigned tag,
      bool (*read_list)(struct menu_dirwalk_list*, const char*, const char*),
      struct menu_dirwalk_list *out, const struct menu_search_terms *search);

/**
 * menu_dirwalk_cancel:
 *
 * Cancels any pending walk and discards any completed-but-unconsumed
 * result.  Called when the user navigates away from the list a walk
 * was feeding, and from menu teardown.  Safe when nothing is pending.
 **/
void menu_dirwalk_cancel(void);

/**
 * menu_dirwalk_pending:
 *
 * True while a walk is in flight or a completed result awaits
 * consumption.  For the displaylist watchdog and tests.
 **/
bool menu_dirwalk_pending(void);

/* Main-thread pump: announces an available preview through the refresh
 * callback. No enumeration or allocation. */
void menu_dirwalk_poll(void);

/* A preview has been consumed and its final listing is still outstanding. */
bool menu_dirwalk_preview_active(void);

/* Main-thread size of a successful, unconsumed result; zero otherwise. */
size_t menu_dirwalk_result_size(void);

/**
 * menu_dirwalk_set_refresh_cb:
 *
 * Registers the function fired (on the main thread, from the task
 * completion callback) when a background walk finishes - normally
 * the hook that marks menu entries for refresh.  Fires on both
 * success and failure of the walk; the re-issued request tells the
 * caller which.  Pass NULL to unregister.  This indirection keeps
 * the module free of menu-state dependencies, which is what lets
 * the sample oracle drive it standalone.
 **/
void menu_dirwalk_set_refresh_cb(void (*cb)(unsigned tag));

RETRO_END_DECLS

#endif
