/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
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

#ifndef __RARCH_SAVE_ITEMS_H
#define __RARCH_SAVE_ITEMS_H

#include <stddef.h>

#include <boolean.h>
#include <libretro.h>
#include <lists/string_list.h>
#include <retro_common_api.h>

#include "subsystem_paths.h"

RETRO_BEGIN_DECLS

#define SAVE_ITEMS_INTERFACE_VERSION 1

/* No such item: save_item_t::prev and ::next. */
#define SAVE_ITEMS_NONE 0xffffffffu

/* What GET_SAVE_FRONTEND_INTERFACE leaves set in each mask. */
#define SAVE_ITEMS_STORAGE_KINDS ( \
      RETRO_SAVE_STORAGE_BIT(RETRO_SAVE_STORAGE_CORE_FILE) \
    | RETRO_SAVE_STORAGE_BIT(RETRO_SAVE_STORAGE_CORE_FOLDER) \
    | RETRO_SAVE_STORAGE_BIT(RETRO_SAVE_STORAGE_FRONTEND_BUFFER) \
    | RETRO_SAVE_STORAGE_BIT(RETRO_SAVE_STORAGE_FRONTEND_BLOB) \
    | RETRO_SAVE_STORAGE_BIT(RETRO_SAVE_STORAGE_IN_CONTENT) \
    | RETRO_SAVE_STORAGE_BIT(RETRO_SAVE_STORAGE_EXTERNAL) \
    | RETRO_SAVE_STORAGE_BIT(RETRO_SAVE_STORAGE_NOT_PERSISTED))
#define SAVE_ITEMS_ITEM_FLAGS ( \
      RETRO_SAVE_FLAG_CONTAINS_CONTENT \
    | RETRO_SAVE_FLAG_DIFF_OF_CONTENT \
    | RETRO_SAVE_FLAG_RELOAD_NEEDS_RESET \
    | RETRO_SAVE_FLAG_CORE_REWRITES \
    | RETRO_SAVE_FLAG_LIVE_ELSEWHERE \
    | RETRO_SAVE_FLAG_HOST_CLOCK \
    | RETRO_SAVE_FLAG_SENSITIVE \
    | RETRO_SAVE_FLAG_RAW_ONLY \
    | RETRO_SAVE_FLAG_HARDWARE_SHARED \
    | RETRO_SAVE_FLAG_EXACT_SIZE \
    | RETRO_SAVE_FLAG_UNLOAD_WRITES \
    | RETRO_SAVE_FLAG_CORE_ENCODES)
#define SAVE_ITEMS_FEATURES RETRO_SAVE_FEATURE_LEGACY_LOAD

/* The smallest retro_save_interface::item_size accepted: version 1's
 * members, which a member appended later leaves where they are. */
#define SAVE_ITEMS_ITEM_MIN_SIZE (offsetof(struct retro_save_item, \
      num_segments) + sizeof(((struct retro_save_item*)0)->num_segments))
/* Beyond these, item_size, num_items and num_segments are taken as
 * garbage. */
#define SAVE_ITEMS_ITEM_MAX_SIZE 4096
#define SAVE_ITEMS_MAX_ITEMS 4096
#define SAVE_ITEMS_MAX_SEGMENTS 4096

typedef struct save_item
{
   /* Every string, list and the segment array belong to the set;
    * segment data stays the core's. */
   struct retro_save_item item;
   /* Resolved path; NULL when the item has none. */
   char *path;
   /* Resolved legacy_paths, NULL-terminated; NULL when none. */
   char **legacy;
   /* What a longer file held past a buffer item's segments, written
    * back after them. */
   void *tail;
   size_t tail_size;
   /* Index of the same id in the set this one replaced. */
   unsigned prev;
   /* Index of the same id in the set that replaced this one. */
   unsigned next;
   /* Left out for a finding: described only, with no path, and it
    * retires no legacy memory. */
   bool left_out;
   /* Bit 1 << memory type: at that memory's .srm or .rtc file, or a
    * folder holding it, which the core did not report at the call. */
   unsigned char legacy_unreported;
} save_item_t;

typedef struct save_items_set
{
   /* items is NULL here: see save_items_set::items. entries points
    * at save_items_set::entries or is NULL. */
   struct retro_save_interface iface;
   struct retro_save_entry_interface entries;
   save_item_t *items;
   unsigned num_items;
   /* The .srm and .rtc names, two PATH_MAX_LENGTH halves, while an item
    * has legacy_unreported bits; NULL otherwise. */
   char *legacy_names;
} save_items_set_t;

/* The directories the folders the frontend keeps are found from,
 * tidied; NULL when not known. */
typedef struct save_items_dirs
{
   /* GET_SAVE_DIRECTORY, the savestate root, the content's directory
    * and GET_SYSTEM_DIRECTORY */
   char *savefile_dir;
   char *state_dir;
   char *content_dir;
   char *system_dir;
   /* The save root: the folders the frontend keeps in it hold no
    * item's files. */
   char *save_dir;
} save_items_dirs_t;

typedef struct save_items_state
{
   /* RETRO_SAVE_FEATURE_* the primary instance negotiated. */
   uint64_t features;
   save_items_set_t *current;
   /* What the last registration replaced, or ended when refused, kept
    * until save_items_drop_previous() so its buffers can be read
    * during that SET_SAVE_INTERFACE call. */
   save_items_set_t *previous;
   /* Legacy memories of items a later set left out, or that reported
    * a size after the set at a kept item's file: retired until the
    * content unloads or a set is refused. */
   unsigned *retired;
   unsigned num_retired;
   /* The last registration's findings, for get_issues, and the slots
    * kept after them for the first fill's. */
   struct retro_save_issue *issues;
   unsigned num_issues;
   unsigned issues_room;
   /* Findings logged, and ids of left-out items told, since the
    * content loaded: each is said once. */
   char **logged;
   unsigned num_logged;
   char **told;
   unsigned num_told;
   /* The last registration was refused. */
   bool refused;
   /* The last registration was refused and ended previous. */
   bool dropped;
   /* A refusal was shown since the content loaded. */
   bool refusal_shown;
   /* The mode the primary got at that GET, or in the last
    * COMPRESSION_CHANGED told; read while asked. */
   unsigned compression;
   /* The core called GET_SAVE_FRONTEND_INTERFACE as the primary. */
   bool asked;
   /* A SET without that GET, or off the core's thread, was logged. */
   bool unasked_told;
   bool thread_told;
   /* From retro_unload_game() until the next core is set up: a SET
    * changes nothing, as one from retro_deinit() would outlive the core. */
   bool unloading;
   /* The core's name, for the lines save.c logs. */
   char *core;
   save_items_dirs_t dirs;
   /* The retro_get_memory_size, retro_get_memory_data, blob_size,
    * blob_save, get_generation, can_snapshot or frontend_event call in
    * progress on the main thread, by name; NULL when none. */
   const char *callback;
   /* The newest event raised inside one of those calls, reported by
    * save_items_ran() */
   uint64_t event_value;
   unsigned event;
   bool event_pending;
} save_items_state_t;

/* What names an item's file, as runloop sees it when asked. */
struct save_items_paths
{
   /* The core's name, for logs. */
   const char *core;
   /* Content paths of a subsystem session; NULL outside one. */
   const struct subsystem_paths *subsystem;
   /* Content 0's .srm outside a subsystem session. */
   const char *savefile;
   /* GET_SAVE_DIRECTORY. */
   const char *savefile_dir;
   /* The save directory before sorting by core or content, which keeps
    * the frontend's own folders; the content's directory when empty. */
   const char *save_root;
   /* The savestate directory before sorting. */
   const char *state_root;
   /* GET_SYSTEM_DIRECTORY. */
   const char *system_dir;
   /* The content path outside a subsystem session. */
   const char *content;
   /* Slot 0's savestate; other slots add their number, the auto state
    * ".auto", and a thumbnail ".png". */
   const char *savestate;
   /* Replays: auto as is, slots add their number. */
   const char *replay;
   /* The disk control index; NULL when the frontend keeps none. */
   const char *disk_index;
   bool savefile_dir_is_dir;
   /* savefile_dir is a netplay session's folder, for every file the
    * frontend writes. */
   bool session;
   /* By memory type: the core reports RETRO_MEMORY_SAVE_RAM or
    * RETRO_MEMORY_RTC, so the frontend writes its file unless retired. */
   bool legacy_live[2];
};

/* In a session's folder: a folder for each of the player's elsewhere */
#define SAVE_ITEMS_SESSION_DIR \
   PATH_DEFAULT_SLASH() "outside" PATH_DEFAULT_SLASH()

save_items_state_t *save_items_state_get_ptr(void);

/* RETRO_ENVIRONMENT_GET_SAVE_FRONTEND_INTERFACE for one instance
 * (enum retro_save_instance); @compression, the user's
 * (enum retro_save_compression). */
bool save_items_get_frontend_interface(
      struct retro_save_frontend_interface *fi, unsigned instance,
      unsigned compression);

/* RETRO_ENVIRONMENT_SET_SAVE_INTERFACE. The old set becomes
 * save_items_state::previous either way. On failure nothing is
 * current, and save_items_state::dropped tells whether a set ended. */
bool save_items_register(const struct retro_save_interface *iface,
      const struct save_items_paths *paths);

/* At its first fill, item @i of the current set is checked again
 * with the legacy memories the core reports now (@live, by memory
 * type), and left out as at the call. True when it was. */
bool save_items_check_reported(unsigned i, const bool *live);

void save_items_drop_previous(void);

/* Whether a registered item names this memory in legacy_memory. */
bool save_items_legacy_retired(unsigned memory_type);

/* Legacy memory @memory_type, which the frontend writes at @path,
 * reported a size for the first time since the content loaded. A kept
 * item of the current set at that file, or a core folder holding it,
 * keeps the file, and the memory is retired. Returns that item's index;
 * SAVE_ITEMS_NONE when none, or when the memory was retired already. */
unsigned save_items_check_memory(unsigned memory_type, const char *path);

/* A left-out item's last image reached its file: the memory it retired
 * goes back to the frontend's own saving. */
void save_items_unretire(unsigned memory_type);

/* Whether the frontend loads and writes this item's file. */
bool save_items_frontend_owned(const save_item_t *it);

/* Whether the core negotiated RETRO_SAVE_FEATURE_LEGACY_LOAD and
 * registered legacy_load(). */
bool save_items_can_legacy_load(void);

/* True once per content load, after a registration was refused: the
 * caller tells the user. */
bool save_items_take_refusal(void);

/* Logs, once per content load, a SET_SAVE_INTERFACE before
 * GET_SAVE_FRONTEND_INTERFACE or from @other_thread. */
void save_items_check_caller(const char *core, bool other_thread);

/* "<core>: save item <i> "<id>" ("<label>")", for a line about item
 * @i of @set. */
void save_items_who(char *s, size_t len, const save_items_set_t *set,
      unsigned i);

/* The refusals the primary would meet for @iface, logged as for it;
 * nothing is kept. True when it would be accepted. Run-ahead's second
 * instance gets this answer. */
bool save_items_check(const struct retro_save_interface *iface,
      const char *core);

/* The label, else the id, of a left-out item of the current set that
 * the frontend would write, not told of since the content loaded, once
 * each; NULL when none. */
const char *save_items_take_left_out(void);

/* False, logged, inside a call save_items_state::callback names: a
 * registration there frees the set its caller reads. */
bool save_items_can_register(void);

/* retro_unload_game() begins: no SET changes anything until
 * save_items_loading(). */
void save_items_unloading(void);

/* A core is set up for content: its SET registers again. */
void save_items_loading(void);

/* Ends the set; no SET changes anything until save_items_loading(). */
void save_items_clear(void);

/* Bytes item @i of @set holds now: its segments and kept tail, or
 * blob_size() when within max_size. 0 when there is nothing to copy. A
 * blob is asked through the core, so @set must be the current one, or
 * the replaced one during its SET_SAVE_INTERFACE. */
size_t save_items_size(const save_items_set_t *set, unsigned i);

/* The core's blob_size(), with no max_size applied. */
size_t save_items_blob_size(const save_items_set_t *set, unsigned i);

/* The core's get_generation(); 0 without one. */
uint64_t save_items_generation(const save_items_set_t *set, unsigned i);

/* The core's can_snapshot(); true without one. */
bool save_items_can_snapshot(const save_items_set_t *set, unsigned i);

/* Reports @event, an enum retro_save_frontend_event, with @value to the
 * primary instance's core; on the main thread between retro_run()
 * calls. Raised inside a call save_items_state::callback names, it
 * waits for save_items_ran(). */
void save_items_frontend_event(unsigned event, uint64_t value);

/* After retro_run(): reports an event that waited. */
void save_items_ran(void);

/* Copies item @i into @buf, which holds save_items_size() bytes: the
 * segments in order, then the tail, or blob_save(). */
bool save_items_copy_out(const save_items_set_t *set, unsigned i,
      void *buf, size_t len);

/* The segments alone: @len is save_items_size() less the tail. */
bool save_items_copy_out_head(const save_items_set_t *set, unsigned i,
      void *buf, size_t len);

/* encoding_crc32() of what save_items_copy_out() gives buffer item @i,
 * read in place */
uint32_t save_items_crc(const save_items_set_t *set, unsigned i);

/* Loads @len bytes into item @i: the leading segments of a buffer (a
 * short image leaves the rest as it is, a long one is cut), or the
 * whole image through blob_load(), which may refuse. */
bool save_items_copy_in(const save_items_set_t *set, unsigned i,
      const void *buf, size_t len);

/* Keeps what @len bytes read for current buffer item @i hold past its
 * segments as its tail. */
void save_items_keep_tail(unsigned i, const void *buf, size_t len);

void save_items_drop_tail(unsigned i);

/* Drops @len bytes of current item @i's tail from offset @at. */
void save_items_cut_tail(unsigned i, size_t at, size_t len);

/* Moves the front of current item @i's tail into the segment bytes
 * from offset @from on, which a re-registration added. Returns the
 * bytes moved. */
size_t save_items_grow_from_tail(unsigned i, size_t from);

/* Whether @path is the file of a registered item: a frontend-owned
 * file, a core file, or a core folder or a file in it that its
 * patterns select. Any thread: the registry as of its last change. */
bool save_items_path_is_live(const char *path);

/* As save_items_path_is_live(), for the files the core writes itself:
 * a core file, or a core folder or a file in it its patterns select.
 * Any thread. */
bool save_items_core_path_is_live(const char *path);

/* As save_items_path_is_live(), or one of the files
 * save_items_pending() last named, both from the same copy. Any
 * thread. */
bool save_items_path_or_pending_is_live(const char *path);

/* The files still written for items that left the set, which
 * save_items_path_or_pending_is_live() answers for, copied; @paths
 * NULL with @num not 0 when they could not be listed: every file
 * counts. */
void save_items_pending(const char *const *paths, unsigned num);

/* As save_items_core_path_is_live(), from the registry as it is. Main
 * thread. */
bool save_items_core_written_live(const char *path);

/* As save_items_core_written_live(), with names that differ by case
 * different files where the filesystem keeps them apart. Main
 * thread. */
bool save_items_core_written_file(const char *path);

/* The type of what a save file holds. Main thread. */
typedef struct save_items_held
{
   char *id;
   char *format;
   size_t size;
   /* The shortest cut named over it, and the bytes that cut keeps */
   char *cut_format;
   size_t cut_size;
   unsigned storage;
   bool known;
} save_items_held_t;

/* @it would replace what @held says the file holds with another type */
bool save_items_held_other(const save_items_held_t *held,
      const save_item_t *it);
/* The file holds @it's type, exactly. */
void save_items_held_set(save_items_held_t *held, const save_item_t *it);
/* @it, no other type by save_items_held_other(), takes the file. */
void save_items_held_follow(save_items_held_t *held, const save_item_t *it);
/* @it, not taking the file, names a cut of what it holds. */
void save_items_held_cut(save_items_held_t *held, const save_item_t *it);
/* The bytes @it may load when it appends another memory after a cut;
 * 0 when it may load them all. */
size_t save_items_held_kept(const save_items_held_t *held,
      const save_item_t *it);
void save_items_held_free(save_items_held_t *held);

RETRO_END_DECLS

#endif
