/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2026 - libretro team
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

/* Shared companion (desktop / WIMP) UI core.
 *
 * Toolkit-agnostic model and command layer shared by the Qt, Win32 and
 * Cocoa companion drivers. Contains no toolkit types and never blocks
 * the caller: anything that can take more than a couple of milliseconds
 * is either driven in budgeted steps from companion_core_iterate() or
 * posted to the RetroArch task queue, with completion reported through
 * the callback table supplied at creation time.
 *
 * Presentation backends own only windows, controls, layout and event
 * wiring. They read model state through the accessors below and issue
 * requests through the request functions; they never own the data. */

#ifndef __UI_COMPANION_CORE_H
#define __UI_COMPANION_CORE_H

#include "companion_rows.h"
#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "../../gfx/video_defines.h"

#include "../../command.h"
#include "../../playlist.h"

RETRO_BEGIN_DECLS

typedef struct companion_core companion_core_t;

/* All callbacks are invoked on the main (UI) thread, from within the
 * request function that caused them or from companion_core_iterate().
 * Every member may be NULL. */
typedef struct companion_callbacks
{
   /* The set of available playlist files changed
    * (companion_core_playlist_count / _name / _path). */
   void (*on_playlists_changed)(void *ud);
   /* The selected playlist finished (re)loading, or was cleared
    * (companion_core_entry_count / _entry). */
   void (*on_playlist_changed)(void *ud);
   /* A status-bar message from RetroArch's message queue. */
   void (*on_status_message)(void *ud, const char *msg,
         unsigned prio, unsigned duration, bool flush);
   /* A log line RetroArch wants shown in the companion's log view. */
   void (*on_log_message)(void *ud, const char *msg);
   /* RetroArch asked the companion to refresh whatever it shows. */
   void (*on_notify_refresh)(void *ud);
   /* A scan started with companion_core_request_scan() finished; the
    * playlist files may have changed. */
   void (*on_scan_finished)(void *ud);
   /* A single thumbnail download finished. @path is the file written
    * (NULL on failure). */
   void (*on_thumbnail_downloaded)(void *ud, const char *db_name,
         const char *label, const char *subdir, const char *path,
         bool success);
   /* A companion_core_browse_open() finished: the listing is in place.
    * Fired from companion_core_iterate() on the UI thread. (Last, so
    * existing positional tables stay valid; NULL if unused.) */
   void (*on_browse_changed)(void *ud);
   /* The shown playlist's stored thumbnail matches changed: a row
    * found without a thumbnail may have one now. (Last, as above.) */
   void (*on_thumbnails_changed)(void *ud);
   /* A companion_core_browse_delete() finished: @path was removed, or
    * not all of it (@ok false). Fired from companion_core_iterate()
    * after the listing it re-made has landed. (Last, as above.) */
   void (*on_delete_finished)(void *ud, const char *path, bool ok);
   /* The cheats or the cheat search changed elsewhere (the menu, a
    * hotkey): COMPANION_CHEATS_CHANGED_* in @what. (Last, as above.) */
   void (*on_cheats_changed)(void *ud, unsigned what);
} companion_callbacks_t;

/* Lifecycle */
companion_core_t *companion_core_new(const companion_callbacks_t *cb,
      void *ud);
/* Change the user pointer handed to the callbacks (a backend that
 * creates the core before the object its callbacks act on). */
void companion_core_set_ud(companion_core_t *core, void *ud);
void companion_core_free(companion_core_t *core);

/* Advance pending budgeted work (playlist parse, ...) for at most
 * @budget_us microseconds. Call from the backend's iterate / idle
 * path. Never blocks past the budget. */
void companion_core_iterate(companion_core_t *core, unsigned budget_us);

/* "All Playlists": the first playlist entry every companion lists. Not
 * a file - selecting it loads every playlist file in turn (under the
 * same per-frame budget) and presents the union, sorted by label, capped
 * by desktop_menu_all_playlists_list/grid_max_count (0 = no cap). Its
 * companion_core_playlist_path() is this token, as the Qt companion has
 * always used, so desktop_menu_initial_playlist can name it. */
#define COMPANION_ALL_PLAYLISTS_TOKEN "|||ALL|||"

/* The playlist file entry @i of the current view belongs to: the selected
 * playlist normally, or, under All Playlists, the file that entry came
 * from. Edits (delete, associate core) must target this, never the All
 * token. NULL when unknown. */
const char *companion_core_entry_playlist_path(companion_core_t *core,
      size_t i);
/* Entry @i's index within that file (== @i except under All Playlists);
 * (size_t)-1 when unknown. Pair with the path above for edits. */
size_t companion_core_entry_index_in_playlist(companion_core_t *core, size_t i);

/* --- Playlist files ------------------------------------------------ */

/* Rescan the playlist directory. Cheap (directory listing only),
 * completes synchronously and fires on_playlists_changed. */
void companion_core_refresh_playlists(companion_core_t *core);
size_t companion_core_playlist_count(companion_core_t *core);
/* Display name: file name without the .lpl extension. */
const char *companion_core_playlist_name(companion_core_t *core, size_t i);
const char *companion_core_playlist_path(companion_core_t *core, size_t i);

/* --- Selected playlist --------------------------------------------- */

/* Start loading playlist @i. Parsing is spread over
 * companion_core_iterate() calls; on_playlist_changed fires when the
 * entries are available. Selecting while a load is pending aborts the
 * pending load. Returns false if @i is out of range. */
bool companion_core_select_playlist(companion_core_t *core, size_t i);
/* Same as companion_core_select_playlist() for an arbitrary playlist
 * file @path (it need not be in the playlist directory). The selected
 * index becomes the matching entry of the file list, or (size_t)-1. */
bool companion_core_select_playlist_path(companion_core_t *core,
      const char *path);
/* Same, but the playlists loaded before @path keep their thumbnail
 * matches, though only @path's entries stay: a listing of several,
 * one after another. */
bool companion_core_append_playlist_path(companion_core_t *core,
      const char *path);
/* Index of the selected playlist, or (size_t)-1 if none. */
size_t companion_core_selected_playlist(companion_core_t *core);
/* Path of the playlist currently selected / loading ("" if none). */
const char *companion_core_selected_playlist_path(companion_core_t *core);
bool companion_core_playlist_loading(companion_core_t *core);
size_t companion_core_entry_count(companion_core_t *core);
const struct playlist_entry *companion_core_entry(companion_core_t *core,
      size_t i);

/* --- File-system browser ------------------------------------------- */

/* Open @path as the browse directory (NULL / empty -> the configured
 * default content directory, else the filesystem root). Lists it
 * (directories first, then files), replacing the previous listing.
 * Cheap - a single directory read. Returns false only on a listing
 * error, in which case the previous listing is kept. */
bool companion_core_browse_open(companion_core_t *core, const char *path);
/* The directory currently listed ("" before the first open). */
const char *companion_core_browse_dir(companion_core_t *core);
/* Every listing from now on is a search of its folder and everything
 * under it (links not followed) for names holding each word of @text,
 * case and kana folded; empty @text lists the folder as it is. Starts
 * with the current folder. */
bool companion_core_browse_search(companion_core_t *core, const char *text);
/* The landed listing is a search: its rows come from many folders. */
bool companion_core_browse_is_search(companion_core_t *core);
/* Removes @path off the UI thread, a folder with everything in it and
 * a link without what it points to, then lists the folder again;
 * on_delete_finished says how it went. Refuses a file system's root. */
bool companion_core_browse_delete(companion_core_t *core, const char *path);
size_t companion_core_browse_count(companion_core_t *core);
/* Whether a browse_open() is still enumerating (show "Loading..."). The
 * previous listing stays readable until the new one lands. */
bool companion_core_browse_busy(companion_core_t *core);
/* Size (bytes; 0 for directories) and modification time (seconds since
 * the epoch; 0 unknown) of entry @i, gathered with the listing off the
 * UI thread so a view never touches the disk to paint. */
uint64_t companion_core_browse_size(companion_core_t *core, size_t i);
int64_t  companion_core_browse_mtime(companion_core_t *core, size_t i);
/* The browser table's columns as the Qt companion shows them, formatted
 * once here for every backend: Size ("12 KB", "1.5 MB", "" for a
 * folder), Type ("Drive", "File Folder", "ZIP File"), Date Modified
 * (local time, "YYYY-MM-DD HH:MM"). Each writes into @s and returns it. */
const char *companion_core_browse_size_str(companion_core_t *core, size_t i,
      char *s, size_t len);
const char *companion_core_browse_type_str(companion_core_t *core, size_t i,
      char *s, size_t len);
const char *companion_core_browse_date_str(companion_core_t *core, size_t i,
      char *s, size_t len);
/* The listing is directories first (".." included), then files: indices
 * [0, dir_count) are directories, [dir_count, count) files. A Qt-style
 * browser shows the first range in its folder pane and the second as
 * the selected folder's content. */
size_t companion_core_browse_dir_count(companion_core_t *core);
/* Go to the parent directory (Qt's "Up"); false at the top. */
bool companion_core_browse_up(companion_core_t *core);

/* Sort the listing by a column, as clicking the browser's header does
 * in every companion: folders always first (and ".." first of all),
 * then the files by name (case-insensitive), size, type (extension) or
 * modification time, ascending or not. Applies to the current listing
 * at once (on_browse_changed fires) and to every listing after it. */
enum companion_browse_column
{
   COMPANION_BROWSE_SORT_NAME = 0,
   COMPANION_BROWSE_SORT_SIZE,
   COMPANION_BROWSE_SORT_TYPE,
   COMPANION_BROWSE_SORT_DATE
};
void companion_core_browse_sort(companion_core_t *core,
      enum companion_browse_column column, bool ascending);
enum companion_browse_column companion_core_browse_sort_column(companion_core_t *core);
bool companion_core_browse_sort_ascending(companion_core_t *core);
/* Display name of entry @i (base name; ".." for the parent link). */
const char *companion_core_browse_name(companion_core_t *core, size_t i);
/* Full path of entry @i. */
const char *companion_core_browse_path(companion_core_t *core, size_t i);
bool companion_core_browse_is_dir(companion_core_t *core, size_t i);
/* Activate entry @i: descend into a directory (re-opens it, fires
 * nothing) or, for a file, load it - through the current core, or, when
 * @pick_core_path is given, that core. Returns 1 when content was
 * requested (the caller may hide its window), 0 when a directory was
 * entered, -1 on error. A file with no usable core and no
 * @pick_core_path returns -1 with *needs_core set and the path in
 * @content, so the caller can open a core picker. */
int companion_core_browse_activate(companion_core_t *core, size_t i,
      const char *pick_core_path, bool *needs_core,
      char *content, size_t content_len);

/* --- Commands (never block; work goes to the task queue) ----------- */

/* Load playlist entry @i with its associated core (or the current core
 * when the entry has none). Returns false when it cannot proceed - a
 * common reason is that the entry needs a core chosen (see
 * companion_core_entry_needs_core); the caller then opens a picker. */
bool companion_core_request_load_entry(companion_core_t *core, size_t i);
/* True when entry @i has no usable core: its own core is empty or
 * "DETECT" and no core is currently loaded, so the entry cannot run
 * until the user picks one. Copies the entry's content path into @s
 * (a picker filters its core list by it). */
bool companion_core_entry_needs_core(companion_core_t *core, size_t i,
      char *s, size_t len);
/* Load arbitrary content. @core_path may be NULL to use the current
 * core; @content_path may be NULL to start the core without content. */
bool companion_core_request_load(companion_core_t *core,
      const char *core_path, const char *content_path);
/* Playlist-style load request, as issued by a companion's Run action:
 * @core_path is sanitised against core_info, @db_name gets its .lpl
 * extension, the running core is unloaded and the load is pushed to
 * the task queue with the menu parked on the quick menu. Any argument
 * but @core_path and @content_path may be NULL. Returns false when
 * the task could not be pushed (the caller reports the failure). */
bool companion_core_request_load_content(companion_core_t *core,
      const char *core_path, const char *content_path,
      const char *label, const char *db_name, const char *crc32);
/* Start the running core without content (contentless cores). */
bool companion_core_start_core(companion_core_t *core);
/* Load a core with no content (HAVE_DYNAMIC): sets the core path,
 * rebuilds core_info and issues CMD_EVENT_LOAD_CORE. Returns false if
 * the core could not be loaded (or the build is not HAVE_DYNAMIC). */
bool companion_core_load_core(companion_core_t *core, const char *path);
/* Unload the running core (CMD_EVENT_UNLOAD_CORE), resetting the menu
 * selection as the companions do. */
bool companion_core_unload_core(companion_core_t *core);
/* Path of the currently loaded core ("" if none). */
const char *companion_core_current_core_path(companion_core_t *core);
/* Copy the default core path of playlist @name (file name without
 * .lpl) into @s. Empty result when the playlist has none or "DETECT".
 * Uses the menu's cached playlist when it is the same file; otherwise
 * parses the file (synchronously - behaviour inherited from the Qt
 * companion, to be moved to a budgeted parse). */
size_t companion_core_playlist_default_core(companion_core_t *core,
      const char *name, char *s, size_t len);
void companion_core_event_command(companion_core_t *core,
      enum event_command cmd);
/* Scan @path, a directory or a single file, against the content
 * databases into the playlist directory, on the task queue. on_scan_finished fires when done, after the menu's horizontal
 * list has been reset. Returns false when no scan could be started
 * (no libretrodb in this build, or the task could not be pushed). */
bool companion_core_request_scan(companion_core_t *core, const char *path);
/* Why companion_core_request_scan() refused, for the status line. */
const char *companion_core_scan_refusal(void);

/* --- Companion settings (retroarch.cfg) ------------------------------- */

/* The desktop companion's presentation settings live in retroarch.cfg
 * (settings->*.desktop_menu_*), shared by the Qt, Win32 and Cocoa
 * companions and saved with the main config. These accessors are the
 * shape the backends use; values are plain (no toolkit blobs). */

/* View: false = list, true = icons. */
bool companion_core_pref_icon_view(companion_core_t *core);
void companion_core_pref_set_icon_view(companion_core_t *core, bool icons);
/* Thumbnail repository subdir for the icon view / boxart pane
 * (COMPANION_THUMB_BOXART etc.) from desktop_menu_thumbnail_type. */
const char *companion_core_pref_thumbnail_subdir(companion_core_t *core);
/* Playlist file to open at startup ("" = use History). */
const char *companion_core_pref_initial_playlist(companion_core_t *core);
bool companion_core_pref_suggest_loaded_core_first(companion_core_t *core);
/* Content-browser tab to restore: -1 when not remembering, else 0/1. */
int companion_core_pref_last_tab(companion_core_t *core);
void companion_core_pref_set_last_tab(companion_core_t *core, int tab);
/* Icon-view zoom, 0..100 (desktop_menu_icon_view_zoom). */
unsigned companion_core_pref_icon_view_zoom(companion_core_t *core);
void companion_core_pref_set_icon_view_zoom(companion_core_t *core, unsigned z);
/* Thumbnail type, 0 boxart / 1 screenshot / 2 title / 3 logo. */
unsigned companion_core_pref_thumbnail_type(companion_core_t *core);
void companion_core_pref_set_thumbnail_type(companion_core_t *core, unsigned t);

/* --- Playlist icons ------------------------------------------------ */

/* The icon a playlist list shows for playlist @i: the XMB dot-art asset
 * <assets>/xmb/dot-art/png/<playlist name>.png when it exists, else the
 * generic folder.png from the same set (what the Qt companion shows).
 * Copies the path into @s; returns its length, 0 if neither exists. */
size_t companion_core_playlist_icon_path(companion_core_t *core, size_t i,
      char *s, size_t len);
/* The generic folder icon of the same asset set (folder.png), for
 * playlists without their own and for the file browser. */
size_t companion_core_folder_icon_path(companion_core_t *core,
      char *s, size_t len);

/* --- Thumbnails ---------------------------------------------------- */

/* Subdirectory names of the thumbnail repository layout. */
#define COMPANION_THUMB_BOXART     "Named_Boxarts"
#define COMPANION_THUMB_SCREENSHOT "Named_Snaps"
#define COMPANION_THUMB_TITLE      "Named_Titles"
#define COMPANION_THUMB_LOGO       "Named_Logos"

/* <thumbnails dir>/<db_name>/<subdir>. Returns the length written. */
size_t companion_core_thumbnail_dir(companion_core_t *core,
      const char *db_name, const char *subdir, char *s, size_t len);
/* Thumbnail file for an entry, in the menu's order: the label, the
 * content file name (both with the characters the thumbnail repository
 * forbids replaced by '_', with the first image extension that exists
 * under companion_core_thumbnail_dir()), then the match the thumbnail
 * task stored; else companion_core_thumbnail_save_path(). A
 * label that is empty, or the entry's path or file name, means none:
 * the file name stands in. When @content_path is itself an image file
 * it is returned as-is. @db_name is the entry's system:
 * companion_core_entry_thumbnail_system(). Returns the length written. */
size_t companion_core_thumbnail_path(companion_core_t *core,
      const char *db_name, const char *subdir, const char *label,
      const char *content_path, char *s, size_t len);
/* Where a dropped thumbnail is saved: the .png of the name
 * companion_core_thumbnail_path() looks up first, never another
 * extension found there. Returns the length written; 0 (and "") when
 * it does not fit in @len. */
size_t companion_core_thumbnail_save_path(companion_core_t *core,
      const char *db_name, const char *subdir, const char *label,
      const char *content_path, char *s, size_t len);
/* The thumbnails/<system> folder of entry @i, as the menu and the
 * thumbnail task name it: its db_name, else its playlist's name; in
 * history and favourites its core's first database, else its content's
 * folder. The @db_name for the calls above and for
 * companion_core_thumbnail_download(). Returns the length written. */
size_t companion_core_entry_thumbnail_system(companion_core_t *core,
      size_t i, char *s, size_t len);

/* --- Running core -------------------------------------------------- */

/* Library name of the running core ("" if none). */
const char *companion_core_current_core_name(companion_core_t *core);
/* Version string of the running core ("" if none). */
const char *companion_core_current_core_version(companion_core_t *core);
/* True when the running core can start without content. */
bool companion_core_current_core_supports_no_content(companion_core_t *core);

/* --- "Launch with" candidates -------------------------------------- */

enum companion_launch_selection
{
   COMPANION_LAUNCH_CURRENT = 0,      /* the running core */
   COMPANION_LAUNCH_PLAYLIST_SAVED,   /* the entry's own core */
   COMPANION_LAUNCH_PLAYLIST_DEFAULT, /* the playlist's default core */
   COMPANION_LAUNCH_ASK,              /* presentation: "Ask" */
   COMPANION_LAUNCH_LOAD_CORE         /* presentation: "Load Core..." */
};

typedef struct companion_launch_option
{
   char name[NAME_MAX_LENGTH];
   char path[PATH_MAX_LENGTH];
   enum companion_launch_selection selection;
} companion_launch_option_t;

/* Cores worth offering to launch a content entry with, in menu order
 * and de-duplicated: the running core (when @suggest_loaded_first and
 * one is loaded), the entry's own core (@entry_core_path /
 * @entry_core_name, skipped when empty or "DETECT"), and the default
 * core of playlist @playlist_name (name without .lpl; for a file
 * browser pass the directory name) resolved through core_info.
 * The presentation appends its own ASK / LOAD_CORE items.
 * Returns the number of options written to @out (at most @max). */
size_t companion_core_launch_options(companion_core_t *core,
      const char *entry_core_path, const char *entry_core_name,
      const char *playlist_name, bool suggest_loaded_first,
      companion_launch_option_t *out, size_t max);

/* --- Thumbnail downloads (HAVE_NETWORKING) -------------------------- */

/* Fetch <db_name>/<subdir>/<name>.png from the thumbnail server to
 * companion_core_thumbnail_save_path(), <name> being its scrubbed key:
 * the label, or the content file's stem for a label-less entry. It is
 * streamed to disk; a file already there is replaced only by a download
 * that finishes cleanly. One
 * download is in flight at a time; a caller wanting several queues
 * them off on_thumbnail_downloaded. Returns false if the transfer could
 * not be started (no networking, or one is already running). */
bool companion_core_thumbnail_download(companion_core_t *core,
      const char *db_name, const char *label, const char *content_path,
      const char *subdir);
/* Cancel the transfer in flight, if any. */
void companion_core_download_cancel(companion_core_t *core);
bool companion_core_download_active(companion_core_t *core);

/* --- Core information panel ---------------------------------------- */

/* Status codes carried in the companion row type for the
 * core-info value list returned by companion_core_core_info_rows(). */
enum companion_core_info_row_status
{
   COMPANION_CORE_INFO_ROW_NORMAL = 0,
   /* Firmware section: header rows with a key but empty value. */
   COMPANION_CORE_INFO_ROW_FIRMWARE_NOTE,
   /* Firmware status rows that should render in green. */
   COMPANION_CORE_INFO_ROW_FIRMWARE_PRESENT,
   /* Firmware status rows that should render in red. */
   COMPANION_CORE_INFO_ROW_FIRMWARE_MISSING,
   /* Notes: no key, free-form value. */
   COMPANION_CORE_INFO_ROW_NOTE_NO_KEY
};


/* Fill @keys / @values (parallel, caller-created row lists) with the
 * rows a core-information panel shows for @core_path: name, label,
 * version, system, authors, permissions, licences, extensions, then the
 * firmware section and free-form notes. Each value's type carries a
 * companion_core_info_row_status. Returns false when there is no
 * information (one "no information" row is still emitted). */
bool companion_core_core_info_rows(const char *core_path,
      struct companion_rows *keys, struct companion_rows *values);

/* --- Installed cores (for "associate core" style pickers) ---------- */

size_t companion_core_installed_core_count(companion_core_t *core);
const char *companion_core_installed_core_path(companion_core_t *core,
      size_t i);
/* Display name, falling back to the core file's base name. */
const char *companion_core_installed_core_name(companion_core_t *core,
      size_t i);
const char *companion_core_installed_core_version(companion_core_t *core,
      size_t i);
/* Reorder the installed-core list so the cores that can run
 * @content_path - by its extension, or any member's when it is an
 * archive, using core_info's matcher - come first, and return how many
 * there are. Indices 0..n-1 of the accessors above then name them.
 * NULL / empty @content_path leaves the order and returns the count. */
size_t companion_core_installed_cores_supporting(companion_core_t *core,
      const char *content_path);

/* --- Playlist editing ---------------------------------------------- */

/* Open playlist file @path for reading or editing. When it is the
 * playlist the menu currently has cached, that object is returned and
 * *owned is false (edits then go through the object the menu reads);
 * otherwise the file is parsed (synchronously) and *owned is true.
 * Release with companion_core_playlist_release(); NULL on failure. */
playlist_t *companion_core_playlist_open(companion_core_t *core,
      const char *path, bool *owned);
/* Write @playlist to disk if @write, then free it if @owned. */
void companion_core_playlist_release(companion_core_t *core,
      playlist_t *playlist, bool owned, bool write);
/* Hidden playlists: the comma-separated file-name list Qt's context
 * menu maintains (desktop_menu_hidden_playlists in retroarch.cfg).
 * @path is a playlist file path; only its file name is stored.
 * A hidden playlist is not in the listing at all: companion_core_
 * playlist_count / _name / _path skip it, so every backend shows the
 * same rows at the same indices. The hidden ones are enumerated
 * separately, for the menu that puts them back. */
bool companion_core_playlist_is_hidden(companion_core_t *core, const char *path);
void companion_core_playlist_set_hidden(companion_core_t *core,
      const char *path, bool hidden);
size_t      companion_core_hidden_count(companion_core_t *core);
const char *companion_core_hidden_name(companion_core_t *core, size_t i);
const char *companion_core_hidden_path(companion_core_t *core, size_t i);

/* Qt's New Playlist... / Delete Playlist...: an empty .lpl in the
 * playlists directory (refused if one by that name is there), and
 * deleting a file from that directory (specials refused). Both refresh
 * the listing. */
bool companion_core_playlist_new(companion_core_t *core, const char *name,
      char *out_path, size_t len);
bool companion_core_playlist_delete(companion_core_t *core, const char *path);

/* Rename playlist file @path to @new_name (no directory, no extension)
 * within the playlists directory, as Qt's rename does: special
 * playlists (history, favorites - outside that directory) cannot be
 * renamed. Writes @out_path (the new file) on success. */
bool companion_core_playlist_rename(companion_core_t *core,
      const char *path, const char *new_name, char *out_path, size_t len);

/* Add content to playlist file @playlist_path, as Qt's drop / "Add
 * files" does: each of @paths that is a file is pushed (label = file
 * name without extension, db_name = the playlist's name); a directory
 * is walked recursively. @core_path / @core_name may be NULL (DETECT).
 * Returns the number added; the playlist is written once at the end
 * and on_playlist_changed fires if it is the one shown. */
size_t companion_core_playlist_add_files(companion_core_t *core,
      const char *playlist_path, const char *const *paths, size_t n,
      const char *core_path, const char *core_name);

/* Install an image dropped on a thumbnail pane as entry's thumbnail of
 * @type (COMPANION_THUMB_*), as Qt's changeThumbnail does: decoded,
 * downscaled to desktop_menu_thumbnail_max_size if set, written as
 * PNG to companion_core_thumbnail_save_path() (directories created),
 * @label and @content_path as the entry's. Writes the
 * file path to @out_path on success. @image_path is a file; the
 * caller's engine should forget() that path afterwards. */
bool companion_core_thumbnail_install(companion_core_t *core,
      const char *db_name, const char *type, const char *label,
      const char *content_path, const char *image_path,
      char *out_path, size_t len);

/* --- Options (Qt's View > Options dialog) --------------------------------
 * The desktop-menu settings that dialog edits, as a typed table every
 * backend can render as rows: a label, a kind, the current value as a
 * string, and a setter from a string. Settings are written to the
 * config by RetroArch as usual. */
enum companion_setting_kind
{
   COMPANION_SETTING_BOOL = 0,   /* "0" / "1" */
   COMPANION_SETTING_UINT,       /* decimal */
   COMPANION_SETTING_STRING,     /* free text */
   COMPANION_SETTING_CHOICE      /* one of companion_core_setting_choice() */
};
size_t      companion_core_setting_count(companion_core_t *core);
const char *companion_core_setting_label(companion_core_t *core, size_t i);
/* One-line help for row @i, for a tooltip; "" for a row without one. */
const char *companion_core_setting_sublabel(companion_core_t *core, size_t i);
enum companion_setting_kind companion_core_setting_kind(companion_core_t *core, size_t i);
/* Current value as text into @s; returns @s. */
const char *companion_core_setting_get(companion_core_t *core, size_t i, char *s, size_t len);
/* Set from text (a bool takes 0/1/true/false; a choice its label or
 * index); false when the text is not acceptable. */
bool        companion_core_setting_set(companion_core_t *core, size_t i, const char *text);
/* Row @i back to its default value (Qt's right-click Reset to Default) */
bool        companion_core_setting_row_reset(companion_core_t *core, size_t i);
size_t      companion_core_setting_choice_count(companion_core_t *core, size_t i);
const char *companion_core_setting_choice(companion_core_t *core, size_t i, size_t c);

/* --- Controller shortcuts (the hotkeys list's entries and macros) -----
 * Combinations (input_combo_N) and macros (input_macro_N) as rows of
 * text, each as the configuration writes it: every combination there
 * is by its number and an empty row to add the next, then the same for
 * macros. companion_core_shortcut_count() reads what there is; the
 * other calls go by that reading, so call it again after a set. */
size_t      companion_core_shortcut_count(companion_core_t *core);
bool        companion_core_shortcut_is_macro(companion_core_t *core, size_t i);
/* "Combination 3", "New combination", "Macro 1", "New macro" */
const char *companion_core_shortcut_label(companion_core_t *core, size_t i,
      char *s, size_t len);
const char *companion_core_shortcut_get(companion_core_t *core, size_t i,
      char *s, size_t len);
/* Set from text; an empty text takes the row's number out. False when
 * the text is not read as a combination or a macro, which is then left
 * as it was. */
bool        companion_core_shortcut_set(companion_core_t *core, size_t i,
      const char *text);
/* How a row is written, and for a combination what it can do. */
const char *companion_core_shortcut_help(companion_core_t *core, bool macro,
      char *s, size_t len);

/* --- Core Options (the Core Options windows) ---------------------------
 * The running core's visible options in the menu's order: a category
 * is a heading row followed by its options. Row strings are borrowed
 * from the option manager, valid while the serial
 * companion_core_option_rows() gives stays the same; a row asked for
 * after the layout moved on is refused. Value indices are per option,
 * as companion_core_option_set() takes them. */
enum companion_option_row_kind
{
   COMPANION_OPTION_ROW_OPTION = 0,
   COMPANION_OPTION_ROW_CATEGORY
};

typedef struct companion_option_row
{
   const char *desc;
   const char *info;    /* "" when none */
   const char *key;     /* the option's or the category's */
   size_t option;       /* option index, OPTION rows */
   size_t heading;      /* row of its category, (size_t)-1 at the top */
   enum companion_option_row_kind kind;
} companion_option_row_t;

/* Lays the rows out again when the options changed; *@serial (may be
 * NULL) names this layout. */
size_t      companion_core_option_rows(companion_core_t *core, unsigned *serial);
bool        companion_core_option_row(companion_core_t *core, size_t r,
      companion_option_row_t *row);
size_t      companion_core_option_value_count(companion_core_t *core, size_t i);
const char *companion_core_option_value_label(companion_core_t *core, size_t i, size_t v);
size_t      companion_core_option_current(companion_core_t *core, size_t i);   /* value index */
/* Set option @i to value index @v (written when the core flushes, as
 * the menu does); reset to its default. */
void        companion_core_option_set(companion_core_t *core, size_t i, size_t v);
void        companion_core_option_reset(companion_core_t *core, size_t i);
/* Whether category @key is shown open; the state lives here so every
 * frontend's window keeps it across its own layouts. */
bool        companion_core_option_category_open(companion_core_t *core,
      const char *key);
void        companion_core_option_category_set_open(companion_core_t *core,
      const char *key, bool open);
/* What a Core Options window shows besides the options: each list built
 * once, its entry count and file in effect (companion_core_actions_file).
 * Returned, hashed (FNV-1a): which lists are there and the override files
 * in effect. A change means the window is laid out again. */
typedef struct companion_option_extras
{
   size_t      options;     /* Manage Core Options entries */
   size_t      overrides;   /* Overrides entries */
   const char *options_label, *options_file;
   const char *overrides_label, *overrides_file;
} companion_option_extras_t;
uint32_t    companion_core_option_extras(companion_core_t *core,
      companion_option_extras_t *ex);
/* ui_companion_driver_notify_core_options() glue, from any thread:
 * true when this is the first mark since the last take, so the
 * frontend posts itself one wake for any number of changes. */
bool        companion_core_option_mark_changed(companion_core_t *core);
/* On the UI thread, in that wake, before reading the rows again. */
void        companion_core_option_take_changed(companion_core_t *core);

/* --- Menu action lists ---------------------------------------------------
 * Manage Core Options, the Overrides list, the shader preset manager
 * and Manage Remap Files, built as the menu builds them: the same entries show under
 * the same conditions and run the menu's own actions. Settings rows
 * the lists carry are left out. Labels are borrowed from the built
 * list until the next build. */
enum companion_action_list
{
   COMPANION_ACTIONS_CORE_OPTIONS = 0,
   COMPANION_ACTIONS_OVERRIDES,
   COMPANION_ACTIONS_SHADER_PRESETS,
   COMPANION_ACTIONS_REMAPS
};
#define COMPANION_ACTIONS_COUNT 4

enum companion_action_kind
{
   COMPANION_ACTION_RUN = 0,
   COMPANION_ACTION_INFO,       /* no action: the file in use */
   COMPANION_ACTION_OPEN_FILE,  /* runs with a file the user picks */
   COMPANION_ACTION_NAME        /* runs with a name the user types */
};

size_t      companion_core_actions_build(companion_core_t *core,
      enum companion_action_list which);
/* List @which built anew; its entry count. The file in effect (its INFO
 * entry, if any): @label borrowed from the list, @file lent from the
 * companion core, both valid until @which is built again. */
size_t      companion_core_actions_file(companion_core_t *core,
      enum companion_action_list which, const char **label,
      const char **file);
/* Entry @i's label and kind. An INFO entry's value goes to @s (when
 * given); otherwise @s gets the entry's help text. */
const char *companion_core_action(companion_core_t *core, size_t i,
      enum companion_action_kind *kind, char *s, size_t len);
/* For OPEN_FILE: the folder to start in; returns the file extension
 * to pick, without the dot. */
const char *companion_core_action_browse(companion_core_t *core, size_t i,
      char *dir, size_t len);
/* Runs entry @i, with the picked file or typed name as @arg. The list
 * may no longer apply afterwards: build it again. */
bool        companion_core_action_run(companion_core_t *core, size_t i,
      const char *arg);

/* Override file @i of those in effect, in the order they were applied:
 * *@s points into RetroArch's own record of them (valid until the
 * next override load or unload) and the length is returned; 0 past the
 * last. */
size_t      companion_core_override_layer(companion_core_t *core, size_t i,
      const char **s);

/* --- Shader parameters (the Shader Parameters windows) -----------------
 * The menu shader's parameters: description, range, step, current. A
 * parameter with an empty range (min == max) is a section heading:
 * presets name a group of parameters with one; it has no value to
 * show. A value set or reset takes effect at once, as the menu's do;
 * apply (CMD_EVENT_SHADERS_APPLY_CHANGES) is for changes to passes. */
size_t      companion_core_shader_param_count(companion_core_t *core);
const char *companion_core_shader_param_desc(companion_core_t *core, size_t i);
bool        companion_core_shader_param_range(companion_core_t *core, size_t i,
      float *min, float *max, float *step, float *initial);
float       companion_core_shader_param_current(companion_core_t *core, size_t i);
void        companion_core_shader_param_set(companion_core_t *core, size_t i, float v);
void        companion_core_shader_param_reset(companion_core_t *core, size_t i);
/* How a parameter is edited, and which pass declares it (parameters
 * are listed in the order of their passes). A slider covers
 * 0 .. COMPANION_SHADER_SLIDER_MAX over the range; the value it gives
 * is held to the step. */
enum companion_shader_param_kind
{
   COMPANION_SHADER_PARAM_NONE = 0, /* no such parameter */
   COMPANION_SHADER_PARAM_HEADING,  /* an empty range: a title */
   COMPANION_SHADER_PARAM_CHECK,    /* min 0, max the step: on or off */
   COMPANION_SHADER_PARAM_INT,      /* a whole step */
   COMPANION_SHADER_PARAM_FLOAT
};
#define COMPANION_SHADER_SLIDER_MAX 100
enum companion_shader_param_kind companion_core_shader_param_kind(
      companion_core_t *core, size_t i);
int         companion_core_shader_param_pass(companion_core_t *core, size_t i);
/* The value as its controls show it: as many decimals as the step has */
void        companion_core_shader_param_text(companion_core_t *core, size_t i,
      char *s, size_t len);
unsigned    companion_core_shader_param_slider(companion_core_t *core, size_t i);
void        companion_core_shader_param_set_slider(companion_core_t *core,
      size_t i, unsigned pos);
/* Every parameter of pass @pass back to its initial value, or of all
 * passes for a negative @pass */
void        companion_core_shader_param_reset_pass(companion_core_t *core,
      int pass);
/* A pass's name: its file's, without folder and extension */
void        companion_core_shader_pass_name(companion_core_t *core, size_t i,
      char *s, size_t len);
/* The window's title: the preset in effect, or the shader options */
void        companion_core_shader_title(companion_core_t *core, char *s,
      size_t len);
/* What a layout of the passes and parameters shows, values aside (the
 * preset, passes and their files, each parameter and its range): a
 * layout is current while this holds. */
uint32_t    companion_core_shader_structure(companion_core_t *core);
/* The preset in effect ("" when none), as the menu names it. */
const char *companion_core_shader_path(companion_core_t *core);
void        companion_core_shader_apply(companion_core_t *core);

/* The simulated input resolution's width and height, packed
 * (VIDEO_SCALE_PACK): the current one, its default, or the least and
 * most it takes. Set applies both at once, held to that range; it
 * applies nothing when they are as they were. */
enum companion_sim_res
{
   COMPANION_SIM_RES_CURRENT = 0,
   COMPANION_SIM_RES_DEFAULT,
   COMPANION_SIM_RES_MIN,
   COMPANION_SIM_RES_MAX
};
unsigned    companion_core_shader_sim_res(companion_core_t *core,
      enum companion_sim_res which);
void        companion_core_shader_sim_res_set(companion_core_t *core,
      unsigned dims);

enum companion_shader_load
{
   COMPANION_SHADER_LOAD = 0,
   COMPANION_SHADER_PREPEND,  /* the preset's passes before the ones in use */
   COMPANION_SHADER_APPEND    /* and after */
};

/* --- Shader passes -----------------------------------------------------
 * The menu shader's passes. Every edit changes the menu copy, keeps
 * each parameter's value, and is applied as the menu's Apply Changes. */
typedef struct companion_shader_pass
{
   const char *path;   /* its source, borrowed from the shader */
   unsigned filter;    /* see companion_core_shader_filter_label() */
   unsigned scale;     /* 0: don't care, else times its input */
} companion_shader_pass_t;

#define COMPANION_SHADER_SCALE_MAX 6

size_t      companion_core_shader_pass_count(companion_core_t *core);
bool        companion_core_shader_pass(companion_core_t *core, size_t i,
      companion_shader_pass_t *pass);
/* The name of filter value @filter; NULL past the last */
const char *companion_core_shader_filter_label(unsigned filter);
bool        companion_core_shader_pass_set(companion_core_t *core, size_t i,
      unsigned filter, unsigned scale);
/* Pass @i one place earlier (@up) or later */
bool        companion_core_shader_pass_move(companion_core_t *core,
      size_t i, bool up);
/* Removes pass @i, or every pass for (size_t)-1 */
bool        companion_core_shader_pass_remove(companion_core_t *core,
      size_t i);
/* Adds shader file @path as the last pass, remembering its folder */
bool        companion_core_shader_pass_add(companion_core_t *core,
      const char *path);

/* The folder to pick a preset in (the last one used, as the menu
 * keeps it) and the extensions the video driver takes, space
 * separated without dots; with @pass, the same for a pass's shader. */
void        companion_core_shader_preset_browse(companion_core_t *core,
      bool pass, char *dir, size_t dir_len, char *exts, size_t exts_len);
bool        companion_core_shader_preset_load(companion_core_t *core,
      const char *path, enum companion_shader_load mode);

/* Replace entry @index of playlist file @path with @entry and write. */
bool companion_core_playlist_update_entry(companion_core_t *core,
      const char *path, size_t index, const struct playlist_entry *entry);
/* Delete entry @index of playlist file @path and write. */
bool companion_core_playlist_delete_entry(companion_core_t *core,
      const char *path, size_t index);
/* Associate playlist file @path with @core_path (resolved through
 * core_info; unknown or NULL -> "DETECT") and write. */
bool companion_core_playlist_set_default_core(companion_core_t *core,
      const char *path, const char *core_path);

/* Bulk add. Opens playlist @path as a private instance (never the
 * menu's cached one), so a cancelled add can be discarded unwritten:
 * commit with companion_core_playlist_release(core, pl, true, true),
 * abort with companion_core_playlist_release(core, pl, true, false). */
playlist_t *companion_core_playlist_open_private(companion_core_t *core,
      const char *path);
/* Content path a playlist entry should carry for @path: an archive
 * holding exactly one file resolves to "archive#file" (not to every
 * member: for MAME/FBA-style content the archive itself is the entry).
 * Copies into @s; returns its length. */
size_t companion_core_resolve_content_path(companion_core_t *core,
      const char *path, char *s, size_t len);
/* Append an entry. NULL / empty @core_path or @core_name become
 * "DETECT"; the crc is the unknown marker. */
bool companion_core_playlist_push(companion_core_t *core,
      playlist_t *playlist, const char *content_path, const char *label,
      const char *core_path, const char *core_name, const char *db_name);

/* --- Window hand-off ------------------------------------------------ */

/* Before a companion raises its window: release the mouse grab, show
 * the cursor and leave fullscreen so the window can be reached. Every
 * backend's toggle does exactly this. */
void companion_core_prepare_show_window(companion_core_t *core);
void companion_core_prepare_show_window_no_fullscreen(companion_core_t *core);
enum companion_cycle_window
{
   COMPANION_CYCLE_INACTIVE = 0,
   COMPANION_CYCLE_MAIN,
   COMPANION_CYCLE_CORE_OPTIONS,
   COMPANION_CYCLE_CONTROLS,
   COMPANION_CYCLE_SHADERS,
   COMPANION_CYCLE_CHEATS
};
#define COMPANION_CYCLE_MASK(window) (1u << (window))
/* The toggle hotkey's window cycle (desktop_menu_toggle_cycle), the same
 * in every backend: main window, Core Options, Controls, Shaders,
 * Cheats, main window again (a backend without one skips it). */
void companion_core_cycle_reset(companion_core_t *core);
enum companion_cycle_window companion_core_cycle_current(companion_core_t *core);
enum companion_cycle_window companion_core_cycle_next(companion_core_t *core);
/* A toggle press: from_retroarch when the video window had it, windows
 * the COMPANION_CYCLE_MASKs of the windows this backend has. False with
 * the cycle off (the backend shows its window as it always has); else
 * *show is the window to bring forward and *hide the quick menu window
 * to close once it is up (COMPANION_CYCLE_INACTIVE: none). Leaving
 * fullscreen is not done: from RetroArch the video stays as it is. The
 * backend calls companion_core_cycle_step_done once both are done. */
bool companion_core_cycle_step(companion_core_t *core, bool from_retroarch,
      unsigned windows, enum companion_cycle_window *show,
      enum companion_cycle_window *hide);
void companion_core_cycle_step_done(companion_core_t *core);
/* A key pressed or let go in a companion window (auto-repeats left out),
 * as a RETROK_*: true when it is the toggle hotkey (with the enable
 * hotkey held, where one is bound) and the cycle is on. */
bool companion_core_cycle_key(companion_core_t *core, unsigned key, bool down);
/* The application lost the focus: the cycle starts over. */
void companion_core_cycle_deactivate(companion_core_t *core);
#define COMPANION_CYCLE_RETURN_FOCUS (1u << 0) /* to the video window */
#define COMPANION_CYCLE_LOWER_MAIN   (1u << 1) /* main window behind video */
/* A quick menu window was hidden or closed (was_active: it had the
 * focus): what the backend does next, COMPANION_CYCLE_* flags. The
 * cycle starts over. Nothing while a step is under way. */
unsigned companion_core_cycle_window_hidden(companion_core_t *core,
      enum companion_cycle_window window, bool was_active);
/* Request video focus only if the foreground still belongs to this handoff. */
void companion_core_cycle_focus_video(uintptr_t main_window, uintptr_t dialog_window);
/* True when RetroArch started in fullscreen (a companion may prefer to
 * stay behind the video window then). */
bool companion_core_video_started_fullscreen(companion_core_t *core);
float companion_core_quick_menu_opacity(void);
struct rarch_setting;
bool companion_core_setting_reset(struct rarch_setting *setting);
enum companion_desktop_option
{
   COMPANION_DESKTOP_SAVE_GEOMETRY,
   COMPANION_DESKTOP_SAVE_DOCK_POSITIONS,
   COMPANION_DESKTOP_SAVE_LAST_TAB,
   COMPANION_DESKTOP_TOGGLE_CYCLE,
   COMPANION_DESKTOP_QUICK_MENU_OPACITY,
   COMPANION_DESKTOP_SHOW_HIDDEN_FILES,
   COMPANION_DESKTOP_SUGGEST_CORE,
   COMPANION_DESKTOP_INITIAL_PLAYLIST,
   COMPANION_DESKTOP_THUMBNAIL_CACHE,
   COMPANION_DESKTOP_THUMBNAIL_SIZE,
   COMPANION_DESKTOP_THEME,
   COMPANION_DESKTOP_HIGHLIGHT_COLOR,
   COMPANION_DESKTOP_CUSTOM_THEME,
   COMPANION_DESKTOP_ALL_PLAYLISTS_LIST_MAX,
   COMPANION_DESKTOP_ALL_PLAYLISTS_GRID_MAX,
   COMPANION_DESKTOP_SCAN_FINISH_CONFIRM
};
bool companion_core_desktop_option_reset(enum companion_desktop_option option);

/* --- Dock layout rows ----------------------------------------------- */

/* A companion's dock (pane) placement, one plain retroarch.cfg row per
 * dock (desktop_menu_dock_<name>):
 *
 *    <area>,<shown>,<width>,<height>,<tabbed_with>,<raised>,<order>[,<x>,<y>]
 *    e.g.  right,1,320,400,boxart,0,0
 *          float,1,300,200,-,0,0,640,120
 *
 * area        left | right | top | bottom | float
 * shown       1 visible, 0 hidden
 * width,      the dock's size in logical pixels, 0 = keep the default
 * height
 * tabbed_with the name of the dock this one is tabbed onto, "-" if none
 * raised      1 when it is the tab on top of its group
 * order       the dock's slot on its side, counted from the top (left
 *             and right sides) or the left (top and bottom): 0 is the
 *             first slot. Tabs share their group's slot. Two docks on
 *             one side keep their stacking order across a restart
 *             through this field alone, so a row that has it wins over
 *             the built-in order of the dock list.
 * x, y        screen position of a floating dock (logical pixels);
 *             written only for area float, ignored otherwise
 *
 * Shared so every backend reads and writes the same rows. The field
 * count tells the rows apart: six or eight fields is a row from before
 * order existed (order 0, x,y at fields 7-8), seven or nine is the
 * current shape. Older three/four-field rows (area,shown,size[,tab])
 * still parse: size lands in width and the rest defaults.
 *
 * The native companions (Win32, Cocoa) lay their panes out on a fixed
 * grid - a left column, the entries, a right column, the log - so they
 * honour what fits that grid: the right column's two panes (Core Info
 * and the thumbnail group) in the order rows say and with the heights
 * rows say, which pane and which thumbnail tab is shown, the left and
 * right column widths, the log's visibility and height. A left/right
 * dock they cannot move stays in its column. */
enum companion_dock_area
{
   COMPANION_DOCK_LEFT = 0,
   COMPANION_DOCK_RIGHT,
   COMPANION_DOCK_TOP,
   COMPANION_DOCK_BOTTOM,
   COMPANION_DOCK_FLOAT
};

/* The docks every companion has, in row order; also the built-in
 * stacking order a row without an order field falls back to. */
enum companion_dock_id
{
   COMPANION_DOCK_SEARCH = 0,
   COMPANION_DOCK_PLAYLISTS,
   COMPANION_DOCK_CORE,
   COMPANION_DOCK_BOXART,
   COMPANION_DOCK_TITLE,
   COMPANION_DOCK_SCREENSHOT,
   COMPANION_DOCK_LOGO,
   COMPANION_DOCK_CORE_INFO,
   COMPANION_DOCK_LOG,
   COMPANION_DOCK_SHORTCUTS,
   COMPANION_DOCK_COUNT
};

typedef struct companion_dock_state
{
   enum companion_dock_area area;
   unsigned dims;        /* VIDEO_SCALE_PACK */
   unsigned pos;         /* VIDEO_POS_PACK, floating docks only */
   int  order;           /* slot on its side, from the top / left */
   char tabbed_with[16]; /* empty when standing alone */
   bool shown;
   bool raised;
} companion_dock_state_t;

/* The tabbed_with token of dock @id ("boxart", "core_info", ...). */
const char *companion_dock_key(enum companion_dock_id id);
/* The retroarch.cfg row of dock @id (settings->arrays.desktop_menu_dock_*)
 * and its buffer size, so every backend reads and writes the same
 * settings_t fields. Returns NULL for an id out of range. */
char *companion_dock_row(struct settings *settings,
      enum companion_dock_id id, size_t *len);

/* Format @st into @s; returns the length written. */
size_t companion_dock_row_format(char *s, size_t len,
      const companion_dock_state_t *st);
/* Parse a row into @st; false when empty or not a dock row. Sizes
 * outside 2..32767 become 0 (default). */
bool companion_dock_row_parse(const char *s, companion_dock_state_t *st);

/* --- Shortcuts dock --------------------------------------------------
 *
 * A strip of icon buttons: one per utility window, and one per dock
 * that reopens the dock while it is closed (a dock button is hidden
 * while its dock is open). Every backend builds its strip from this
 * table, in the order of desktop_menu_shortcuts_order, leaving out
 * the keys in desktop_menu_shortcuts_removed. Both rows are comma
 * lists of keys; a backend may add keys of its own to the order row
 * (Qt's pinned settings pages, "settings:<id>"), which the others
 * skip. Keys missing from the order row go at the end, in table
 * order. */
enum companion_window
{
   COMPANION_WINDOW_CORE_OPTIONS = 0,
   COMPANION_WINDOW_CONTROLS,
   COMPANION_WINDOW_SHADER_PARAMS,
   COMPANION_WINDOW_CHEATS,
   COMPANION_WINDOW_COUNT
};

enum companion_shortcut_kind
{
   COMPANION_SHORTCUT_WINDOW = 0,
   COMPANION_SHORTCUT_DOCK
};

typedef struct companion_shortcut
{
   const char *key;      /* its token in the order / removed rows */
   const char *icon;     /* assets/xmb/monochrome/png/<icon>.png */
   unsigned label;       /* enum msg_hash_enums: tooltip, menu text */
   unsigned char kind;   /* enum companion_shortcut_kind */
   unsigned char target; /* enum companion_window or companion_dock_id */
} companion_shortcut_t;

/* Every window, and every dock but Shortcuts itself. */
#define COMPANION_SHORTCUT_COUNT (COMPANION_WINDOW_COUNT + COMPANION_DOCK_COUNT - 1)

const companion_shortcut_t *companion_shortcut_get(size_t i);
/* Shortcut @i's icon file; false when the assets directory is unset. */
bool companion_shortcut_icon_path(const struct settings *settings,
      size_t i, char *s, size_t len);
/* The table in saved order: @out gets COMPANION_SHORTCUT_COUNT
 * indices. */
void companion_shortcuts_order(const struct settings *settings,
      unsigned char *order);
bool companion_shortcut_removed(const struct settings *settings, size_t i);

/* Comma-list rows. companion_list_index() is the token's position
 * (-1 when absent); companion_list_add() appends a missing token and
 * fails when it does not fit; companion_list_remove() drops it. */
int  companion_list_index(const char *list, const char *token);
bool companion_list_add(char *list, size_t len, const char *token);
void companion_list_remove(char *list, const char *token);
/* Rewrite order row @list as @keys (the @n buttons a backend has, in
 * its order), keeping every token of the old row that is not among
 * @keys at its old position: another backend's tokens (Qt's pinned
 * pages) survive a save from one that does not show them. */
void companion_list_merge_order(char *list, size_t len,
      const char * const *keys, size_t n);


/* --- Secondary window placement ------------------------------------- */

/* A rectangle in screen coordinates: the top-left corner packed with
 * VIDEO_POS_PACK, the size with VIDEO_SCALE_PACK. */
typedef struct companion_rect
{
   unsigned pos;
   unsigned dims;
} companion_rect_t;

/* Where a secondary window (the Load Core picker) goes: as large as it
 * needs to be to show everything (@need, the window's frame size that
 * fits every row and column without a scrollbar), never smaller than
 * @min, never larger than the available screen area @avail less a
 * margin, centred over the companion window @owner and then moved so
 * it lies inside @avail. The same rule on every backend, so the picker
 * opens at the same place and size for the same cores. Sizes and
 * positions are in the backend's own units (pixels or points). */
void companion_place_window(const companion_rect_t *avail,
      const companion_rect_t *owner, unsigned need_dims,
      unsigned min_dims, companion_rect_t *out);

/* --- Utility window rows ---------------------------------------------
 *
 * Where a utility window was, desktop_menu_<name>_window = "x,y,w,h"
 * in logical pixels, honoured when desktop_menu_save_geometry is on.
 * Negative x,y are kept: a monitor left of or above the primary has
 * them. */
char *companion_window_row(struct settings *settings,
      enum companion_window id, size_t *len);
size_t companion_window_row_format(char *s, size_t len,
      const companion_rect_t *r);
/* False when empty, malformed or zero-sized. */
bool companion_window_row_parse(const char *s, companion_rect_t *r);

/* --- Theme ----------------------------------------------------------- */

/* desktop_menu_theme: what the setting holds. Custom is a Qt style
 * sheet; the other frontends have no use for one and draw it as the
 * system default. */
enum companion_theme
{
   COMPANION_THEME_SYSTEM = 0,
   COMPANION_THEME_DARK,
   COMPANION_THEME_CUSTOM
};

/* The colours of the dark theme, as 0xRRGGBB. The light theme is the
 * system's own and has none. */
enum companion_color
{
   COMPANION_COLOR_WINDOW = 0,   /* dialogs, controls' surroundings */
   COMPANION_COLOR_PANEL,        /* lists, the central area */
   COMPANION_COLOR_INPUT,        /* edit boxes, combo boxes */
   COMPANION_COLOR_TEXT,
   COMPANION_COLOR_DISABLED,     /* text of what is disabled */
   COMPANION_COLOR_BORDER,
   COMPANION_COLOR_BUTTON,
   COMPANION_COLOR_BUTTON_HOT,
   COMPANION_COLOR_BUTTON_DOWN,
   COMPANION_COLOR_HIGHLIGHT,    /* the chosen highlight or @fallback */
   COMPANION_COLOR_HIGHLIGHT_TEXT,
   COMPANION_COLOR_COUNT
};

/* Whether @theme (a desktop_menu_theme value) is dark, given whether
 * the system's own is: the default follows it. */
bool companion_theme_is_dark(unsigned theme, bool system_dark);
/* "#rrggbb" or "#rgb" (the leading # optional) to 0xRRGGBB. */
bool companion_theme_parse_color(const char *s, uint32_t *rgb);
/* The dark theme's colour. The highlight is desktop_menu_highlight_color
 * when it holds a colour, @highlight_fallback (0xRRGGBB, the system's)
 * when not. */
uint32_t companion_theme_color(enum companion_color color,
      uint32_t highlight_fallback);

/* --- Inbound notifications from RetroArch (called by the driver glue) */

void companion_core_status_message(companion_core_t *core,
      const char *msg, unsigned prio, unsigned duration, bool flush);
void companion_core_log_message(companion_core_t *core, const char *msg);
void companion_core_notify_refresh(companion_core_t *core);
/* Fires on_thumbnails_changed if @playlist_path is shown. */
void companion_core_notify_thumbnails(companion_core_t *core,
      const char *playlist_path);

RETRO_END_DECLS

#endif
