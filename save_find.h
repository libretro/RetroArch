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

#ifndef __RARCH_SAVE_FIND_H
#define __RARCH_SAVE_FIND_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

struct content_lend;
struct playlist_entry;
struct string_list;

enum save_found_flags
{
   SAVE_FOUND_LIKELY   = (1 << 0), /* the core's size; its record, if any, names this system */
   SAVE_FOUND_STATE    = (1 << 1), /* a state: listed, never adopted */
   SAVE_FOUND_LISTED   = (1 << 2), /* rows 7-8 and other discs' names: offered only */
   SAVE_FOUND_FALLBACK = (1 << 3), /* row 9: made under a temporary save folder */
   SAVE_FOUND_COPIED   = (1 << 4), /* the auto-copy's source */
   SAVE_FOUND_STAND_IN = (1 << 5), /* elsewhere under a temporary save folder:
                                    * offered only; its file is not copied */
   SAVE_FOUND_SEARCHED = (1 << 6)  /* in a folder the user picked:
                                    * offered only */
};

/* The places looked in, by row:
 * 1: under the save root, the folders of this system's other cores and
 *    of the cores history ran this content with
 * 2: the save root's sorting layouts, an older version's too, and
 *    those of a relative save folder under the working directory
 * 3: the content's folder
 * 4: this install's default save folders
 * 5: earlier save roots (save_backups_old_roots())
 * 6: where other installs keep saves (save_find_common_roots())
 * 7: the backups folders, an old cloud sync's too
 * 8: what netplay left in a row 1-3 folder; a subsystem's memories
 *    under the running core's folder
 * 9: folders that stood in for the configured save folder */
struct save_found
{
   char *path;      /* the candidate, absolute */
   char *expected;  /* the session file it stands for */
   char *core;      /* its record's core name, else that of the core
                     * folder it is in; may be NULL */
   int64_t size;
   int64_t mtime;   /* what declined stores */
   unsigned row;    /* 1-9, above */
   unsigned flags;  /* enum save_found_flags */
   char time[20];   /* its mtime, "YYYY-MM-DD HH:MM:SS" local */
};

/* What discovery found for a content load. Main thread only; valid
 * until save_find_clear(), at each content load and unload. */
struct save_found_list
{
   struct save_found *found;
   size_t num;
   unsigned gen;    /* the content load it belongs to */
};

/* NULL when nothing was found */
const struct save_found_list *save_find_found(void);
/* Session files discovery found missing at this load */
size_t save_find_missing(void);
/* Drops the lists and cancels a discovery or listing under way */
void save_find_clear(void);

enum save_listed_kind
{
   SAVE_LISTED_BACKUP = 0, /* a copy */
   SAVE_LISTED_UNSAVED     /* a recovery file */
};

struct save_listed
{
   char *path;      /* absolute */
   char *expected;  /* the session file it is a copy of */
   char *core;      /* from its name; may be NULL */
   int64_t size;
   int64_t mtime;
   char time[20];   /* its name's, "YYYY-MM-DD HH:MM:SS" */
   int reason;      /* enum save_backup_reason */
   unsigned kind;   /* enum save_listed_kind */
};

/* This content's copies and recovery files: written by the listing
 * task on its own heap, moved here by its callback. Main thread only;
 * valid until the next listing's callback or save_find_clear(). */
struct save_listed_list
{
   struct save_listed *rows; /* backups newest first, then unsaved newest first */
   size_t num;
   size_t num_backups;
   unsigned gen;    /* the content load it belongs to */
};

/* Built on the main thread; every string owned by the input */
struct save_list_input
{
   unsigned gen;
   int changes;     /* save_backups_changes() read before the push */
   char **files;    /* the session's save files, absolute */
   size_t num_files;
};

/* NULL when nothing is listed */
const struct save_listed_list *save_find_listed(void);
/* Rows Save Backups shows: discovery's offered rows (not SAVE_FOUND_COPIED)
 * plus the listing's. Main thread; no I/O. */
size_t save_find_count(void);
/* Takes @in, also when it fails */
bool task_push_save_list(struct save_list_input *in);
/* Main thread: a listing was pushed for this load, none is in flight,
 * and save_backups_changes() moved since the last push. True once a
 * move. */
bool save_find_listing_stale(void);

/* Use This Save (main thread). The row of @path: its expected file
 * into @expected and its save_found flags (0 for a listed row) into
 * *@flags; false when no current row has that path */
bool save_find_row_of(const char *path, char *expected, size_t len,
      unsigned *flags);
/* The file a Use This Save takes: the row's first OK */
void save_find_use_select(const char *path);
/* CMD_EVENT_SAVE_USE. False, with one notice, when refused */
bool save_find_use(void);
/* Use This Save could relaunch the content: there is some, and it is
 * no subsystem's and no session's, which a relaunch does not start */
bool save_find_use_relaunches(void);
/* Once a frame: the job, once the flush before it is written; refused
 * when that did not land */
void save_find_use_check(void);
/* The close, before its saves: a Use This Save whose job is not pushed
 * is dropped, and the close saves what the game holds */
void save_find_use_close(void);
/* A Use This Save job is pushed and its callback has not run */
bool save_find_use_running(void);
/* The content load being started is the relaunch a Use This Save pushed */
bool save_find_use_relaunching(void);
/* Each content load's (event_init_content()): it is that relaunch;
 * once, whatever it returns */
bool save_find_use_reload(void);
/* Start Fresh (main thread): the found rows offered (not
 * SAVE_FOUND_COPIED) declined in their expected files' records and
 * dropped; false when none was stored */
bool save_find_start_fresh(void);

struct save_find_file
{
   char *path;          /* expected, absolute */
   char *record;        /* its record file, NULL when none fits */
   char *suffix;        /* its name after N, the content's save name, and
                         * the player's tag: ".srm", ".pak1.mpk" */
   char **legacy;       /* an item's earlier names */
   size_t num_legacy;
   int64_t mem_size;    /* the core's size for it, -1 unknown */
   uint32_t fresh_crc;  /* CRC32 of the core's memory at the push */
   bool fresh;
   bool rtc;            /* RETRO_MEMORY_RTC */
   bool no_memory;      /* save RAM the core reports none of: listed only */
   bool subsystem;      /* a subsystem rom's memory: also looked for in
                         * subsystem_dir, as row 8 */
   bool other_rom;      /* named after another rom than N's: there only */
};

struct save_find_dir
{
   char *dir;           /* absolute */
   char *root;          /* the root its records are under */
   unsigned row;        /* as save_found's */
   bool all_names;      /* every name variant and the case stat */
   bool states;         /* N.state, N.state.auto only */
   bool stand_in;       /* rows 1-8, saves under a fallback: offered only */
   bool of_core;        /* row 2, the running core's folder: not the plain
                         * one nor one by content */
};

struct save_find_name
{
   char *stem;          /* without the player tag */
   bool base;           /* the archive form: tried in every dir */
   bool offer_only;     /* other discs, the .m3u name */
};

/* Built on the main thread; every string is its own. */
struct save_find_input
{
   unsigned gen;
   struct save_find_file *files; size_t num_files;
   struct save_find_dir  *dirs;  size_t num_dirs;
   struct save_find_name *names; size_t num_names; /* names[0]: N */
   char *player_tag;    /* " (P2)", or "" */
   char *m3u;           /* an .m3u content: the task adds its first disc */
   char **info;         /* uninstalled cores' info files: the task adds
                         * <save_root>/<corename> to row 1 */
   size_t num_info;
   char *save_root;     /* row 1's root */
   char *state_root;    /* and the states', else NULL */
   char *subsystem_dir; /* a subsystem session: the running core's folder
                         * under the save root */
   /* Folders the task lists, once each, for copies of the files */
   char **listings;
   unsigned *listing_rows;
   size_t num_listings;
   /* No history loaded: its file, which the task reads for this
    * content's cores, each by its info file */
   char *history;
   size_t history_size;
   char *content;       /* this content's path, as history spells it */
   char *core;          /* the running core's path */
   char *info_dir;
   struct string_list *skip; /* this install's save folders, as spelled */
   char *system;        /* this core's systemname, may be NULL */
   struct content_lend *lend; /* this content's bytes, or NULL */
   uint32_t crc;        /* the session's content CRC, when has_crc */
   uint32_t got_crc;    /* the task's CRC of lend, when hashed */
   bool has_crc;
   bool hashed;
   /* event_save_find_files(): the paths alone, no image read */
   bool paths_only;
   bool offer_only;     /* the session does not write SRAM */
   /* A folder the user picked: for the files missing at this load,
    * rows appended and offered only; no hold, copy, notice or CRC */
   bool extra;
   /* The folders that stood in for the configured save folder, as
    * save_backups_fallback_notes() lists them; each one's row 9 dir has
    * the current layout */
   char **fallbacks;
   size_t num_fallbacks;
   char *fallback_name; /* the configured save folder, for the notice */
   /* The task's: the fallbacks that are gone, whose notes go */
   char **gone;
   size_t num_gone;
};

enum save_find_os
{
   SAVE_FIND_OS_LINUX = 0,
   SAVE_FIND_OS_WINDOWS,
   SAVE_FIND_OS_MACOS,
   SAVE_FIND_OS_ANDROID,
   SAVE_FIND_OS_OTHER
};

/* Where a platform's installs keep their roots */
struct save_find_platform
{
   enum save_find_os os;
   const char *home;            /* ~, as fill_pathname_expand_special */
   const char *appdata;         /* %APPDATA% */
   const char *android_storage; /* "/storage/emulated/0" */
   const char *android_data;    /* "/data/user/0" */
   const char *android[3];      /* this install's default roots (row 4) */
   const char *packages[3];     /* this build's first */
};

/* For the tests, main thread: the platform the next push uses, kept
 * until the next call; NULL: the running one's */
void save_find_set_platform(const struct save_find_platform *p);
/* What save_find_set_platform() set, else NULL */
const struct save_find_platform *save_find_get_platform(void);
/* The roots of @p's installs, each joined with "saves" (or "states"
 * with @states), appended to @out once; none in @skip, this install's
 * save folders as spelled (the task compares them resolved) */
void save_find_common_roots(const struct save_find_platform *p, bool states,
      const struct string_list *skip, struct string_list *out);

/* Splits a trailing " (P<n>)" off @stem: @rest gets the stem without
 * it; returns n, 0 when there is none ("Game (P2) x" has none) */
unsigned save_find_player_tag(const char *stem, char *rest, size_t len);
/* Finds a " (Disc N)" or " (Disk N)" tag, with an optional " of M":
 * its start and end in @stem, N and M (0 when absent) */
bool save_find_disc_tag(const char *stem, size_t *at, size_t *end,
      unsigned *disc, unsigned *of);
/* Adds @stem to @in's names, once; false when it could not */
bool save_find_name_add(struct save_find_input *in, const char *stem,
      bool base, bool offer_only);
/* @d: @dir under @root as row @row, for saves or @states (name variants
 * and the case stat in rows 1-3 of saves only; saves under one of @in's
 * fallbacks offered only); false when @in lists @dir already for the
 * same, or it could not */
bool save_find_dir_init(const struct save_find_input *in,
      struct save_find_dir *d, const char *dir, const char *root,
      unsigned row, bool states);
/* @e: @content, as spelled, run by a core other than @core */
bool save_find_history_entry(const struct playlist_entry *e,
      const char *content, const char *core);
/* @core_path's info file under @info_dir to @in's, once */
void save_find_info_add(struct save_find_input *in, const char *info_dir,
      const char *core_path);
/* @dir to @in's listings as row @row, once */
void save_find_listing_add(struct save_find_input *in, const char *dir,
      unsigned row);

/* Main thread: takes @in; unless @in->extra, holds
 * SAVE_LOAD_HOLD_DISCOVERY until its callback. False: @in freed,
 * nothing held. */
bool task_push_save_find(struct save_find_input *in);
/* Returns a lend it still holds */
void save_find_input_free(struct save_find_input *in);

RETRO_END_DECLS

#endif
