/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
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

#ifndef _PLAYLIST_H__
#define _PLAYLIST_H__

#include <stdint.h>
#include <boolean.h>
#include <stddef.h>

#include <retro_common_api.h>
#include "subsystem_paths.h"
#include <retro_miscellaneous.h>

#include "core_info.h"

/* Default maximum playlist size */
#define COLLECTION_SIZE 0x7FFFFFFF

RETRO_BEGIN_DECLS

enum playlist_runtime_status
{
   PLAYLIST_RUNTIME_UNKNOWN = 0,
   PLAYLIST_RUNTIME_MISSING,
   PLAYLIST_RUNTIME_VALID
};

enum playlist_file_mode
{
   PLAYLIST_LOAD = 0,
   PLAYLIST_SAVE
};

enum playlist_label_display_mode
{
   LABEL_DISPLAY_MODE_DEFAULT = 0,
   LABEL_DISPLAY_MODE_REMOVE_PARENTHESES,
   LABEL_DISPLAY_MODE_REMOVE_BRACKETS,
   LABEL_DISPLAY_MODE_REMOVE_PARENTHESES_AND_BRACKETS,
   LABEL_DISPLAY_MODE_KEEP_REGION,
   LABEL_DISPLAY_MODE_KEEP_DISC_INDEX,
   LABEL_DISPLAY_MODE_KEEP_REGION_AND_DISC_INDEX
};

enum playlist_thumbnail_mode
{
   PLAYLIST_THUMBNAIL_MODE_DEFAULT = 0,
   PLAYLIST_THUMBNAIL_MODE_OFF,
   PLAYLIST_THUMBNAIL_MODE_SCREENSHOTS,
   PLAYLIST_THUMBNAIL_MODE_TITLE_SCREENS,
   PLAYLIST_THUMBNAIL_MODE_BOXARTS,
   PLAYLIST_THUMBNAIL_MODE_LOGOS,

   PLAYLIST_THUMBNAIL_MODE_LAST
};

enum playlist_thumbnail_match_mode
{
   PLAYLIST_THUMBNAIL_MATCH_MODE_DEFAULT = 0,
   PLAYLIST_THUMBNAIL_MATCH_MODE_WITH_LABEL = PLAYLIST_THUMBNAIL_MATCH_MODE_DEFAULT,
   PLAYLIST_THUMBNAIL_MATCH_MODE_WITH_FILENAME
};

enum playlist_sort_mode
{
   PLAYLIST_SORT_MODE_DEFAULT = 0,
   PLAYLIST_SORT_MODE_ALPHABETICAL,
   PLAYLIST_SORT_MODE_OFF
};

enum playlist_view_sort_mode
{
   PLAYLIST_VIEW_SORT_DEFAULT = 0,
   PLAYLIST_VIEW_SORT_ORIGINAL,
   PLAYLIST_VIEW_SORT_TITLE,
   PLAYLIST_VIEW_SORT_TITLE_DESCENDING,
   PLAYLIST_VIEW_SORT_LAST
};

enum playlist_view_group_mode
{
   PLAYLIST_VIEW_GROUP_NONE = 0,
   PLAYLIST_VIEW_GROUP_SYSTEM,
   PLAYLIST_VIEW_GROUP_CORE,
   PLAYLIST_VIEW_GROUP_FOLDER,
   PLAYLIST_VIEW_GROUP_LAST
};

/* Note: We already have a left/right enum defined
 * in gfx_thumbnail_path.h - but we can't include
 * menu code here, so have to make a 'duplicate'... */
enum playlist_thumbnail_id
{
   PLAYLIST_THUMBNAIL_RIGHT = 0,
   PLAYLIST_THUMBNAIL_LEFT,
   PLAYLIST_THUMBNAIL_ICON
};

enum playlist_thumbnail_name_flags
{
   PLAYLIST_THUMBNAIL_FLAG_INVALID          = 0,
   PLAYLIST_THUMBNAIL_FLAG_FULL_NAME        = (1 << 0),
   PLAYLIST_THUMBNAIL_FLAG_STD_NAME         = (1 << 1),
   PLAYLIST_THUMBNAIL_FLAG_SHORT_NAME       = (1 << 2),
   PLAYLIST_THUMBNAIL_FLAG_NONE             = (1 << 3)
};

typedef struct content_playlist playlist_t;

/* Holds all parameters required to uniquely
 * identify a playlist content path. Internally owned and immutable
 * after construction, including its strings. */
typedef struct
{
   char *real_path;
   char *archive_path;
   uint32_t real_path_hash;
   uint32_t archive_path_hash;
   bool is_archive;
   bool is_in_archive;
} playlist_path_id_t;

struct playlist_entry
{
   char *path;
   char *label;
   char *core_path;
   char *core_name;
   char *db_name;
   char *crc32;
   char *subsystem_ident;
   char *subsystem_name;
   char *runtime_str;
   char *last_played_str;
   struct subsystem_paths *subsystem_roms;
   playlist_path_id_t *path_id;
   /* Note: due to platform dependence, have to record
    * timestamp as either a string or independent integer
    * values. The latter is more verbose, but more efficient.
    *
    * Packed: a playlist holds one of these per item and each of
    * these nine values is a handful of bits, so they ride in three
    * words rather than nine. That is 24 bytes off every entry, which
    * on a large playlist is hundreds of kilobytes. The hour count
    * gets 20 bits, which is 119 years of play; the rest are what a
    * calendar and a clock allow. Reach them through the accessors
    * below rather than the words. */
   uint32_t runtime;            /* hours:20 | minutes:6 | seconds:6 */
   uint32_t last_played_ymd;    /* year:16  | month:4   | day:5     */
   uint32_t last_played_hms;    /* hour:5   | minute:6  | second:6  */
   /* Packed, for the same reason as the timestamps above: the slot
    * index is a subsystem content slot, the runtime status has three
    * values and the thumbnail flags are five bits. */
   uint32_t attr;               /* slot:16 | status:3 | thumbs:5 | added:1 */
};

/* Signed: -1, no slot, is what the runtime has for most content */
#define PLAYLIST_ENTRY_SLOT(e)         ((int)(int16_t)((e)->attr & 0xffffu))
#define PLAYLIST_RUNTIME_STATUS(e) \
   ((enum playlist_runtime_status)(((e)->attr >> 16) & 0x7u))
#define PLAYLIST_THUMBNAIL_FLAGS(e)    ((int)(((e)->attr >> 19) & 0x1fu))
#define PLAYLIST_SET_ENTRY_SLOT(e, v) \
   ((e)->attr = ((e)->attr & ~0xffffu) | ((uint32_t)(v) & 0xffffu))
#define PLAYLIST_SET_RUNTIME_STATUS(e, v) \
   ((e)->attr = ((e)->attr & ~(0x7u << 16)) \
              | (((uint32_t)(v) & 0x7u) << 16))
#define PLAYLIST_SET_THUMBNAIL_FLAGS(e, v) \
   ((e)->attr = ((e)->attr & ~(0x1fu << 19)) \
              | (((uint32_t)(v) & 0x1fu) << 19))
#define PLAYLIST_OR_THUMBNAIL_FLAGS(e, v) \
   PLAYLIST_SET_THUMBNAIL_FLAGS((e), PLAYLIST_THUMBNAIL_FLAGS(e) | (int)(v))

/* Pushed, and not in the file yet */
#define PLAYLIST_ENTRY_ADDED           (1u << 24)
#define PLAYLIST_RUNTIME_HOURS(e)      ((e)->runtime >> 12)
#define PLAYLIST_RUNTIME_MINUTES(e)    (((e)->runtime >> 6) & 0x3fu)
#define PLAYLIST_RUNTIME_SECONDS(e)    ((e)->runtime & 0x3fu)
#define PLAYLIST_SET_RUNTIME_HOURS(e, v) \
   ((e)->runtime = ((e)->runtime & 0xfffu) | (((uint32_t)(v) & 0xfffffu) << 12))
#define PLAYLIST_SET_RUNTIME_MINUTES(e, v) \
   ((e)->runtime = ((e)->runtime & ~0xfc0u) | (((uint32_t)(v) & 0x3fu) << 6))
#define PLAYLIST_SET_RUNTIME_SECONDS(e, v) \
   ((e)->runtime = ((e)->runtime & ~0x3fu) | ((uint32_t)(v) & 0x3fu))

#define PLAYLIST_LAST_PLAYED_YEAR(e)   ((e)->last_played_ymd >> 9)
#define PLAYLIST_LAST_PLAYED_MONTH(e)  (((e)->last_played_ymd >> 5) & 0xfu)
#define PLAYLIST_LAST_PLAYED_DAY(e)    ((e)->last_played_ymd & 0x1fu)
#define PLAYLIST_SET_LAST_PLAYED_YEAR(e, v) \
   ((e)->last_played_ymd = ((e)->last_played_ymd & 0x1ffu) \
                         | (((uint32_t)(v) & 0xffffu) << 9))
#define PLAYLIST_SET_LAST_PLAYED_MONTH(e, v) \
   ((e)->last_played_ymd = ((e)->last_played_ymd & ~0x1e0u) \
                         | (((uint32_t)(v) & 0xfu) << 5))
#define PLAYLIST_SET_LAST_PLAYED_DAY(e, v) \
   ((e)->last_played_ymd = ((e)->last_played_ymd & ~0x1fu) \
                         | ((uint32_t)(v) & 0x1fu))

#define PLAYLIST_LAST_PLAYED_HOUR(e)   ((e)->last_played_hms >> 12)
#define PLAYLIST_LAST_PLAYED_MINUTE(e) (((e)->last_played_hms >> 6) & 0x3fu)
#define PLAYLIST_LAST_PLAYED_SECOND(e) ((e)->last_played_hms & 0x3fu)
#define PLAYLIST_SET_LAST_PLAYED_HOUR(e, v) \
   ((e)->last_played_hms = ((e)->last_played_hms & 0xfffu) \
                         | (((uint32_t)(v) & 0x1fu) << 12))
#define PLAYLIST_SET_LAST_PLAYED_MINUTE(e, v) \
   ((e)->last_played_hms = ((e)->last_played_hms & ~0xfc0u) \
                         | (((uint32_t)(v) & 0x3fu) << 6))
#define PLAYLIST_SET_LAST_PLAYED_SECOND(e, v) \
   ((e)->last_played_hms = ((e)->last_played_hms & ~0x3fu) \
                         | ((uint32_t)(v) & 0x3fu))

/* Holds all configuration parameters required
 * when initialising/saving playlists */
typedef struct
{
   size_t capacity;
   bool old_format;
   bool compress;
   bool fuzzy_archive_match;
   bool autofix_paths;
   char path[PATH_MAX_LENGTH];
   char base_content_directory[DIR_MAX_LENGTH];
} playlist_config_t;

/* Convenience function: copies specified playlist
 * path to specified playlist configuration object */
size_t playlist_config_set_path(playlist_config_t *config, const char *path);

/* Convenience function: copies base content directory
 * path to specified playlist configuration object */
size_t playlist_config_set_base_content_directory(playlist_config_t* config, const char* path);

/* Creates a copy of the specified playlist configuration.
 * Returns false in the event of an error */
bool playlist_config_copy(const playlist_config_t *src, playlist_config_t *dst);

/* Returns internal playlist configuration object
 * of specified playlist.
 * Returns NULL it the event of an error. */
playlist_config_t *playlist_get_config(playlist_t *playlist);

/**
 * playlist_init:
 * @config            	: Playlist configuration object.
 *
 * Creates and initializes a playlist.
 *
 * Returns: handle to new playlist if successful, otherwise NULL
 **/
playlist_t *playlist_init(const playlist_config_t *config);

/* playlist_init() for a list the main thread keeps, the favorites and the
 * histories, which may be on a share that does not answer, or on a drive
 * that is not there. It then comes back with nothing in it and is never
 * written, while a thread reads it for as long as that takes; entries can
 * be added to it meanwhile. On a share, the folder of the @favorites is
 * made when it is missing.
 *
 * Such lists are ended with playlist_late_close(). One still being read is
 * kept with what was added to it, for the next playlist_init_late() of the
 * same file. All of these are for the main thread. */
playlist_t *playlist_init_late(const playlist_config_t *config,
      bool favorites);

/* Writes @playlist, unless the share it is on has just not answered, and
 * frees it. What was added and could not be written is kept. */
void playlist_late_close(playlist_t *playlist);

/* Keeps what was added to @playlist and could not be written to its share
 * or drive in a file here, in place of what was kept before. The next
 * playlist_init_late() takes it from there, and it goes once the list has
 * it. False when nothing is kept. */
bool playlist_late_keep(playlist_t *playlist);

/* Names the file to keep the entries of the list at @path in. Without it
 * nothing is kept. */
typedef bool (*playlist_kept_path_t)(char *s, size_t len, const char *path);
void playlist_late_set_kept_path(playlist_kept_path_t kept_path);

/* A list that has now been read, filled in where it is, with what was
 * added to it: playlist_is_modified() says whether anything was. NULL when
 * there is none. */
playlist_t *playlist_late_next(void);

/* Whether a share that has not answered is asked again: not during a game,
 * which each starts with one try. What is being read is given up. */
void playlist_late_retry(bool retry);

/* Ends the thread. The lists in use stay, as they are. */
void playlist_late_stop(void);

/* In-memory thumbnail metadata for mixed-source views. Never saved.
 * Entries own copies of the strings and are released by playlist_free(). */
playlist_t *playlist_view_new(void);
bool playlist_view_append(playlist_t *view, const struct playlist_entry *entry,
      const char *fallback_db);

/* Resumable playlist parse.
 *
 * playlist_parse_begin() opens and sniffs the playlist file and
 * returns a parse handle (NULL only on allocation failure; a missing
 * or unreadable file resolves - as it always has - to an empty
 * playlist at the first step).  playlist_parse_step() advances the
 * parse, consulting @budget_cb between batches of work when
 * non-NULL: it returns 1 when the playlist is complete, 0 when the
 * budget ran out mid-parse (call again), and -1 on a failed parse.
 * With a NULL @budget_cb the step runs to completion -
 * playlist_init() is exactly begin + one unbudgeted step + end, so
 * the blocking and budgeted paths cannot drift apart.
 * playlist_parse_end() returns the finished playlist (or NULL after
 * a failure) and frees the handle; playlist_parse_abort() abandons a
 * parse at any point, releasing everything. */
typedef struct playlist_parse playlist_parse_t;

playlist_parse_t *playlist_parse_begin(const playlist_config_t *config);
/* The same, for what comes ahead of the entries only - the defaults
 * and the scan record, which the writer puts before them - as a
 * playlist with no entries that playlist_write_file() never writes.
 * The scan record's paths move to the configured base content
 * directory as a full read's autofix would move them, in memory. */
playlist_parse_t *playlist_parse_begin_header(const playlist_config_t *config);
int playlist_parse_step(playlist_parse_t *p,
      bool (*budget_cb)(void *), void *budget_ud);
playlist_t *playlist_parse_end(playlist_parse_t *p);
void playlist_parse_abort(playlist_parse_t *p);

/* Deferred variant of playlist_init_cached(): same contract, spread
 * over budgeted steps.  playlist_init_cached_deferred() returns 1
 * when the requested playlist is cached and ready (cache hit, or the
 * parse completed within budget), 0 while a parse is pending, -1 on
 * failure.  While pending, playlist_init_cached_continue() advances
 * the parse (it never touches the global cache, so a worker task may
 * drive it; 1 means the parse finished and
 * playlist_init_cached_finish() - main thread - must install it).
 * playlist_init_cached_defer_abort() abandons any pending parse. */
int playlist_init_cached_deferred(const playlist_config_t *config,
      bool (*budget_cb)(void *), void *budget_ud);
bool playlist_init_cached_pending(void);
int playlist_init_cached_continue(bool (*budget_cb)(void *), void *budget_ud);
int playlist_init_cached_finish(void);
void playlist_init_cached_defer_abort(void);

/**
 * playlist_free:
 * @playlist        	   : Playlist handle.
 *
 * Frees playlist handle.
 */
void playlist_free(playlist_t *playlist);

/* An entry's strings, as a reader on another thread needs them */
typedef struct playlist_lend_row
{
   const char *path;
   const char *label;
   const char *crc32;
   const char *db_name;
   const char *core_path;
} playlist_lend_row_t;

typedef struct playlist_lend
{
   playlist_lend_row_t *rows; /* One per entry, in playlist order */
   size_t count;
   struct menu_string_store *held; /* The playlist's store, held */
   struct menu_string_store *own;  /* Strings set after load, copied */
} playlist_lend_t;

/**
 * playlist_lend:
 * @playlist           : Playlist handle.
 *
 * Lends the entries' strings to a reader on any thread, so it need not
 * read and parse the file again. Strings in playlist-owned blocks are
 * lent with a hold on their store. Strings allocated individually
 * by an update or a history push are copied. Call on the thread
 * that owns @playlist; the lend stays good whatever happens to the
 * playlist after, freed or changed.
 *
 * Returns: the lend, freed with playlist_lend_free() on any thread,
 * or NULL on allocation failure.
 **/
playlist_lend_t *playlist_lend(playlist_t *playlist);

struct menu_rows;
/* Lend strings from the retained playlist store. */
void playlist_lend_strings(playlist_t *playlist, struct menu_rows *list);

void playlist_lend_free(playlist_lend_t *lend);

/**
 * playlist_clear:
 * @playlist        	   : Playlist handle.
 *
 * Clears all playlist entries in playlist.
 **/
void playlist_clear(playlist_t *playlist);

/**
 * playlist_size:
 * @playlist        	   : Playlist handle.
 *
 * Gets size of playlist.
 * Returns: size of playlist.
 **/
size_t playlist_size(playlist_t *playlist);

/**
 * playlist_capacity:
 * @playlist        	   : Playlist handle.
 *
 * Gets maximum capacity of playlist.
 * Returns: maximum capacity of playlist.
 **/
size_t playlist_capacity(playlist_t *playlist);

/**
 * playlist_get_index:
 * @playlist               : Playlist handle.
 * @idx                 : Index of playlist entry.
 *
 * Gets values of playlist index:
 **/
void playlist_get_index(playlist_t *playlist,
      size_t idx,
      const struct playlist_entry **entry);

/**
 * playlist_delete_index:
 * @playlist               : Playlist handle.
 * @idx                 : Index of playlist entry.
 *
 * Deletes the entry at index:
 **/
void playlist_delete_index(playlist_t *playlist,
      size_t idx);

/**
 * playlist_delete_marked:
 * @playlist            : Playlist handle.
 * @marks               : One byte per entry; non-zero deletes it.
 *
 * Deletes every marked entry in one pass, the others keeping their
 * order: what deleting them one at a time would leave, without moving
 * the rest of the list for each.
 **/
void playlist_delete_marked(playlist_t *playlist, const uint8_t *marks);

/**
 * playlist_delete_by_path:
 * @playlist            : Playlist handle.
 * @search_path         : Content path.
 *
 * Deletes all entries with content path
 * matching 'search_path'
 **/
void playlist_delete_by_path(playlist_t *playlist,
      const char *search_path);

/**
 * playlist_resolve_path:
 * @mode      : PLAYLIST_LOAD or PLAYLIST_SAVE
 * @is_core   : Set true if path to be resolved is a core file
 * @path      : The path to be modified
 *
 * Resolves the path of an item, such as the content path or path to the core, to a format
 * appropriate for saving or loading depending on the @mode parameter
 *
 * Can be platform specific. File paths for saving can be abbreviated to avoid saving absolute
 * paths, as the base directory (home or application dir) may change after each subsequent
 * install (iOS)
 **/
void playlist_resolve_path(enum playlist_file_mode mode,
      bool is_core, char *path, size_t len);

/**
 * playlist_content_path_is_valid:
 * @path      : Content path
 *
 * Checks whether specified playlist content path
 * refers to an existent file. Handles all playlist
 * content path 'types' (i.e. can validate paths
 * referencing files inside archives).
 *
 * Returns true if file referenced by content
 * path exists on the host filesystem.
 **/
bool playlist_content_path_is_valid(const char *path);

/* The same, for removing what is gone: 1 when it is there, 0 when it is
 * not, and -1 when it is on a share that does not say. */
int playlist_content_path_presence(const char *path);

/* What playlist_content_is_gone() found last, for the entries that follow
 * in the same folder. Starts zeroed; @buf is freed by its owner. */
typedef struct
{
   char *buf;
   bool gone;
} playlist_look_t;

/* Whether the content at @path, which is not there, was deleted. It is
 * not known to be when its folder is empty, as one a drive or share is
 * mounted on is without it, or when that is missing along with the drive.
 * A folder that was deleted is missing from one that has others. @root is
 * a folder that is known to be in place, or NULL. */
bool playlist_content_is_gone(playlist_look_t *look, const char *path,
      const char *root);

/**
 * playlist_push:
 * @playlist        	   : Playlist handle.
 *
 * Push entry to top of playlist.
 **/
bool playlist_push(playlist_t *playlist,
      const struct playlist_entry *entry);

/**
 * playlist_push_unchecked:
 *
 * Appends @entry at the front of @playlist WITHOUT searching for an
 * existing matching entry.  The caller must have already proven the
 * entry's content path absent (via playlist_entry_exists() or a
 * playlist_dedup_t index); pushing a path that is present creates a
 * duplicate.  Applies the same validation, capacity and eviction
 * rules as playlist_push().
 **/
bool playlist_push_unchecked(playlist_t *playlist,
      const struct playlist_entry *entry);

bool playlist_push_runtime(playlist_t *playlist,
      const struct playlist_entry *entry);

void playlist_update(playlist_t *playlist, size_t idx,
      const struct playlist_entry *update_entry);

/* Note: register_update determines whether the internal
 * 'playlist->modified' flag is set when updating runtime
 * values. Since these are normally set temporarily (for
 * display purposes), we do not always want this function
 * to trigger a re-write of the playlist file. */
void playlist_update_runtime(playlist_t *playlist, size_t idx,
      const struct playlist_entry *update_entry,
      bool register_update);

void playlist_update_thumbnail_name_flag(playlist_t *playlist, size_t idx,
     enum playlist_thumbnail_name_flags thumbnail_flags);
enum playlist_thumbnail_name_flags playlist_get_next_thumbnail_name_flag(playlist_t *playlist, size_t idx);
enum playlist_thumbnail_name_flags playlist_get_curr_thumbnail_name_flag(playlist_t *playlist, size_t idx);

void playlist_get_index_by_path(playlist_t *playlist,
      const char *search_path,
      const struct playlist_entry **entry);

bool playlist_entry_exists(playlist_t *playlist,
      const char *path);

/* Content path dedup index: answers playlist_entry_exists() queries
 * in O(1) expected time for repeated probes against the same
 * playlist.  Verified candidates go through the same matching rules
 * as the linear scan (including fuzzy archive matching), so answers
 * are identical; internal allocation failure degrades the index to
 * the linear scan transparently.  The index owns all of its state
 * and may be freed before or after the playlist. */
typedef struct playlist_dedup playlist_dedup_t;

playlist_dedup_t *playlist_dedup_init(void);

/**
 * playlist_dedup_seed_step:
 *
 * Indexes @playlist's current entries, resuming from where the
 * previous call stopped.  When @budget_cb is non-NULL it is
 * consulted between entries and seeding yields (returning false)
 * once it reports the budget exhausted; at least one entry is
 * seeded per call.  Returns true when seeding has completed.
 **/
bool playlist_dedup_seed_step(playlist_dedup_t *dedup,
      playlist_t *playlist,
      bool (*budget_cb)(void *userdata), void *userdata);

/**
 * playlist_dedup_check_add:
 *
 * Returns what playlist_entry_exists(@playlist, @path) would
 * return.  When @will_add is true and the path was absent, the
 * path is recorded in the index so that subsequent queries see it;
 * the caller is expected to push the corresponding entry.
 **/
bool playlist_dedup_check_add(playlist_dedup_t *dedup,
      playlist_t *playlist, const char *path, bool will_add);

void playlist_dedup_free(playlist_dedup_t *dedup);

/**
 * playlist_push_unchecked_dedup:
 *
 * playlist_push_unchecked() of the entry whose path (the same string,
 * by pointer) was given to the last playlist_dedup_check_add() on
 * @dedup, found absent and recorded: the path is not resolved again,
 * the record's path ID is retained. New strings use bounded playlist
 * blocks while entries fit within capacity and its store has no retained
 * readers. These strings live
 * until the playlist and its retained readers release the store.
 * Any other entry follows playlist_push_unchecked().
 **/
bool playlist_push_unchecked_dedup(playlist_t *playlist,
      const struct playlist_entry *entry, playlist_dedup_t *dedup);

char *playlist_get_conf_path(playlist_t *playlist);

uint32_t playlist_get_size(playlist_t *playlist);

void playlist_write_file(playlist_t *playlist);

/* Whether the file has all that was changed. It has not when the write
 * failed, the disk being full, say; the next one takes it along. */
bool playlist_is_saved(const playlist_t *playlist);

/* playlist_write_file() a batch of entries at a time, for a task that
 * must not hold a frame for a large playlist. playlist_write_begin()
 * opens the temporary and writes the header, or returns NULL when
 * there is nothing to write (as playlist_write_file() skips) or it
 * cannot open. playlist_write_step() writes entries, consulting
 * @budget_cb between them (at least one a call); 1 when all are out,
 * 0 to be called again. playlist_write_end() finishes the file and
 * moves it over the playlist's, as playlist_write_file() does; true
 * when it did. playlist_write_abort() drops the temporary, leaving the
 * file as it was. @playlist must not change between begin and end. */
typedef struct playlist_write playlist_write_t;

playlist_write_t *playlist_write_begin(playlist_t *playlist);

int playlist_write_step(playlist_write_t *w, playlist_t *playlist,
      bool (*budget_cb)(void *userdata), void *userdata);

bool playlist_write_end(playlist_write_t *w, playlist_t *playlist);

void playlist_write_abort(playlist_write_t *w);

void playlist_write_runtime_file(playlist_t *playlist);

void playlist_qsort(playlist_t *playlist);

void playlist_free_cached(void);

playlist_t *playlist_get_cached(void);

/* If current on-disk playlist file referenced
 * by 'config->path' does not match requested
 * 'old format' or 'compression' state, file will
 * be updated automatically
 * > Since this function is called whenever a
 *   playlist is browsed via the menu, this is
 *   a simple method for ensuring that files
 *   are always kept synced with user settings */
bool playlist_init_cached(const playlist_config_t *config);

/* Main thread. @playlist, which has just written the file the cache
 * holds, becomes the cache, instead of that file being read and parsed
 * back. Returns true when it took @playlist over; false, leaving it to
 * the caller, when there is no cache, the configs differ or @playlist
 * has changes it did not write. */
bool playlist_cached_adopt(playlist_t *playlist);

/* True while @playlist has changes its file does not have */
bool playlist_is_modified(const playlist_t *playlist);

void command_playlist_push_write(
      playlist_t *playlist,
      const struct playlist_entry *entry);

void command_playlist_update_write(
      playlist_t *playlist,
      size_t idx,
      const struct playlist_entry *entry);

/* Returns true if specified playlist index matches
 * specified content/core paths */
bool playlist_index_is_valid(playlist_t *playlist, size_t idx,
      const char *path, const char *core_path);

/* Returns true if entries at specified indices
 * of specified playlist have identical content
 * and core paths */
bool playlist_index_entries_are_equal(
      playlist_t *playlist, size_t idx_a, size_t idx_b);

/* Finds the duplicates a front-to-back pass deletes: each entry
 * playlist_index_entries_are_equal() to one after it. A hash of the
 * content paths stands in for comparing every pair; each candidate is
 * still checked with playlist_index_entries_are_equal() itself, so the
 * entries found are the same.
 *
 * playlist_dup_scan_new() sizes it for @playlist as it is, which must
 * not change until the scan is done. playlist_dup_scan_step() marks
 * @marks[i] for each duplicate (one byte per entry, zeroed by the
 * caller), consulting @budget_cb between entries (at least one entry
 * a call); 1 when done, 0 to be called again. Out of memory, the scan
 * compares every pair instead, with the same result. */
typedef struct playlist_dup_scan playlist_dup_scan_t;

playlist_dup_scan_t *playlist_dup_scan_new(playlist_t *playlist);

int playlist_dup_scan_step(playlist_dup_scan_t *scan,
      playlist_t *playlist, uint8_t *marks,
      bool (*budget_cb)(void *userdata), void *userdata);

void playlist_dup_scan_free(playlist_dup_scan_t *scan);

void playlist_get_crc32(playlist_t *playlist, size_t idx,
      const char **crc32);

/* If db_name is empty, 'returns' playlist file basename */
void playlist_get_db_name(playlist_t *playlist, size_t idx,
      const char **db_name);

const char *playlist_get_default_core_path(playlist_t *playlist);
const char *playlist_get_default_core_name(playlist_t *playlist);
enum playlist_label_display_mode playlist_get_label_display_mode(playlist_t *playlist);
enum playlist_thumbnail_mode playlist_get_thumbnail_mode(
      playlist_t *playlist, enum playlist_thumbnail_id thumbnail_id);
bool playlist_thumbnail_match_with_filename(playlist_t *playlist);
enum playlist_sort_mode playlist_get_sort_mode(playlist_t *playlist);
enum playlist_view_sort_mode playlist_get_view_sort_mode(const playlist_t *playlist);
enum playlist_view_group_mode playlist_get_view_group_mode(const playlist_t *playlist);
/* Borrowed from entry or playlist until that owner changes. Folder keys
 * are spans and need not end at NUL. */
const char *playlist_entry_group_key(const playlist_t *playlist,
      const struct playlist_entry *entry, enum playlist_view_group_mode mode,
      size_t *length);
const char *playlist_get_scan_content_dir(playlist_t *playlist);
const char *playlist_get_scan_file_exts(playlist_t *playlist);
const char *playlist_get_scan_dat_file_path(playlist_t *playlist);
const char *playlist_get_scan_database_name(playlist_t *playlist);
bool playlist_get_scan_search_recursively(playlist_t *playlist);
bool playlist_get_scan_search_archives(playlist_t *playlist);
bool playlist_get_scan_filter_dat_content(playlist_t *playlist);
bool playlist_get_scan_omit_db_ref(playlist_t *playlist);
bool playlist_get_scan_overwrite_playlist(playlist_t *playlist);
int playlist_get_scan_db_usage(playlist_t *playlist);
bool playlist_scan_refresh_enabled(playlist_t *playlist);

void playlist_set_default_core_path(playlist_t *playlist, const char *core_path);
void playlist_set_default_core_name(playlist_t *playlist, const char *core_name);
void playlist_set_label_display_mode(playlist_t *playlist, enum playlist_label_display_mode label_display_mode);
void playlist_set_thumbnail_mode(
      playlist_t *playlist, enum playlist_thumbnail_id thumbnail_id, enum playlist_thumbnail_mode thumbnail_mode);
void playlist_set_sort_mode(playlist_t *playlist, enum playlist_sort_mode sort_mode);
void playlist_set_view_sort_mode(playlist_t *playlist, enum playlist_view_sort_mode mode);
void playlist_set_view_group_mode(playlist_t *playlist, enum playlist_view_group_mode mode);
void playlist_set_scan_content_dir(playlist_t *playlist, const char *content_dir);
void playlist_set_scan_file_exts(playlist_t *playlist, const char *file_exts);
void playlist_set_scan_dat_file_path(playlist_t *playlist, const char *dat_file_path);
void playlist_set_scan_database_name(playlist_t *playlist, const char *database_name);
void playlist_set_scan_search_recursively(playlist_t *playlist, bool search_recursively);
void playlist_set_scan_search_archives(playlist_t *playlist, bool search_archives);
void playlist_set_scan_filter_dat_content(playlist_t *playlist, bool filter_dat_content);
void playlist_set_scan_omit_db_ref(playlist_t *playlist, bool omit_db_ref);
void playlist_set_scan_overwrite_playlist(playlist_t *playlist, bool overwrite_playlist);
void playlist_set_scan_db_usage(playlist_t *playlist, int db_usage);

/* Returns true if specified entry has a valid
 * core association (i.e. a non-empty string
 * other than DETECT) */
bool playlist_entry_has_core(const struct playlist_entry *entry);

/* Fetches core info object corresponding to the
 * currently associated core of the specified
 * playlist entry.
 * Returns NULL if entry does not have a valid
 * core association */
core_info_t *playlist_entry_get_core_info(const struct playlist_entry* entry);

/* Fetches core info object corresponding to the
 * currently associated default core of the
 * specified playlist.
 * Returns NULL if playlist does not have a valid
 * default core association */
core_info_t *playlist_get_default_core_info(playlist_t* playlist);

void playlist_set_cached_external(playlist_t* pl);

RETRO_END_DECLS

#endif
