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

#ifndef __RARCH_SAVE_BACKUPS_H
#define __RARCH_SAVE_BACKUPS_H

#include <stddef.h>

#include <retro_common_api.h>
#include <boolean.h>
#include <lists/string_list.h>

RETRO_BEGIN_DECLS

/* Safety copies of saves and states, kept in a backups folder beside
 * them, and recovery files for images that could not be written.
 * Callable from any thread; logs nothing. */

#define SAVE_BACKUPS_DIR             "backups"
#define SAVE_BACKUPS_RECOVERY_DIR    "recovery"
/* Kept free under the save root for save records. */
#define SAVE_BACKUPS_RECORDS_DIR     "records"
#define SAVE_BACKUPS_RECORD_VERSION  1
/* The system folder's copies go in <save root>/backups/system. */
#define SAVE_BACKUPS_SYSTEM_DIR      "system"
/* The core field of cloud sync's own backups. */
#define SAVE_BACKUPS_CORE_CLOUD_SYNC "cloud-sync"
/* Copies kept per file until save_backups_set_retention() runs, and of
 * cloud sync's for each reason. */
#define SAVE_BACKUPS_KEEP            10
/* Held names a not-loaded automatic state has beside itself. */
#define SAVE_BACKUPS_HELD_MAX        9

enum save_backup_result
{
   SAVE_BACKUP_MADE = 0,
   SAVE_BACKUP_NO_FILE,
   SAVE_BACKUP_FAILED,
   /* save_backups_move_begin(): the rename failed, the copy is owed */
   SAVE_BACKUP_COPY_OWED
};

/* The reason word in a copy's name. Fixed English, never translated. */
enum save_backup_reason
{
   SAVE_BACKUP_BEFORE_STATE_LOAD = 0,
   SAVE_BACKUP_UNREADABLE,
   SAVE_BACKUP_CUT,
   SAVE_BACKUP_CHANGED_ELSEWHERE,
   SAVE_BACKUP_NOT_LOADED,
   SAVE_BACKUP_CORE_CHANGED,
   SAVE_BACKUP_OTHER_CONTENT,
   SAVE_BACKUP_BLANKED,
   SAVE_BACKUP_UNSAVED,
   SAVE_BACKUP_REPLACED,
   SAVE_BACKUP_DELETED,
   SAVE_BACKUP_PREVIOUS_SESSION,
   SAVE_BACKUP_MID_SAVE,
   SAVE_BACKUP_REASON_LAST
};

/* A parsed name "<Game> - <time> - <seq>-<device> - <core> - <reason><ext>",
 * or with no number, as a user may rename one,
 * "<Game> - <time>[-<n>] - <core> - <reason><ext>". */
struct save_backup_name
{
   size_t game_len; /* the game is the first game_len bytes */
   size_t core_off;
   size_t core_len;
   size_t ext_off;  /* to the end of the name */
   unsigned number; /* 1 when the name has none */
   unsigned seq;    /* 0 when the name has none */
   enum save_backup_reason reason;
   char time[20];   /* "YYYY-MM-DD HH-MM-SS" */
   char device[5];  /* "" when the name has none */
   /* The time copies are ordered by: the parse sets it to time; among
    * a folder's copies, the latest of its device's numbered up to it */
   char eff[20];
};

/* Copies the folders copies are placed by and the core named in them.
 * An empty or NULL @savefile_dir is the content folder. Main thread,
 * while no copy is being made. NULLs throughout clear them. Until a
 * save_folders.json gave this device's tag, reads it from
 * @config_dir's. */
void save_backups_set_roots(const char *savefile_dir,
      const char *savestate_dir, const char *content_dir,
      const char *system_dir, const char *config_dir,
      const char *app_data_dir, const char *core);

/* Until a save_folders.json gave this device's tag, reads it from
 * @config_dir's: copies made before any content load are named with
 * it too. Main thread. */
void save_backups_device_load(const char *config_dir);

enum save_backups_retention
{
   SAVE_BACKUPS_RETAIN_ALL = 0,
   SAVE_BACKUPS_RETAIN_NEWEST,
   SAVE_BACKUPS_RETAIN_THIN
};

/* How each save's timelines are kept from the next file made: every
 * file, the newest @keep, or thinned with age, none older than
 * @max_age_days (0: forever). An unknown @mode is ignored. Any thread
 * may be making a copy. */
void save_backups_set_retention(enum save_backups_retention mode,
      unsigned keep, unsigned max_age_days);

/* The folder copies of the file at @path go to. Returns its length,
 * 0 when there is none. */
size_t save_backups_dir(char *s, size_t len, const char *path);

/* Reads a file name (no folder). False when it is not a copy's name. */
bool save_backups_parse(const char *name, struct save_backup_name *out);

/* @name (no folder) is a copy of the file at @path under its whole
 * name; a cut one, which two names can share, never is */
bool save_backups_copy_of(const char *name, const char *path);

/* @reason's word, as in a copy's name. */
const char *save_backups_reason_name(enum save_backup_reason reason);

/* Writes @data, or with NULL the file at @path as it is, into @dir as
 * a copy of @path, named with @core (NULL: the roots' core). Nothing
 * is written when the newest copy of @path there is @core's, made on
 * this device, and holds the same bytes.
 * NO_FILE: @data is NULL and there is no file at @path.
 * @sync: the write reaches the disk before it replaces anything (off
 * the frame loop); false inside a frame. */
enum save_backup_result save_backups_copy_to(const char *dir,
      const char *path, const char *core, enum save_backup_reason reason,
      const void *data, size_t len, bool sync);

/* Moves the file at @path into @dir under the name
 * save_backups_copy_to() would give its copy: a rename, or across
 * drives a synced copy and then the delete, undone when the original
 * stays. Retention follows as for a copy; *@unpruned, unless NULL, is
 * set when a copy due to go stays. */
enum save_backup_result save_backups_move_to(const char *dir,
      const char *path, const char *core, enum save_backup_reason reason,
      bool *unpruned);

/* save_backups_move_to() up to the copy: renames @path into @dir, or
 * when that fails returns COPY_OWED with the copy's path in @s and
 * nothing written, its name held by *@claim (let go here with NULL)
 * until save_backups_unclaim(), once the copy's temporary is there.
 * With @due, the copies retention would delete after a rename go into
 * *@due (a new list when NULL) for the caller to delete; only those it
 * can't take are deleted here. */
enum save_backup_result save_backups_move_begin(const char *dir,
      const char *path, const char *core, enum save_backup_reason reason,
      char *s, size_t len, struct string_list **due, bool *unpruned,
      int *claim);

/* Copies @path to @to a piece at a time, synced and renamed into place
 * as an atomic synced write is. Its temporary is opened first and goes
 * on any later failure; one made beforehand to hold @to's name that
 * can't be opened stays for the next sync's sweep. Reads no roots:
 * safe off the main thread. */
bool save_backups_copy_synced(const char *path, const char *to);

/* As save_backups_copy_synced(), but @publish must approve the rename
 * after the temporary is synced and closed. A refusal discards it. */
bool save_backups_copy_synced_if(const char *path, const char *to,
      bool (*publish)(void *), void *userdata);

/* Held name @n (1 to SAVE_BACKUPS_HELD_MAX) of @path, in its own
 * folder: "<path>.not-loaded.prev", then "<path>.not-loaded.<n>.prev".
 * A not-loaded automatic state that cannot move into its backups waits
 * there, on its own volume, until its copy is made. Returns its
 * length, 0 when it does not fit. */
size_t save_backups_held_name(char *s, size_t len, const char *path,
      unsigned n);

/* Whether a ".state.auto" @path has a held name in use. */
bool save_backups_held(const char *path);

/* The name save_backups_copy_to() would give a copy of @path into @s.
 * Writes no file. No other writer of this process takes the name until
 * *@claim goes to save_backups_unclaim(), once its file or temporary
 * exists. */
enum save_backup_result save_backups_name_copy(char *s, size_t len,
      const char *dir, const char *path, const char *core,
      enum save_backup_reason reason, int *claim);

void save_backups_unclaim(int claim);

/* Deletes the temporary files of @path's copies in its backups folder
 * last changed before @before (seconds, as path_get_mtime()), but none
 * that may be an image's only copy, nor any under a cut name. */
void save_backups_sweep_temps(const char *path, int64_t before);

/* Deletes the temporary files of @path's @reason copies in @dir: copies
 * that never finished. Returns the copies themselves, newest first,
 * in a new list; NULL on failure. */
struct string_list *save_backups_delete_temps(const char *dir,
      const char *path, const char *core, enum save_backup_reason reason);

/* Retention for a copy of @path at @made, put there by its own copy:
 * as save_backups_copy_to() runs it, @made counted and kept. @due as in
 * save_backups_move_begin(). False when a copy due to go stays or @dir
 * can't be listed. */
bool save_backups_retain_made(const char *dir, const char *path,
      const char *core, enum save_backup_reason reason, const char *made,
      struct string_list **due);

/* Deletes @path once its copy at @to is made. A delete that fails
 * deletes the copy and returns false, unless the original went all the
 * same (a network drive's lost reply). */
bool save_backups_move_finish(const char *path, const char *to);

/* save_backups_copy_to() into save_backups_dir() of @path, or when no
 * name fits there, into @path's own folder where save_backups_recover()
 * writes. With @seq: in, a copy retention keeps (0: none); out, the
 * copy that holds the data (0: none), with 0 in never a copy with no
 * number. A copy is held by its number; at the last number, which
 * copies share, by a value above every number made from its time. */
enum save_backup_result save_backups_copy_image(const char *path,
      enum save_backup_reason reason, const void *data, size_t len,
      bool sync, unsigned *seq);

/* Where a copy or recovery file is: the copy folder, or the recovery
 * folder under <config> or <app data> */
enum save_backups_place
{
   SAVE_BACKUPS_PLACE_COPIES = 0,
   SAVE_BACKUPS_PLACE_CONFIG,
   SAVE_BACKUPS_PLACE_APP_DATA
};

/* save_backups_copy_image(); the copy's place in @place, unless NULL */
enum save_backup_result save_backups_copy_image_at(const char *path,
      enum save_backup_reason reason, const void *data, size_t len,
      bool sync, unsigned *seq, enum save_backups_place *place);

/* save_backups_copy_image() of @path's file; the copy's place in
 * @place, unless NULL */
enum save_backup_result save_backups_copy_file_at(const char *path,
      enum save_backup_reason reason, bool sync, unsigned *seq,
      enum save_backups_place *place);

/* The place of @file, a copy or recovery file */
enum save_backups_place save_backups_place_of(const char *file);

/* The folder at @place for @path's files: with @own, its own folder
 * there, where copies go; else where recovery files go. Builds the
 * name only. Returns its length, 0 when there is none. */
size_t save_backups_place_dir(char *s, size_t len, const char *path,
      enum save_backups_place place, bool own);

/* @path's own folder where save_backups_recover() writes, under
 * <config>, or with @app_data under <app data>, into @s ("" and false
 * when that root is not set). Builds the name only. */
bool save_backups_recovery_folder(char *s, size_t len, const char *path,
      bool app_data);

/* When no name of a copy of @path for @reason, named with @core,
 * fits in the folder @dir: the first of @config_rec and @app_rec
 * (save_backups_recovery_folder(); "" skipped) that can be made and
 * one fits in, into @dir. False, @dir as it was, otherwise. Lists the
 * folders; reads no roots when @core is set. */
bool save_backups_recovery_pick(char *dir, size_t len,
      const char *config_rec, const char *app_rec, const char *path,
      const char *core, enum save_backup_reason reason);

/* save_backups_recovery_pick() from save_backups_dir() of @path, into
 * @s. */
bool save_backups_recovery_dir(char *s, size_t len, const char *path,
      const char *core, enum save_backup_reason reason);

/* Writes @data, meant for @path, as a new "unsaved" file: in the copy
 * folder, else <config>/recovery, else <app data>/recovery. When the
 * newest one, wherever it is, holds @data, that file serves instead.
 * Puts the path in @s and returns its length; 0 when none could be. */
size_t save_backups_recover(char *s, size_t len, const char *path,
      const void *data, size_t data_len, bool sync);

/* As save_backups_recover(), never in the copy folder: for a save whose
 * folder is missing. */
size_t save_backups_recover_away(char *s, size_t len, const char *path,
      const void *data, size_t data_len, bool sync);

/* As save_backups_recover_away(), always in a file of its own */
size_t save_backups_recover_new(char *s, size_t len, const char *path,
      const void *data, size_t data_len, bool sync);

/* Whether the caller may take the recovery file @file */
typedef bool (*save_backups_mine_t)(const char *file, void *data);

/* Recovery file @file was made (@made) or pruned */
typedef void (*save_backups_told_t)(const char *file, bool made,
      void *data);

/* As save_backups_recover_away(), where only a file @mine takes (any
 * without) serves; *@existing: the file already held @data, so is not
 * the caller's to replace. A file made in a recovery folder prunes
 * there the files @prune takes (none without), as the setting says;
 * @told, if any, hears of that file and of each pruned. */
size_t save_backups_recover_found(char *s, size_t len, const char *path,
      const void *data, size_t data_len, bool sync, bool *existing,
      save_backups_mine_t mine, void *mine_data, save_backups_mine_t prune,
      save_backups_told_t told, void *prune_data);

/* As save_backups_recover(), or without @beside
 * save_backups_recover_away(), where only a file @mine takes serves;
 * @prune and @told as save_backups_recover_found()'s */
size_t save_backups_recover_mine(char *s, size_t len, const char *path,
      const void *data, size_t data_len, bool sync, bool beside,
      save_backups_mine_t mine, void *mine_data, save_backups_mine_t prune,
      save_backups_told_t told, void *prune_data);

/* The newest "unsaved" file of @path changed after @mtime (INT64_MIN:
 * any) that @mine takes (NULL: any), from where save_backups_recover()
 * writes; its length, or 0. */
size_t save_backups_find_mine(char *s, size_t len, const char *path,
      int64_t mtime, save_backups_mine_t mine, void *mine_data);

/* A file save_backups_list_at() found */
struct save_backups_entry
{
   char *path;                   /* absolute */
   int64_t size;
   int64_t mtime;
   struct save_backup_name name;
};

struct save_backups_entries
{
   struct save_backups_entry *list;
   size_t num;
   size_t cap;
};

void save_backups_entries_free(struct save_backups_entries *e);

#define SAVE_BACKUPS_PLACES 5

/* The folders save_backups_list_at() lists for a save, read from the
 * roots, so a task lists them without reading the roots, which change
 * at a load */
struct save_backups_places
{
   char *dirs[SAVE_BACKUPS_PLACES]; /* NULL where none */
   char *core;
};

/* Main thread. False when out of memory; save_backups_places_free()
 * after, whatever it returns. */
bool save_backups_places_of(const char *path, struct save_backups_places *p);
void save_backups_places_free(struct save_backups_places *p);
/* save_backups_copy_image_at() into @p's folders, named with @p's core;
 * reads no roots */
enum save_backup_result save_backups_copy_image_places(const char *path,
      const struct save_backups_places *p, enum save_backup_reason reason,
      const void *data, size_t len, bool sync);
/* As save_backups_recover(), always into a file of its own in @p's
 * folders, pruning none; reads no roots */
size_t save_backups_recover_places(char *s, size_t len, const char *path,
      const struct save_backups_places *p, const void *data,
      size_t data_len, bool sync);
/* Appends to @copies every copy of save @path in save_backups_dir() and
 * in the no-room folders (<config|app data>/recovery/<crc32>/), and to
 * @unsaved every unsaved recovery file of @path's game and extension
 * beside it and in the recovery folders, all as @p has them; one listing
 * per folder, no roots read. False when out of memory. */
bool save_backups_list_at(const char *path,
      const struct save_backups_places *p,
      struct save_backups_entries *copies,
      struct save_backups_entries *unsaved);
/* As save_backups_list_at(), in @p's folder @i alone (one listing), not
 * sorted, each entry's size -1 and mtime 0 until
 * save_backups_entry_stat() */
bool save_backups_list_place(const char *path,
      const struct save_backups_places *p, unsigned i,
      struct save_backups_entries *copies,
      struct save_backups_entries *unsaved);
/* Reads @e's size and mtime */
void save_backups_entry_stat(struct save_backups_entry *e);

/* A copy or recovery file was made or removed. Any thread. */
void save_backups_changed(void);
/* How often save_backups_changed() ran. Any thread. */
int save_backups_changes(void);

/* Recovery file @s, as save_backups_recover() leaves one. @sync: it
 * may not have been synced when written, so it is now, and false if
 * that fails. @beside: it is made newer than the save. */
bool save_backups_recovery_settle(const char *s, bool sync, bool beside);

/* Whether the newest recovery file of @path that @mine takes (any
 * without), its path in @s, holds @data; then
 * save_backups_recovery_settle() of it. */
bool save_backups_recovered(char *s, size_t len, const char *path,
      const void *data, size_t data_len, bool sync, bool beside,
      save_backups_mine_t mine, void *mine_data);

/* Whether recovery files of @a and @b can go by one name: in a folder
 * both are looked for in, a cut leaves the same game and extension */
bool save_backups_recovery_alike(const char *a, const char *b);

struct save_record_declined
{
   char *path;
   int64_t size;
   int64_t mtime;
};

/* What last wrote a save. Strings may be NULL; sizes -1 when absent. */
struct save_record
{
   char *save;
   char *content_path;
   char *core_name;
   char *core_version;
   char *system;
   char *type_id;          /* a frontend-owned item's held type */
   char *type_format;
   char *type_cut_format;
   struct save_record_declined *declined;
   size_t num_declined;
   int64_t content_size;
   int64_t type_size;
   int64_t type_cut_size;
   unsigned type_storage;
   uint32_t crc;
   bool has_crc;
   bool other_device;      /* as read: written by another device */
   char first_written[20]; /* "YYYY-MM-DDTHH:MM:SS", "" when none */
   char last_written[20];
};

/* @path's record file under the current roots; 0 when it does not fit */
size_t save_backups_record_path(char *s, size_t len, const char *path);
/* The same under @root, for a file under no current root; 0 when
 * @path is not under @root or the name does not fit */
size_t save_backups_record_path_in(char *s, size_t len, const char *root,
      const char *path);
/* False, @r zeroed, when @file is missing or not read whole */
bool save_backups_record_read(const char *file, struct save_record *r);
/* Writes @r with last_written @now (NULL: local time now), and
 * first_written @now too when @r has none; folder made; atomic, synced
 * with @sync */
bool save_backups_record_write(const char *file, const struct save_record *r,
      const char *now, bool sync);
bool save_backups_record_copy(struct save_record *to,
      const struct save_record *from);
void save_backups_record_free(struct save_record *r);

#define SAVE_BACKUPS_FOLDERS_FILE "save_folders.json"

/* <config>/save_folders.json: adds the save and state roots as an
 * entry when they differ from the last one, else updates its last_seen
 * once a day; with @configured, also a note that @used stood in for
 * it, for the state root with @states; drops the notes
 * save_backups_drop_notes() named; and this device's tag when it holds
 * none, else takes the tag from it. Rewritten only when something
 * changed. */
bool save_backups_note_folders(const char *configured, const char *used,
      bool states, bool sync);

struct save_folders_note
{
   char *configured; /* as configured: may be relative or start with ~ */
   char *used;
   bool states;      /* "root": "states"; false without the key */
};

/* Main thread: the fallback notes the last save_backups_note_folders()
 * read, each once; valid until its next call */
const struct save_folders_note *save_backups_fallback_notes(size_t *num);
/* Main thread: the next save_backups_note_folders() drops the notes
 * whose used folder is @gone, as listed */
void save_backups_drop_notes(const char *gone);
/* Main thread: the saves (or @states) folder of each entry but the
 * current one, as this load's save_backups_note_folders() read them;
 * NULL when none */
struct string_list *save_backups_old_roots(bool states);

RETRO_END_DECLS

#endif
