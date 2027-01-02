/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2014-2017 - Jean-André Santoni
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

#include <array/array_storage.h>
#include <math.h>
#include <compat/strcasestr.h>
#include <compat/strl.h>
#include <retro_miscellaneous.h>
#include <retro_dirent.h>
#include <string/stdstring.h>
#include <ctype.h>
#include <lists/dir_list.h>
#include <memory/mem_stats.h>
#include <file/file_path.h>
#include <formats/xdvdfs.h>
#include <formats/logiqx_dat.h>
#include <formats/rm3u.h>
#include <formats/rm3u_stream.h>
#include <encodings/crc32.h>
#include <lrc_hash.h>
#include <streams/interface_stream.h>
#include <streams/file_stream.h>
#if !defined(_WIN32) && !defined(ORBIS) \
      && (defined(__unix__) || defined(__APPLE__))
#include <unistd.h>
#endif
#ifdef HAVE_THREADS
#include <retro_atomic.h>
#include <features/features_cpu.h>
#endif
#include "tasks_internal.h"

#include "../core_info.h"
#include "../database_info.h"
#include "../manual_content_scan.h"

#include "../file_path_special.h"
#include "../msg_hash.h"
#include "../playlist.h"
#include "../configuration.h"
#include "../ui/ui_companion_driver.h"
#ifdef HAVE_MENU
#include "../menu/menu_driver.h"
#endif
#include "../runloop.h"
#include "../retroarch.h"
#include "../verbosity.h"
#include "task_database_cue.h"
#ifdef HAVE_SMBCLIENT
#include "../libretro-common/vfs/vfs_implementation_smb.h"
#endif

enum scan_result_path_mode
{
   SCAN_RESULT_PATH_OWNED = 0,
   SCAN_RESULT_PATH_COPIED,
   SCAN_RESULT_PATH_BORROWED
};

/* Scan result structure for accumulating identification results */
typedef struct scan_result
{
   char *entry_path;       /* Full path to the ROM file */
   /* entry_label[-1] records enum scan_result_path_mode. */
   char *entry_label;      /* Display label (usually game name) */
   char *db_crc;           /* CRC or serial identifier */
   char *db_name;          /* Shared database/playlist name, owned by the scan. */
} scan_result_t;

/* Reference counts let M3U compaction release blocks whose results
 * have all been removed, while retained string addresses stay stable. */
typedef struct scan_result_strings
{
   struct scan_result_strings *next;
   struct scan_result_strings *prev;
   size_t capacity;
   size_t available;
   size_t live;
} scan_result_strings_t;

/* Database names are shared for the scan's lifetime. */
typedef struct scan_result_database_strings
{
   struct scan_result_database_strings *next;
   size_t capacity;
   size_t available;
} scan_result_database_strings_t;

/* Result accumulation infrastructure */
typedef struct scan_results
{
   scan_result_t *results; /* Dynamic array of results */
   size_t count;           /* Number of results */
   size_t capacity;        /* Allocated capacity */
   scan_result_strings_t *strings;
   scan_result_database_strings_t *database_strings;
   char *databases[32];
} scan_results_t;

/* Helper functions for result accumulation */
static bool scan_results_init(scan_results_t *sr, size_t initial_capacity)
{
   sr->results = (scan_result_t*)malloc(initial_capacity * sizeof(scan_result_t));
   if (!sr->results)
      return false;
   sr->strings  = NULL;
   sr->database_strings = NULL;
   memset(sr->databases, 0, sizeof(sr->databases));
   sr->count    = 0;
   sr->capacity = initial_capacity;
   return true;
}

static bool scan_results_ensure_capacity(scan_results_t *sr)
{
   if (sr->count >= sr->capacity)
   {
      size_t new_capacity = sr->capacity * 2;
      scan_result_t *new_results = (scan_result_t*)realloc(
         sr->results, new_capacity * sizeof(scan_result_t));
      if (!new_results)
         return false;
      sr->results  = new_results;
      sr->capacity = new_capacity;
   }
   return true;
}

static char *scan_results_database_name(scan_results_t *sr, const char *name)
{
   size_t bucket = djb2_calculate(name) % ARRAY_SIZE(sr->databases);
   char *entry = sr->databases[bucket];
   const char *next_link;
   scan_result_database_strings_t *block = sr->database_strings;
   size_t bytes;
   size_t record_size;

   /* Links are copied so packed names need no pointer alignment. */
   while (entry)
   {
      if (!strcmp(entry + sizeof(entry), name))
         return entry + sizeof(entry);
      next_link = entry;
      memcpy(&entry, next_link, sizeof(entry));
   }
   bytes = strlen(name) + 1;
   if (bytes > (size_t)-1 - sizeof(entry))
      return NULL;
   record_size = bytes + sizeof(entry);
   if (!block || block->available < record_size)
   {
      size_t capacity = block ? block->capacity : 256;
      scan_result_database_strings_t *next;
      if (capacity < 4096)
         capacity *= 2;
      if (capacity > 4096)
         capacity = 4096;
      if (capacity < record_size)
         capacity = record_size;
      if (capacity > (size_t)-1 - sizeof(*next))
         return NULL;
      next = (scan_result_database_strings_t*)malloc(sizeof(*next) + capacity);
      if (!next && capacity > record_size)
      {
         capacity = record_size;
         next = (scan_result_database_strings_t*)malloc(sizeof(*next) + capacity);
      }
      if (!next)
         return NULL;
      next->next = block;
      next->capacity = next->available = capacity;
      sr->database_strings = block = next;
   }
   entry = (char*)(block + 1) + block->capacity - block->available;
   block->available -= record_size;
   memcpy(entry, &sr->databases[bucket], sizeof(sr->databases[bucket]));
   memcpy(entry + sizeof(entry), name, bytes);
   sr->databases[bucket] = entry;
   return entry + sizeof(entry);
}

/* Each record carries its block pointer before the ownership byte.
 * memcpy permits records of arbitrary byte length without padding. */
static char *scan_results_alloc_metadata(scan_results_t *sr, size_t bytes)
{
   scan_result_strings_t *block = sr->strings;
   char *record;
   size_t record_size;

   if (bytes > (size_t)-1 - sizeof(block))
      return NULL;
   record_size = bytes + sizeof(block);
   if (!block || block->available < record_size)
   {
      size_t capacity = block ? block->capacity : 256;
      scan_result_strings_t *next;
      if (capacity < 4096)
         capacity *= 2;
      if (capacity > 4096)
         capacity = 4096;
      if (capacity < record_size)
         capacity = record_size;
      if (capacity > (size_t)-1 - sizeof(*next))
         return NULL;
      next = (scan_result_strings_t*)malloc(sizeof(*next) + capacity);
      if (!next && capacity > record_size)
      {
         capacity = record_size;
         next = (scan_result_strings_t*)malloc(sizeof(*next) + capacity);
      }
      if (!next)
         return NULL;
      next->next = block;
      next->prev = NULL;
      next->capacity = next->available = capacity;
      next->live = 0;
      if (block)
         block->prev = next;
      sr->strings = block = next;
   }
   record = (char*)(block + 1) + block->capacity - block->available;
   memcpy(record, &block, sizeof(block));
   block->available -= record_size;
   block->live++;
   return record + sizeof(block);
}

static void scan_results_release_metadata(scan_results_t *sr,
      scan_result_t *result)
{
   scan_result_strings_t *block;
   memcpy(&block, result->entry_label - 1 - sizeof(block), sizeof(block));
   if (--block->live)
      return;
   if (block->prev)
      block->prev->next = block->next;
   else
      sr->strings = block->next;
   if (block->next)
      block->next->prev = block->prev;
   free(block);
}
/* Paths can be copied into metadata, transferred (including on failure),
 * or borrowed until the content list is released after scan results. */
static bool scan_results_add_internal(scan_results_t *sr,
   char *entry_path, enum scan_result_path_mode path_mode, const char *entry_label,
   const char *db_crc, const char *db_name)
{
   scan_result_t *result;
   size_t label_len = strlen(entry_label) + 1;
   size_t crc_len   = strlen(db_crc) + 1;
   char *shared_name;
   size_t path_len = path_mode == SCAN_RESULT_PATH_COPIED && entry_path ? strlen(entry_path) + 1 : 0;
   char *metadata;

   if (   !entry_path
       || label_len > (size_t)-1 - crc_len
       || label_len + crc_len >= (size_t)-1 - path_len
       || !scan_results_ensure_capacity(sr)
       || !(shared_name = scan_results_database_name(sr, db_name))
       || !(metadata = scan_results_alloc_metadata(sr, 1 + label_len + crc_len + path_len)))
   {
      if (path_mode == SCAN_RESULT_PATH_OWNED)
         free(entry_path);
      return false;
   }

   result              = &sr->results[sr->count];
   metadata[0] = (char)path_mode;
   result->entry_path  = path_mode == SCAN_RESULT_PATH_COPIED ? metadata + 1 + label_len + crc_len : entry_path;
   if (path_mode == SCAN_RESULT_PATH_COPIED)
      memcpy(result->entry_path, entry_path, path_len);
   result->entry_label = metadata + 1;
   result->db_crc      = result->entry_label + label_len;
   result->db_name     = shared_name;
   memcpy(result->entry_label, entry_label, label_len);
   memcpy(result->db_crc, db_crc, crc_len);

#ifdef DEBUG
   RARCH_DBG("[Scanner] Adding scan result %d: %s %s\n",sr->count, entry_path, db_name);
#endif
   sr->count++;
   return true;
}

static void scan_result_drop_path(scan_result_t *result)
{
   if (result->entry_label[-1] == SCAN_RESULT_PATH_OWNED)
      free(result->entry_path);
   result->entry_path = NULL;
}

/* The caller keeps path bytes alive until scan_results_free(). */
static bool scan_results_add_borrowed(scan_results_t *sr,
   const char *entry_path, const char *entry_label,
   const char *db_crc, const char *db_name)
{
   return scan_results_add_internal(sr, (char*)entry_path, SCAN_RESULT_PATH_BORROWED, entry_label,
         db_crc, db_name);
}

static scan_result_t *scan_results_find(scan_results_t *sr,
      const char *entry_path)
{
   size_t i;
   for (i = 0; i < sr->count; i++)
      if (string_is_equal(sr->results[i].entry_path, entry_path))
         return &sr->results[i];
   return NULL;
}

static void scan_results_free(scan_results_t *sr)
{
   size_t i;
   for (i = 0; i < sr->count; i++)
   {
      scan_result_drop_path(&sr->results[i]);
      scan_results_release_metadata(sr, &sr->results[i]);
   }
   while (sr->database_strings)
   {
      scan_result_database_strings_t *block = sr->database_strings;
      sr->database_strings = block->next;
      free(block);
   }
   memset(sr->databases, 0, sizeof(sr->databases));
   if (sr->results)
      free(sr->results);
   sr->results = NULL;
   sr->count = 0;
   sr->capacity = 0;
}

enum db_state_flags_enum
{
   DB_STATE_FLAG_HAS_SERIAL               = (1 << 0),
   DB_STATE_FLAG_HAS_CRC                  = (1 << 1),
   DB_STATE_FLAG_HAS_SIZE                 = (1 << 2),
   DB_STATE_FLAG_MATCHED                  = (1 << 3),
   /* Set once the size range for a database has been queried,
    * whatever the answer was.  A separate flag, because
    * "min_sizes[i] == 0" cannot carry it: zero is what an unqueried
    * slot holds AND what a database whose smallest record is
    * zero-sized legitimately produces, and keying the probe off it
    * re-queries such a database for every content file, at two full
    * walks a time. */
   DB_STATE_FLAG_SIZE_CHECKED             = (1 << 4),
   /* A core claiming this database matches archive members. */
   DB_STATE_FLAG_ARCHIVE_MEMBER           = (1 << 5),
   /* Its crc index build was refused.  The budget only shrinks, so a
    * retry would walk the database again to the same answer. */
   DB_STATE_FLAG_NO_CRC_INDEX             = (1 << 6),
   /* Its set fingerprint index has been asked for. */
   DB_STATE_FLAG_SETFP_CHECKED            = (1 << 7)
};

#ifdef HAVE_LIBRETRODB
/* Ceiling on the crc and serial indexes a single scan may hold.
 *
 * Taken as a share of what is actually free rather than from a
 * platform list: mem_stats_free() has implementations for the 3DS and
 * the GameCube/Wii among others, which are the platforms where this
 * matters, and task_audio_mixer_threshold() already sizes a
 * task-lifetime allocation the same way.
 *
 * An eighth is deliberately more conservative than the quarter the
 * mixer uses, because these indexes are held for the whole scan
 * rather than consulted once.  The cap keeps a large-memory host from
 * hoarding: the biggest database shipped today indexes to 237 KB
 * across roughly 30000 records, so 32 MB covers far more databases
 * than exist.  Below the
 * floor there is no point starting, and the query path is only
 * slower, never wrong. */
#define DB_STATE_INDEX_BUDGET_SHARE  8
#define DB_STATE_INDEX_BUDGET_CAP    (32 * 1024 * 1024)
#define DB_STATE_INDEX_BUDGET_FLOOR  (256 * 1024)

/* Used when mem_stats_free() has no implementation for the platform
 * and returns 0.  Small enough to be harmless where memory is tight,
 * since the only cost of running out is falling back to querying. */
#ifndef DB_STATE_INDEX_BUDGET_UNKNOWN
#define DB_STATE_INDEX_BUDGET_UNKNOWN (2 * 1024 * 1024)
#endif

static size_t task_database_index_budget(void)
{
   uint64_t free_mem = mem_stats_free();
   uint64_t share;

   if (!free_mem)
      return (size_t)DB_STATE_INDEX_BUDGET_UNKNOWN;

   share = free_mem / DB_STATE_INDEX_BUDGET_SHARE;

   if (share > (uint64_t)DB_STATE_INDEX_BUDGET_CAP)
      share = (uint64_t)DB_STATE_INDEX_BUDGET_CAP;
   if (share < (uint64_t)DB_STATE_INDEX_BUDGET_FLOOR)
      return 0;

   return (size_t)share;
}
#endif

/* Bytes a stepped CRC reads between two looks at the window. */
#ifndef SCAN_CRC_QUANTUM
#define SCAN_CRC_QUANTUM (256 * 1024)
#endif

/* Records an index build walks, and entries it merges, between two
 * looks at the window. */
#ifndef SCAN_INDEX_RECORDS
#define SCAN_INDEX_RECORDS 1024
#endif
#ifndef SCAN_INDEX_ENTRIES
#define SCAN_INDEX_ENTRIES 32768
#endif

/* Archive members whose records an index lookup reads, or held hits
 * written as entries, between two looks at the window. */
#ifndef SCAN_MEMBER_HITS
#define SCAN_MEMBER_HITS 64
#endif

enum scan_member_ext_state
{
   SCAN_EXT_UNCHECKED = 0,
   SCAN_EXT_CHECKED,
   SCAN_EXT_FIRST
};

/* An archive's directory, read once: each member's stored CRC (0:
 * none stored), size and name, in directory order.  Directories are
 * left out.  A first member with no stored CRC (a zstd stream, a
 * BLAKE2 RAR 5 member) is decoded for one, as the member pass looks it
 * up; a .bz2 is decoded to be listed at all.  The scan notes in a
 * member the record its CRC hit. */
typedef struct scan_member
{
   uint64_t size;
   size_t   name;      /* in names */
   size_t   hit_db;    /* the database, when hit */
   char    *hit_name;  /* the record's name, or NULL */
   uint32_t crc;
   uint32_t hit_crc;   /* the record's crc */
   bool     hit;
   uint8_t  ext_state; /* enum scan_member_ext_state */
   bool     in_fp;     /* contributes to the set fingerprint */
   bool     hit_arc;   /* the record's rom_name names this archive */
   uint32_t ext_offset; /* from name, zero when the scan filter rejects it */
} scan_member_t;

/* Unfiltered RAR listings include empty and slash-terminated file
 * names. Store only these exceptions, with the name after the node. */
typedef struct scan_rar_extra
{
   struct scan_rar_extra *next;
   size_t before; /* number of ordinary members preceding this name */
} scan_rar_extra_t;

typedef struct scan_members
{
   scan_rar_extra_t *rar_extras;
   scan_member_t *list;
   char          *names;
   size_t         count;
   uint64_t       first_size;
   uint64_t       file_size;  /* the archive's, 0: unknown */
   uint32_t       first_crc;  /* the first member's */
   uint32_t       set_fp;     /* 0: none */
   char           first_ext[16];
   bool           torrentzip; /* a zip TorrentZip wrote */
   bool           has_crc;         /* at least one member can be looked up */
   bool           missing_crc;     /* a nonempty member needs expansion */
   bool           rar_listing; /* members came from the RAR reader */
   bool           first_ext_used;
   uint32_t       first_ext_or_filtered; /* members checked and either
                                          * filtered out or of first_ext */
   /* Keep a single ROM and its name in the directory allocation. */
   scan_member_t first_member;
   char          first_name[128];
} scan_members_t;

/* Private archive walk storage, owned by the task that uses it. */
typedef struct scan_members_walk scan_members_walk_t;

typedef struct database_state_handle
{
   database_info_list_t *info;
   database_info_list_t indexed_info; /* survives task yields */
   database_info_t indexed_record;
   struct scan_paths *list;
   uint8_t *buf;
   size_t list_index;
   size_t entry_index;
   uint32_t crc;
   uint32_t archive_crc;
   uint64_t size;
   uint64_t archive_size;
   char archive_name[512]; /* TODO/FIXME - check size */
   char serial[4096];      /* TODO/FIXME - check size */
   /* One entry per database in 'list', allocated to list->size:
    * list_index is bounded only by list->size - the number of .rdb
    * files in the database directory - so a fixed
    * [MAX_DATABASE_COUNT] array would need a clamp, and a database
    * directory with more than MAX_DATABASE_COUNT entries wrote past
    * all three arrays, and the shuffle in
    * database_info_list_iterate_found_match() memmove()d past them
    * as well.  The shipped set is already over half that limit and
    * grows every release.  Allocated by
    * task_database_state_alloc_arrays(). */
   int64_t *min_sizes; /* Owns the seven per-database tables. */
   int64_t *max_sizes;
   uint8_t *flags;
   /* One crc index per database, built the first time that database
    * is probed and kept for the rest of the scan.  Without it every
    * (content file, database) pair is a full walk of the database. */
   database_info_crc_index_t **crc_index;
   /* Likewise for the serial lookup disc content uses. */
   database_info_serial_index_t **serial_index;
   /* And for the arcade set fingerprints: NULL when the database
    * carries none. */
   database_info_crc_index_t **setfp_index;
   /* The extensions of the cores claiming each database, resolved
    * from core info when the scan starts, or NULL when no core
    * claims it. The per-file test is then one lookup in that list. */
   char **claim_exts;
   /* Bytes of index the scan may still allocate.  Indexes are held
    * for the whole scan, so without a ceiling a large database set
    * costs tens of megabytes.  See task_database_index_budget(). */
   size_t index_budget;
   /* A CRC hashed a few quanta per step by task_database_crc_step():
    * the open span or NULL, the bytes left (-1: to the end) and the
    * running value.  crc_done says crc (or, for DB_CRC_DEST_ARCHIVE,
    * archive_crc) holds this file's value, which may be 0. */
   intfstream_t *crc_fd;
   int64_t crc_left;
   uint32_t crc_acc;
   uint8_t crc_dest;  /* enum db_crc_dest */
   uint8_t crc_fail;  /* enum db_crc_fail */
   /* Set when the span opens: the step that would hash its first
    * quantum asks first whether any database could take the file. */
   uint8_t crc_claim_pending;
   /* The XDVDFS_REGION_* an Xbox title's executable says it is for,
    * or 0: picks among the releases its serial is shared by. */
   uint8_t regions;
   /* A Wii U serial is a product code, which a release's serial may
    * follow with its maker's two characters: those, when the content
    * says them, pick among the releases the code is shared by. */
   bool wiiu;
   char wiiu_maker[3];
   bool crc_done;
   bool console_pkg;
   /* The index build in flight, run by task_database_index_step()
    * until index_ready, then taken by the lookup that began it. */
   database_info_index_job_t *index_job;
   /* The archive's directory, for each of its passes. */
   scan_members_t *members;
   scan_members_walk_t *members_walk;
   /* The member the every-member pass and the archive's entries go on
    * from in the next step, and the scan's extensions, split once. */
   size_t member_next;
   size_t member_first;   /* earliest hit in directory order */
   size_t member_start;   /* first member outside the matched prefix */
   size_t member_pending; /* not yet matched or permanently excluded */
   /* The lookup's pass, and whether archive_crc holds the archive's
    * own CRC or its read is under way. */
   uint8_t crc_pass;  /* enum db_crc_pass */
   bool whole_done;
   /* The member pass hit where only the first member's extension is
    * claimed: every member is looked up next, unless one claimed for
    * the archive's own name matches too. */
   bool member_hit;
   /* The archive's own CRC was asked for, so a whole read is used. */
   bool whole_asked;
   bool index_ready;
} database_state_handle_t;

/* Where a stepped CRC and its size go. */
enum db_crc_dest
{
   DB_CRC_DEST_FILE = 0,
   DB_CRC_DEST_ARCHIVE
};

/* What a failed read of a stepped CRC does. */
enum db_crc_fail
{
   DB_CRC_FAIL_ERROR = 0,  /* the file errors out */
   DB_CRC_FAIL_ZERO        /* the CRC is 0, so no entry matches */
};

/* What the CRC lookup compares.  An archive of one member is looked up
 * by its member's CRC; if that misses, it is read whole only when a
 * database may hold it by its size.  An archive of several members is
 * read whole only when a database may hold it by its size, and each
 * database that opens its type takes either CRC.  A set fingerprint of
 * its members' CRCs comes first, where a database carries one; one
 * member's own CRC still comes before it.  Where none of these
 * matches, every member's stored CRC is looked up. */
enum db_crc_pass
{
   DB_CRC_PASS_FILE = 0,  /* crc: any other name */
   DB_CRC_PASS_MEMBER,    /* crc, the first member's */
   DB_CRC_PASS_EVERY,     /* each member's stored crc */
   DB_CRC_PASS_SIZE,      /* the archive's size, by archive records */
   DB_CRC_PASS_WHOLE,     /* archive_crc */
   DB_CRC_PASS_BOTH,      /* crc, or archive_crc once read */
   DB_CRC_PASS_SETFP      /* set_fp */
};

/* None on Wii U: its newlib and libfat take no locks, and without
 * libfat its SD layer serialises every call.  None on Vita: Vita3K's
 * sceIo tables take no lock. */
#if defined(HAVE_LIBRETRODB) && defined(HAVE_THREADS) \
 && defined(RETRO_ATOMIC_LOCK_FREE) && !defined(WIIU) && !defined(VITA)
#define SCAN_HAVE_READERS
#endif

/* Reader tasks: min(SCAN_READERS_MAX, cores), none below 2, on the
 * threaded queue's parallel workers.  The scan hands them up to
 * SCAN_READER_DEPTH files each ahead of it and parks at most
 * SCAN_READER_PARK_USEC on one still being read; an idle reader parks
 * as long. */
#ifndef SCAN_READERS_MAX
#define SCAN_READERS_MAX 4
#endif
#ifndef SCAN_READER_DEPTH
#define SCAN_READER_DEPTH 64
#endif
#ifndef SCAN_READER_PARK_USEC
#define SCAN_READER_PARK_USEC 100000
#endif
/* Files at or under this size are read by the readers. */
#ifndef SCAN_READER_CUTOFF
#define SCAN_READER_CUTOFF (128 * 1024 * 1024)
#endif
/* Archives the readers may read whole ahead of the scan at most.  Each
 * whole match in a row grants 1, 2, 4 ... more. */
#ifndef SCAN_READER_AHEAD_MAX
#define SCAN_READER_AHEAD_MAX 16
#endif

#ifdef SCAN_HAVE_READERS
enum scan_slot_state
{
   SCAN_SLOT_EMPTY = 0,
   SCAN_SLOT_READY,       /* for a reader to claim */
   SCAN_SLOT_IN_FLIGHT,
   SCAN_SLOT_OK,
   SCAN_SLOT_MEMBER_OK,   /* an archive's directory, not read whole */
   SCAN_SLOT_BIG,
   SCAN_SLOT_FAIL
};

/* A file handed out.  The scan writes it while EMPTY, its reader while
 * IN_FLIGHT, and each publishes with the state.  For an archive the
 * reader reads the directory first, into members, which the scan
 * takes with the file or frees. */
typedef struct scan_slot
{
   uint64_t           size;
   size_t             index;   /* in the content list */
   char              *path;    /* PATH_MAX_LENGTH, its own copy */
   scan_members_t    *members;
   uint32_t           crc;
   retro_atomic_int_t state;   /* enum scan_slot_state */
   bool               archive;
} scan_slot_t;

/* Shared by the scan and its readers; the last reference frees it.
 * Fields marked scan are the scan's alone. */
typedef struct scan_readers
{
   scan_slot_t       *win;      /* by fill order % window */
   char              *paths;
   uint32_t          *idents;   /* the readers' */
   size_t             window;
   size_t             fill;     /* scan: next list index to look at */
   unsigned           seq;      /* scan: slots filled */
   unsigned           take;     /* scan: slots given back */
   unsigned           count;    /* scan: readers pushed */
   unsigned           grant;    /* scan: the last whole match's, else 0 */
   uint32_t           ident;    /* the scan's */
   retro_atomic_int_t filled;   /* seq, for the readers */
   retro_atomic_int_t claim;    /* the next slot to claim */
   retro_atomic_int_t idle;     /* readers parked or parking */
   retro_atomic_int_t live;     /* readers not yet gone */
   retro_atomic_int_t quit;
   retro_atomic_int_t refs;
   /* Archives the readers may still read whole ahead, beyond their
    * directories: granted when an archive matches by its own CRC,
    * taken back when one ends otherwise.  A hint: each slot's state
    * says what it holds. */
   retro_atomic_int_t whole_ahead;
   retro_atomic_int_t rearm;    /* the next slot to take back */
   bool               off;      /* scan: the readers are gone or going */
   /* Fixed before the readers start: some database opens zip and none
    * of those carries set fingerprints, so a TorrentZip set's own CRC
    * may be asked. */
   bool               tz_free;
   /* While tz_free: the scan asked the last TorrentZip set's own CRC,
    * so the readers read the next ones whole. */
   retro_atomic_int_t tz_whole;
} scan_readers_t;

/* A reader task's own. */
typedef struct scan_reader
{
   scan_readers_t *blk;
   scan_slot_t    *slot;   /* the file in hand */
   scan_slot_t    *own;    /* its last MEMBER_OK */
   intfstream_t   *fd;
   scan_members_walk_t *members_walk;
   int64_t         left;
   uint32_t        acc;
   bool            parked;
   bool            gone;   /* left: counted out of live */
} scan_reader_t;

enum scan_take
{
   SCAN_TAKE_NONE = 0,   /* the task reads the file itself */
   SCAN_TAKE_DONE,
   SCAN_TAKE_WAIT
};
#endif

enum db_flags_enum
{
   DB_HANDLE_FLAG_IS_DIRECTORY            = (1 << 0),
   DB_HANDLE_FLAG_SCAN_STARTED            = (1 << 1),
   DB_HANDLE_FLAG_SCAN_WITHOUT_CORE_MATCH = (1 << 2),
   DB_HANDLE_FLAG_SHOW_HIDDEN_FILES       = (1 << 3),
   DB_HANDLE_FLAG_USE_FIRST_MATCH_ONLY    = (1 << 4),
   DB_HANDLE_FLAG_DO_MENU_REFRESH         = (1 << 5)
};

enum manual_scan_status
{
   /* The BEGIN family: setup, the recursive directory walk, the DAT
    * load and the playlist setup as separate sub-states, each
    * respecting the shared per-frame I/O window (task_nbio_slice_*,
    * the same window the file-transfer spine uses).  Completed
    * sub-states collapse into one invocation while the window
    * lasts, so small libraries keep single-tick latency.  The
    * task's public identity (handler, state) is one task across all
    * sub-states, so task_queue_find()-based duplicate-scan
    * suppression is unaffected. */
   MANUAL_SCAN_BEGIN = 0,
   MANUAL_SCAN_BEGIN_DIR_LIST,
   MANUAL_SCAN_BEGIN_DAT_LOAD,
   MANUAL_SCAN_BEGIN_PLAYLIST,
   MANUAL_SCAN_ITERATE_CLEAN,
   DATABASE_SCAN_ITERATE_START,
   DATABASE_SCAN_ITERATE_CONTENT,
   DATABASE_SCAN_ITERATE_NEXT,
   MANUAL_SCAN_ITERATE_CONTENT,
   MANUAL_SCAN_ITERATE_M3U,
   MANUAL_SCAN_END
};

enum manual_scan_dir_state
{
   MANUAL_SCAN_DIR_UNKNOWN = 0,
   MANUAL_SCAN_DIR_MISSING,
   MANUAL_SCAN_DIR_EMPTY,
   MANUAL_SCAN_DIR_FILLED
};

/* Content paths live through the slice. Cleanup can delete its entry. */
struct manual_scan_progress
{
   const char *file;
   int percent;
   char title[128];
};

struct scan_m3u
{
   const char *path;
   bool counted;
};

typedef struct manual_scan_handle
{
   manual_content_scan_task_config_t *task_config;
   playlist_t *playlist;
   const char *clean_exts;
   struct scan_paths *content_list; /* Also owns borrowed result paths. */
   /* Resumable walk filling content_list across gathers; non-NULL
    * only between MANUAL_SCAN_BEGIN and the completion of
    * MANUAL_SCAN_BEGIN_DIR_LIST. */
   dir_list_iter_t *content_iter;
   /* Chunked DAT read in flight (MANUAL_SCAN_BEGIN_DAT_LOAD): the
    * file handle, the destination buffer (dat_size + 1 bytes) and
    * the fill position.  dat_buf ownership passes to
    * logiqx_dat_parse_begin_owned() once the read completes, and
    * dat_parse holds the budgeted parse + index build until its
    * verdict. */
   RFILE *dat_stream;
   char *dat_buf;
   logiqx_dat_parse_t *dat_parse;
   int64_t dat_size;
   int64_t dat_read;
   /* Resumable batch playlist flush (MANUAL_SCAN_END): position in
    * scan_results, the playlist currently open for the group being
    * written, its group key and running count, and the path scratch
    * buffer, kept on the handle so the flush can yield on the
    * shared window and resume next gather.  flush_group points into
    * the task config, the owned results array or the group's names,
    * all of which outlive the flush. */
   size_t flush_pos;
   playlist_t *flush_playlist;
   const char *flush_group;
   char *flush_path_buf;
   unsigned flush_added;
   bool flush_started;
   playlist_dedup_t *flush_dedup;
   logiqx_dat_t *dat_file;
   struct scan_m3u *m3us; /* Paths borrow the scan's stable storage. */
   struct retro_array_size m3us_size;
   /* The CLEAN pass's buffers, one allocation of three
    * PATH_MAX_LENGTH runs: path scratch, the content folder with its
    * symlinks resolved ("" if that fails or changes nothing) and the
    * last folder outside it looked in. NULL until an entry needs it. */
   char *clean_buf;
   playlist_look_t clean_look;
   playlist_config_t playlist_config; /* size_t alignment */
   size_t playlist_size;
   size_t playlist_index;
   size_t content_list_index;
   size_t m3u_index;
   /* Highest progress percentage reported so far - a defensive
    * backstop (see manual_scan_progress_percent_clamp()) kept on top
    * of progress_total/progress_done below, in case some case they
    * do not cover still lets the computed value dip. */
   unsigned progress_percent_high_water;
   /* content_list->size is not a stable denominator for a progress
    * percentage: both the manual (no-DB / custom extension) and the
    * database-matching scan can append rows to content_list - one
    * member per file found inside an archive - after part of the
    * list has already been walked (see add_files_from_archive() and
    * task_database_expand_archive()), so the total keeps growing
    * alongside content_list_index instead of staying fixed, making a
    * plain index/size computation decelerate or stall instead of
    * advancing at a steady rate.
    *
    * progress_total is content_list->size frozen at the end of the
    * directory walk, before any archive has been expanded by either
    * scan path - the true count of top-level files found. Each of
    * its entries is one "unit" of progress; an entry that turns out
    * to be an archive owes however many members got spliced in for
    * it, tracked here as a FIFO (progress_owed, drained from
    * progress_owed_head), because entries are always appended to the
    * tail and later consumed in that same order, so the archives
    * among the first progress_total entries are expanded, in order,
    * before any of their own members are reached. progress_done
    * counts units whose full tally (itself, plus every member it
    * owned) has now been consumed; increase_content_list_index()
    * updates all of this every time it advances past an entry, by
    * comparing content_list->size before and after - the only time
    * it can have grown is while that one entry was just processed.
    * progress_last_size is that "before" snapshot for next time.
    * NULL progress_owed means the one-time allocation failed; the
    * two call sites fall back to the plain (less stable) computation
    * when that happens, rather than lose progress reporting. */
   size_t  progress_total;
   size_t  progress_done;
   size_t  progress_last_size;
   size_t *progress_owed;
   size_t  progress_owed_count;
   size_t  progress_owed_head;
   enum manual_scan_status status; /* merged, the other status is in dbinfo */
   /* What the CLEAN pass found in clean_dir and the content folder */
   enum manual_scan_dir_state clean_dir_state;
   enum manual_scan_dir_state clean_content_state;
   scan_results_t scan_results;
   char *playlist_directory;
#ifdef HAVE_LIBRETRODB
   char *content_database_path;
   database_info_handle_t handle;
#ifdef SCAN_HAVE_READERS
   scan_readers_t *readers;
#endif
   database_state_handle_t state;
   uint8_t flags;
#ifdef SCAN_HAVE_READERS
   /* The fingerprint indexes built before the readers start: the build
    * in flight, the next database, and whether one that opens zip may
    * match a set by its fingerprint. */
   database_info_index_job_t *setfp_job;
   size_t setfp_next;
   bool setfp_keyed;
   bool readers_tried;
#endif
#endif
   /* The caller's completion callback, run after the task's own -
    * this is how a task_push_dbscan caller learns the scan finished;
    * see cb_task_manual_content_scan. */
   retro_task_callback_t user_cb;
   void *user_data;
   /* The callback's task_data. */
   task_dbscan_result_t result;
   /* What a scan that could not start told the user. */
   const char *fail_msg;
#ifdef HAVE_SMBCLIENT
   /* fail_msg for an smb:// folder: the English reason, " detail". */
   char smb_fail[320];
#endif
   /* What the --scan lines call the scan instead of its content
    * folder: a refreshed playlist's name. */
   char *cli_name;
   /* A group scan's members: their names, each also its database's,
    * and their playlists, open from MANUAL_SCAN_BEGIN_PLAYLIST to the
    * end.  NULL for any other scan. */
   struct scan_paths *group;
   playlist_t **group_playlists;
   /* The member being opened, validated, filled or written. */
   size_t group_index;
   /* A playlist write in flight, a batch of entries a gather, so a
    * large playlist holds no frame: the write, its playlist and
    * whether that is freed once written. scan_write_playlist is set
    * from the start to the end, scan_write only while entries are
    * going out. */
   playlist_write_t *scan_write;
   playlist_t *scan_write_playlist;
   bool scan_write_frees;
   /* The last playlist that could not be written, or NULL */
   char *scan_unsaved;
} manual_scan_handle_t;

struct manual_scan_task_state
{
   manual_scan_handle_t handle; /* task->state points to this first member */
   manual_content_scan_task_config_t config;
};

enum scan_verdict
{
   SCAN_VERDICT_CONTINUE = 0,
   SCAN_VERDICT_MATCHED_DB,
   SCAN_VERDICT_ARCHIVE_CONTENTS_ADDED,
   SCAN_VERDICT_NO_DB_MATCH,
   SCAN_VERDICT_ERROR,
   /* A reader has the file: park until its result is in. */
   SCAN_VERDICT_WAIT
};

/* The configured filter stays alive throughout the scan. Empty tokens
 * are skipped, and each extension accepts both raw and dotted tokens. */
static bool manual_scan_ext_matches(const char *filter, const char *ext)
{
   size_t len = strlen(ext);
   while (*filter)
   {
      const char *end = strchr(filter, '|');
      size_t n = end ? (size_t)(end - filter) : strlen(filter);
      size_t i;
      if (n && n == len)
      {
         for (i = 0; i < n; i++)
            if (tolower((unsigned char)filter[i]) != tolower((unsigned char)ext[i]))
               break;
         if (i == n)
            return true;
      }
      /* The dotted lookup historically used a 255-byte buffer. */
      if (*filter == '.' && n - 1 == (len > 253 ? 253 : len))
      {
         for (i = 1; i < n; i++)
            if (tolower((unsigned char)filter[i]) != tolower((unsigned char)ext[i - 1]))
               break;
         if (i == n)
            return true;
      }
      if (!end)
         break;
      filter = end + 1;
   }
   return false;
}

static void manual_scan_queue_m3u(manual_scan_handle_t *scan, const char *path)
{
   struct scan_m3u entry;
   entry.path = path;
   entry.counted = false;
   RETRO_ARRAY_APPEND(struct scan_m3u, scan->m3us, scan->m3us_size, entry);
}

/* Updates the progress_total/progress_done accounting (see their
 * comment on manual_scan_handle_t) for the entry at @old_index, which
 * increase_content_list_index() is about to move past. Only
 * content_list->size growing while that one entry was processed can
 * have added to what @old_index owes, so this only needs a
 * before/after size comparison - it never has to know which scan path
 * is running, or why an entry expanded. */
static void manual_scan_progress_note_consumed(
      manual_scan_handle_t *manual_scan, size_t old_index)
{
   size_t size_now;
   size_t grew;

   if (!manual_scan->progress_owed || !manual_scan->content_list)
      return;

   size_now = manual_scan->content_list->size;
   grew     = size_now - manual_scan->progress_last_size;
   manual_scan->progress_last_size = size_now;

   if (old_index < manual_scan->progress_total)
   {
      /* One of the entries content_list held when progress_total was
       * frozen. Entries past progress_total are always reached only
       * after every one of these, in order (appends land at the
       * tail), so the FIFO below is guaranteed empty right now. */
      if (grew > 0)
         manual_scan->progress_owed[manual_scan->progress_owed_count++] = grew;
      else
         manual_scan->progress_done++;
   }
   else
   {
      /* Draining what an earlier entry owed. A further grow here
       * means one of its members was itself an archive that just
       * expanded (rare, but not impossible) - extend the same debt
       * rather than start crediting it early. */
      manual_scan->progress_owed[manual_scan->progress_owed_head] += grew;
      if (--manual_scan->progress_owed[manual_scan->progress_owed_head] == 0)
      {
         manual_scan->progress_owed_head++;
         manual_scan->progress_done++;
      }
   }
}

static void increase_content_list_index(manual_scan_handle_t *manual_scan)
{
   /* Skip any entries pruned by cue/gdi filters. Every index passed
    * over here - the one just processed, and any pruned holes after
    * it - is one this call finishes with, so each gets its own
    * progress_done credit; stopping after the first would silently
    * strand pruned entries below progress_total forever. */
   do
   {
      manual_scan_progress_note_consumed(manual_scan,
            manual_scan->content_list_index);
      manual_scan->content_list_index++;
   }
   while (manual_scan->content_list_index < manual_scan->content_list->size &&
          !manual_scan->content_list->rows[manual_scan->content_list_index].path);
}

#ifdef HAVE_LIBRETRODB

static void task_database_result_clear(database_state_handle_t *state)
{
   if (!state->info)
      return;
   if (state->info == &state->indexed_info)
   {
      database_info_list_free_buffered(state->info, &state->indexed_record);
      state->indexed_info.list = NULL;
      state->indexed_info.count = 0;
   }
   else
   {
      database_info_list_free(state->info);
      free(state->info);
   }
   state->info = NULL;
}

static const char *database_info_get_current_name(
      database_state_handle_t *handle)
{
   if (!handle || !handle->list)
      return NULL;
   return handle->list->rows[handle->list_index].path;
}

static const char *database_info_get_current_element_name(
      struct scan_paths *handle, size_t ptr)
{
   if (!handle || !handle->rows)
      return NULL;
   /* Don't skip pruned entries, otherwise iteration
    * ends prematurely */
   if (!handle->rows[ptr].path)
      return "";
   return handle->rows[ptr].path;
}
#endif
enum scan_console_mark
{
   SCAN_CONSOLE_ADDED = 0,
   SCAN_CONSOLE_DUPLICATE,
   SCAN_CONSOLE_UNMATCHED,
   SCAN_CONSOLE_ERROR
};

/* Whether @stream is a terminal.  Where that cannot be told, say yes. */
static bool task_database_scan_console_is_tty(FILE *stream)
{
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
   DWORD mode;
   return GetConsoleMode(GetStdHandle((stream == stderr)
         ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE), &mode) != 0;
#elif (defined(__unix__) || defined(__APPLE__)) && !defined(ORBIS)
   /* The PS4 toolchain defines __unix__ but has no isatty(). */
   return isatty(fileno(stream)) != 0;
#else
   return true;
#endif
}

static void task_database_scan_console_output(FILE *stream,
      const char *label, const char *db_name, enum scan_console_mark mark)
{
   static const char *const prefixes[] = { "++", "==", "??", "!!" };
   char string[32];
   const char *prefix   = prefixes[mark];
   const char *no_color = getenv("NO_COLOR");
   bool color           = (no_color && no_color[0] != '0')
         ? false : task_database_scan_console_is_tty(stream);

   /* Colorize prefix (add = green, dupe = yellow, not found or error = red) */
#ifdef _WIN32
   HANDLE con      = GetStdHandle((stream == stderr)
         ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
   if (color && con != INVALID_HANDLE_VALUE)
   {
      unsigned red    = FOREGROUND_RED;
      unsigned green  = FOREGROUND_GREEN;
      unsigned yellow = FOREGROUND_RED | FOREGROUND_GREEN;
      unsigned reset  = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;
      size_t _len     = strlcpy_lit(string, " ", sizeof(string));
      _len += strlcpy(string + _len, prefix, sizeof(string) - _len);
      _len += strlcpy_lit(string + _len, " ",    sizeof(string) - _len);
      SetConsoleTextAttribute(con, (mark == SCAN_CONSOLE_ADDED) ? green
            : (mark == SCAN_CONSOLE_DUPLICATE) ? yellow : red);
      WriteConsole(con, string, _len, NULL, NULL);
      SetConsoleTextAttribute(con, reset);
      string[0] = '\0';
   }
#else
   if (color)
   {
      const char *red    = "\x1B[31m";
      const char *green  = "\x1B[32m";
      const char *yellow = "\x1B[33m";
      const char *reset  = "\x1B[0m";
      size_t _len        = 0;
      if (mark == SCAN_CONSOLE_ADDED)
         _len += strlcpy(string + _len, green, sizeof(string) - _len);
      else
         _len += strlcpy(string + _len,
               (mark == SCAN_CONSOLE_DUPLICATE) ? yellow : red,
               sizeof(string) - _len);
      _len    += strlcpy_lit(string + _len, " ",    sizeof(string) - _len);
      _len    += strlcpy(string + _len, prefix, sizeof(string) - _len);
      _len    += strlcpy_lit(string + _len, " ",    sizeof(string) - _len);
      strlcpy(string + _len, reset,  sizeof(string) - _len);
   }
#endif
   else
   {
      size_t _len     = strlcpy_lit(string, " ", sizeof(string));
      _len += strlcpy(string + _len, prefix, sizeof(string) - _len);
      strlcpy_lit(string + _len, " ", sizeof(string) - _len);
   }

   /* One call, so another thread's log line cannot split it.  The
    * Win32 colour prefix is written apart, before it. */
   if (!db_name)
      fprintf(stream, "%s\"%s\"\n", string, label);
   else
      fprintf(stream, "%s\"%s / %s\"\n", string, db_name, label);
}

/* Whether --scan's numbered lines are printed outside the database
 * lookup, which prints its own. */
static bool manual_scan_cli_lines(const manual_scan_handle_t *manual_scan)
{
#ifdef HAVE_LIBRETRODB
   if (   manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_STRICT
       || manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_LOOSE)
      return false;
#endif
   return manual_scan->task_config->cli_scan_output;
}

/* Every scan counts a file unmatched here, so each "??" is one the
 * totals count. */
static void manual_scan_unmatched(manual_scan_handle_t *manual_scan,
      const char *path)
{
   manual_scan->result.unmatched++;
   if (manual_scan->task_config->cli_scan_output)
      task_database_scan_console_output(stdout, path, NULL,
            SCAN_CONSOLE_UNMATCHED);
}

/* Puts the path of group member @i's playlist in @s. */
static void manual_scan_group_path(const manual_scan_handle_t *manual_scan,
      size_t i, char *s, size_t len)
{
   fill_pathname_join_special(s, manual_scan->playlist_directory,
         manual_scan->group->rows[i].path, len);
   strlcat(s, ".lpl", len);
}

/* A group scan's open member named @name; NULL if none is. */
static playlist_t *manual_scan_group_find(
      const manual_scan_handle_t *manual_scan, const char *name)
{
   size_t i;
   for (i = 0; i < manual_scan->group->size; i++)
      if (string_is_equal(manual_scan->group->rows[i].path, name))
         return manual_scan->group_playlists[i];
   return NULL;
}

/* Whether the flush's pass for member group_index takes a result for
 * the database @name; the first makes the member the flush's playlist.
 * A result no member takes counts unmatched in the first pass. */
static bool manual_scan_group_flush_takes(
      manual_scan_handle_t *manual_scan, const char *name,
      const char *path)
{
   size_t i = manual_scan->group_index;

   if (!string_is_equal(manual_scan->group->rows[i].path, name))
   {
      if (!i && !manual_scan_group_find(manual_scan, name))
         manual_scan_unmatched(manual_scan, path);
      return false;
   }
   if (!manual_scan->flush_playlist)
   {
      manual_scan->flush_group    = manual_scan->group->rows[i].path;
      manual_scan->flush_playlist = manual_scan->group_playlists[i];
      /* NULL on failure: existence checks then take the linear
       * fallback */
      manual_scan->flush_dedup    = playlist_dedup_init();
   }
   return true;
}

/* Sorts the playlist that was added to. The way the user has it sorted
 * stays: one set not to be is left in its order, unless all of it is new. */
static void manual_scan_sort(const manual_scan_handle_t *manual_scan)
{
   playlist_t *playlist         = manual_scan->flush_playlist;
   enum playlist_sort_mode mode = playlist_get_sort_mode(playlist);
   if (     mode == PLAYLIST_SORT_MODE_OFF
         && !manual_scan->task_config->overwrite_playlist)
      return;
   playlist_set_sort_mode(playlist, PLAYLIST_SORT_MODE_DEFAULT);
   playlist_qsort(playlist);
   playlist_set_sort_mode(playlist, mode);
}

/* Ends the flush's pass for a group member, sorting it if it took a
 * result, and starts the next member's; false after the last, which
 * the flush closes itself. */
static bool manual_scan_group_flush_next(manual_scan_handle_t *manual_scan)
{
   if (   !manual_scan->group
       || manual_scan->group_index + 1 >= manual_scan->group->size)
      return false;
   if (manual_scan->flush_playlist)
   {
      RARCH_LOG("[Scanner] Added %u entries to \"%s\".\n",
            manual_scan->flush_added, manual_scan->flush_group);
      manual_scan_sort(manual_scan);
      manual_scan->flush_playlist = NULL;
      manual_scan->flush_added    = 0;
   }
   playlist_dedup_free(manual_scan->flush_dedup);
   manual_scan->flush_dedup = NULL;
   manual_scan->group_index++;
   manual_scan->flush_pos   = 0;
   return true;
}
/* Clamps a freshly computed scan progress percentage to the highest
 * value already reported for this scan, and records the result as the
 * new high-water mark. See progress_percent_high_water's comment on
 * manual_scan_handle_t for why content_list->size cannot be trusted
 * to only grow in step with content_list_index. Used by both the
 * manual (no-DB / custom extension) and the database-matching scan
 * paths, so it must not be guarded by HAVE_LIBRETRODB alone. */
static int manual_scan_progress_percent_clamp(
      manual_scan_handle_t *manual_scan, int computed)
{
   if (computed < 0)
      computed = 0;
   else if (computed > 100)
      computed = 100;
   if ((unsigned)computed < manual_scan->progress_percent_high_water)
      computed = (int)manual_scan->progress_percent_high_water;
   manual_scan->progress_percent_high_water = (unsigned)computed;
   return computed;
}

/* The pair to report progress against: progress_done/progress_total
 * when that accounting is available (see its comment on
 * manual_scan_handle_t), since those stay meaningful as archives get
 * expanded, where content_list_index/content_list->size do not. Falls
 * back to the raw list position if the one-time allocation for that
 * accounting failed. */
static void manual_scan_progress_fraction(
      const manual_scan_handle_t *manual_scan, size_t *index, size_t *count)
{
   if (manual_scan->progress_owed && manual_scan->progress_total)
   {
      *index = manual_scan->progress_done;
      *count = manual_scan->progress_total;
   }
   else
   {
      *index = manual_scan->content_list_index;
      *count = manual_scan->content_list->size;
   }
}

#ifdef HAVE_LIBRETRODB
static void task_database_iterate_start(manual_scan_handle_t *manual_scan,
      struct manual_scan_progress *progress, const char *name)
{
   const char *base = (name && *name)
         ? path_basename_nocompression(name) : NULL;

   if (base && *base)
   {
      size_t count, index;

      manual_scan_progress_fraction(manual_scan, &index, &count);

      progress->file = NULL;
      snprintf(progress->title, sizeof(progress->title),
            STRING_REP_USIZE "/" STRING_REP_USIZE ": \"%s\"...\n",
            index + 1, count, base);
      progress->percent = manual_scan_progress_percent_clamp(manual_scan,
            (int)roundf((float)index / ((float)count / 100.0f)));
      RARCH_LOG("[Scanner] %s", progress->title);
      if (manual_scan->task_config->cli_scan_output)
         printf("%s", progress->title);
   }

   manual_scan->handle.status = DATABASE_STATUS_ITERATE;
}

static void task_database_cue_prune(struct scan_paths *list,
      const char *name)
{
   size_t i;
   char path[PATH_MAX_LENGTH];
   intfstream_t *fd = intfstream_open_file(name,
         RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);

   if (!fd)
      return;

   path[0] = '\0';

   while (cue_next_file(fd, name, path, sizeof(path)))
   {
      /* A sheet naming itself would free the path being scanned. */
      if (string_is_equal(path, name))
         continue;
      /* change in filtering: start from 0 */
      for (i = 0; i < list->size; ++i)
      {
         if (list->rows[i].path
               && string_is_equal(path, list->rows[i].path))
         {
            RARCH_DBG("[Scanner] Pruning file referenced by CUE: \"%s\".\n", path);
            list->rows[i].path = NULL;
         }
      }
   }

   intfstream_close(fd);
   free(fd);
}
#endif

/* Remove disc indicators from title string */
/* Helper function to validate if a string is a valid disc indicator
 * Valid formats:
 *   - Single/double digit: 0-99
 *   - Single letter: A-Z
 *   - Roman numerals: I, II, III, IV, V, VI, VII, VIII, IX, X, etc.
 *   - "X of Y" format: 1 of 2, 01 of 10, etc.
 */
static bool is_valid_disc_indicator(const char *str, size_t len)
{
   const char *p = str;
   const char *end = str + len;

   if (len == 0 || len > 10) /* Sanity check */
      return false;

   /* Check for single letter (A-Z) */
   if (len == 1 && isalpha((unsigned char)*p))
      return true;

   /* Check for 1-2 digit number (0-99) */
   if (len <= 2 && isdigit((unsigned char)*p))
   {
      p++;
      if (p == end)
         return true; /* Single digit */
      if (isdigit((unsigned char)*p) && p + 1 == end)
         return true; /* Double digit */
      return false;
   }

   /* Check for "X of Y" pattern where X and Y are 1-2 digits */
   if (len >= 5 && isdigit((unsigned char)*p))
   {
      /* Parse first number (1-2 digits) */
      p++;
      if (p < end && isdigit((unsigned char)*p))
         p++;

      /* Check for " of " */
      if (p + 4 <= end && strncmp(p, " of ", 4) == 0)
      {
         p += 4;
         /* Parse second number (1-2 digits) */
         if (p < end && isdigit((unsigned char)*p))
         {
            p++;
            if (p < end && isdigit((unsigned char)*p))
               p++;
            if (p == end)
               return true;
         }
      }
      return false;
   }

   /* Check for Roman numerals (I, II, III, IV, V, VI, VII, VIII, IX, X, etc.) */
   /* Valid Roman numeral chars: I, V, X (we'll be conservative) */
   if (len >= 1 && len <= 4)
   {
      bool all_roman = true;
      const char *roman_p = str;
      while (roman_p < end)
      {
         char c = *roman_p;
         if (c != 'I' && c != 'V' && c != 'X')
         {
            all_roman = false;
            break;
         }
         roman_p++;
      }
      if (all_roman)
         return true;
   }

   return false;
}

static void remove_disc_indicators(char *title, size_t len)
{
   size_t i;
   char *disc_pos = NULL;
   size_t prefix_len = 0;
   /* Tape and floppy releases usually do not follow the naming
    * convention, so their prefixes skip the leading space - which
    * makes them six characters rather than seven.  The skip must
    * match the prefix: a hard-coded seven lands "(Tape 1)" on the
    * ')' so the indicator comes out empty,
    * is_valid_disc_indicator() rejects it, and no tape or side
    * indicator was ever stripped.  Carry each prefix's own length. */
   static const struct
   {
      const char *pat;
      size_t      len;
   } patterns[] = {
      { " (Disc ", 7 }, { " (disc ", 7 },
      { " (Disk ", 7 }, { " (disk ", 7 },
      { "(Tape ",  6 }, { "(tape ",  6 },
      { "(Side ",  6 }, { "(side ",  6 }
   };

   for (i = 0; i < ARRAY_SIZE(patterns); i++)
   {
      if ((disc_pos = strstr(title, patterns[i].pat)))
      {
         prefix_len = patterns[i].len;
         break;
      }
   }

   if (disc_pos)
   {
      /* Find the closing parenthesis */
      char *end_pos = strchr(disc_pos, ')');
      if (end_pos)
      {
         /* Extract the indicator text between the prefix and ")" */
         const char *indicator_start = disc_pos + prefix_len;
         size_t indicator_len        = (size_t)(end_pos - indicator_start);

         /* Validate this is actually a disc indicator, not arbitrary text */
         if (   end_pos >= indicator_start
             && is_valid_disc_indicator(indicator_start, indicator_len))
         {
            /* Truncate at the disc indicator */
            *disc_pos = '\0';
            /* Remove trailing whitespace */
            string_trim_whitespace_right(title);
         }
      }
   }
}

static void task_database_iterate_m3u(
      manual_scan_handle_t *_db,
      const char *m3u_path, bool counted)
{
   size_t i, j;
   bool found_match = false;
   char first_matched_db[NAME_MAX_LENGTH];
   char first_matched_crc[128];
   char collapsed_title[NAME_MAX_LENGTH];
   rm3u_t *m3u = NULL;
   scan_result_t *own;

   first_matched_db[0] = '\0';
   first_matched_crc[0] = '\0';
   collapsed_title[0] = '\0';

   /* Open M3U file */
   if (!(m3u = rm3u_load_filestream(m3u_path)))
   {
      RARCH_ERR("[Scanner] Failed to open M3U file: \"%s\".\n", m3u_path);
      if (!counted && !scan_results_find(&_db->scan_results, m3u_path))
         manual_scan_unmatched(_db, m3u_path);
      return;
   }

   /* Scan each referenced file and check if it's in scan_results */
   for (i = 0; i < rm3u_get_size(m3u); i++)
   {
      rm3u_entry_t *entry = NULL;
      const char *ref_path = NULL;

      if (!rm3u_get_entry(m3u, i, &entry))
         continue;

      ref_path = entry->full_path;
      if (!ref_path || !*ref_path)
         continue;

      /* Look for this file in scan results */
      for (j = 0; j < _db->scan_results.count; j++)
      {
         scan_result_t *result = &_db->scan_results.results[j];
         char result_path_resolved[PATH_MAX_LENGTH];

         result_path_resolved[0] = '\0';

         if (!result->entry_path)
            continue;

         /* Resolve the scan result path to absolute form for comparison */
         strlcpy(result_path_resolved, result->entry_path,
               sizeof(result_path_resolved));
         path_resolve_realpath(result_path_resolved,
               sizeof(result_path_resolved), false);

         if (string_is_equal(ref_path, result_path_resolved))
         {
            /* Found a match! */
            if (!found_match)
            {
               /* First match - save the info */
               found_match = true;
               strlcpy(first_matched_db, result->db_name,
                     sizeof(first_matched_db));
               strlcpy(first_matched_crc, result->db_crc,
                     sizeof(first_matched_crc));
               {
                  char disc_name[NAME_MAX_LENGTH];
                  fill_pathname(disc_name,
                        path_basename_nocompression(result->entry_path),
                        "", sizeof(disc_name));

                  /* A label that is only the disc's own file name
                   * (no database or DAT title) says nothing the M3U's
                   * name doesn't - and the user chose the M3U's name,
                   * which thumbnails and saves already follow. Keep
                   * it, as before the M3U collapse existed. A real
                   * title has its disc indicator stripped instead. */
                  if (string_is_equal(result->entry_label, disc_name))
                     fill_pathname(collapsed_title,
                           path_basename_nocompression(m3u_path),
                           "", sizeof(collapsed_title));
                  else
                  {
                     strlcpy(collapsed_title, result->entry_label,
                           sizeof(collapsed_title));
                     remove_disc_indicators(collapsed_title,
                           sizeof(collapsed_title));
                  }
               }
            }

#ifdef DEBUG
            RARCH_DBG("[Scanner] Collapsing m3u entry: %s %s -> %s\n",
                      result->entry_label, result->db_name, collapsed_title);
#endif
            /* Mark this result for removal */
            /* We'll remove it by setting entry_path to NULL */
            /* and compacting the array later */
            if (result->entry_path)
            {
               scan_result_drop_path(result);
            }
         }
      }
   }

   rm3u_free(m3u);

   own = scan_results_find(&_db->scan_results, m3u_path);

   /* If we found at least one match, add M3U entry */
   if (found_match)
   {
      /* The content pass's entry for the m3u itself would only be
       * replaced by this one in the same playlist. */
      if (own && (   *_db->task_config->playlist_file
                  || string_is_equal(own->db_name, first_matched_db)))
      {
         scan_result_drop_path(own);
      }
      if (!scan_results_add_borrowed(&_db->scan_results, m3u_path, collapsed_title,
                            first_matched_crc, first_matched_db))
      {
         RARCH_ERR("[Scanner] Failed to add M3U result: \"%s\".\n", m3u_path);
      }
      else
      {
         RARCH_LOG("[Scanner] Matched M3U \"%s\" to \"%s\".\n",
                  collapsed_title, first_matched_db);
      }
   }
   else if (!own && !counted)
      manual_scan_unmatched(_db, m3u_path);

   /* Compact scan_results to remove NULL entries */
   {
      size_t write_idx = 0;
      for (i = 0; i < _db->scan_results.count; i++)
      {
         if (_db->scan_results.results[i].entry_path != NULL)
         {
            if (write_idx != i)
               _db->scan_results.results[write_idx] =
                  _db->scan_results.results[i];
            write_idx++;
         }
         else
            scan_results_release_metadata(&_db->scan_results, &_db->scan_results.results[i]);
      }
      _db->scan_results.count = write_idx;
   }
}

#ifdef HAVE_LIBRETRODB
static void gdi_prune(struct scan_paths *list, const char *name)
{
   size_t i;
   char path[PATH_MAX_LENGTH];
   intfstream_t *fd = intfstream_open_file(name,
         RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);

   if (!fd)
      return;

   path[0] = '\0';

   while (gdi_next_file(fd, name, path, sizeof(path)))
   {
      /* A sheet naming itself would free the path being scanned. */
      if (string_is_equal(path, name))
         continue;
      /* change in filtering */
      for (i = 0; i < list->size; ++i)
      {
         if (list->rows[i].path
               && string_is_equal(path, list->rows[i].path))
         {
            RARCH_DBG("[Scanner] Pruning file referenced by GDI: \"%s\".\n", path);
            list->rows[i].path = NULL;
         }
      }
   }

   /* task_database_cue_prune() above closes the stream before freeing
    * the handle; this one only freed the handle, leaking the OS file
    * descriptor and the inner stream object for every .gdi in the
    * scan.  A large GDI collection exhausts the descriptor table. */
   intfstream_close(fd);
   free(fd);
}

static enum msg_file_type extension_to_file_type(const char *ext)
{
   char ext_lower[6];
   strlcpy(ext_lower, ext, sizeof(ext_lower));
   string_to_lower(ext_lower);

   /* These were memcmp() against a fixed count, which is specified to
    * read all n bytes.  For an extension shorter than the count - an
    * empty extension being the common case - those bytes are
    * uninitialised stack, which MSan reports and which vectorised
    * memcmp() implementations really do load.  string_is_equal()
    * stops at the terminator. */
   if (
            string_is_equal(ext_lower, "7z")
         || string_is_equal(ext_lower, "zip")
         || string_is_equal(ext_lower, "apk")
         || string_is_equal(ext_lower, "zst")
         || string_is_equal(ext_lower, "bz2")
         || string_is_equal(ext_lower, "rar")
      )
      return FILE_TYPE_COMPRESSED;
   if (string_is_equal(ext_lower, "cue"))
      return FILE_TYPE_CUE;
   if (string_is_equal(ext_lower, "gdi"))
      return FILE_TYPE_GDI;
   if (string_is_equal(ext_lower, "iso"))
      return FILE_TYPE_ISO;
   if (string_is_equal(ext_lower, "chd"))
      return FILE_TYPE_CHD;
   if (string_is_equal(ext_lower, "wbfs"))
      return FILE_TYPE_WBFS;
   if (string_is_equal(ext_lower, "rvz"))
      return FILE_TYPE_RVZ;
   if (string_is_equal(ext_lower, "wia"))
      return FILE_TYPE_WIA;
   if (string_is_equal(ext_lower, "ciso"))
      return FILE_TYPE_CISO;
   if (string_is_equal(ext_lower, "xiso"))
      return FILE_TYPE_XISO;
   if (string_is_equal(ext_lower, "xex"))
      return FILE_TYPE_XEX;
   if (string_is_equal(ext_lower, "xcp"))
      return FILE_TYPE_XCP;
   if (string_is_equal(ext_lower, "zar"))
      return FILE_TYPE_ZAR;
   if (     string_is_equal(ext_lower, "wud")
         || string_is_equal(ext_lower, "wux"))
      return FILE_TYPE_WUD;
   if (string_is_equal(ext_lower, "wua"))
      return FILE_TYPE_WUA;
   if (string_is_equal(ext_lower, "pbp"))
      return FILE_TYPE_PBP;
   if (string_is_equal(ext_lower, "lutro"))
      return FILE_TYPE_LUTRO;
   if (
            string_is_equal(ext_lower, "3ds")
         || string_is_equal(ext_lower, "cci")
         || string_is_equal(ext_lower, "cxi")
      )
      return FILE_TYPE_3DS;
   if (string_is_equal(ext_lower, "vpk"))
      return FILE_TYPE_VPK;
   if (string_is_equal(ext_lower, "pkg"))
      return FILE_TYPE_PKG;
   return FILE_TYPE_NONE;
}

static void task_database_members_free(scan_members_t *m)
{
   if (!m)
      return;
   {
      size_t i;
      for (i = 0; i < m->count; i++)
         free(m->list[i].hit_name);
   }
   while (m->rar_extras)
   {
      scan_rar_extra_t *extra = m->rar_extras;
      m->rar_extras = extra->next;
      free(extra);
   }
   if (m->list != &m->first_member)
      free(m->list);
   if (m->names != m->first_name)
      free(m->names);
   free(m);
}

#ifdef HAVE_COMPRESSION
static int task_database_crc_cmp(const void *a, const void *b)
{
   uint32_t x = *(const uint32_t*)a;
   uint32_t y = *(const uint32_t*)b;
   return (x < y) ? -1 : (x > y);
}

/* For large sets, sort by one CRC byte at a time. Stable passes from
 * low to high leave the unsigned values in order in the original array.
 * Keep the bucket offsets off the reader thread stack. */
static void task_database_sort_crcs(uint32_t *crcs, size_t n,
      void *scratch, size_t scratch_size)
{
   size_t *offsets;
   uint32_t *src = crcs;
   uint32_t *dst;
   unsigned shift;
   bool allocated = false;

   if (n < 512 || n > (SIZE_MAX / 2 - 256 * sizeof(size_t)) / sizeof(*crcs))
   {
      qsort(crcs, n, sizeof(*crcs), task_database_crc_cmp);
      return;
   }
   if (scratch_size >= 256 * sizeof(size_t) + n * sizeof(*crcs))
      offsets = (size_t*)scratch;
   else
   {
      if (!(offsets = (size_t*)malloc(256 * sizeof(size_t) + n * sizeof(*crcs))))
      {
         qsort(crcs, n, sizeof(*crcs), task_database_crc_cmp);
         return;
      }
      allocated = true;
   }

   dst = (uint32_t*)(offsets + 256);
   for (shift = 0; shift < 32; shift += 8)
   {
      size_t i;
      size_t start = 0;
      uint32_t *tmp;
      memset(offsets, 0, 256 * sizeof(*offsets));
      for (i = 0; i < n; i++)
         offsets[(src[i] >> shift) & 255]++;
      for (i = 0; i < 256; i++)
      {
         size_t count = offsets[i];
         offsets[i] = start;
         start += count;
      }
      for (i = 0; i < n; i++)
         dst[offsets[(src[i] >> shift) & 255]++] = src[i];
      tmp = src;
      src = dst;
      dst = tmp;
   }
   if (allocated)
      free(offsets);
}

/* CRC-32 over the stored CRCs, de-duplicated and sorted, each as four
 * big-endian bytes, so that any packing of the same ROMs gives the
 * same value.  Empty members and cue or gdi sheets are left out; a
 * member left in that stores no CRC means there is none. */
static uint32_t task_database_members_fp(const scan_members_t *m,
      uint32_t *crcs, void *scratch, size_t scratch_size)
{
   uint32_t  fp   = 0;
   size_t    n    = 0;
   size_t    i;
   bool      sorted = true;

   for (i = 0; i < m->count; i++)
   {
      uint32_t crc = m->list[i].crc;
      if (!m->list[i].in_fp)
         continue;
      if (n && crc < crcs[n - 1])
         sorted = false;
      crcs[n++] = crc;
   }
   if (!sorted && n)
      task_database_sort_crcs(crcs, n, scratch, scratch_size);
   if (n)
   {
      /* Compact in place. The output never overtakes the current CRC.
       * Keep the previous value separately since its bytes may change. */
      uint8_t *bytes = (uint8_t*)crcs;
      size_t   used  = 0;
      uint32_t prev  = 0;
      for (i = 0; i < n; i++)
      {
         uint32_t crc = crcs[i];
         if (crc == prev)
            continue;
         prev = crc;
         bytes[used++] = (uint8_t)(crc >> 24);
         bytes[used++] = (uint8_t)(crc >> 16);
         bytes[used++] = (uint8_t)(crc >>  8);
         bytes[used++] = (uint8_t)crc;
      }
      fp = encoding_crc32(0, bytes, used);
   }
   return fp;
}

/* The walk's transfer and userdata hold two paths each: too large for
 * a reader's frame. */
struct scan_members_walk
{
   file_archive_transfer_t         state;
   struct archive_extract_userdata userdata;
};
#endif

/* @path's directory and its set fingerprint; NULL when the directory
 * cannot be read through. */
static scan_members_t *task_database_members_read(const char *path,
      scan_members_walk_t **scratch)
{
#ifdef HAVE_COMPRESSION
   scan_members_walk_t *w         = *scratch;
   scan_members_t      *m         = (scan_members_t*)calloc(1, sizeof(*m));
   scan_rar_extra_t   **tail      = m ? &m->rar_extras : NULL;
   size_t               cap       = 1;
   size_t               used      = 0;
   size_t               names_cap = sizeof(m->first_name);
   size_t               fp_count  = 0;
   uint32_t             prev_crc  = 0;
   bool                 first     = true;
   bool                 skip_fp   = false;
   bool                 ok;
   bool                 returnerr = false;

   if (!w)
      *scratch = w = (scan_members_walk_t*)calloc(1, sizeof(*w));
   else
      memset(w, 0, sizeof(*w));
   ok = w && m;
   if (ok)
   {
      m->list = &m->first_member;
      m->names = m->first_name;
      w->state.type      = ARCHIVE_TRANSFER_INIT;
      w->state.name_dirs = true;
      w->state.borrow_name = true;
      file_archive_parse_file_iterate(&w->state, &returnerr, path, NULL,
            NULL, &w->userdata);
      ok = (w->state.type == ARCHIVE_TRANSFER_ITERATE);
      if (ok && w->state.archive_size > 0)
         m->file_size = (uint64_t)w->state.archive_size;
      if (ok)
         m->torrentzip = w->state.torrentzip;
#ifdef HAVE_RRAR
      m->rar_listing = ok && w->state.backend == &rar_backend;
#endif
   }
   while (ok)
   {
      size_t      step = w->state.step_current;
      const char *name = w->userdata.current_file_path;
      size_t      len;

      w->userdata.crc                  = 0;
      w->userdata.size                 = 0;
      w->userdata.current_file_path[0] = '\0';
      /* A CRC the archive does not store is decoded for the first
       * member alone. */
      w->userdata.crc_wanted           = first;
      file_archive_parse_file_iterate(&w->state, &returnerr, path, NULL,
            NULL, &w->userdata);
      if (w->state.step_current == step)
      {
         ok = (w->state.type != ARCHIVE_TRANSFER_DEINIT_ERROR);
         break;
      }
      /* The RAR listing omits explicit directories too. */
      if (m->rar_listing && w->state.rar_directory)
         continue;
      if (w->state.borrowed_name)
      {
         name = w->state.borrowed_name;
         len  = w->state.borrowed_name_len;
      }
      else
         len = strlen(name);
      /* With name_dirs a folder ends in '/'; rar leaves a member it
       * cannot unpack unnamed: the set may not be all here. */
      if (!len)
      {
         skip_fp = true;
         /* RAR supplies a borrowed name even for an empty supported
          * filename. An unnamed step is an unsupported member, omitted
          * by the listing callback but still disabling set matching. */
         if (m->rar_listing && !w->state.borrowed_name)
            continue;
      }
      if (!len || name[len - 1] == '/' || name[len - 1] == '\\')
      {
         if (m->rar_listing)
         {
            scan_rar_extra_t *extra = (scan_rar_extra_t*)malloc(
                  sizeof(*extra) + len + 1);
            if (!extra)
               m->rar_listing = false; /* fall back to a fresh listing */
            else
            {
               extra->next   = NULL;
               extra->before = m->count;
               memcpy(extra + 1, name, len + 1);
               *tail = extra;
               tail  = &extra->next;
            }
         }
         continue;
      }
      if (first)
      {
         m->first_crc  = w->userdata.crc;
         m->first_size = w->userdata.size;
         strlcpy(m->first_ext, path_get_extension(name),
               sizeof(m->first_ext));
         first         = false;
      }
      if (m->count == cap)
      {
         size_t ncap = cap * 2;
         scan_member_t *tmp;
         if (m->list == &m->first_member)
         {
            /* The directory count is a hint, including folders. */
            if (w->state.step_total > ncap)
               ncap = w->state.step_total > 64 ? 64 : w->state.step_total;
            tmp = (scan_member_t*)malloc(ncap * sizeof(*tmp));
            if (tmp)
               tmp[0] = m->first_member;
         }
         else
            tmp = (scan_member_t*)realloc(m->list, ncap * sizeof(*tmp));
         if (!tmp)
         {
            ok = false;
            break;
         }
         m->list = tmp;
         cap     = ncap;
      }
      if (used + len + 1 > names_cap)
      {
         size_t ncap = names_cap * 2;
         char  *tmp;
         while (ncap < used + len + 1)
            ncap *= 2;
         if (m->names == m->first_name)
         {
            tmp = (char*)malloc(ncap);
            if (tmp && used)
               memcpy(tmp, m->first_name, used);
         }
         else
            tmp = (char*)realloc(m->names, ncap);
         if (!tmp)
         {
            ok = false;
            break;
         }
         m->names  = tmp;
         names_cap = ncap;
      }
      memcpy(m->names + used, name, len + 1);
      m->list[m->count].size = w->userdata.size;
      m->list[m->count].name = used;
      m->list[m->count].crc  = w->userdata.crc;
      m->list[m->count].ext_state   = SCAN_EXT_UNCHECKED;
      m->list[m->count].ext_offset  = 0;
      m->list[m->count].in_fp = w->userdata.size
            && !(len >= 4 && name[len - 4] == '.'
               && (   string_is_equal_noncase(name + len - 3, "cue")
                   || string_is_equal_noncase(name + len - 3, "gdi")));
      if (w->userdata.crc)
      {
         m->has_crc = true;
         /* Collapse runs before sizing the CRC array. The sorted pass
          * still removes duplicates separated by other CRCs. */
         if (m->list[m->count].in_fp)
         {
            m->list[m->count].in_fp = w->userdata.crc != prev_crc;
            fp_count += m->list[m->count].in_fp;
            prev_crc = w->userdata.crc;
         }
      }
      else if (w->userdata.size)
      {
         m->missing_crc = true;
         /* Sheets need expansion too, but do not enter the fingerprint. */
         if (m->list[m->count].in_fp)
            skip_fp = true;
      }
      m->list[m->count].hit_db   = 0;
      m->list[m->count].hit_name = NULL;
      m->list[m->count].hit_crc  = 0;
      m->list[m->count].hit      = false;
      m->list[m->count].hit_arc  = false;
      m->count++;
      used += len + 1;
   }
   if (w)
      file_archive_parse_file_iterate_stop(&w->state);
   if (!ok)
   {
      task_database_members_free(m);
      return NULL;
   }
   /* Keep the optional fingerprint within the signed object-size
    * limit before sizing either borrowed storage or a heap buffer. */
   if (!skip_fp && fp_count && fp_count <= SIZE_MAX / 2 / sizeof(uint32_t))
   {
      /* No more members or names are appended. Lend their unused tails
       * and the closed iterator until the fingerprint is complete. */
      uint8_t *spare = (uint8_t*)(m->list + m->count);
      size_t spare_size = (cap - m->count) * sizeof(*m->list);
      uint8_t *name_spare = (uint8_t*)m->names + used;
      size_t name_size = names_cap - used;
      size_t name_pad = (sizeof(size_t) - (uintptr_t)name_spare % sizeof(size_t))
         % sizeof(size_t);
      size_t crc_bytes = fp_count * sizeof(uint32_t);
      size_t reserved = (crc_bytes + sizeof(size_t) - 1)
         / sizeof(size_t) * sizeof(size_t);
      uint32_t *crcs = (uint32_t*)w;
      void *sort_scratch = spare;
      size_t sort_size = spare_size;
      void *other_scratch = NULL;
      size_t other_size = 0;
      bool allocated = false;
      if (name_pad <= name_size)
      {
         other_scratch = name_spare + name_pad;
         other_size = name_size - name_pad;
      }
      if (other_size > spare_size)
      {
         other_scratch = spare;
         other_size = spare_size;
         spare = name_spare + name_pad;
         spare_size = name_size - name_pad;
         sort_scratch = spare;
         sort_size = spare_size;
      }
      if (fp_count > sizeof(*w) / sizeof(*crcs))
      {
         if (spare_size >= crc_bytes)
         {
            crcs = (uint32_t*)spare;
            sort_scratch = NULL;
            sort_size = 0;
            if (reserved <= spare_size)
            {
               sort_scratch = spare + reserved;
               sort_size = spare_size - reserved;
            }
         }
         else
         {
            crcs = (uint32_t*)malloc(crc_bytes);
            allocated = true;
         }
      }
      else if (reserved <= sizeof(*w) && sizeof(*w) - reserved > sort_size)
      {
         sort_scratch = (uint8_t*)w + reserved;
         sort_size = sizeof(*w) - reserved;
      }
      /* The CRC input used at most one tail; the other is still free. */
      if (other_size > sort_size)
      {
         sort_scratch = other_scratch;
         sort_size = other_size;
      }
      if (crcs)
         m->set_fp = task_database_members_fp(m, crcs, sort_scratch, sort_size);
      if (allocated)
         free(crcs);
   }

   return m;
#else
   (void)path;
   (void)scratch;
   return NULL;
#endif
}

static void task_database_crc_close(database_state_handle_t *db_state)
{
   if (db_state->crc_fd)
   {
      intfstream_close(db_state->crc_fd);
      free(db_state->crc_fd);
      db_state->crc_fd = NULL;
   }
   db_state->crc_done = false;
}

/* No serial, CRC, size or pass of one file is left for the next. */
static void task_database_crc_reset(database_state_handle_t *db_state)
{
   task_database_crc_close(db_state);
   db_state->console_pkg = false;
   db_state->serial[0]    = '\0';
   db_state->crc          = 0;
   db_state->archive_crc  = 0;
   db_state->size         = 0;
   db_state->archive_size = 0;
   db_state->crc_pass     = DB_CRC_PASS_FILE;
   db_state->whole_done   = false;
   db_state->member_hit   = false;
   db_state->whole_asked  = false;
   task_database_members_free(db_state->members);
   db_state->members      = NULL;
   db_state->member_next  = 0;
}

/* @m, which may be NULL, is the file's directory: its first member's
 * stored CRC and size are the member pass's. */
static void task_database_members_install(database_state_handle_t *db_state,
      scan_members_t *m)
{
   task_database_members_free(db_state->members);
   db_state->members     = m;
   db_state->member_next = 0;
   db_state->crc         = m ? m->first_crc  : 0;
   db_state->size        = m ? m->first_size : 0;
}

/* Opens @name's CRC span for task_database_crc_step() to hash over
 * the steps that follow, and records its size. */
static bool task_database_crc_begin(database_state_handle_t *db_state,
      const char *name, enum task_database_crc_kind kind,
      enum db_crc_dest dest, enum db_crc_fail fail)
{
   uint64_t size = 0;

   task_database_crc_close(db_state);
   if (!(db_state->crc_fd = task_database_crc_open(name, kind,
         &db_state->crc_left, &size)))
      return false;
   db_state->crc_acc           = 0;
   db_state->crc_dest          = (uint8_t)dest;
   db_state->crc_fail          = (uint8_t)fail;
   db_state->crc_claim_pending = 1;
   if (dest == DB_CRC_DEST_ARCHIVE)
      db_state->archive_size = size;
   else
      db_state->size         = size;
   return true;
}

/* Hashes up to one quantum of @fd's span.  -1 on a failed read (a span
 * that ends early is one), 1 at the end of the span, else 0. */
static int task_database_crc_quantum(intfstream_t *fd, int64_t *left,
      uint32_t *acc)
{
   size_t  want = SCAN_CRC_QUANTUM;
   int64_t got  = 0;

   if (*left >= 0 && *left < (int64_t)want)
      want = (size_t)*left;
   if (want)
      got = intfstream_crc_step(fd, acc, want);
   if (got < 0 || (got == 0 && *left > 0))
      return -1;
   if (*left > 0)
      *left -= got;
   return (got == 0 || *left == 0) ? 1 : 0;
}

/* One quantum always, then more while the window lasts.  At the end
 * of the span the lookup runs on the next step. */
static enum scan_verdict task_database_crc_step(
      database_state_handle_t *db_state, nbio_budget_t *b)
{
   for (;;)
   {
      int rv = task_database_crc_quantum(db_state->crc_fd,
            &db_state->crc_left, &db_state->crc_acc);

      if (rv < 0)
      {
         task_database_crc_close(db_state);
         if (db_state->crc_fail == DB_CRC_FAIL_ERROR)
            return SCAN_VERDICT_ERROR;
         db_state->crc      = 0;
         db_state->crc_done = true;
         return SCAN_VERDICT_CONTINUE;
      }
      if (rv > 0)
         break;
      if (!task_nbio_slice_within_budget(b, 0, 0))
         return SCAN_VERDICT_CONTINUE;
   }

   if (db_state->crc_dest == DB_CRC_DEST_ARCHIVE)
      db_state->archive_crc = db_state->crc_acc;
   else
      db_state->crc         = db_state->crc_acc;
   task_database_crc_close(db_state);
   db_state->crc_done = true;
   return SCAN_VERDICT_CONTINUE;
}

#ifdef SCAN_HAVE_READERS
static void scan_readers_unref(scan_readers_t *blk)
{
   size_t i;

   if (retro_atomic_fetch_sub_int(&blk->refs, 1) != 1)
      return;
   if (blk->win)
      for (i = 0; i < blk->window; i++)
         task_database_members_free(blk->win[i].members);
   free(blk->win);
   free(blk);
}

static void scan_readers_wake(scan_readers_t *blk)
{
   unsigned r;

   for (r = 0; r < blk->count; r++)
      task_queue_wake(blk->idents[r]);
}

/* No I/O: a plain path, or with an SMB client an smb:// one (its VFS
 * pools connections), that the default or the archive branch would
 * CRC whole. */
static bool scan_reader_eligible(const char *path)
{
   if (   !path
#ifdef HAVE_SMBCLIENT
       || (   strstr(path, "://")
           && !string_starts_with_size(path, "smb://",
                 STRLEN_CONST("smb://")))
#else
       || strstr(path, "://")
#endif
       || strlen(path) >= PATH_MAX_LENGTH
       || path_contains_compressed_file(path))
      return false;
   switch (extension_to_file_type(path_get_extension(path)))
   {
      case FILE_TYPE_NONE:
#ifdef HAVE_COMPRESSION
      case FILE_TYPE_COMPRESSED:
#endif
         return true;
      default:
         break;
   }
   return false;
}

/* One of the whole reads ahead the scan granted, if any are left. */
static bool scan_reader_credit(scan_readers_t *blk)
{
   int n;

   while ((n = retro_atomic_load_acquire_int(&blk->whole_ahead)) > 0)
      if (retro_atomic_cas_int(&blk->whole_ahead, n, n - 1))
         return true;
   return false;
}

/* While whole reads ahead are granted, a slot that holds only an
 * archive's directory, taken back to read whole: the next from the
 * scan's on, in order, then this reader's last (it may have missed the
 * grant). */
static bool scan_reader_rearm(scan_reader_t *rd)
{
   scan_readers_t *blk = rd->blk;

   while (retro_atomic_load_acquire_int(&blk->whole_ahead) > 0)
   {
      scan_slot_t *slot = rd->own;
      int          k    = retro_atomic_load_acquire_int(&blk->rearm);

      if (k < retro_atomic_load_acquire_int(&blk->claim))
      {
         if (!retro_atomic_cas_int(&blk->rearm, k, k + 1))
            continue;
         slot = &blk->win[(size_t)k % blk->window];
      }
      else if (!slot)
         return false;
      else
         rd->own = NULL;
      if (!retro_atomic_cas_int(&slot->state, SCAN_SLOT_MEMBER_OK,
            SCAN_SLOT_IN_FLIGHT))
         continue;
      /* The slot first, then a credit: with none left it goes back. */
      if (scan_reader_credit(blk))
      {
         rd->slot = slot;
         return true;
      }
      retro_atomic_store_release_int(&slot->state, SCAN_SLOT_MEMBER_OK);
      task_queue_wake(blk->ident);
   }
   return false;
}

/* The next filled slot, in order; one the scan took back is passed
 * over.  One to take back comes first.  False when none is filled. */
static bool scan_reader_claim(scan_reader_t *rd)
{
   scan_readers_t *blk = rd->blk;

   if (scan_reader_rearm(rd))
      return true;
   for (;;)
   {
      int          c = retro_atomic_load_acquire_int(&blk->claim);
      scan_slot_t *slot;

      if (c >= retro_atomic_load_seq_cst_int(&blk->filled))
         return false;
      if (!retro_atomic_cas_int(&blk->claim, c, c + 1))
         continue;
      slot = &blk->win[(size_t)c % blk->window];
      if (retro_atomic_cas_int(&slot->state, SCAN_SLOT_READY,
            SCAN_SLOT_IN_FLIGHT))
      {
         rd->slot = slot;
         return true;
      }
   }
}

/* Wakes the scan, which may be parked on this file. */
static void scan_reader_publish(scan_reader_t *rd, int state)
{
   if (rd->fd)
   {
      intfstream_close(rd->fd);
      free(rd->fd);
      rd->fd = NULL;
   }
   if (state == SCAN_SLOT_OK)
      rd->slot->crc = rd->acc;
   retro_atomic_store_release_int(&rd->slot->state, state);
   rd->slot = NULL;
   task_queue_wake(rd->blk->ident);
}

/* A file in hand goes back as FAIL, for the scan to read. */
static void scan_reader_leave(scan_reader_t *rd)
{
   scan_readers_t *blk = rd->blk;

   if (rd->slot)
      scan_reader_publish(rd, SCAN_SLOT_FAIL);
   if (rd->parked)
      retro_atomic_fetch_sub_int(&blk->idle, 1);
   retro_atomic_fetch_add_seq_cst_int(&blk->live, -1);
   /* With none left, the scan reads what was filled. */
   task_queue_wake(blk->ident);
   rd->gone = true;
}

/* Where every reader drops its share: at its retirement, or on the
 * worker a queue deinit left it behind on, once its read returns. */
static void scan_reader_cleanup(retro_task_t *task)
{
   scan_reader_t *rd = (scan_reader_t*)task->state;

   if (!rd->gone)
      scan_reader_leave(rd);
   free(rd->members_walk);
   rd->members_walk = NULL;
   scan_readers_unref(rd->blk);
}

/* One call: a claim and the open, or one quantum of the file in hand.
 * Leaves on quit, on cancel and off the threaded queue (whose
 * unthreaded runner would run it on the main thread). */
static void scan_reader_handler(retro_task_t *task)
{
   scan_reader_t  *rd  = (scan_reader_t*)task->state;
   scan_readers_t *blk = rd->blk;
   int             rv;

   if (rd->parked)
   {
      rd->parked = false;
      retro_atomic_fetch_sub_int(&blk->idle, 1);
   }
   if (   retro_atomic_load_acquire_int(&blk->quit)
       || !task_queue_is_threaded()
       || (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
      goto leave;
   if (!rd->slot)
   {
      uint64_t size = 0;

      if (!scan_reader_claim(rd))
      {
         /* seq_cst both ways with the scan's fill: it sees this reader
          * idle and wakes it, or this sees the fill. */
         retro_atomic_fetch_add_seq_cst_int(&blk->idle, 1);
         rd->parked = true;
         if (!scan_reader_claim(rd))
         {
            task_queue_park(task, SCAN_READER_PARK_USEC);
            return;
         }
         rd->parked = false;
         retro_atomic_fetch_sub_int(&blk->idle, 1);
      }
      /* One taken back has its directory. */
      if (rd->slot->archive && !rd->slot->members)
      {
         scan_members_t *m = task_database_members_read(rd->slot->path,
               &rd->members_walk);

         rd->slot->members = m;
         /* Over the cutoff the scan reads it if it must: no grant is
          * spent on it. */
         if (m && m->file_size > SCAN_READER_CUTOFF)
         {
            rd->slot->size = m->file_size;
            scan_reader_publish(rd, SCAN_SLOT_BIG);
            return;
         }
         /* Only the directory unless a whole read is granted, or it is
          * a TorrentZip set of several members while a database opens
          * zip and none of those carries fingerprints: the scan reads
          * it whole if its passes ask for that. */
         if (   m
             && !(   m->torrentzip && m->count > 1
                  && retro_atomic_load_acquire_int(&blk->tz_whole))
             && !scan_reader_credit(blk))
         {
            rd->own = rd->slot;
            scan_reader_publish(rd, SCAN_SLOT_MEMBER_OK);
            return;
         }
      }
      if (!(rd->fd = task_database_crc_open(rd->slot->path,
            TASK_DATABASE_CRC_FILE, &rd->left, &size)))
      {
         scan_reader_publish(rd, SCAN_SLOT_FAIL);
         return;
      }
      rd->slot->size = size;
      rd->acc        = 0;
      if (size > SCAN_READER_CUTOFF)
      {
         scan_reader_publish(rd, SCAN_SLOT_BIG);
         return;
      }
   }
   if ((rv = task_database_crc_quantum(rd->fd, &rd->left, &rd->acc)))
      scan_reader_publish(rd, rv > 0 ? SCAN_SLOT_OK : SCAN_SLOT_FAIL);
   return;
leave:
   scan_reader_leave(rd);
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

/* How many readers scan_readers_start() pushes: none below 2. */
static unsigned scan_readers_wanted(void)
{
   unsigned n = cpu_features_get_core_amount();

   if (n > SCAN_READERS_MAX)
      n = SCAN_READERS_MAX;
   if (n < 2 || !task_queue_is_threaded())
      return 0;
   return n;
}

static bool task_database_opens_archive_ext(manual_scan_handle_t *_db,
      database_state_handle_t *db_state, size_t i, const char *ext);

/* The cores claiming database @i open zip. */
static bool scan_readers_opens_zip(manual_scan_handle_t *manual_scan,
      size_t i)
{
   return task_database_opens_archive_ext(manual_scan, &manual_scan->state,
         i, "zip");
}

/* Some database opens zip and none of those may match a set by its
 * fingerprint: a TorrentZip set of several members is then read whole
 * with no grant, as its own CRC may be asked. */
static bool scan_readers_tz_free(manual_scan_handle_t *manual_scan)
{
   database_state_handle_t *st = &manual_scan->state;
   size_t                   i;

   if (!st->list || !st->claim_exts || manual_scan->setfp_keyed)
      return false;
   for (i = 0; i < st->list->size; i++)
      if (scan_readers_opens_zip(manual_scan, i))
         return true;
   return false;
}

/* Readers pushed are kept when a later push fails.  Tried once per
 * scan. */
static void scan_readers_start(retro_task_t *task,
      manual_scan_handle_t *manual_scan)
{
   scan_readers_t *blk;
   size_t          i;
   size_t          bytes;
   unsigned        n = scan_readers_wanted();
   unsigned        r;

   manual_scan->readers_tried = true;
   if (!n)
      return;
   if (!(blk = (scan_readers_t*)calloc(1, sizeof(*blk))))
      return;
   retro_atomic_int_init(&blk->refs, 1);
   blk->window = n * SCAN_READER_DEPTH;
   /* Slot descriptors and reader IDs are initialized before publishing.
    * Path bytes share their allocation and are filled by the scan. */
   if (blk->window > ((size_t)-1 - n * sizeof(*blk->idents)) /
         (sizeof(*blk->win) + PATH_MAX_LENGTH))
   {
      scan_readers_unref(blk);
      return;
   }
   bytes = blk->window * (sizeof(*blk->win) + PATH_MAX_LENGTH)
      + n * sizeof(*blk->idents);
   if (!(blk->win = (scan_slot_t*)malloc(bytes)))
   {
      scan_readers_unref(blk);
      return;
   }
   blk->idents = (uint32_t*)(blk->win + blk->window);
   blk->paths = (char*)(blk->idents + n);
   memset(blk->win, 0, blk->window * sizeof(*blk->win) + n * sizeof(*blk->idents));
   for (i = 0; i < blk->window; i++)
   {
      blk->win[i].path = blk->paths + i * PATH_MAX_LENGTH;
      retro_atomic_int_init(&blk->win[i].state, SCAN_SLOT_EMPTY);
   }
   blk->ident = task->ident;
   blk->fill  = manual_scan->content_list_index;
   blk->tz_free = scan_readers_tz_free(manual_scan);
   retro_atomic_int_init(&blk->tz_whole, blk->tz_free);
   retro_atomic_int_init(&blk->filled, 0);
   retro_atomic_int_init(&blk->claim,  0);
   retro_atomic_int_init(&blk->idle,   0);
   retro_atomic_int_init(&blk->quit,   0);
   retro_atomic_int_init(&blk->whole_ahead, 0);
   retro_atomic_int_init(&blk->rearm,  0);
   retro_atomic_int_init(&blk->live,   (int)n);
   retro_atomic_int_init(&blk->refs,   (int)n + 1);
   for (r = 0; r < n; r++)
   {
      retro_task_t *rt = task_init_with_state(sizeof(scan_reader_t));
      scan_reader_t *rd;

      if (!rt)
         break;
      rd = (scan_reader_t*)rt->state;
      memset(rd, 0, sizeof(*rd));
      rd->blk              = blk;
      rt->handler          = scan_reader_handler;
      rt->cleanup          = scan_reader_cleanup;
      rt->parallel_workers = n;
      task_set_flags(rt, RETRO_TASK_FLG_PARALLEL
            | RETRO_TASK_FLG_DETACHABLE | RETRO_TASK_FLG_MUTE, true);
      blk->idents[r]       = rt->ident;
      /* A refused task is still ours. */
      if (!task_queue_push(rt))
      {
         free(rt);
         break;
      }
      blk->count++;
   }
   for (; r < n; r++)
   {
      retro_atomic_fetch_add_int(&blk->live, -1);
      scan_readers_unref(blk);
   }
   if (!blk->count)
   {
      scan_readers_unref(blk);
      return;
   }
   manual_scan->readers = blk;
}

/* The scan lets go: each reader leaves at its next call.  Idempotent. */
static void scan_readers_stop(manual_scan_handle_t *manual_scan)
{
   scan_readers_t *blk = manual_scan->readers;

   if (!blk)
      return;
   manual_scan->readers = NULL;
   retro_atomic_store_release_int(&blk->quit, 1);
   scan_readers_wake(blk);
   scan_readers_unref(blk);
}

/* Free slots take the eligible files of the window ahead, in list
 * order.  None while the scan is on a cue or gdi: those sort first
 * (manual_content_scan_sort_disc_first()), and each prunes its tracks
 * when the scan reaches it. */
static void scan_readers_fill(manual_scan_handle_t *manual_scan)
{
   scan_readers_t     *blk   = manual_scan->readers;
   struct scan_paths *list  = manual_scan->content_list;
   int                 added = 0;
   size_t              end;

   if (!blk || blk->off)
      return;
   if (   !task_queue_is_threaded()
       || retro_atomic_load_seq_cst_int(&blk->live) <= 0)
   {
      blk->off = true;
      return;
   }
   if (manual_scan->content_list_index < list->size)
      switch (extension_to_file_type(path_get_extension(
            list->rows[manual_scan->content_list_index].path)))
      {
         case FILE_TYPE_CUE:
         case FILE_TYPE_GDI:
            return;
         default:
            break;
      }
   end = manual_scan->content_list_index + blk->window;
   if (end > list->size)
      end = list->size;
   if (blk->fill < manual_scan->content_list_index)
      blk->fill = manual_scan->content_list_index;
   while (blk->fill < end && blk->seq - blk->take < blk->window)
   {
      const char *path = list->rows[blk->fill].path;

      if (scan_reader_eligible(path))
      {
         scan_slot_t *slot = &blk->win[blk->seq % blk->window];

         slot->index      = blk->fill;
         slot->size       = 0;
         slot->crc        = 0;
         slot->archive    = extension_to_file_type(path_get_extension(path))
               == FILE_TYPE_COMPRESSED;
         /* A copy: the list moves and is pruned under the readers. */
         strlcpy(slot->path, path, PATH_MAX_LENGTH);
         retro_atomic_store_release_int(&slot->state, SCAN_SLOT_READY);
         blk->seq++;
         added++;
      }
      blk->fill++;
   }
   if (!added)
      return;
   /* seq_cst: see scan_reader_handler(). */
   retro_atomic_fetch_add_seq_cst_int(&blk->filled, added);
   if (retro_atomic_load_seq_cst_int(&blk->idle) > 0)
      scan_readers_wake(blk);
}

/* File content_list_index's result, at its own place only: an OK one
 * leaves the state a finished stepped CRC leaves.  The slots up to it
 * go back for refilling; a READY one is the readers' until they are
 * off. */
static enum scan_take scan_readers_take(manual_scan_handle_t *manual_scan,
      database_state_handle_t *db_state, database_info_handle_t *db,
      const char *name)
{
   scan_readers_t *blk = manual_scan->readers;
   size_t          i   = manual_scan->content_list_index;

   if (!blk)
      return SCAN_TAKE_NONE;
   while (blk->take != blk->seq)
   {
      scan_slot_t *slot = &blk->win[blk->take % blk->window];
      int          state;

      if (slot->index > i)
         break;
      state = retro_atomic_load_acquire_int(&slot->state);
      if (state == SCAN_SLOT_IN_FLIGHT)
         return SCAN_TAKE_WAIT;
      if (state == SCAN_SLOT_READY)
      {
         if (   !blk->off
             || !retro_atomic_cas_int(&slot->state, SCAN_SLOT_READY,
                  SCAN_SLOT_EMPTY))
            return SCAN_TAKE_WAIT;
         state = SCAN_SLOT_EMPTY;
      }
      /* A reader may take it back to read whole. */
      if (   state == SCAN_SLOT_MEMBER_OK
          && !retro_atomic_cas_int(&slot->state, SCAN_SLOT_MEMBER_OK,
               SCAN_SLOT_EMPTY))
         return SCAN_TAKE_WAIT;
      blk->take++;
      if (   slot->index == i
          && (state == SCAN_SLOT_OK || state == SCAN_SLOT_MEMBER_OK))
      {
         if (slot->archive)
         {
            scan_members_t *m = slot->members;

            slot->members      = NULL;
            task_database_members_install(db_state, m);
            db_state->crc_pass = DB_CRC_PASS_MEMBER;
            if (state == SCAN_SLOT_OK)
            {
               db_state->archive_crc  = slot->crc;
               db_state->archive_size = slot->size;
               db_state->whole_done   = true;
               /* No directory: only its own can match. */
               if (!m)
                  db_state->crc_pass  = DB_CRC_PASS_WHOLE;
            }
         }
         else
         {
            db_state->serial[0] = '\0';
            db_state->crc       = slot->crc;
            db_state->size      = slot->size;
         }
         db_state->crc_done = true;
         db->type           = DATABASE_TYPE_CRC_LOOKUP;
         retro_atomic_store_release_int(&slot->state, SCAN_SLOT_EMPTY);
         return SCAN_TAKE_DONE;
      }
      /* The scan reads it itself: its directory is in. */
      if (slot->index == i && slot->archive && slot->members)
      {
         task_database_members_install(db_state, slot->members);
         slot->members = NULL;
      }
      task_database_members_free(slot->members);
      slot->members = NULL;
      retro_atomic_store_release_int(&slot->state, SCAN_SLOT_EMPTY);
      if (slot->index == i)
         break;
   }
   /* The task reads it: not a reader too. */
   if (blk->fill <= i)
      blk->fill = i + 1;
   return SCAN_TAKE_NONE;
}

/* Adds whole reads ahead, up to SCAN_READER_AHEAD_MAX.  With some
 * granted, readers also take back what they have only the member CRC
 * of, from the scan's next file on; any parked on a full window
 * wake. */
static void scan_readers_grant(scan_readers_t *blk, int add)
{
   int had, n;

   /* Readers only take: a count of 0 stays 0 until this adds. */
   do
   {
      had = retro_atomic_load_acquire_int(&blk->whole_ahead);
      if (had >= SCAN_READER_AHEAD_MAX)
         return;
      n   = had + add;
      if (n > SCAN_READER_AHEAD_MAX)
         n = SCAN_READER_AHEAD_MAX;
      /* Before the count: a reader that sees it sees the cursor. */
      if (!had)
         retro_atomic_store_release_int(&blk->rearm, (int)blk->take);
   } while (!retro_atomic_cas_int(&blk->whole_ahead, had, n));
   if (!had)
      scan_readers_wake(blk);
}

/* An archive matched whole grants the readers whole reads ahead,
 * twice the last match's, up to SCAN_READER_AHEAD_MAX; any other
 * archive verdict takes back what is left. */
static void scan_readers_whole_ahead(manual_scan_handle_t *manual_scan,
      int whole)
{
   scan_readers_t       *blk = manual_scan->readers;
   const scan_members_t *m   = manual_scan->state.members;

   if (!blk)
      return;
   /* A TorrentZip set its sizes kept from a whole read: the readers'
    * whole reads of the next ones would be dropped. */
   if (m && m->torrentzip && m->count > 1 && blk->tz_free)
      retro_atomic_store_release_int(&blk->tz_whole,
            manual_scan->state.whole_asked);
   if (!whole)
   {
      blk->grant = 0;
      if (retro_atomic_load_acquire_int(&blk->whole_ahead))
         retro_atomic_store_release_int(&blk->whole_ahead, 0);
      return;
   }
   blk->grant = blk->grant ? blk->grant * 2 : 1;
   if (blk->grant > SCAN_READER_AHEAD_MAX)
      blk->grant = SCAN_READER_AHEAD_MAX;
   scan_readers_grant(blk, (int)blk->grant);
}

/* While the scan walks a database in a member pass mid match streak,
 * the readers may read whole up to the cap.  The streak's grant is
 * left as it is. */
static void scan_readers_top_up(manual_scan_handle_t *manual_scan)
{
   scan_readers_t *blk = manual_scan->readers;

   if (blk && blk->grant)
      scan_readers_grant(blk, SCAN_READER_AHEAD_MAX);
}
#endif

static void task_database_index_close(database_state_handle_t *db_state)
{
   database_info_index_job_free(db_state->index_job);
   db_state->index_job   = NULL;
   db_state->index_ready = false;
}

/* Begins the current database's index build, or takes what it built.
 * False while it runs: the caller returns SCAN_VERDICT_CONTINUE, the
 * steps that follow run the build, and the caller comes back here for
 * it.  A build that cannot begin gives nothing, as a failed one.  In
 * the set_fp pass, @crc is keyed on the set fingerprints instead. */
static bool task_database_index_take(database_state_handle_t *db_state,
      database_info_crc_index_t **crc,
      database_info_serial_index_t **serial, bool *has_serial)
{
   if (!db_state->index_job)
   {
      unsigned want = 0;

      if (crc)
         want |= DATABASE_INFO_INDEX_CRC;
      if (crc && db_state->crc_pass == DB_CRC_PASS_SETFP)
         want |= DATABASE_INFO_INDEX_SETFP;
      /* A database matched by members is never asked for its sizes,
       * and MAME's run to 100k records. */
      if (   crc
          && !(db_state->flags[db_state->list_index]
             & DB_STATE_FLAG_ARCHIVE_MEMBER))
         want |= DATABASE_INFO_INDEX_ARCHIVE_SIZES;
      if (serial)
         want |= DATABASE_INFO_INDEX_SERIAL;
      if (has_serial)
         want |= DATABASE_INFO_INDEX_HAS_SERIAL;
      if ((db_state->index_job = database_info_index_job_new(
            db_state->list->rows[db_state->list_index].path,
            db_state->index_budget, want)))
         return false;
   }
   database_info_index_job_finish(db_state->index_job, crc, serial,
         has_serial);
   db_state->index_job   = NULL;
   db_state->index_ready = false;
   return true;
}

/* One unit of the build always, then more while the window lasts. */
static enum scan_verdict task_database_index_step(
      database_state_handle_t *db_state, nbio_budget_t *b)
{
   while (!database_info_index_job_step(db_state->index_job,
            SCAN_INDEX_RECORDS, SCAN_INDEX_ENTRIES))
      if (!task_nbio_slice_within_budget(b, 0, 0))
         return SCAN_VERDICT_CONTINUE;
   db_state->index_ready = true;
   return SCAN_VERDICT_CONTINUE;
}

/* Keeps database @i's fingerprint index, NULL when it carries no
 * fingerprint or its build was refused, and charges it to the
 * budget. */
static void task_database_setfp_keep(database_state_handle_t *db_state,
      size_t i, database_info_crc_index_t *fi)
{
   if (fi && !database_info_crc_index_count(fi))
   {
      database_info_crc_index_free(fi);
      fi = NULL;
   }
   if (fi)
   {
      size_t used = database_info_crc_index_bytes(fi);
      db_state->index_budget = (used < db_state->index_budget)
         ? db_state->index_budget - used : 0;
   }
   db_state->setfp_index[i]  = fi;
   db_state->flags[i]       |= DB_STATE_FLAG_SETFP_CHECKED;
}

#ifdef SCAN_HAVE_READERS
/* Before the readers start, the fingerprint index of each database
 * whose cores open zip, so that they know whether a TorrentZip set may
 * match without its own CRC.  A refused build counts as none: that
 * database can match such a set only by its CRC, read whole.  False
 * while a build runs. */
static bool task_database_setfp_eager(manual_scan_handle_t *manual_scan,
      nbio_budget_t *b)
{
   database_state_handle_t *st = &manual_scan->state;

   if (!st->list || !st->claim_exts || !scan_readers_wanted())
      return true;
   for (; manual_scan->setfp_next < st->list->size;
         manual_scan->setfp_next++)
   {
      size_t                     i  = manual_scan->setfp_next;
      database_info_crc_index_t *fi = NULL;

      if (   (st->flags[i] & DB_STATE_FLAG_SETFP_CHECKED)
          || !scan_readers_opens_zip(manual_scan, i))
         continue;
      if (!manual_scan->setfp_job && st->index_budget)
         manual_scan->setfp_job = database_info_index_job_new(
               st->list->rows[i].path, st->index_budget,
               DATABASE_INFO_INDEX_CRC | DATABASE_INFO_INDEX_SETFP);
      if (manual_scan->setfp_job)
      {
         while (!database_info_index_job_step(manual_scan->setfp_job,
                  SCAN_INDEX_RECORDS, SCAN_INDEX_ENTRIES))
            if (!task_nbio_slice_within_budget(b, 0, 0))
               return false;
         database_info_index_job_finish(manual_scan->setfp_job, &fi,
               NULL, NULL);
         manual_scan->setfp_job = NULL;
      }
      if (fi && database_info_crc_index_count(fi))
         manual_scan->setfp_keyed = true;
      task_database_setfp_keep(st, i, fi);
   }
   return true;
}
#endif

static int task_database_iterate_playlist(
      manual_scan_handle_t *_db,
      database_state_handle_t *db_state,
      database_info_handle_t *db, const char *name)
{
   db_state->regions       = 0;
   db_state->wiiu          = false;
   db_state->wiiu_maker[0] = '\0';
   switch (extension_to_file_type(path_get_extension(name)))
   {
      case FILE_TYPE_COMPRESSED:
#ifdef HAVE_COMPRESSION
         db->type           = DATABASE_TYPE_CRC_LOOKUP;
         db_state->crc_pass = DB_CRC_PASS_MEMBER;
         break;
#else
         break;
#endif
      case FILE_TYPE_CUE:
         task_database_cue_prune(_db->content_list, name);
         db_state->serial[0] = '\0';
         if (task_database_cue_get_serial(name, db_state->serial,
             sizeof(db_state->serial),&db_state->size))
            db->type = DATABASE_TYPE_SERIAL_LOOKUP;
         else
         {
            db->type = DATABASE_TYPE_CRC_LOOKUP;
            db_state->serial[0] = '\0';
            RARCH_DBG("[Scanner] CUE file serial not detected, fallback to crc.\n");
            return task_database_crc_begin(db_state, name,
                  TASK_DATABASE_CRC_CUE, DB_CRC_DEST_FILE, DB_CRC_FAIL_ERROR);
         }
         break;
      case FILE_TYPE_GDI:
         gdi_prune(_db->content_list, name);
         db_state->serial[0] = '\0';
         if (task_database_gdi_get_serial(name, db_state->serial, 
             sizeof(db_state->serial),&db_state->size))
            db->type = DATABASE_TYPE_SERIAL_LOOKUP;
         else
         {
            db->type = DATABASE_TYPE_CRC_LOOKUP;
            db_state->serial[0] = '\0';
            RARCH_DBG("[Scanner] GDI file serial not detected, fallback to crc.\n");
            return task_database_crc_begin(db_state, name,
                  TASK_DATABASE_CRC_GDI, DB_CRC_DEST_FILE, DB_CRC_FAIL_ERROR);
         }
         break;
      /* Consider WBFS, RVZ and WIA files similar to ISO files. */
      case FILE_TYPE_WBFS:
      case FILE_TYPE_RVZ:
      case FILE_TYPE_WIA:
         db_state->serial[0] = '\0';
         intfstream_file_get_serial(name, 0, INT64_MAX, db_state->serial, sizeof(db_state->serial),&db_state->size);
         db->type            =  DATABASE_TYPE_SERIAL_LOOKUP;
         break;
      case FILE_TYPE_CISO:
         db_state->serial[0] = '\0';
         task_database_ciso_get_serial(name, db_state->serial, sizeof(db_state->serial),&db_state->size);
         db->type            =  DATABASE_TYPE_SERIAL_LOOKUP;
         break;
      case FILE_TYPE_ISO:
         db_state->serial[0] = '\0';
         db->type            =  DATABASE_TYPE_SERIAL_LOOKUP_SIZEHINT;
         /* A Wii U disc, then an Xbox one, is looked for only when
          * nothing else is found, so other discs read nothing more for
          * them. The size says nothing: an XISO is trimmed, and a Wii U
          * database has no sizes. */
         if (!intfstream_file_get_serial(name, 0, INT64_MAX, db_state->serial, sizeof(db_state->serial),&db_state->size))
         {
            if (task_database_wiiu_get_serial(name, db_state->serial, sizeof(db_state->serial),&db_state->size))
            {
               db_state->wiiu = true;
               db->type       = DATABASE_TYPE_SERIAL_LOOKUP;
            }
            else if (task_database_xbox_get_serial(name, true, db_state->serial, sizeof(db_state->serial),&db_state->size,&db_state->regions))
               db->type       = DATABASE_TYPE_SERIAL_LOOKUP;
         }
         break;
      case FILE_TYPE_XISO:
         db_state->serial[0] = '\0';
         task_database_xbox_get_serial(name, true, db_state->serial, sizeof(db_state->serial),&db_state->size,&db_state->regions);
         db->type            =  DATABASE_TYPE_SERIAL_LOOKUP;
         break;
      case FILE_TYPE_WUD:
         db_state->serial[0] = '\0';
         db_state->wiiu      = task_database_wiiu_get_serial(name, db_state->serial, sizeof(db_state->serial),&db_state->size) != 0;
         db->type            =  DATABASE_TYPE_SERIAL_LOOKUP;
         break;
      case FILE_TYPE_WUA:
         db_state->serial[0] = '\0';
         db_state->wiiu      = task_database_wua_get_serial(name, db_state->serial, sizeof(db_state->serial),&db_state->size,db_state->wiiu_maker) != 0;
         db->type            =  DATABASE_TYPE_SERIAL_LOOKUP;
         break;
      case FILE_TYPE_ZAR:
         db_state->serial[0] = '\0';
         task_database_zar_get_serial(name, db_state->serial, sizeof(db_state->serial),&db_state->size,&db_state->regions);
         db->type            =  DATABASE_TYPE_SERIAL_LOOKUP;
         break;
      /* An Xbox 360 executable or package; anything else by these names
       * (an Atari 8-bit .xex) goes on to the CRC lookup */
      case FILE_TYPE_XEX:
      case FILE_TYPE_XCP:
         db_state->serial[0] = '\0';
         if (task_database_xbox_get_serial(name, false, db_state->serial, sizeof(db_state->serial),&db_state->size,&db_state->regions))
         {
            db->type         =  DATABASE_TYPE_SERIAL_LOOKUP;
            break;
         }
         db_state->serial[0] = '\0';
         db->type            = DATABASE_TYPE_CRC_LOOKUP;
         return task_database_crc_begin(db_state, name,
               TASK_DATABASE_CRC_FILE, DB_CRC_DEST_FILE, DB_CRC_FAIL_ERROR);
      case FILE_TYPE_CHD:
         db_state->serial[0] = '\0';
         if (task_database_chd_get_serial(name, db_state->serial, sizeof(db_state->serial),&db_state->size,&db_state->regions))
            db->type         = DATABASE_TYPE_SERIAL_LOOKUP;
         else
         {
            db->type         = DATABASE_TYPE_CRC_LOOKUP;
            db_state->serial[0] = '\0';
            RARCH_DBG("[Scanner] CHD file serial not detected, fallback to crc.\n");
            return task_database_crc_begin(db_state, name,
                  TASK_DATABASE_CRC_CHD, DB_CRC_DEST_FILE, DB_CRC_FAIL_ERROR);
         }
         break;
      case FILE_TYPE_PBP:
         db_state->serial[0] = '\0';
         if (task_database_pbp_get_serial(name, db_state->serial, sizeof(db_state->serial),&db_state->size))
            db->type         = DATABASE_TYPE_SERIAL_LOOKUP;
         else
         {
            db->type         = DATABASE_TYPE_CRC_LOOKUP;
            db_state->serial[0] = '\0';
            RARCH_DBG("[Scanner] PBP file serial not detected, fallback to crc.\n");
            return task_database_crc_begin(db_state, name,
                  TASK_DATABASE_CRC_FILE, DB_CRC_DEST_FILE, DB_CRC_FAIL_ERROR);
         }
         break;
      case FILE_TYPE_3DS:
         db_state->serial[0] = '\0';
         if (task_database_3ds_get_serial(name, db_state->serial, sizeof(db_state->serial),&db_state->size))
            db->type         = DATABASE_TYPE_SERIAL_LOOKUP;
         else
         {
            db->type         = DATABASE_TYPE_CRC_LOOKUP;
            db_state->serial[0] = '\0';
            RARCH_DBG("[Scanner] 3DS file serial not detected, fallback to crc.\n");
            return task_database_crc_begin(db_state, name,
                  TASK_DATABASE_CRC_FILE, DB_CRC_DEST_FILE, DB_CRC_FAIL_ERROR);
         }
         break;
      case FILE_TYPE_VPK:
         db_state->serial[0] = '\0';
         if (task_database_vpk_get_serial(name, db_state->serial, sizeof(db_state->serial),&db_state->size))
            db->type         = DATABASE_TYPE_SERIAL_LOOKUP;
         else
         {
            db->type         = DATABASE_TYPE_CRC_LOOKUP;
            db_state->serial[0] = '\0';
            RARCH_DBG("[Scanner] VPK file serial not detected, fallback to crc.\n");
            return task_database_crc_begin(db_state, name,
                  TASK_DATABASE_CRC_FILE, DB_CRC_DEST_FILE, DB_CRC_FAIL_ERROR);
         }
         break;
      case FILE_TYPE_PKG:
         db_state->serial[0] = '\0';
         if (task_database_pkg_get_serial(name, db_state->serial,
               sizeof(db_state->serial), &db_state->size, &db_state->console_pkg))
            db->type         = DATABASE_TYPE_SERIAL_LOOKUP;
         else
         {
            db->type         = DATABASE_TYPE_CRC_LOOKUP;
            db_state->serial[0] = '\0';
            if (db_state->console_pkg)
               break;
            RARCH_DBG("[Scanner] PKG file serial not detected, fallback to crc.\n");
            return task_database_crc_begin(db_state, name,
                  TASK_DATABASE_CRC_FILE, DB_CRC_DEST_FILE, DB_CRC_FAIL_ERROR);
         }
         break;
      case FILE_TYPE_LUTRO:
         db->type            = DATABASE_TYPE_ITERATE_LUTRO;
         break;
      default:
         db_state->serial[0] = '\0';
         db->type            = DATABASE_TYPE_CRC_LOOKUP;
         return task_database_crc_begin(db_state, name,
               TASK_DATABASE_CRC_FILE, DB_CRC_DEST_FILE, DB_CRC_FAIL_ERROR);
   }

   return 1;
}
#endif

/* Private to the scan queue. A cached member carries its CRC and size
 * just past the path terminator, in the same list-owned allocation.
 * The trailer may be unaligned, so copy its fields individually. */
#define SCAN_MEMBER_WITH_CRC (-RARCH_COMPRESSED_FILE_IN_ARCHIVE)

static void append_archive_member(manual_scan_handle_t *_db,
      const char *path, size_t len, const char *name,
      uint32_t crc, uint64_t size)
{
   int type = RARCH_COMPRESSED_FILE_IN_ARCHIVE;
   size_t name_len = strlen(name);
   if (len + name_len + 1 < PATH_MAX_LENGTH)
   {
      size_t path_len = len + 1 + name_len;
      char *new_path;
      if (crc)
         type = SCAN_MEMBER_WITH_CRC;
      new_path = scan_paths_reserve(_db->content_list,
            path_len + 1 + (crc ? sizeof(crc) + sizeof(size) : 0), type);
      if (!new_path)
         return;
      memcpy(new_path, path, len);
      new_path[len] = '#';
      memcpy(new_path + len + 1, name, name_len + 1);
      if (crc)
      {
         char *meta = new_path + path_len + 1;
         memcpy(meta, &crc, sizeof(crc));
         memcpy(meta + sizeof(crc), &size, sizeof(size));
      }
   }
   else
      scan_paths_append(_db->content_list, path, type);
}

struct scan_archive_listing
{
   manual_scan_handle_t *scan;
   const char *path;
   size_t path_len;
   bool found;
};

static void scan_append_archive_name(const char *name, void *ctx)
{
   struct scan_archive_listing *listing = (struct scan_archive_listing*)ctx;
   listing->found = true;
   append_archive_member(listing->scan, listing->path, listing->path_len, name, 0, 0);
}

static bool add_files_from_archive(manual_scan_handle_t *_db,
      const char *path)
{
   struct scan_archive_listing listing;
   struct scan_paths *queue = _db->content_list;
   size_t start = queue->size;
   listing.scan = _db;
   listing.path = path;
   listing.path_len = strlen(path);
   listing.found = false;
   if (file_archive_visit_filtered_names(path,
            *_db->task_config->file_exts ? _db->task_config->file_exts : NULL,
            scan_append_archive_name, &listing))
      return listing.found;

   /* A later archive error invalidates every row from this walk. */
   scan_paths_discard_tail(queue, start);
   return false;
}
#ifdef HAVE_LIBRETRODB
static void task_database_take_member_crc(database_state_handle_t *state,
      struct scan_path_row *elem)
{
   if (elem->type == SCAN_MEMBER_WITH_CRC)
   {
      const char *meta = elem->path + strlen(elem->path) + 1;
      memcpy(&state->crc, meta, sizeof(state->crc));
      memcpy(&state->size, meta + sizeof(state->crc), sizeof(state->size));
      /* Loose scans may hand the entry back to the manual scanner. */
      elem->type = RARCH_COMPRESSED_FILE_IN_ARCHIVE;
   }
}

/* The RAR reader already supplied the supported files in listing
 * order. Borrow their names until the content list owns each path. */
static bool task_database_expand_archive(manual_scan_handle_t *_db,
      database_state_handle_t *db_state, const char *path)
{
   const scan_members_t *m = db_state->members;
   uint32_t *first = NULL;
   const scan_rar_extra_t *extra;
   size_t count;
   size_t split;
   size_t cursor = 0;
   size_t i;
   size_t len;
   bool added = false;

   if (!m || !m->rar_listing)
      return add_files_from_archive(_db, path);

   extra = *_db->task_config->file_exts ? NULL : m->rar_extras;
   /* This is the last pass before cleanup. Keep matching members in
    * directory order at the front so skipped names cannot force an
    * index or inflate it. Swap whole records to retain all hit names. */
   count = m->count;
   if (*_db->task_config->file_exts)
   {
      count = 0;
      for (i = 0; i < m->count; i++)
      {
         scan_member_t *mb = &m->list[i];
         /* The database gate skips zero CRCs before testing extensions. */
         if (mb->crc && mb->ext_state != SCAN_EXT_UNCHECKED)
         {
            if (!mb->ext_offset)
               continue;
         }
         else if (!manual_scan_ext_matches(_db->task_config->file_exts, path_get_extension(m->names + mb->name)))
            continue;
         if (i != count)
         {
            scan_member_t tmp = m->list[count];
            m->list[count] = *mb;
            *mb = tmp;
         }
         count++;
      }
   }

   /* In two strictly increasing runs, duplicates can only occur
    * across the split. Walk the first run alongside the second.
    * A third run needs the general first-name index. */
   split = count;
   for (i = 1; i < count; i++)
      if (strcmp(m->names + m->list[i - 1].name,
                 m->names + m->list[i].name) >= 0)
      {
         if (split == count)
            split = i;
         else
         {
            split = 0;
            /* RAR counts entries in 32 bits. Store one-based indices
             * so zero marks an empty slot even for the first member. */
            first = (uint32_t*)calloc(count, 2 * sizeof(*first));
            break;
         }
      }
   /* Skip the non-overlapping prefix, e.g. when only the last
    * pair is out of order. */
   if (split && split < count)
   {
      const char *start = m->names + m->list[split].name;
      size_t end = split;
      while (cursor < end)
      {
         size_t mid = cursor + (end - cursor) / 2;
         if (strcmp(m->names + m->list[mid].name, start) < 0)
            cursor = mid + 1;
         else
            end = mid;
      }
   }
   len = strlen(path);
   for (i = 0; ; i++)
   {
      const char *name;
      const scan_member_t *member;
      while (extra && extra->before == i)
      {
         append_archive_member(_db, path, len, (const char*)(extra + 1), 0, 0);
         extra = extra->next;
         added = true;
      }
      if (i == count)
         break;
      name   = m->names + m->list[i].name;
      member = split ? &m->list[i] : NULL;
      if (first)
      {
         size_t slots = 2 * count;
         size_t pos   = djb2_calculate(name) % slots;
         while (first[pos])
         {
            member = &m->list[first[pos] - 1];
            if (!strcmp(m->names + member->name, name))
               break;
            pos = (pos + 1 == slots) ? 0 : pos + 1;
         }
         if (!first[pos])
         {
            first[pos] = (uint32_t)(i + 1);
            member = &m->list[i];
         }
      }
      else if (i >= split)
      {
         while (cursor < split)
         {
            int cmp = strcmp(m->names + m->list[cursor].name, name);
            if (cmp >= 0)
            {
               if (!cmp)
                  member = &m->list[cursor];
               break;
            }
            cursor++;
         }
      }
      append_archive_member(_db, path, len, name,
            member ? member->crc : 0, member ? member->size : 0);
      added = true;
   }
   free(first);
   return added;
}

static enum scan_verdict database_info_list_iterate_end_no_match(
      manual_scan_handle_t *_db,
      database_info_handle_t *db,
      database_state_handle_t *db_state,
      const char *path,
      bool path_contains_compressed_file)
{
   bool archive_added = false;

   /* With its directory read, an archive's held hits were its
    * expansion.  It still expands where a member stores no CRC, and
    * for a scan that keeps unmatched files. */
   if (   !path_contains_compressed_file && path_is_compressed_file(path)
       && _db->task_config->search_archives
       && (   !db_state->members
           || db_state->members->missing_crc
           || _db->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_LOOSE))
   {
      archive_added = task_database_expand_archive(_db, db_state, path);
   }
   else
      RARCH_LOG("[Scanner] No match for: \"%s\" (%s %08X).\n", path,
                db_state->serial, db_state->crc);

   db_state->list_index   = 0;
   db_state->entry_index  = 0;
   task_database_crc_reset(db_state);

   return archive_added ? SCAN_VERDICT_ARCHIVE_CONTENTS_ADDED : SCAN_VERDICT_NO_DB_MATCH;
}

static int database_info_list_iterate_new(
      database_state_handle_t *db_state,
      const char *query)
{
   const char *new_database = database_info_get_current_name(db_state);

   if (db_state->info)
   {
      task_database_result_clear(db_state);
   }
   /* the records' regions only for a title that says its own */
   db_state->info = database_info_list_new_filtered(
         new_database, query, DB_EXTRACT_SCAN_FIELDS
         | (db_state->regions ? DB_EXTRACT_REGION : 0));
   return 0;
}

/* Adds the entry for the record @rec_name, @rec_crc of database
 * list_index; @archive_name, when set, is the archive member it names.
 * False when the entry could not be built. */
static bool task_database_result_add(manual_scan_handle_t *_db,
      database_state_handle_t *db_state, const char *rec_name,
      uint32_t rec_crc, const char *archive_name, size_t member_len)
{
   char entry_lbl[128] = {0};
   char db_playlist_base_str[NAME_MAX_LENGTH];
   /* Keep CRCs and short serials on the stack. A long serial may
    * require up to a full path buffer, so allocate it separately. */
   char  db_crc_buf[128];
   size_t db_crc_len              = (*db_state->serial)
      ? (strlen(db_state->serial) + STRLEN_CONST("|serial") + 1)
      : (STRLEN_CONST("XXXXXXXX|crc") + 1);
   char* db_crc                   = (db_crc_len <= sizeof(db_crc_buf))
      ? db_crc_buf
      : (char*)malloc(db_crc_len);
   char entry_path_buf[512];
   char *entry_path_str;
   size_t entry_path_size;
   enum scan_result_path_mode path_mode;
   char *hash                     = NULL;
   const char *db_ref             = db_playlist_base_str;
   const char         *db_path    =
      database_info_get_current_name(db_state);
   const char         *entry_path =
      database_info_get_current_element_name(_db->content_list, _db->content_list_index);

   size_t path_len   = entry_path ? strlen(entry_path) : 0;
   bool join_member  = member_len
         && path_len < PATH_MAX_LENGTH - 1;

   /* Plain list-owned paths need no copy. Paths that can be rewritten
    * below use temporary storage, keeping the browser's length limit. */
   path_mode = !join_member && entry_path && path_len < PATH_MAX_LENGTH &&
         !strchr(entry_path, '#') ? SCAN_RESULT_PATH_BORROWED : SCAN_RESULT_PATH_COPIED;
   if (path_len >= PATH_MAX_LENGTH)
      path_len = PATH_MAX_LENGTH - 1;
   if (!join_member)
      member_len = 0;
   else if (member_len > PATH_MAX_LENGTH - path_len - 2)
      member_len = PATH_MAX_LENGTH - path_len - 2;
   entry_path_size = path_len + member_len + (join_member ? 2 : 1);
   if (!db_crc || !db_path || !(entry_path_str =
            path_mode == SCAN_RESULT_PATH_BORROWED ? (char*)entry_path
            : entry_path_size <= sizeof(entry_path_buf) ? entry_path_buf
            : (char*)malloc(entry_path_size)))
   {
      if (db_crc != db_crc_buf)
         free(db_crc);
      return false;
   }
   if (path_mode != SCAN_RESULT_PATH_BORROWED && entry_path_str != entry_path_buf)
      path_mode = SCAN_RESULT_PATH_OWNED;
   if (join_member)
      fill_pathname_join_delim(entry_path_str, entry_path ? entry_path : "",
            archive_name, '#', path_len + member_len + 2);
   else if (path_mode != SCAN_RESULT_PATH_BORROWED)
   {
      if (path_len)
         memcpy(entry_path_str, entry_path, path_len);
      entry_path_str[path_len] = '\0';
   }

   fill_pathname(db_playlist_base_str,
         path_basename_nocompression(db_path), ".lpl", sizeof(db_playlist_base_str));

   if (*db_state->serial)
   {
      size_t _len = strlcpy(db_crc, db_state->serial, db_crc_len);
      strlcpy_lit(db_crc  + _len,
            "|serial",
            db_crc_len - _len);
   }
   else
      snprintf(db_crc, db_crc_len, "%08lX|crc",
      (unsigned long)rec_crc);

   /* Use database name for label if found,
    * otherwise use filename without extension */
   if (rec_name && *rec_name)
   {
      /* Use the archive as path instead of the file inside the archive
       * if the file is a multidisk game, because database entry
       * matches with the last disk, which is never bootable */
      char *delim = (char*)strchr(entry_path_str, '#');

      if (delim && compat_strcasestr(entry_path_str, " (Disk "))
         *delim = '\0';

      strlcpy(entry_lbl, rec_name, sizeof(entry_lbl));
   }
   else if (entry_path && *entry_path)
   {
      char *delim = strchr(entry_path_str, '#');

      if (delim)
         *delim = '\0';
      fill_pathname(entry_lbl,
            path_basename_nocompression(entry_path_str), "", sizeof(entry_lbl));
      if (delim)
         *delim = '#';

      RARCH_LOG("[Scanner] Faulty match for: \"%s\", CRC: 0x%08X.\n", entry_path_str, db_state->crc);
   }

   if (   (db_state->flags[db_state->list_index]
            & DB_STATE_FLAG_ARCHIVE_MEMBER)
       && (hash = strchr(entry_path_str, '#')))
       *hash = '\0';

   /* Without a fixed playlist, db_name picks the playlist. */
   if (_db->task_config->omit_db_reference && *_db->task_config->playlist_file)
      db_ref = path_basename_nocompression(_db->task_config->playlist_file);

   /* Accumulate result instead of immediately updating playlist */

   if (!scan_results_add_internal(&_db->scan_results, entry_path_str,
            path_mode, entry_lbl, db_crc, db_ref))
      RARCH_ERR("[Scanner] Failed to add result for: \"%s\".\n", entry_lbl);

   if (db_crc != db_crc_buf)
      free(db_crc);
   return true;
}

/* The file has its entries: database list_index moves to the front,
 * where the next file is likely to match it too. */
static enum scan_verdict task_database_matched(manual_scan_handle_t *_db,
      database_state_handle_t *db_state)
{
#ifdef SCAN_HAVE_READERS
   if (db_state->crc_pass != DB_CRC_PASS_FILE)
      scan_readers_whole_ahead(_db,
            db_state->crc_pass == DB_CRC_PASS_WHOLE);
#endif
   task_database_result_clear(db_state);

   db_state->info         = NULL;
   task_database_crc_reset(db_state);

   /* Move database to start since we are likely to match against it
      again */
   if (db_state->list_index != 0)
   {
      struct scan_path_row entry =
         db_state->list->rows[db_state->list_index];
      uint64_t min = db_state->min_sizes[db_state->list_index];
      uint64_t max = db_state->max_sizes[db_state->list_index];
      uint8_t flag = db_state->flags[db_state->list_index];
      memmove(&db_state->list->rows[1],
              &db_state->list->rows[0],
              sizeof(entry) * db_state->list_index);
      memmove(&db_state->min_sizes[1],
              &db_state->min_sizes[0],
              sizeof(min) * db_state->list_index);
      memmove(&db_state->max_sizes[1],
              &db_state->max_sizes[0],
              sizeof(max) * db_state->list_index);
      memmove(&db_state->flags[1],
              &db_state->flags[0],
              sizeof(flag) * db_state->list_index);

      /* The index caches are keyed by the same position, so they have
       * to travel with the entry.  Leaving them behind pairs a
       * database with another database's index, and the lookup then
       * answers with records that belong to a different system. */
      {
         database_info_crc_index_t    *ci =
            db_state->crc_index[db_state->list_index];
         database_info_crc_index_t    *fi =
            db_state->setfp_index[db_state->list_index];
         database_info_serial_index_t *si =
            db_state->serial_index[db_state->list_index];
         char                         *ce =
            db_state->claim_exts[db_state->list_index];

         memmove(&db_state->crc_index[1],
                 &db_state->crc_index[0],
                 sizeof(ci) * db_state->list_index);
         memmove(&db_state->setfp_index[1],
                 &db_state->setfp_index[0],
                 sizeof(fi) * db_state->list_index);
         memmove(&db_state->serial_index[1],
                 &db_state->serial_index[0],
                 sizeof(si) * db_state->list_index);
         memmove(&db_state->claim_exts[1],
                 &db_state->claim_exts[0],
                 sizeof(ce) * db_state->list_index);

         db_state->crc_index[0]    = ci;
         db_state->setfp_index[0]  = fi;
         db_state->serial_index[0] = si;
         db_state->claim_exts[0]   = ce;
      }

      db_state->list->rows[0] = entry;
      db_state->min_sizes[0]   = min;
      db_state->max_sizes[0]   = max;
      db_state->flags[0]       = flag;
      db_state->flags[0]      |= DB_STATE_FLAG_MATCHED;
   }

   return SCAN_VERDICT_MATCHED_DB;
}

static enum scan_verdict database_info_list_iterate_found_match(
      manual_scan_handle_t *_db,
      database_state_handle_t *db_state,
      database_info_handle_t *db,
      const char *archive_name
      )
{
   /* Taking the matched entry as &info->list[entry_index]
    * unconditionally reads info and indexes list on nothing but the
    * caller's word.  Every caller does test both - each reaches this
    * function from inside an "info && entry_index < info->count" - so
    * this is the invariant being stated where it is relied on rather
    * than a reachable fault.  It is the same shape as the two the
    * callers were given after they were found dereferencing list[0]
    * on an empty result, and the only place left in the file taking
    * that address without a bound. */
   database_info_t *db_info_entry = (db_state->info
         && db_state->entry_index < db_state->info->count)
      ? &db_state->info->list[db_state->entry_index]
      : NULL;

   if (   !db_info_entry
       || !task_database_result_add(_db, db_state, db_info_entry->name,
            db_info_entry->crc32, archive_name,
            archive_name ? strlen(archive_name) : 0))
      return SCAN_VERDICT_ERROR;
   return task_database_matched(_db, db_state);
}

/* End of entries in database info list and didn't find a
 * match, go to the next database. */
static enum scan_verdict database_info_list_iterate_next(
      database_state_handle_t *db_state)
{
   db_state->list_index++;
   db_state->entry_index = 0;

   task_database_result_clear(db_state);
   db_state->info        = NULL;

   return SCAN_VERDICT_CONTINUE;
}

/* Allocate the per-database size/flag caches once the database list
 * is known.  Returns false on OOM; the caller aborts the scan. */
static bool task_database_state_alloc_arrays(
      database_state_handle_t *db_state)
{
   size_t i;
   size_t count;
   size_t stride = 2 * sizeof(int64_t) + sizeof(uint8_t)
      + sizeof(*db_state->crc_index) + sizeof(*db_state->serial_index)
      + sizeof(*db_state->setfp_index) + sizeof(*db_state->claim_exts);

   if (!db_state || !db_state->list)
      return false;

   count = db_state->list->size;

   /* An empty database directory is not an error: every lookup path
    * bails on "list_index == list->size" before touching these. */
   if (count == 0)
      return true;

   /* Integer arrays precede pointer arrays, with byte flags last.
    * min_sizes owns the block. Each table keeps its existing indexing. */
   if (count > (size_t)-1 / stride ||
         !(db_state->min_sizes = (int64_t*)calloc(count, stride)))
      return false;
   db_state->max_sizes = db_state->min_sizes + count;
   db_state->crc_index = (database_info_crc_index_t**)(db_state->max_sizes + count);
   db_state->serial_index = (database_info_serial_index_t**)(db_state->crc_index + count);
   db_state->setfp_index = (database_info_crc_index_t**)(db_state->serial_index + count);
   db_state->claim_exts = (char**)(db_state->setfp_index + count);
   db_state->flags = (uint8_t*)(db_state->claim_exts + count);
   db_state->index_budget = task_database_index_budget();

   /* Which cores claim a database does not depend on the file being
    * scanned, so it is resolved once here for the whole scan. */
   for (i = 0; i < count; i++)
   {
      bool archive_member     = false;
      db_state->claim_exts[i] = core_info_database_claim(
            db_state->list->rows[i].path, &archive_member);
      if (archive_member)
         db_state->flags[i]  |= DB_STATE_FLAG_ARCHIVE_MEMBER;
   }

   return true;
}

/* False while the index walk it began runs: it is called again once
 * the walk is done. */
static bool task_database_fill_db_min_max(database_state_handle_t *db_state,
      database_info_serial_index_t **serial)
{
   const char *rdb        = db_state->list->rows[db_state->list_index].path;
   bool        has_serial = false;
   char query[50];
   query[0] = '\0';

   /* The crc index collects the size range while it walks, so build
    * it here and take the range from it: one walk instead of this
    * function's two, and the crc lookup then finds the index already
    * built.  The same walk sees whether any record carries a serial
    * and, given @serial, builds the serial index too, so the serial
    * lookup reads the database once. */
   if (   rdb && *rdb
       && !db_state->crc_index[db_state->list_index]
       && !(db_state->flags[db_state->list_index]
          & DB_STATE_FLAG_NO_CRC_INDEX)
       && db_state->index_budget)
   {
      database_info_crc_index_t *ci = NULL;

      if (!task_database_index_take(db_state, &ci, serial, &has_serial))
         return false;
      if (!ci)
         db_state->flags[db_state->list_index] |=
            DB_STATE_FLAG_NO_CRC_INDEX;
      else
      {
         size_t used = database_info_crc_index_bytes(ci);
         db_state->index_budget = (used < db_state->index_budget)
            ? db_state->index_budget - used : 0;
         db_state->crc_index[db_state->list_index] = ci;
      }
   }

   /* Marked once the walk is in, so that every exit below - including
    * the ones that record a placeholder range - counts as having been
    * asked.  This is what stops the walks repeating per content
    * file. */
   db_state->flags[db_state->list_index] |= DB_STATE_FLAG_SIZE_CHECKED;

   /* The queries below still run for a database the index cannot
    * cover. */
   {
      int64_t lo = 0;
      int64_t hi = 0;

      if (rdb && *rdb)
      {
         if (   db_state->crc_index[db_state->list_index]
             && database_info_crc_index_size_range(
                   db_state->crc_index[db_state->list_index], &lo, &hi))
         {
            db_state->min_sizes[db_state->list_index] = lo;
            db_state->max_sizes[db_state->list_index] = hi;
            db_state->flags[db_state->list_index]    |=
               DB_STATE_FLAG_HAS_SIZE;

            /* HAS_SERIAL gates a skip in the serial lookup.  HAS_CRC
             * is set for symmetry; nothing reads it beyond a debug
             * line. */
            db_state->flags[db_state->list_index] |= DB_STATE_FLAG_HAS_CRC;
            if (has_serial)
               db_state->flags[db_state->list_index] |=
                  DB_STATE_FLAG_HAS_SERIAL;

            db_state->entry_index = 0;
            return true;
         }
      }
   }

   snprintf(query, sizeof(query), "{size:min(0)}");
   database_info_list_iterate_new(db_state, query);

   /* database_info_list_new_filtered() returns NULL when the .rdb
    * cannot be opened, when the query fails to compile, or on OOM, so
    * db_state->info is not guaranteed here.  Treat a failed query the
    * same way an empty result is treated below: mark the database as
    * having no usable size range and move on. */
   if (!db_state->info)
   {
      db_state->min_sizes[db_state->list_index] = -1;
      db_state->max_sizes[db_state->list_index] = -1;
      db_state->entry_index                     = 0;
      return true;
   }

   if (db_state->info->count > 0)
   {
      db_state->min_sizes[db_state->list_index] = db_state->info->list[db_state->info->count-1].size;
      snprintf(query, sizeof(query), "{size:max(0)}");
      database_info_list_iterate_new(db_state, query);

      /* Second query, same failure modes as the first. */
      if (db_state->info && db_state->info->count > 0)
      {
         size_t i;
         db_state->max_sizes[db_state->list_index] = db_state->info->list[db_state->info->count-1].size;
         db_state->flags[db_state->list_index] |= DB_STATE_FLAG_HAS_SIZE;
         for(i=0 ; i < db_state->info->count; i++)
         {
            if (   db_state->info->list[i].serial 
                && strlen(db_state->info->list[i].serial)>0)
               db_state->flags[db_state->list_index] |= DB_STATE_FLAG_HAS_SERIAL;
            if (db_state->info->list[i].crc32 > 0)
               db_state->flags[db_state->list_index] |= DB_STATE_FLAG_HAS_CRC;
         }
      }
#ifdef DEBUG
      RARCH_DBG("[Scanner] Queried min/max, values %ld / %ld, size %s serial %s crc %s\n",
             db_state->min_sizes[db_state->list_index],
             db_state->max_sizes[db_state->list_index],
             db_state->flags[db_state->list_index] & DB_STATE_FLAG_HAS_SIZE   ? "yes" : "no",
             db_state->flags[db_state->list_index] & DB_STATE_FLAG_HAS_SERIAL ? "yes" : "no",
             db_state->flags[db_state->list_index] & DB_STATE_FLAG_HAS_CRC    ? "yes" : "no");
#endif
   }
   /* Unsuccessful query (no size info), use placeholder */
   else
   {
      db_state->min_sizes[db_state->list_index] = -1;
      db_state->max_sizes[db_state->list_index] = -1;
#ifdef DEBUG
      RARCH_DBG("[Scanner] Queried min/max, size field not found.\n");
#endif
   }
   db_state->entry_index = 0;
   return true;
}

/* An installed core claims the current database for @ext; one that
 * matches archive members, only for a member. */
static bool task_database_claimed(database_state_handle_t *db_state,
      const char *ext, bool member)
{
   return core_info_has_token(
            db_state->claim_exts[db_state->list_index], ext)
      && (   member
          || !(db_state->flags[db_state->list_index]
             & DB_STATE_FLAG_ARCHIVE_MEMBER));
}

/* Passes over the run of databases, from the current one, that no
 * installed core claims @name for, nor @member_ext when given and the
 * database has or may still get a crc index: unindexed, a member
 * lookup is a whole walk the expansion repeats.  True when it passed
 * over any. */
static bool task_database_skip_unclaimed(database_state_handle_t *db_state,
      const char *name, const char *member_ext,
      bool path_contains_compressed_file)
{
   /* Every database the gate refuses is passed over in this one
    * step, so a file costs a step per database it can match rather
    * than one per database in the directory. */
   const char *ext = path_get_extension(name);
   bool skipped    = false;

   while (   db_state->list_index < db_state->list->size
          && !task_database_claimed(db_state, ext,
               path_contains_compressed_file)
          && !(   member_ext
               && task_database_claimed(db_state, member_ext, true)
               && (   db_state->crc_index[db_state->list_index]
                   || (   !(db_state->flags[db_state->list_index]
                            & DB_STATE_FLAG_NO_CRC_INDEX)
                       && db_state->index_budget))))
   {
      database_info_list_iterate_next(db_state);
      skipped = true;
   }

   return skipped;
}

/* The databases again from the first, for the archive's next pass. */
static enum scan_verdict task_database_pass_begin(
      database_state_handle_t *db_state, enum db_crc_pass pass)
{
   task_database_result_clear(db_state);
   db_state->info        = NULL;
   db_state->list_index  = 0;
   db_state->entry_index = 0;
   db_state->member_next = 0;
   db_state->crc_pass    = (uint8_t)pass;
   if (pass == DB_CRC_PASS_EVERY)
   {
      db_state->member_start   = 0;
      db_state->member_first   = db_state->members->count;
      db_state->member_pending = db_state->members->count;
   }
   return SCAN_VERDICT_CONTINUE;
}

/* The cores claiming database @i open archives of type @ext. */
static bool task_database_opens_archive_ext(manual_scan_handle_t *_db,
      database_state_handle_t *db_state, size_t i, const char *ext)
{
   if (_db->flags & DB_HANDLE_FLAG_SCAN_WITHOUT_CORE_MATCH)
      return true;
   return !(db_state->flags[i] & DB_STATE_FLAG_ARCHIVE_MEMBER)
      && core_info_has_token(db_state->claim_exts[i], ext);
}

/* Every member is looked up when the scan looks inside archives, as
 * its expansion would, and one stores a CRC.  A loose scan expands
 * the archive instead: its unmatched members are entries too. */
static bool task_database_every_wanted(manual_scan_handle_t *_db,
      const database_state_handle_t *db_state)
{
   return db_state->members && db_state->members->has_crc
         && _db->task_config->search_archives
         && _db->task_config->db_usage != MANUAL_CONTENT_SCAN_USE_DB_LOOSE;
}

/* Whether the expansion would look @mb up in database @i: in the
 * scan's extensions, and claimed by its own. */
static bool task_database_member_gate(manual_scan_handle_t *_db,
      database_state_handle_t *db_state, size_t i, scan_member_t *mb,
      int *first_claim)
{
   const char *name;
   const char *ext;

   if (mb->hit)
      return false;
   if (!mb->crc)
   {
      if (mb->ext_state == SCAN_EXT_UNCHECKED)
      {
         mb->ext_state = SCAN_EXT_CHECKED;
         db_state->member_pending--;
      }
      return false;
   }
   name = db_state->members->names + mb->name;
   /* The scan filter is fixed across databases. Cache its decision
    * only when this member is probed, after the name buffer has grown. */
   if (mb->ext_state != SCAN_EXT_UNCHECKED)
   {
      if (!mb->ext_offset)
         return false;
      ext = name + mb->ext_offset;
   }
   else
   {
      ext = path_get_extension(name);
      mb->ext_state = SCAN_EXT_CHECKED;
      if (   *_db->task_config->file_exts
          && !manual_scan_ext_matches(_db->task_config->file_exts, ext))
      {
         db_state->members->first_ext_or_filtered++;
         db_state->member_pending--;
         return false;
      }
      /* An absent extension is a literal. Cache the offset of the
       * nonempty name's terminator in that case. */
      mb->ext_offset = (uint32_t)(*ext ? (size_t)(ext - name) : strlen(name));
      if (!strcmp(ext, db_state->members->first_ext))
      {
         mb->ext_state = SCAN_EXT_FIRST;
         db_state->members->first_ext_used = true;
         db_state->members->first_ext_or_filtered++;
      }
   }
   if (_db->flags & DB_HANDLE_FLAG_SCAN_WITHOUT_CORE_MATCH)
      return true;
   /* Members often share the first extension. Only the extension
    * comparison survives a database change, never the core claim. */
   if (mb->ext_state == SCAN_EXT_FIRST)
   {
      if (*first_claim < 0)
         *first_claim = core_info_has_token(db_state->claim_exts[i], ext) != 0;
      return *first_claim != 0;
   }
   return core_info_has_token(db_state->claim_exts[i], ext) != 0;
}

/* @rom_name names the archive @path: an archive name whose name less
 * its extension is @path's, in any case, so set.zip names set.7z.  A
 * set inside another archive (outer.zip#set.zip) names only itself. */
static bool task_database_names_archive(const char *rom_name,
      const char *path)
{
   char        stem[NAME_MAX_LENGTH];
   const char *base;
   size_t      len;

   if (!rom_name || !path || !path_is_compressed_file(rom_name))
      return false;
   base = path_basename_nocompression(rom_name);
   len  = (size_t)(path_get_extension(base) - base) - 1;
   if (len >= sizeof(stem))
      return false;
   strlcpy(stem, base, len + 1);
   base = path_basename_nocompression(path);
   return string_starts_with_case_insensitive(base, stem)
      && path_get_extension(base) == base + len + 1;
}

/* @mb's first record in @hits, held as database @i's; @name is the
 * archive. */
static bool task_database_every_hold(scan_member_t *mb, size_t i,
      database_info_list_t *hits, const char *name)
{
   size_t j;

   for (j = 0; j < hits->count; j++)
   {
      database_info_t *rec = &hits->list[j];

      if (rec->crc32 != mb->crc)
         continue;
      mb->hit      = true;
      mb->hit_db   = i;
      mb->hit_crc  = rec->crc32;
      /* Take the title before the temporary result list is freed. */
      if (rec->name && *rec->name)
      {
         mb->hit_name = rec->name;
         rec->name    = NULL;
      }
      mb->hit_arc  = task_database_names_archive(rec->rom_name, name);
      return true;
   }
   return false;
}

/* One database's lookup of each member's stored CRC, as the expansion
 * looks a member up.  A member keeps the first database it hits. */
static enum scan_verdict task_database_iterate_every(
      manual_scan_handle_t *_db, database_state_handle_t *db_state,
      const char *name)
{
   scan_members_t *m   = db_state->members;
   size_t          i   = db_state->list_index;
   const char     *rdb = db_state->list->rows[i].path;
   size_t          k;
   unsigned        n   = 0;
   int     first_claim = -1;
   bool   shared_claim = false;

   /* No member can match a database without a core claim unless
    * the scan explicitly ignores core matching. */
   if (   !rdb || !*rdb
       || (   !(_db->flags & DB_HANDLE_FLAG_SCAN_WITHOUT_CORE_MATCH)
           && !db_state->claim_exts[i]))
   {
      db_state->member_next = 0;
      return database_info_list_iterate_next(db_state);
   }

   /* Once every member has passed through the scan filter, the
    * remaining candidates may all share one extension. Check it
    * once for this database before walking the members again. */
   if (m->count > 1 && m->first_ext_or_filtered == m->count)
   {
      if (   !m->first_ext_used
          || (   !(_db->flags & DB_HANDLE_FLAG_SCAN_WITHOUT_CORE_MATCH)
              && !core_info_has_token(db_state->claim_exts[i], m->first_ext)))
      {
         db_state->member_next = 0;
         return database_info_list_iterate_next(db_state);
      }
      shared_claim = true;
   }

   /* A matched member keeps its first database. Skip the settled
    * prefix on later passes without changing the order of emission. */
   k = db_state->member_next;
   if (!k)
   {
      k = db_state->member_start;
      while (k < m->count && m->list[k].hit)
         k++;
      db_state->member_start = k;
   }
   for (; k < m->count; k++)
   {
      database_info_list_t  indexed;
      database_info_t       record;
      scan_member_t        *mb    = &m->list[k];
      database_info_list_t *hits  = NULL;
      bool                  query = false;
      bool             size_known = (db_state->flags[i]
            & DB_STATE_FLAG_SIZE_CHECKED) != 0;

      /* With the shared extension accepted above, only unclaimed
       * members that passed the scan filter remain eligible. */
      if (shared_claim && (mb->hit || mb->ext_state != SCAN_EXT_FIRST))
         continue;

      /* Build the index only on the first eligible member. Resume
       * there if the build yields, skipping the rejected prefix. */
      if (!size_known)
      {
         if (!shared_claim
               && !task_database_member_gate(_db, db_state, i, mb, &first_claim))
            continue;
         if (!task_database_fill_db_min_max(db_state, NULL))
         {
            db_state->member_next = k;
            return SCAN_VERDICT_CONTINUE;
         }
      }
      if (   db_state->min_sizes[i] > 0
          && (   !mb->size
              || db_state->min_sizes[i] > (int64_t)mb->size
              || db_state->max_sizes[i] < (int64_t)mb->size))
         continue;
      if (   size_known && !shared_claim
          && !task_database_member_gate(_db, db_state, i, mb, &first_claim))
         continue;
      if (   db_state->crc_index[i]
          && database_info_list_lookup_crc_buffered(&indexed, db_state->crc_index[i],
               rdb, mb->crc, 0, DB_EXTRACT_SCAN_FIELDS | DB_EXTRACT_ROM_NAME,
               &record, 1))
      {
         /* A clean index miss owns no records and needs no cleanup. */
         if (!indexed.list)
            continue;
         hits = &indexed;
      }
      else
      {
         char q[50];
         snprintf(q, sizeof(q), "{crc:b\"%08lX\"}", (unsigned long)mb->crc);
         hits  = database_info_list_new_filtered(rdb, q,
               DB_EXTRACT_SCAN_FIELDS | DB_EXTRACT_ROM_NAME);
         query = true;
      }
      if (hits)
      {
         if (hits->count)
         {
            if (task_database_every_hold(mb, i, hits, name))
            {
               /* A later database can match an earlier member. */
               if (k < db_state->member_first)
                  db_state->member_first = k;
               db_state->member_pending--;
            }
            n++;
         }
         if (query)
         {
            database_info_list_free(hits);
            free(hits);
         }
         else
            database_info_list_free_buffered(hits, &record);
      }
      /* A query walks the database: one a step. */
      if (query || n == SCAN_MEMBER_HITS)
      {
         if (!db_state->member_pending)
            break;
         db_state->member_next = k + 1;
         return SCAN_VERDICT_CONTINUE;
      }
   }
   db_state->member_next = 0;
   /* The first hit wins. Finish this pass through the usual list-end
    * path once no later database can contribute another member. */
   if (!db_state->member_pending)
      db_state->list_index = db_state->list->size - 1;
   return database_info_list_iterate_next(db_state);
}

/* All hits refer to the same database record as the first hit. */
static bool task_database_every_one(const scan_members_t *m, size_t first)
{
   size_t k;
   for (k = first + 1; k < m->count; k++)
      if (   m->list[k].hit
          && (   m->list[k].hit_db  != m->list[first].hit_db
              || m->list[k].hit_crc != m->list[first].hit_crc))
         return false;
   return true;
}

/* The archive's passes are over: the members it held are its entries,
 * as its expansion would have written them. */
static enum scan_verdict task_database_archive_end(
      manual_scan_handle_t *_db, database_info_handle_t *db,
      database_state_handle_t *db_state, const char *name,
      bool path_contains_compressed_file)
{
   scan_members_t *m = db_state->members;
   size_t          len = strlen(name);
   size_t          first;
   size_t          k = db_state->member_first;
   unsigned        n = 0;

   if (!m || db_state->crc_pass != DB_CRC_PASS_EVERY || k >= m->count)
      return database_info_list_iterate_end_no_match(_db, db, db_state,
            name, path_contains_compressed_file);

   first = m->list[k].hit_db;
   if (k < db_state->member_next)
      k = db_state->member_next;
   for (; k < m->count; k++)
   {
      const char *member = m->names + m->list[k].name;
      size_t member_len;

      if (!m->list[k].hit)
         continue;
      /* The list's end brings the next step back here. */
      if (n == SCAN_MEMBER_HITS)
      {
         db_state->member_next = k;
         db_state->list_index  = db_state->list->size;
         return SCAN_VERDICT_CONTINUE;
      }
      /* Its archive#member path would be cut short.  A member
       * database's entry and a disc set's are the archive alone. */
      member_len = strlen(member);
      if (len + 1 + member_len >= PATH_MAX_LENGTH)
      {
         if (   !(db_state->flags[m->list[k].hit_db]
                  & DB_STATE_FLAG_ARCHIVE_MEMBER)
             && !(   m->list[k].hit_name && *m->list[k].hit_name
                  && (   compat_strcasestr(name, " (Disk ")
                      || compat_strcasestr(member, " (Disk "))))
            continue;
         member_len = 0;
      }
      db_state->list_index = m->list[k].hit_db;
      if (!task_database_result_add(_db, db_state, m->list[k].hit_name,
               m->list[k].hit_crc, member, member_len))
         return SCAN_VERDICT_ERROR;
      n++;
   }
   db_state->list_index = first;
   return task_database_matched(_db, db_state);
}

/* A database may hold the archive, or its directory cannot be read:
 * the databases again from the first, for the archive's own CRC.  The
 * steps that follow read the archive whole unless a reader has. */
static enum scan_verdict task_database_whole_pass(
      database_state_handle_t *db_state, const char *name)
{
   task_database_result_clear(db_state);
   db_state->info        = NULL;
   db_state->list_index  = 0;
   db_state->entry_index = 0;
   db_state->crc_pass    = DB_CRC_PASS_WHOLE;
   db_state->whole_asked = true;
   if (   !db_state->whole_done
       && !task_database_crc_begin(db_state, name, TASK_DATABASE_CRC_FILE,
            DB_CRC_DEST_ARCHIVE, DB_CRC_FAIL_ERROR))
      return SCAN_VERDICT_ERROR;
   return SCAN_VERDICT_CONTINUE;
}

/* Several members: each database that opens the type is asked for the
 * first member's CRC and, when @whole, for the archive's own, which the
 * steps that follow read unless a reader has.  Without @whole a CRC a
 * reader read is dropped: the sizes decide, not the readers' timing. */
static enum scan_verdict task_database_both_pass(
      database_state_handle_t *db_state, const char *name, bool whole)
{
   task_database_pass_begin(db_state, DB_CRC_PASS_BOTH);
   if (!whole)
   {
      db_state->whole_done  = false;
      db_state->archive_crc = 0;
      return SCAN_VERDICT_CONTINUE;
   }
   db_state->whole_asked = true;
   if (   !db_state->whole_done
       && !task_database_crc_begin(db_state, name, TASK_DATABASE_CRC_FILE,
            DB_CRC_DEST_ARCHIVE, DB_CRC_FAIL_ERROR))
      return SCAN_VERDICT_ERROR;
   db_state->whole_done = true;
   return SCAN_VERDICT_CONTINUE;
}

/* Choose the fingerprint or size pass in one walk of the databases.
 * After finding a size candidate only a possible fingerprint hit can
 * change the decision. An unchecked index may still hold one. */
static bool task_database_archive_wanted(manual_scan_handle_t *_db,
      database_state_handle_t *db_state, const char *name,
      enum db_crc_pass *pass)
{
   size_t n = db_state->list->size;
   size_t i;
   const char *ext = path_get_extension(name);
   bool check_fp = db_state->crc_pass == DB_CRC_PASS_MEMBER
         && db_state->members && db_state->members->set_fp;
   bool found = false;

   if (   (_db->flags & DB_HANDLE_FLAG_USE_FIRST_MATCH_ONLY)
       && n && (db_state->flags[0] & DB_STATE_FLAG_MATCHED))
      n = 1;
   for (i = 0; i < n; i++)
   {
      bool may_match = check_fp
            && (   !(db_state->flags[i] & DB_STATE_FLAG_SETFP_CHECKED)
                || db_state->setfp_index[i]);
      if (found && !may_match)
         continue;
      if (!task_database_opens_archive_ext(_db, db_state, i, ext))
         continue;
      *pass = may_match ? DB_CRC_PASS_SETFP : DB_CRC_PASS_SIZE;
      found = true;
      if (may_match || !check_fp)
         break;
   }
   return found;
}

/* One database's fingerprint lookup, where its cores open the
 * archive's type.  A hit is written as a match on the archive's own
 * CRC would be, so the entry is the record's.  Of several records the
 * one of the archive's size is taken; where several have it the whole
 * read decides, and where none does, the first named for the archive,
 * as a clone's set can hold its parent's merged ROMs, else the first. */
static enum scan_verdict task_database_iterate_setfp(
      manual_scan_handle_t *_db,
      database_state_handle_t *db_state,
      database_info_handle_t *db,
      const char *name)
{
   size_t                     i = db_state->list_index;
   database_info_crc_index_t *fi;
   database_info_list_t      *hits;
   uint64_t                   size;
   size_t                     j, k, sized;

   if (!task_database_opens_archive_ext(_db, db_state, i,
            path_get_extension(name)))
      return database_info_list_iterate_next(db_state);
   if (!(db_state->flags[i] & DB_STATE_FLAG_SETFP_CHECKED))
   {
      fi = NULL;
      if (   db_state->index_budget
          && !task_database_index_take(db_state, &fi, NULL, NULL))
         return SCAN_VERDICT_CONTINUE;
      task_database_setfp_keep(db_state, i, fi);
   }

   if (!(fi = db_state->setfp_index[i]))
      return database_info_list_iterate_next(db_state);
   task_database_result_clear(db_state);
   if (!database_info_list_lookup_crc_buffered(&db_state->indexed_info, fi,
            db_state->list->rows[i].path, db_state->members->set_fp, 0,
            DB_EXTRACT_SCAN_FIELDS | DB_EXTRACT_ROM_NAME,
            &db_state->indexed_record, 1))
      return database_info_list_iterate_next(db_state);
   hits = &db_state->indexed_info;
   db_state->info = hits;

   for (k = 0; k < hits->count; k++)
      if (hits->list[k].crc32)
         break;
   size  = db_state->members->file_size;
   sized = 0;
   for (j = k; size && j < hits->count; j++)
      if (hits->list[j].crc32 && hits->list[j].size == size)
      {
         if (!sized)
            k = j;
         sized++;
      }
   for (j = k; !sized && j < hits->count; j++)
      if (   hits->list[j].crc32
          && task_database_names_archive(hits->list[j].rom_name, name))
      {
         k = j;
         break;
      }
   if (k == hits->count || sized > 1)
      return database_info_list_iterate_next(db_state);

   db_state->entry_index = k;
   return database_info_list_iterate_found_match(_db, db_state, db, NULL);
}

/* One database's say on reading the archive whole: one whose cores
 * open the type may hold it, unless the archive's size is outside its
 * size range, where the whole pass would skip it too, or its index
 * says that no record named for the type has that size.  The first
 * that may begins the whole pass. */
static enum scan_verdict task_database_iterate_size(
      manual_scan_handle_t *_db, database_state_handle_t *db_state,
      const char *name)
{
   size_t   i    = db_state->list_index;
   uint64_t size = db_state->members ? db_state->members->file_size : 0;

   if (!task_database_opens_archive_ext(_db, db_state, i,
            path_get_extension(name)))
      return database_info_list_iterate_next(db_state);
   if (   !(db_state->flags[i] & DB_STATE_FLAG_SIZE_CHECKED)
       && !task_database_fill_db_min_max(db_state, NULL))
      return SCAN_VERDICT_CONTINUE;
   if (   size && db_state->min_sizes[i] > 0
       && (   db_state->min_sizes[i] > (int64_t)size
           || db_state->max_sizes[i] < (int64_t)size))
      return database_info_list_iterate_next(db_state);
   if (   size
       && !database_info_crc_index_may_hold_archive(
            db_state->crc_index[i], path_get_extension(name), size))
      return database_info_list_iterate_next(db_state);
   if (db_state->members && db_state->members->count > 1)
      return task_database_both_pass(db_state, name, true);
   return task_database_whole_pass(db_state, name);
}

/* The archive's next pass.  One member: a miss asks for its set
 * fingerprint, then whether a database may hold the archive by its
 * size, which reads it whole; a held hit goes straight to every
 * member's, the cartridge record being the archive's.  Several members:
 * the fingerprint, the size pass, then either CRC where the type is
 * opened, the archive's own only if the size let it be read.  Where
 * none of that matches, every member's stored CRC, whose lookups walk
 * each database that claims a member's type. */
static enum scan_verdict task_database_archive_next(
      manual_scan_handle_t *_db, database_state_handle_t *db_state,
      database_info_handle_t *db, const char *name,
      bool path_contains_compressed_file)
{
   size_t first = db_state->member_first;

   if (   (   db_state->crc_pass == DB_CRC_PASS_MEMBER
           || db_state->crc_pass == DB_CRC_PASS_SETFP)
       && !db_state->member_hit)
   {
      enum db_crc_pass pass;
      if (task_database_archive_wanted(_db, db_state, name, &pass))
         return task_database_pass_begin(db_state, pass);
   }
   /* No database holds it by its size: its first member's CRC alone. */
   if (   db_state->crc_pass == DB_CRC_PASS_SIZE
       && db_state->members && db_state->members->count > 1
       && db_state->crc)
      return task_database_both_pass(db_state, name, false);
   if (   db_state->crc_pass != DB_CRC_PASS_EVERY
       && task_database_every_wanted(_db, db_state))
      return task_database_pass_begin(db_state, DB_CRC_PASS_EVERY);
   /* One record, named for this archive, of a database whose cores
    * open it: the archive is its entry, as a first member's hit writes
    * it.  A disc track's record never is: Flycast lists zip but loads
    * every zip as a Naomi cart. */
   if (   db_state->crc_pass == DB_CRC_PASS_EVERY
       && !db_state->member_next
       && first < db_state->members->count
       && db_state->members->list[first].hit_arc
       && task_database_every_one(db_state->members, first)
       && task_database_opens_archive_ext(_db, db_state,
            db_state->members->list[first].hit_db, path_get_extension(name)))
   {
      scan_member_t *mb = &db_state->members->list[first];

      db_state->list_index = mb->hit_db;
      if (!task_database_result_add(_db, db_state, mb->hit_name,
               mb->hit_crc, NULL, 0))
         return SCAN_VERDICT_ERROR;
      return task_database_matched(_db, db_state);
   }
#ifdef SCAN_HAVE_READERS
   scan_readers_whole_ahead(_db, 0);
#endif
   return task_database_archive_end(_db, db, db_state, name,
         path_contains_compressed_file);
}

static enum scan_verdict task_database_iterate_crc_lookup(
      manual_scan_handle_t *_db,
      database_state_handle_t *db_state,
      database_info_handle_t *db,
      const char *name,
      const char *archive_entry,
      bool path_contains_compressed_file)
{
   if (   !db_state->list
       || (unsigned)db_state->list_index == (unsigned)db_state->list->size
       || ( _db->flags & DB_HANDLE_FLAG_USE_FIRST_MATCH_ONLY &&
            db_state->list_index > 0 &&
            db_state->flags[0] & DB_STATE_FLAG_MATCHED))
   {
      if (db_state->list && db_state->crc_pass != DB_CRC_PASS_FILE)
         return task_database_archive_next(_db, db_state, db, name,
               path_contains_compressed_file);
      return database_info_list_iterate_end_no_match(_db, db, db_state, name,
            path_contains_compressed_file);
   }

   if (db_state->crc_pass == DB_CRC_PASS_SETFP)
      return task_database_iterate_setfp(_db, db_state, db, name);
   if (db_state->crc_pass == DB_CRC_PASS_EVERY)
      return task_database_iterate_every(_db, db_state, name);
   if (db_state->crc_pass == DB_CRC_PASS_SIZE)
      return task_database_iterate_size(_db, db_state, name);

   /* The directory, read here unless a reader has. */
   if (db_state->crc_pass == DB_CRC_PASS_MEMBER)
   {
      if (!db_state->members)
      {
         scan_members_t *m = task_database_members_read(name,
               &db_state->members_walk);

         if (!m)
            return task_database_whole_pass(db_state, name);
         task_database_members_install(db_state, m);
      }
      /* Several members take no member pass, nor does a first member
       * with no CRC, or no member at all: nothing to look up. */
      if (!db_state->crc || db_state->members->count > 1)
         return task_database_archive_next(_db, db_state, db, name,
               path_contains_compressed_file);
   }

   /* Archive did not contain a CRC for this entry,
    * or the file is empty. */
   if (   !db_state->crc && db_state->crc_pass == DB_CRC_PASS_FILE
       && (!db_state->console_pkg || db_state->crc_done))
   {
#ifdef DEBUG
      RARCH_DBG("[Scanner] Extra crc check 1: %x %d / %x %d %s\n",
            db_state->crc, db_state->size, db_state->archive_crc, db_state->archive_size,
            path_contains_compressed_file ? "compressed:true" : "compressed:false");
#endif
      db_state->crc = file_archive_get_file_crc32_and_size(name, &db_state->size);
#ifdef DEBUG
      RARCH_DBG("[Scanner] Extra crc check 2: %x %d / %x %d.\n",
            db_state->crc, db_state->size, db_state->archive_crc, db_state->archive_size);
#endif
      /* A nonempty member can have a real zero CRC. The scanner
       * cannot match it, and changing databases cannot change it.
       * Keep the existing retry path when no size was returned. */
      if (!db_state->crc && db_state->size && path_contains_compressed_file)
         return database_info_list_iterate_end_no_match(_db, db,
               db_state, name, path_contains_compressed_file);
      if (!db_state->crc)
         return database_info_list_iterate_next(db_state);
   }

   /* The core-info gate is an in-memory string check; the size gate
    * below costs a full walk of the database the first time it is
    * consulted, because task_database_fill_db_min_max() builds the
    * crc index in that walk.  Running the walk first meant every
    * database in the directory was read end to end once per scan,
    * including the ones no installed core claims and which can never
    * match - 200 MB of .rdb reads to scan a 70 MB set with the
    * shipped database directory.  Ask the cheap question first.
    * The member pass asks it for the first member too, as its
    * expansion will, until one matches; not when nothing expands. */
   if (   !(_db->flags & DB_HANDLE_FLAG_SCAN_WITHOUT_CORE_MATCH)
       && task_database_skip_unclaimed(db_state, name,
            (   db_state->crc_pass == DB_CRC_PASS_MEMBER
             && !db_state->member_hit
             && _db->task_config->search_archives)
            ? db_state->members->first_ext : NULL,
            path_contains_compressed_file))
      return SCAN_VERDICT_CONTINUE;

   /* If size boundaries are not filled for this DB, run the queries */
   if (   !(db_state->flags[db_state->list_index] & DB_STATE_FLAG_SIZE_CHECKED)
       && !task_database_fill_db_min_max(db_state, NULL))
      return SCAN_VERDICT_CONTINUE;

   if (db_state->min_sizes[db_state->list_index] > 0)
   {
      int64_t  lo   = db_state->min_sizes[db_state->list_index];
      int64_t  hi   = db_state->max_sizes[db_state->list_index];
      uint64_t size = (db_state->crc_pass == DB_CRC_PASS_WHOLE)
         ? db_state->archive_size : db_state->size;

      if (   db_state->crc_pass == DB_CRC_PASS_BOTH && db_state->whole_done
          && db_state->archive_size >= (uint64_t)lo
          && db_state->archive_size <= (uint64_t)hi)
         size = db_state->archive_size;
      if (         size > 0
                && (    db_state->min_sizes[db_state->list_index] > (int64_t) size
                     || db_state->max_sizes[db_state->list_index] < (int64_t) size))
      {
#ifdef DEBUG
         RARCH_DBG("[Scanner] Skipping DB, file size %ld not in range.\n", size);
#endif
         return database_info_list_iterate_next(db_state);
      }
      else if (size == 0)
      {
#ifdef DEBUG
         RARCH_DBG("[Scanner] Zero-length file, skipping database match\n");
#endif
         return database_info_list_iterate_next(db_state);
      }

   }

   /* A console package can be several GB. Wait until a claimed
    * database can match its package size before reading the payload. */
   if (db_state->console_pkg && !db_state->crc_done)
   {
      if (!database_info_crc_index_may_hold_archive(
               db_state->crc_index[db_state->list_index], "pkg", db_state->size))
         return database_info_list_iterate_next(db_state);
      if (!task_database_crc_begin(db_state, name, TASK_DATABASE_CRC_FILE,
               DB_CRC_DEST_FILE, DB_CRC_FAIL_ERROR))
         return SCAN_VERDICT_ERROR;
      db_state->crc_claim_pending = 0;
      return SCAN_VERDICT_CONTINUE;
   }

   if (db_state->entry_index == 0)
   {
      char query[50];
      const char *rdb            = db_state->list->rows[
         db_state->list_index].path;
      database_info_list_t *hits = NULL;
      uint32_t crc               = (db_state->crc_pass == DB_CRC_PASS_WHOLE)
         ? db_state->archive_crc : db_state->crc;

      query[0] = '\0';

      /* Answer from this database's crc index when we can.  Building
       * it costs one walk - about the price of a single unindexed
       * probe - and every later content file is then a binary search
       * instead
       * of another walk.  The index is only a faster route to the
       * same records: it reports them in file order with the same
       * fields extracted, so the matching below is unchanged.
       *
       * Anything the index cannot serve falls through to the query,
       * which stays the reference path. */
      if (rdb && *rdb)
      {
         if (   !db_state->crc_index[db_state->list_index]
             && !(db_state->flags[db_state->list_index]
                & DB_STATE_FLAG_NO_CRC_INDEX)
             && db_state->index_budget)
         {
            database_info_crc_index_t *ci = NULL;

            if (!task_database_index_take(db_state, &ci, NULL, NULL))
               return SCAN_VERDICT_CONTINUE;
            if (!ci)
               db_state->flags[db_state->list_index] |=
                  DB_STATE_FLAG_NO_CRC_INDEX;
            else
            {
               size_t used = database_info_crc_index_bytes(ci);
               db_state->index_budget = (used < db_state->index_budget)
                  ? db_state->index_budget - used : 0;
               db_state->crc_index[db_state->list_index] = ci;
            }
         }

         if (db_state->crc_index[db_state->list_index])
         {
            task_database_result_clear(db_state);
            if (database_info_list_lookup_crc_buffered(&db_state->indexed_info,
                     db_state->crc_index[db_state->list_index], rdb,
                     crc, (   db_state->crc_pass == DB_CRC_PASS_BOTH
                           && db_state->whole_done)
                     ? db_state->archive_crc : 0, DB_EXTRACT_SCAN_FIELDS,
                     &db_state->indexed_record, 1))
               hits = &db_state->indexed_info;
         }
      }

      if (hits)
         db_state->info = hits;
      else if (   db_state->crc_pass == DB_CRC_PASS_BOTH
               && db_state->whole_done)
      {
         snprintf(query, sizeof(query),
               "{crc:or(b\"%08lX\",b\"%08lX\")}",
               (unsigned long)crc,
               (unsigned long)db_state->archive_crc);
         database_info_list_iterate_new(db_state, query);
      }
      else
      {
         snprintf(query, sizeof(query), "{crc:b\"%08lX\"}",
               (unsigned long)crc);

         database_info_list_iterate_new(db_state, query);
      }

      /* database_info_list_new_filtered() returns NULL when the .rdb
       * cannot be opened or the query fails to compile.  Nothing below
       * advances list_index on a NULL info, so every subsequent tick
       * re-entered here with entry_index != 0, skipped the query and
       * returned SCAN_VERDICT_CONTINUE - the scan hung on the first
       * content file that reached an unreadable database.  A database
       * that cannot answer is a database with no match: move on. */
      if (!db_state->info)
         return database_info_list_iterate_next(db_state);
   }

   /* Same shape as the serial lookup below: entry_index must be
    * checked against count before indexing the list, or a query that
    * matched nothing (count == 0, list either empty or NULL) has
    * list[0] dereferenced anyway. */
   if (db_state->info && db_state->entry_index < db_state->info->count)
   {
      database_info_t *db_info_entry =
         &db_state->info->list[db_state->entry_index];

      if (db_info_entry->crc32)
      {
         if (   db_state->crc_pass == DB_CRC_PASS_WHOLE
             || (   db_state->crc_pass == DB_CRC_PASS_BOTH
                 && db_state->whole_done))
         {
            if (db_state->archive_crc == db_info_entry->crc32)
            {
               /* Its own CRC: a whole match, which grants reads ahead. */
               db_state->crc_pass = DB_CRC_PASS_WHOLE;
               return database_info_list_iterate_found_match(
                     _db,
                     db_state, db, NULL);
            }
         }
         if (   db_state->crc_pass != DB_CRC_PASS_WHOLE
             && db_state->crc == db_info_entry->crc32)
         {
            if (   db_state->crc_pass == DB_CRC_PASS_MEMBER
                && !(_db->flags & DB_HANDLE_FLAG_SCAN_WITHOUT_CORE_MATCH)
                && !task_database_claimed(db_state,
                     path_get_extension(name),
                     path_contains_compressed_file))
            {
               db_state->member_hit = true;
               return database_info_list_iterate_next(db_state);
            }
            return database_info_list_iterate_found_match(
                  _db,
                  db_state, db, archive_entry);
         }
      }
   }

   db_state->entry_index++;

   if (db_state->info)
   {
      if (db_state->entry_index >= db_state->info->count)
         return database_info_list_iterate_next(db_state);
   }

   /* If we haven't reached the end of the database list yet,
    * continue iterating. */
   if (db_state->list_index < db_state->list->size)
      return SCAN_VERDICT_CONTINUE;

   task_database_result_clear(db_state);

   return SCAN_VERDICT_NO_DB_MATCH;
}

/* There is a Lutro database, but without crc/serial, so all .lutro files will be recognized. */
static int task_database_iterate_playlist_lutro(
      manual_scan_handle_t *_db,
      database_state_handle_t *db_state,
      database_info_handle_t *db,
      const char *path)
{
   char game_title[NAME_MAX_LENGTH];
   fill_pathname(game_title,
         path_basename(path), "", sizeof(game_title));

   /* Skip if strict scan was asked with specific database */
   if ((_db->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_STRICT)
       && *_db->task_config->database_name
       && memcmp(_db->task_config->database_name, "Lutro",  6) != 0 )
      return SCAN_VERDICT_NO_DB_MATCH;
   /* Or a group scan without a Lutro playlist. */
   if (_db->group && !manual_scan_group_find(_db, "Lutro"))
      return SCAN_VERDICT_NO_DB_MATCH;

   scan_results_add_borrowed(&_db->scan_results,
                    path,
                    game_title,
                    (char*)"00000000|crc",
                    "Lutro.lpl");

   return SCAN_VERDICT_MATCHED_DB;
}

static bool task_database_check_serial_and_crc(
      database_state_handle_t *db_state, bool scan_serial_and_crc)
{
   const char *db_name;
   /* The toggle comes captured from the task's config: this runs on
    * the threaded task queue's worker. */
   if (!scan_serial_and_crc)
       return false;
   /* database_info_get_current_name() can return NULL (missing
    * handle/list, or a NULL element). Guard it before it reaches
    * path_basename_nocompression()/string_starts_with(), both of
    * which would dereference the NULL and crash. */
   if (!(db_name = database_info_get_current_name(db_state)))
       return false;
   db_name = path_basename_nocompression(db_name);
   /* the PSP shares serials for disc/download content */
   return (string_starts_with(db_name, "Sony - PlayStation Portable") ||
           string_starts_with(db_name, "Sega - Dreamcast"));
}

/* The XDVDFS_REGION_* a Redump region list ("USA / Europe") names:
 * the Xbox's three, North America, Japan with the rest of Asia, and
 * the rest of the world */
static uint8_t task_database_xbox_regions(const char *list)
{
   static const char *const na[]    = { "USA", "Canada", "Brazil" };
   static const char *const japan[] = {
      "Japan", "Asia", "Korea", "Taiwan", "China", "Hong Kong" };
   uint8_t regions = 0;

   while (list && *list)
   {
      const char *end;
      size_t      len, i;
      uint8_t     r = XDVDFS_REGION_REST;

      while (*list == ' ' || *list == ',' || *list == '/')
         list++;
      for (end = list; *end && *end != ',' && *end != '/'; end++) { }
      len = (size_t)(end - list);
      while (len && list[len - 1] == ' ')
         len--;
      if (!len)
         break;
      if (len == 5 && !strncmp(list, "World", 5))
         r = XDVDFS_REGION_NA | XDVDFS_REGION_JAPAN | XDVDFS_REGION_REST;
      for (i = 0; i < ARRAY_SIZE(na); i++)
         if (strlen(na[i]) == len && !strncmp(list, na[i], len))
            r = XDVDFS_REGION_NA;
      for (i = 0; i < ARRAY_SIZE(japan); i++)
         if (strlen(japan[i]) == len && !strncmp(list, japan[i], len))
            r = XDVDFS_REGION_JAPAN;
      regions |= r;
      list     = end;
   }
   return regions;
}

/* The database a Wii U product code is looked up in */
static bool task_database_is_wiiu_db(const char *rdb)
{
   return rdb && string_is_equal(path_basename(rdb), "Nintendo - Wii U.rdb");
}

/* Of the records a Wii U product code's stem query found, the one the
 * content is: the maker's release when the content names its maker;
 * otherwise, for a game from an archive, the record of the code alone,
 * as a title sold as a download is; for a disc, a disc release, whose
 * serial adds its maker. Returns the record's index, or the count when
 * none is a release of the code. */
static size_t task_database_wiiu_pick(const database_info_list_t *info,
      const char *code, const char *maker)
{
   size_t i;
   size_t pick     = info->count;
   size_t code_len = strlen(code);
   int    best     = 3;
   for (i = 0; i < info->count && best; i++)
   {
      const char *serial = info->list[i].serial;
      size_t      len;
      int         rank   = 2;
      if (!serial || strncmp(serial, code, code_len))
         continue;
      len = strlen(serial);
      if (len != code_len && len != code_len + 2)
         continue;
      if (*maker && len == code_len + 2 && !strcmp(serial + code_len, maker))
         rank = 0;
      else if (len == (*maker ? code_len : code_len + 2))
         rank = 1;
      if (rank < best)
      {
         best = rank;
         pick = i;
      }
   }
   return pick;
}

static int task_database_iterate_serial_lookup(
      manual_scan_handle_t *_db,
      database_state_handle_t *db_state,
      database_info_handle_t *db, const char *name,
      bool path_contains_compressed_file,
      bool size_hint_allowed)
{
   /* The serial index the size walk builds: taken below, or freed
    * where a gate passes the database over. */
   database_info_serial_index_t *si = NULL;
   /* 3DS images and PlayStation packages are files, not discs: an unmatched
    * one goes on to the crc lookup, and each keeps its core gate */
   enum msg_file_type serial_ft     =
      extension_to_file_type(path_get_extension(name));
   bool serial_is_file              =
         serial_ft == FILE_TYPE_3DS
      || serial_ft == FILE_TYPE_VPK
      || serial_ft == FILE_TYPE_PKG;
#ifdef DEBUG
   RARCH_DBG("[Scanner] Serial check, list_idx %d/%d, entry_idx %d.\n",
         db_state->list_index, db_state->list->size, db_state->entry_index);
#endif

   if (
           !db_state->list
         || (unsigned)db_state->list_index == (unsigned)db_state->list->size
         || ( _db->flags & DB_HANDLE_FLAG_USE_FIRST_MATCH_ONLY
         && db_state->list_index > 0 
         && db_state->flags[0] & DB_STATE_FLAG_MATCHED)
      )
   {
      /* A 3DS file or PlayStation package the serial pass left unmatched goes
       * to the crc lookup, reusing any crc the serial check computed. */
      if (db_state->list && serial_is_file)
      {
         db_state->serial[0]   = '\0';
         db_state->list_index  = 0;
         db_state->entry_index = 0;
         db->type              = DATABASE_TYPE_CRC_LOOKUP;
         if (   !db_state->crc_done && !db_state->console_pkg
             && !task_database_crc_begin(db_state, name,
                  TASK_DATABASE_CRC_FILE, DB_CRC_DEST_FILE,
                  DB_CRC_FAIL_ERROR))
            return SCAN_VERDICT_ERROR;
         return SCAN_VERDICT_CONTINUE;
      }
      return database_info_list_iterate_end_no_match(_db, db, db_state, name,
            path_contains_compressed_file);
   }

   /* 3DS images and PlayStation packages, unlike discs, keep the crc
    * lookup's core gate: a database no installed core claims the
    * file's extension for is passed over before its serial index is
    * built. */
   if (   !(_db->flags & DB_HANDLE_FLAG_SCAN_WITHOUT_CORE_MATCH)
       && serial_is_file
       && task_database_skip_unclaimed(db_state, name, NULL,
            path_contains_compressed_file))
      return SCAN_VERDICT_CONTINUE;

   /* A Wii U product code means nothing to another database */
   if (   db_state->wiiu
       && !task_database_is_wiiu_db(
          db_state->list->rows[db_state->list_index].path))
      return database_info_list_iterate_next(db_state);

   /* If size boundaries are not filled for this DB, run the queries */
   if (   !(db_state->flags[db_state->list_index] & DB_STATE_FLAG_SIZE_CHECKED)
       && !task_database_fill_db_min_max(db_state, &si))
      return SCAN_VERDICT_CONTINUE;

   if (db_state->min_sizes[db_state->list_index] > 0)
   {
      if (!(db_state->flags[db_state->list_index] & DB_STATE_FLAG_HAS_SERIAL))
      {
#ifdef DEBUG
         RARCH_DBG("[Scanner] Skipping DB, no serials here.\n");
#endif
         database_info_serial_index_free(si);
         return database_info_list_iterate_next(db_state);
      }

      /* Size check is conditional - it is unreliable in 
       * case of multitrack formats as serial is always 
       * in the first track, which may not be the actual game data.
       * Same for those compressed image formats that are not 
       * supported by VFS. */

      /* Examining ZIP file main entry (archive size filled, but 
         no indication of compressed file) */
      if (     size_hint_allowed 
           && !path_contains_compressed_file 
           && db_state->archive_size > 0)
      {
         if (       ( db_state->min_sizes[db_state->list_index] > (int64_t) db_state->archive_size
                   && db_state->min_sizes[db_state->list_index] > (int64_t) db_state->size )
              || (    db_state->max_sizes[db_state->list_index] < (int64_t) db_state->archive_size
                   && db_state->max_sizes[db_state->list_index] < (int64_t) db_state->size ))
         {
#ifdef DEBUG
            RARCH_DBG("[Scanner] Skipping DB, neither archive nor uncompressed size %ld/%ld is in range.\n",
                  db_state->archive_size, db_state->size);
#endif
            database_info_serial_index_free(si);
            return database_info_list_iterate_next(db_state);
         }
      }
      /* Any other case (non-archive file, or a file inside the archive */
      else if ( size_hint_allowed && db_state->size > 0
                && (    db_state->min_sizes[db_state->list_index] > (int64_t) db_state->size
                     || db_state->max_sizes[db_state->list_index] < (int64_t) db_state->size))
      {
#ifdef DEBUG
         RARCH_DBG("[Scanner] Skipping DB, file size %ld not in range.\n", db_state->size);
#endif
         database_info_serial_index_free(si);
         return database_info_list_iterate_next(db_state);
      }
   }

   if (db_state->entry_index == 0)
   {
      size_t query_len, serial_len;
      char  query_buf[128];
      char *query      = query_buf;
      const char *rdb  = db_state->list->rows[db_state->list_index].path;
      database_info_list_t *hits = NULL;

      /* Same treatment as the crc path: one walk builds this
       * database's serial index, and every content file after that is
       * a lookup instead of another walk.  The index reports the same
       * records in the same order with the same fields extracted, and
       * returns NULL for anything it cannot serve so the query below
       * still runs. */
      if (rdb && *rdb)
      {
         if (   !si
             && !db_state->serial_index[db_state->list_index]
             && db_state->index_budget
             && !task_database_index_take(db_state, NULL, &si, NULL))
            return SCAN_VERDICT_CONTINUE;
         if (si)
         {
            size_t used = database_info_serial_index_bytes(si);
            db_state->index_budget = (used < db_state->index_budget)
               ? db_state->index_budget - used : 0;
            db_state->serial_index[db_state->list_index] = si;
         }

         /* the index answers whole serials, not a product code's
          * stem */
         if (     db_state->serial_index[db_state->list_index]
               && !db_state->wiiu)
         {
            task_database_result_clear(db_state);
            if (database_info_list_lookup_serial_buffered(&db_state->indexed_info,
                     db_state->serial_index[db_state->list_index], rdb,
                     db_state->serial, DB_EXTRACT_SCAN_FIELDS
                     | (db_state->regions ? DB_EXTRACT_REGION : 0),
                     &db_state->indexed_record, 1))
               hits = &db_state->indexed_info;
         }
      }

      if (hits)
      {
         db_state->info = hits;
         goto serial_query_done;
      }

      /* A Wii U product code, four characters the probe checked:
       * the releases that are it, with a maker or without */
      if (db_state->wiiu)
      {
         static const char head[] = "{'serial':glob('";
         static const char tail[] = "*')}";
         size_t code_len = strlen(db_state->serial);
         if (code_len + sizeof(head) + sizeof(tail) > sizeof(query_buf))
            return database_info_list_iterate_next(db_state);
         memcpy(query_buf, head, sizeof(head) - 1);
         memcpy(query_buf + sizeof(head) - 1, db_state->serial, code_len);
         memcpy(query_buf + sizeof(head) - 1 + code_len, tail,
               sizeof(tail));
         database_info_list_iterate_new(db_state, query_buf);
         goto serial_query_done;
      }

      serial_len = strlen(db_state->serial);
      query_len  = STRLEN_CONST("{'serial': b'")
                 + serial_len * 2
                 + STRLEN_CONST("'}") + 1;

      if (query_len > sizeof(query_buf))
         query = (char*)malloc(query_len);
      if (!query)
         return SCAN_VERDICT_ERROR;

      memcpy(query, "{'serial': b'", STRLEN_CONST("{'serial': b'"));
      bin_to_hex((const uint8_t*)db_state->serial, serial_len,
            query + STRLEN_CONST("{'serial': b'"));
      memcpy(query + STRLEN_CONST("{'serial': b'") + serial_len * 2, "'}",
            STRLEN_CONST("'}") + 1);
#ifdef DEBUG
      RARCH_DBG("[Scanner] Serial orig / query: \"%s\" / \"%s\".\n", db_state->serial, query);
#endif
      database_info_list_iterate_new(db_state, query);

      if (query != query_buf)
         free(query);

serial_query_done:
      /* See the crc lookup: a database that cannot be queried must
       * not leave list_index where it is, or the scan never ends. */
      if (!db_state->info)
         return database_info_list_iterate_next(db_state);
   }

   /* An Xbox serial is shared by a title's releases, and by the
    * extras that came with them: the regions its executable says it is
    * for pick the first that fits, and when none does the first of them
    * stands in, as the loop below finds it. */
   if (db_state->info && db_state->regions && !db_state->entry_index)
   {
      size_t i;
      for (i = 0; i < db_state->info->count; i++)
      {
         const database_info_t *rec = &db_state->info->list[i];
         if (     rec->serial
               && string_is_equal(db_state->serial, rec->serial)
               && (task_database_xbox_regions(rec->region)
                  & db_state->regions))
         {
            db_state->entry_index = i;
            return database_info_list_iterate_found_match(_db,
                  db_state, db, NULL);
         }
      }
   }
   if (db_state->info && db_state->wiiu && !db_state->entry_index)
   {
      size_t i = task_database_wiiu_pick(db_state->info, db_state->serial,
            db_state->wiiu_maker);
      if (i < db_state->info->count)
      {
         /* the playlist names the release found */
         strlcpy(db_state->serial, db_state->info->list[i].serial,
               sizeof(db_state->serial));
         db_state->entry_index = i;
         return database_info_list_iterate_found_match(_db,
               db_state, db, NULL);
      }
   }
   if (db_state->info)
   {
      /* A 3DS product code is shared by a title's revisions and
       * regions: the crc picks among them, and the first stands in
       * when it matches none.  scan_serial_and_crc makes the crc a
       * requirement, as it is for PSP and Dreamcast. */
      size_t ctr_first = db_state->info->count;
      size_t ctr_hits  = 0;
      bool   ctr_crc   = false;

      if (extension_to_file_type(path_get_extension(name)) == FILE_TYPE_3DS)
      {
         size_t i;
         for (i = 0; i < db_state->info->count; i++)
         {
            const char *serial = db_state->info->list[i].serial;
            if (!serial || !string_is_equal(db_state->serial, serial))
               continue;
            if (!ctr_hits++)
               ctr_first = i;
         }
         ctr_crc = ctr_hits > 1 || _db->task_config->scan_serial_and_crc;
      }

      /* "<=" walked one element past the end of the list and then
       * dereferenced it: db_info_entry->serial reads a pointer out of
       * whatever follows the allocation and hands it to
       * string_is_equal().  The list is empty on the common no-match
       * path, so this fired on ordinary scans, not just crafted ones.
       *
       * The "db_info_entry &&" test below was dead - the address of an
       * array element is never NULL - and is dropped with it. */
      while (db_state->entry_index < db_state->info->count)
      {
         database_info_t *db_info_entry = &db_state->info->list[
            db_state->entry_index];

         if (db_info_entry->serial)
         {
            if (string_is_equal(db_state->serial, db_info_entry->serial))
            {
               if (   ctr_crc
                   || task_database_check_serial_and_crc(db_state,
                     _db->task_config->scan_serial_and_crc))
               {
                  /* Resumes at this entry once the CRC is in.  A file
                   * that cannot be read keeps a CRC of 0. */
                  if (!db_state->crc_done)
                  {
                     if (task_database_crc_begin(db_state, name,
                           extension_to_file_type(path_get_extension(name))
                              == FILE_TYPE_GDI
                           ? TASK_DATABASE_CRC_GDI : TASK_DATABASE_CRC_FILE,
                           DB_CRC_DEST_FILE, DB_CRC_FAIL_ZERO))
                        return SCAN_VERDICT_CONTINUE;
                     db_state->crc      = 0;
                     db_state->crc_done = true;
                  }

                  if (db_state->crc == db_info_entry->crc32)
                     return database_info_list_iterate_found_match(_db,
                           db_state, db, NULL);
               }
               else
                  return database_info_list_iterate_found_match(_db,
                        db_state, db, NULL);
            }
         }
         db_state->entry_index++;
      }

      if (ctr_hits > 1 && !_db->task_config->scan_serial_and_crc)
      {
         db_state->entry_index = ctr_first;
         return database_info_list_iterate_found_match(_db,
               db_state, db, NULL);
      }
   }

   if (db_state->info)
   {
      if (db_state->entry_index >= db_state->info->count)
         return database_info_list_iterate_next(db_state);
   }

   /* If we haven't reached the end of the database list yet,
    * continue iterating. */
   if (db_state->list_index < db_state->list->size)
      return SCAN_VERDICT_CONTINUE;

   task_database_result_clear(db_state);
   db_state->info = NULL;
   return SCAN_VERDICT_NO_DB_MATCH;
}

/* No database the scan holds is claimed by an installed core for the
 * extension of @name, a file of its own (not an archive, nor in one):
 * the crc lookup's core gate would pass over every one of them, so
 * the file's CRC could match nothing. False when the scan matches
 * without cores, or before the claims are known. */
static bool task_database_none_claims(manual_scan_handle_t *_db,
      const database_state_handle_t *db_state, const char *name)
{
   const char *ext;
   size_t      i;

   if (   (_db->flags & DB_HANDLE_FLAG_SCAN_WITHOUT_CORE_MATCH)
       || !db_state->list
       || !db_state->claim_exts
       || !db_state->flags)
      return false;
   ext = path_get_extension(name);
   for (i = 0; i < db_state->list->size; i++)
      if (   core_info_has_token(db_state->claim_exts[i], ext)
          && !(db_state->flags[i] & DB_STATE_FLAG_ARCHIVE_MEMBER))
         return false;
   return true;
}

static int task_database_iterate(
      manual_scan_handle_t *_db,
      const char *name,
      database_state_handle_t *db_state,
      database_info_handle_t *db,
      bool path_contains_compressed_file,
      nbio_budget_t *b)
{
   if (db_state->crc_fd)
   {
      /* A file no database can take is not hashed only to be passed
       * over by every one of them: a multi-gigabyte package or image
       * that no installed core's databases claim ends here, unread,
       * as the crc lookup would have ended it once the hash was done.
       * Its CRC goes nowhere but the no-match log line. */
      if (db_state->crc_claim_pending)
      {
         db_state->crc_claim_pending = 0;
         if (   db_state->crc_dest == DB_CRC_DEST_FILE
             && db_state->crc_pass == DB_CRC_PASS_FILE
             && db->type           == DATABASE_TYPE_CRC_LOOKUP
             && !path_contains_compressed_file
             && !path_is_compressed_file(name)
             && task_database_none_claims(_db, db_state, name))
            return database_info_list_iterate_end_no_match(_db, db,
                  db_state, name, path_contains_compressed_file);
      }
      return task_database_crc_step(db_state, b);
   }
   if (db_state->index_job && !db_state->index_ready)
   {
#ifdef SCAN_HAVE_READERS
      if (   db_state->crc_pass == DB_CRC_PASS_MEMBER
          && !db_state->member_hit)
         scan_readers_top_up(_db);
#endif
      return task_database_index_step(db_state, b);
   }
#ifdef DEBUG
   RARCH_DBG("[Scanner] Type %d, \"%s\" against \"%s\".\n", db->type, name, database_info_get_current_name(db_state));
   /* list_index == list->size is a valid state here (every database
    * tried, the "against (null)" tick), and the size arrays have
    * list->size entries - reading them unguarded was a one-past-the-
    * end read on every content file under ASan. */
   if (db_state->list && (size_t)db_state->list_index < db_state->list->size)
      RARCH_DBG("[Scanner] Size: min %ld actual %ld max %ld.\n", db_state->min_sizes[db_state->list_index], db_state->size, db_state->max_sizes[db_state->list_index]);
#endif
   switch (db->type)
   {
      case DATABASE_TYPE_ITERATE:
#ifdef SCAN_HAVE_READERS
         switch (scan_readers_take(_db, db_state, db, name))
         {
            case SCAN_TAKE_DONE:
               return SCAN_VERDICT_CONTINUE;
            case SCAN_TAKE_WAIT:
               return SCAN_VERDICT_WAIT;
            default:
               break;
         }
#endif
         if (task_database_iterate_playlist(_db, db_state, db, name))
            return SCAN_VERDICT_CONTINUE;
         else
            return SCAN_VERDICT_ERROR;
         
      case DATABASE_TYPE_ITERATE_ARCHIVE:
#ifdef HAVE_COMPRESSION
         return task_database_iterate_crc_lookup(
               _db, db_state, db, name, db_state->archive_name,
               path_contains_compressed_file);
#else
         return SCAN_VERDICT_NO_DB_MATCH;
#endif
      case DATABASE_TYPE_ITERATE_LUTRO:
         return task_database_iterate_playlist_lutro(_db, db_state, db, name);
      case DATABASE_TYPE_SERIAL_LOOKUP:
         return task_database_iterate_serial_lookup(_db, db_state, db, name,
               path_contains_compressed_file, false);
      case DATABASE_TYPE_SERIAL_LOOKUP_SIZEHINT:
         return task_database_iterate_serial_lookup(_db, db_state, db, name,
               path_contains_compressed_file, true);
      case DATABASE_TYPE_CRC_LOOKUP:
         return task_database_iterate_crc_lookup(_db, db_state, db, name, NULL,
               path_contains_compressed_file);
      case DATABASE_TYPE_NONE:
      default:
         break;
   }

   return SCAN_VERDICT_ERROR;
}

static void task_database_cleanup_state(database_state_handle_t *db_state)
{
   if (!db_state)
      return;

   if (db_state->buf)
      free(db_state->buf);
   db_state->buf = NULL;
   task_database_crc_reset(db_state);
   task_database_index_close(db_state);
}
#endif
/* Batch update playlists from accumulated scan results */
/* One gather's worth of the batch playlist flush, under the same
 * shared window as the BEGIN family, yielding between results and
 * resuming from the state kept on the handle.
 *
 * The group-close write for multi-playlist scans and the final
 * sort+write are single blocking operations: a playlist file write
 * is atomic by design (a partial write would corrupt the playlist
 * on a cancelled scan), so those are the floor this flush cannot
 * go below.
 *
 * Returns true when the flush has fully completed (including the
 * failure mode of the scratch allocation, which skips the batch),
 * false when yielding. */
static bool manual_scan_walk_within_budget(void *ud);

static bool manual_scan_within_budget(void *ud)
{
   return task_nbio_slice_within_budget(ud, 0, 0);
}

/* Written, or not: what was found is then in no file */
static void manual_scan_written(manual_scan_handle_t *manual_scan,
      playlist_t *playlist)
{
   if (playlist_is_saved(playlist))
      return;
   free(manual_scan->scan_unsaved);
   manual_scan->scan_unsaved = strdup(path_basename(
            playlist_get_conf_path(playlist)));
   manual_scan->result.failed = true;
}

/* Drives the playlist write in flight under @b; true once there is
 * none left, the playlist freed if it was handed over to be. */
static bool manual_scan_write_tick(manual_scan_handle_t *manual_scan,
      nbio_budget_t *b)
{
   if (!manual_scan->scan_write_playlist)
      return true;
   if (manual_scan->scan_write)
   {
      if (!playlist_write_step(manual_scan->scan_write,
            manual_scan->scan_write_playlist, manual_scan_within_budget, b))
         return false;
      playlist_write_end(manual_scan->scan_write,
            manual_scan->scan_write_playlist);
      manual_scan->scan_write = NULL;
   }
   manual_scan_written(manual_scan, manual_scan->scan_write_playlist);
   if (manual_scan->scan_write_frees)
      playlist_free(manual_scan->scan_write_playlist);
   manual_scan->scan_write_playlist = NULL;
   manual_scan->scan_write_frees    = false;
   return true;
}

/* Starts writing @playlist, as playlist_write_file() would, to go on
 * in manual_scan_write_tick(); @frees hands the playlist over. */
static void manual_scan_write_start(manual_scan_handle_t *manual_scan,
      playlist_t *playlist, bool frees)
{
   manual_scan->scan_write_playlist = playlist;
   manual_scan->scan_write_frees    = frees;
   manual_scan->scan_write          = playlist_write_begin(playlist);
}

static bool manual_scan_end_flush_tick(
   manual_scan_handle_t* manual_scan, bool single_playlist)
{
   scan_results_t *sr = &manual_scan->scan_results;
   nbio_budget_t b;
   bool first = true;
   size_t str_len = PATH_MAX_LENGTH * sizeof(char);
   const char *last_db = NULL;
   char db_name_noext[PATH_MAX_LENGTH];

   if (!manual_scan->flush_started)
   {
      manual_scan->flush_started = true;

      if (!(manual_scan->flush_path_buf = (char*)malloc(str_len)))
      {
         RARCH_ERR("[Scanner] Failed to allocate memory for batch playlist update.\n");
         return true;
      }

      RARCH_LOG("[Scanner] Batch updating playlists with %u results...\n",
               (unsigned)sr->count);

      if (single_playlist)
      {
         manual_scan->flush_group    = manual_scan->task_config->playlist_file;
         manual_scan->flush_playlist = manual_scan->playlist;
         /* NULL on failure: existence checks then take the linear
          * fallback below */
         manual_scan->flush_dedup    = playlist_dedup_init();
      }
   }
   else if (!manual_scan->flush_path_buf)
      return true;   /* scratch allocation failed on a previous gather */

   task_nbio_slice_open(&b);

   /* The previous group's playlist goes out first */
   if (!manual_scan_write_tick(manual_scan, &b))
   {
      task_nbio_slice_close(&b);
      return false;
   }

   /* Process results, grouping by playlist.  A group takes one pass
    * per member, so each is indexed and sorted once however their
    * files interleave. */
   while (   manual_scan->flush_pos < sr->count
          || manual_scan_group_flush_next(manual_scan))
   {
      scan_result_t *result = &sr->results[manual_scan->flush_pos];
      /* The key identifying which playlist this result belongs to:
       * the fixed playlist file when one is set, else the database
       * name.  The fixed path never equals a db_name, so comparing
       * against db_name unconditionally here would close and reopen
       * the playlist (a full write + parse) once per result. */
      const char *group_key = (*manual_scan->task_config->playlist_file)
         ? manual_scan->task_config->playlist_file
         : result->db_name;
      bool entry_present;
      bool is_m3u;

      /* The floor: one result per gather regardless of the window,
       * then yield between any two results. */
      if (!first && !task_nbio_slice_within_budget(&b, 0, 0))
      {
         task_nbio_slice_close(&b);
         return false;
      }
      first = false;

      /* Results own their names throughout the flush. Reuse the
       * display name across consecutive matches within this slice. */
      if (!last_db || !string_is_equal(last_db, result->db_name))
      {
         last_db = result->db_name;
         strlcpy(db_name_noext, last_db, sizeof(db_name_noext));
         path_remove_extension(db_name_noext);
      }

      if (manual_scan->group)
      {
         if (!manual_scan_group_flush_takes(manual_scan, db_name_noext,
               result->entry_path))
         {
            manual_scan->flush_pos++;
            continue;
         }
      }
      /* Check if we need to switch to a different playlist */
      else if (!single_playlist && (!manual_scan->flush_group || !string_is_equal(manual_scan->flush_group, group_key)))
      {
         /* Write and close previous playlist if any, a batch of
          * entries a gather: this result is taken up again once it
          * is out, so a group that comes round again reads what was
          * written. */
         if (manual_scan->flush_playlist)
         {
            RARCH_LOG("[Scanner] Added %u entries to \"%s\".\n", manual_scan->flush_added, manual_scan->flush_group);
            manual_scan_write_start(manual_scan,
                  manual_scan->flush_playlist, true);
            manual_scan->flush_playlist = NULL;
            manual_scan->flush_added = 0;
            if (!manual_scan_write_tick(manual_scan, &b))
            {
               task_nbio_slice_close(&b);
               return false;
            }
         }
         playlist_dedup_free(manual_scan->flush_dedup);
         manual_scan->flush_dedup = NULL;

         /* Open new playlist - if not fixed, use database name */
         if (!*manual_scan->task_config->playlist_file)
         {
            manual_scan->flush_group = result->db_name;
            manual_scan->flush_path_buf[0] = '\0';
            if (manual_scan->playlist_directory && *manual_scan->playlist_directory)
               fill_pathname_join_special(manual_scan->flush_path_buf, manual_scan->playlist_directory,
                     result->db_name, str_len);
            playlist_config_set_path(&manual_scan->playlist_config, manual_scan->flush_path_buf);
         }
         else
         {
            manual_scan->flush_group = manual_scan->task_config->playlist_file;
            playlist_config_set_path(&manual_scan->playlist_config, manual_scan->flush_group);
         }

         manual_scan->flush_playlist = playlist_init(&manual_scan->playlist_config);

         /* Check before use: the playlist_set_scan_* calls below are
          * not all NULL-guarded (playlist_set_scan_search_recursively,
          * playlist_set_sort_mode, playlist_qsort, playlist_write_file
          * and several others dereference unconditionally), so this
          * test must come before all of them. */
         if (!manual_scan->flush_playlist)
         {
            RARCH_ERR("[Scanner] Failed to open playlist: \"%s\".\n", result->db_name);
            manual_scan->flush_group = NULL;
            /* Advance past this result before continuing, or the
             * same unopenable playlist is retried every gather
             * forever. */
            manual_scan->flush_pos++;
            continue;
         }

         /* NULL on failure: existence checks then take the linear
          * fallback below */
         manual_scan->flush_dedup = playlist_dedup_init();

         /* Set default core, if required.
          * A file is only added: the playlist keeps its own. */
         if (    manual_scan->task_config->core_set
             && !manual_scan->task_config->content_is_file)
         {
            playlist_set_default_core_path(manual_scan->flush_playlist,
                  manual_scan->task_config->core_path);
            playlist_set_default_core_name(manual_scan->flush_playlist,
                  manual_scan->task_config->core_name);
         }

         /* Record remaining scan parameters to enable
          * subsequent 'refresh playlist' operations.
          * A file is only added, so the playlist keeps its folder's scan
          * settings. */
         if (!manual_scan->task_config->content_is_file)
         {
            playlist_set_scan_content_dir(manual_scan->flush_playlist,
                  manual_scan->task_config->content_dir);
            playlist_set_scan_file_exts(manual_scan->flush_playlist,
                  manual_scan->task_config->file_exts_custom_set ?
                        manual_scan->task_config->file_exts : NULL);
            if (manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_DAT_LOOSE ||
                manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_DAT_STRICT)
               playlist_set_scan_dat_file_path(manual_scan->flush_playlist,
                     manual_scan->task_config->dat_file_path);
            playlist_set_scan_database_name(manual_scan->flush_playlist,
                     manual_scan->task_config->database_name);
            playlist_set_scan_search_recursively(manual_scan->flush_playlist,
                  manual_scan->task_config->search_recursively);
            playlist_set_scan_search_archives(manual_scan->flush_playlist,
                  manual_scan->task_config->search_archives);
            playlist_set_scan_filter_dat_content(manual_scan->flush_playlist,
                  manual_scan->task_config->filter_dat_content);
            playlist_set_scan_overwrite_playlist(manual_scan->flush_playlist,
                  manual_scan->task_config->overwrite_playlist);
            playlist_set_scan_db_usage(manual_scan->flush_playlist,
                  manual_scan->task_config->db_usage);
            playlist_set_scan_omit_db_ref(manual_scan->flush_playlist,
                  manual_scan->task_config->omit_db_reference);
         }

         RARCH_LOG("[Scanner] Processing playlist: \"%s\".\n", result->db_name);
      }

      /* Index the playlist's pre-existing entries before consulting
       * the dedup index, resuming across gathers on the shared
       * window.  flush_pos has not advanced, so a resumed gather
       * re-enters here with the same group. */
      if (   manual_scan->flush_dedup
          && manual_scan->flush_playlist
          && !playlist_dedup_seed_step(manual_scan->flush_dedup,
                manual_scan->flush_playlist,
                manual_scan_walk_within_budget, &b))
      {
         task_nbio_slice_close(&b);
         return false;
      }

      /* Add entry to playlist if it doesn't already exist */
      /* ...except for M3U, since the processing occurs at the end,
         we overwrite any previous m3u entry (which has same file,
         but less descriptive label, database, crc */
      is_m3u        = rm3u_is_m3u_filestream(result->entry_path);
      /* will_add records the path as present exactly when this
       * result is pushed below: when absent (the push is
       * unconditional), and in the m3u-present case the path
       * remains present across the delete + re-push. */
      entry_present = manual_scan->flush_dedup
         ? playlist_dedup_check_add(manual_scan->flush_dedup,
               manual_scan->flush_playlist, result->entry_path, true)
         : playlist_entry_exists(manual_scan->flush_playlist,
               result->entry_path);

      if (manual_scan->flush_playlist && (!entry_present || is_m3u))
      {
         struct playlist_entry entry;

         if(is_m3u)
            playlist_delete_by_path(manual_scan->flush_playlist, result->entry_path);
         
         /* Build entry */
         entry.path              = result->entry_path;
         entry.label             = result->entry_label;
         entry.core_path         = (char*)"DETECT";
         entry.core_name         = (char*)"DETECT";
         entry.db_name           = result->db_name;
         entry.crc32             = result->db_crc;
         entry.subsystem_ident   = NULL;
         entry.subsystem_name    = NULL;
         entry.subsystem_roms    = NULL;
         PLAYLIST_SET_ENTRY_SLOT(&entry, 0);
         PLAYLIST_SET_RUNTIME_HOURS(&entry, 0);
         PLAYLIST_SET_RUNTIME_MINUTES(&entry, 0);
         PLAYLIST_SET_RUNTIME_SECONDS(&entry, 0);
         PLAYLIST_SET_LAST_PLAYED_YEAR(&entry, 0);
         PLAYLIST_SET_LAST_PLAYED_MONTH(&entry, 0);
         PLAYLIST_SET_LAST_PLAYED_DAY(&entry, 0);
         PLAYLIST_SET_LAST_PLAYED_HOUR(&entry, 0);
         PLAYLIST_SET_LAST_PLAYED_MINUTE(&entry, 0);
         PLAYLIST_SET_LAST_PLAYED_SECOND(&entry, 0);

         /* Absence is proven: the existence check above said so, or
          * this is an m3u whose previous entries were just deleted.
          * The checked playlist_push() would re-scan the entire
          * playlist for the same answer. */
         playlist_push_unchecked_dedup(manual_scan->flush_playlist,
               &entry, manual_scan->flush_dedup);
         manual_scan->flush_added++;
         /* A present m3u is replaced, not added. */
         if (entry_present)
            manual_scan->result.duplicates++;
         else
            manual_scan->result.added++;

         RARCH_LOG("[Scanner] Add \"%s / %s\".\n", db_name_noext, result->entry_label);

         if (manual_scan->task_config->cli_scan_output)
            task_database_scan_console_output(stdout,
                  result->entry_label, db_name_noext, SCAN_CONSOLE_ADDED);
      }
      /* Entry already exists - output duplicate indicator for CLI scans */
      else if (manual_scan->flush_playlist)
      {
         manual_scan->result.duplicates++;
         if (manual_scan->task_config->cli_scan_output)
            task_database_scan_console_output(stdout,
                  result->entry_label, db_name_noext,
                  SCAN_CONSOLE_DUPLICATE);
      }

      manual_scan->flush_pos++;
   }

   /* Write and close final playlist */
   if (manual_scan->flush_playlist)
   {
      RARCH_LOG("[Scanner] Added %u entries to \"%s\".\n", manual_scan->flush_added, manual_scan->flush_group);
      manual_scan_sort(manual_scan);
      /* Write and free whatever this flush opened.  Only the
       * single-playlist path borrows manual_scan->playlist, which the
       * handle teardown owns; comparing the handles says that exactly,
       * where the previous string compare against playlist_file also
       * matched the playlist this flush had opened itself and leaked
       * it.  A group's members are written after. */
      if (!manual_scan->group)
         manual_scan_write_start(manual_scan, manual_scan->flush_playlist,
               manual_scan->flush_playlist != manual_scan->playlist);
      manual_scan->flush_playlist = NULL;
   }
   if (!manual_scan_write_tick(manual_scan, &b))
   {
      task_nbio_slice_close(&b);
      return false;
   }

   playlist_dedup_free(manual_scan->flush_dedup);
   manual_scan->flush_dedup = NULL;
   /* A group's members are then written from the first */
   manual_scan->group_index = 0;

   free(manual_scan->flush_path_buf);
   manual_scan->flush_path_buf = NULL;
   RARCH_LOG("[Scanner] Batch playlist update complete.\n");
   task_nbio_slice_close(&b);
   return true;
}

/* Writes every member of a group scan, new entries or not, yielding
 * between members and within a large one; true once all are written. */
static bool manual_scan_group_write_tick(manual_scan_handle_t *manual_scan)
{
   nbio_budget_t b;

   task_nbio_slice_open(&b);
   for (;;)
   {
      /* The member in flight first, a batch of entries a gather */
      if (!manual_scan_write_tick(manual_scan, &b))
      {
         task_nbio_slice_close(&b);
         return false;
      }
      if (manual_scan->group_index >= manual_scan->group->size)
         break;
      /* The window's floor grants the first */
      if (!task_nbio_slice_within_budget(&b, 0, 0))
      {
         task_nbio_slice_close(&b);
         return false;
      }
      manual_scan_write_start(manual_scan,
            manual_scan->group_playlists[manual_scan->group_index++],
            false);
   }
   task_nbio_slice_close(&b);
   return true;
}

#ifdef HAVE_LIBRETRODB
static bool task_push_dbscan_kind(const char *fullpath,
      enum manual_content_scan_path_kind kind, retro_task_callback_t cb,
      void *user_data)
{
   if (task_dbscan_chain_refuse())
      return false;
   manual_content_scan_set_menu_content_dir_kind(fullpath, kind);
   return task_push_manual_content_scan(false, cb, user_data);
}

bool task_push_dbscan(const char *fullpath, retro_task_callback_t cb,
      void *user_data)
{
   return task_push_dbscan_kind(fullpath, MANUAL_CONTENT_SCAN_PATH_UNKNOWN,
         cb, user_data);
}

bool task_push_dbscan_known(const char *fullpath, bool is_dir,
      retro_task_callback_t cb, void *user_data)
{
   return task_push_dbscan_kind(fullpath, is_dir
         ? MANUAL_CONTENT_SCAN_PATH_FOLDER : MANUAL_CONTENT_SCAN_PATH_FILE,
         cb, user_data);
}

#endif

/* Release resources owned separately from the task allocation. */
static void manual_scan_release_resources(manual_scan_handle_t *manual_scan)
{
   if (!manual_scan)
      return;

#ifdef SCAN_HAVE_READERS
   scan_readers_stop(manual_scan);
#endif

   /* A cancelled task can die mid-flush: close the playlist the
    * flush had open.  This must run before manual_scan->playlist is
    * released below - in single-playlist mode flush_playlist borrows
    * that handle, and the identity comparison that prevents a double
    * free needs the pointer still live to say so. */
   if (  manual_scan->flush_playlist
       && manual_scan->flush_playlist != manual_scan->playlist
       && !manual_scan->group)
      playlist_free(manual_scan->flush_playlist);
   manual_scan->flush_playlist = NULL;

   /* ...or mid-write: the file stays as it was */
   playlist_write_abort(manual_scan->scan_write);
   manual_scan->scan_write = NULL;
   free(manual_scan->scan_unsaved);
   manual_scan->scan_unsaved = NULL;
   if (manual_scan->scan_write_frees)
      playlist_free(manual_scan->scan_write_playlist);
   manual_scan->scan_write_playlist = NULL;

   /* The dedup index owns all of its state; order relative to the
    * playlist frees is immaterial. */
   playlist_dedup_free(manual_scan->flush_dedup);
   manual_scan->flush_dedup = NULL;

   if (manual_scan->flush_path_buf)
   {
      free(manual_scan->flush_path_buf);
      manual_scan->flush_path_buf = NULL;
   }

   /* A group scan's manual_scan->playlist borrows a member */
   if (manual_scan->group_playlists)
   {
      size_t i;
      for (i = 0; i < manual_scan->group->size; i++)
         playlist_free(manual_scan->group_playlists[i]);
      free(manual_scan->group_playlists);
      manual_scan->group_playlists = NULL;
      manual_scan->playlist        = NULL;
   }
   scan_paths_free(manual_scan->group);
   manual_scan->group = NULL;

   if (manual_scan->playlist)
   {
      playlist_free(manual_scan->playlist);
      manual_scan->playlist = NULL;
   }

   if (manual_scan->clean_buf)
   {
      free(manual_scan->clean_buf);
      manual_scan->clean_buf = NULL;
   }
   free(manual_scan->clean_look.buf);
   manual_scan->clean_look.buf = NULL;

   /* A cancelled task can die mid-walk or mid-DAT-read; the
    * iterator closes any directory handles still open, and the
    * read buffer is only non-NULL while its ownership is still
    * here (it passes to logiqx_dat_init_owned() on completion). */
   if (manual_scan->content_iter)
   {
      dir_list_iter_free(manual_scan->content_iter);
      manual_scan->content_iter = NULL;
   }

   if (manual_scan->dat_stream)
   {
      filestream_close(manual_scan->dat_stream);
      manual_scan->dat_stream = NULL;
   }

   if (manual_scan->dat_buf)
   {
      free(manual_scan->dat_buf);
      manual_scan->dat_buf = NULL;
   }

   /* A cancelled task can also die mid-parse. */
   if (manual_scan->dat_parse)
   {
      logiqx_dat_parse_abort(manual_scan->dat_parse);
      manual_scan->dat_parse = NULL;
   }

   /* Results may borrow list-owned paths. Release them first. */
   scan_results_free(&manual_scan->scan_results);

   if (manual_scan->content_list)
   {
      scan_paths_free(manual_scan->content_list);
      manual_scan->content_list = NULL;
   }

   free(manual_scan->progress_owed);
   manual_scan->progress_owed = NULL;

   RETRO_ARRAY_FREE(manual_scan->m3us, manual_scan->m3us_size);

   if (manual_scan->dat_file)
   {
      logiqx_dat_free(manual_scan->dat_file);
      manual_scan->dat_file = NULL;
   }

#ifdef HAVE_LIBRETRODB
   if (1)
   {
      database_state_handle_t *dbstate = &manual_scan->state;

      if (dbstate)
      {
         /* The per-database arrays are sized from the list, so the
          * count has to be taken before the list goes away.  Reading
          * it afterwards is a use-after-free, and the value it
          * returns then drives the loops below. */
         size_t db_count = dbstate->list ? dbstate->list->size : 0;

         task_database_crc_close(dbstate);
         task_database_members_free(dbstate->members);
         dbstate->members = NULL;
         free(dbstate->members_walk);
         dbstate->members_walk = NULL;
         task_database_index_close(dbstate);
#ifdef SCAN_HAVE_READERS
         database_info_index_job_free(manual_scan->setfp_job);
         manual_scan->setfp_job = NULL;
#endif
         if (dbstate->list)
         {
            scan_paths_free(dbstate->list);
            dbstate->list = NULL;
         }
         /* A cancelled task may still hold an indexed or queried result. */
         task_database_result_clear(dbstate);
         if (dbstate->crc_index)
         {
            size_t ci;
            for (ci = 0; ci < db_count; ci++)
               database_info_crc_index_free(dbstate->crc_index[ci]);
            dbstate->crc_index = NULL;
         }
         if (dbstate->serial_index)
         {
            size_t si;
            for (si = 0; si < db_count; si++)
               database_info_serial_index_free(dbstate->serial_index[si]);
            dbstate->serial_index = NULL;
         }
         if (dbstate->setfp_index)
         {
            size_t fi;
            for (fi = 0; fi < db_count; fi++)
               database_info_crc_index_free(dbstate->setfp_index[fi]);
            dbstate->setfp_index = NULL;
         }
         if (dbstate->claim_exts)
         {
            size_t ce;
            for (ce = 0; ce < db_count; ce++)
               free(dbstate->claim_exts[ce]);
            dbstate->claim_exts = NULL;
         }
         if (dbstate->min_sizes)
            free(dbstate->min_sizes);
         dbstate->min_sizes = NULL;
         dbstate->max_sizes = NULL;
         dbstate->flags     = NULL;
      }

      if (manual_scan->state.buf)
         free(manual_scan->state.buf);
   }
#endif
}

static void cb_task_manual_content_scan(
      retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   manual_scan_handle_t *manual_scan = NULL;
   playlist_t *cached_playlist       = playlist_get_cached();
#if defined(HAVE_MENU)
   struct menu_state *menu_st        = menu_state_get_ptr();
   if (!task)
      goto end;
#else
   if (!task)
      return;
#endif

   /* At retrieval, on the main thread, where the companion
    * belongs: ui_companion_driver_notify_refresh reads companion
    * state that main-thread code owns, so the handler must not
    * call it from the worker. */
   ui_companion_driver_notify_refresh();

   if (!(manual_scan = (manual_scan_handle_t*)task->state))
   {
#if defined(HAVE_MENU)
      goto end;
#else
      return;
#endif
   }

   /* If the manual content scan task has modified the
    * currently cached playlist, then it must be re-cached
    * (otherwise changes will be lost if the currently
    * cached playlist is saved to disk for any reason...) */
   if (cached_playlist)
   {
      if (string_is_equal(
            manual_scan->playlist_config.path,
            playlist_get_conf_path(cached_playlist)))
      {
         playlist_config_t playlist_config;

         /* Copy configuration of cached playlist
          * (could use manual_scan->playlist_config,
          * but doing it this way guarantees that
          * the cached playlist is preserved in
          * its original state) */
         if (playlist_config_copy(
               playlist_get_config(cached_playlist),
               &playlist_config))
         {
            playlist_free_cached();
            playlist_init_cached(&playlist_config);
         }
      }
   }

#if defined(HAVE_MENU)
end:
#endif
   /* The caller's callback, if it gave one.  Read before the handle is
    * released below.
    *
    * Outside the HAVE_MENU block deliberately: inside it, a build
    * without menu support runs the scan and then drops the callback,
    * and a caller waiting on it waits forever.
    * The in-tree callers only supply one under HAVE_MENU themselves,
    * which is why nothing noticed, but the parameter is not
    * documented as menu-only and the sample in samples/tasks/database
    * hangs on exactly this. */
   if (manual_scan && manual_scan->user_cb)
   {
      if (err)
         manual_scan->result.failed = true;
      manual_scan->user_cb(task, &manual_scan->result,
            manual_scan->user_data, err);
   }

#if defined(HAVE_MENU)
   /* When creating playlists, the playlist tabs of
    * any active menu driver must be refreshed */
   if (   
#ifdef HAVE_LIBRETRODB
         (!manual_scan || 
         (manual_scan->flags & DB_HANDLE_FLAG_DO_MENU_REFRESH)) && 
#endif
       menu_st->driver_ctx->environ_cb)
      menu_st->driver_ctx->environ_cb(MENU_ENVIRON_RESET_HORIZONTAL_LIST,
            NULL, menu_st->userdata);
#endif
}

static void task_manual_content_scan_free(retro_task_t *task)
{
   manual_scan_handle_t *manual_scan = NULL;

   if (!task)
      return;

   manual_scan = (manual_scan_handle_t*)task->state;

   manual_scan_release_resources(manual_scan);
}

/* --- MANUAL_SCAN_BEGIN family ---------------------------------------
 *
 * A short sequence of budgeted sub-states sharing the per-frame I/O
 * window with the file-transfer spine (task_nbio_slice_*).  The walk
 * is incremental and lands directly in the content list, and the DAT
 * is read in chunks into a single buffer that is then handed to the
 * parser whole, so no single gather freezes the frame.  Each
 * sub-state function returns true when the task must finish (error
 * or nothing to scan). */

/* Chunk size for the budgeted DAT read.  Large enough that fast
 * storage delivers a big DAT in a handful of gathers, small enough
 * that the guaranteed floor chunk of a spent window costs well under
 * a millisecond. */
#define MANUAL_SCAN_DAT_CHUNK (256 * 1024)

/* Bytes of XML handed to logiqx_dat_parse_step() per step: small
 * enough that several steps fit one shared window in a plain build
 * and one step stays frame-sized even under sanitizer inflation,
 * large enough that a MAME-sized list completes in a few hundred
 * steps. */
#define MANUAL_SCAN_DAT_PARSE_STEP (256 * 1024)

/* dir_list_iter_step()'s budget callback carries no sizes. */
static bool manual_scan_walk_within_budget(void *ud)
{
   return task_nbio_slice_within_budget(ud, 0, 0);
}

#ifdef HAVE_SMBCLIENT
/* True when no SMB server is set, or the smb:// URL @dir names
 * another share than the SMB settings: @reason says which, and
 * @detail the configured share on a mismatch, else "".  No I/O. */
static bool scan_smb_url_refused(const char *dir,
      enum msg_hash_enums *reason, char *detail, size_t len)
{
   *reason = MSG_UNKNOWN;
   switch (smb_url_check(dir, detail, len))
   {
      case SMB_URL_NO_SERVER:
         *reason = MSG_SCAN_SMB_NO_SERVER;
         return true;
      case SMB_URL_SHARE_DIFFERS:
         *reason = MSG_SCAN_SMB_SHARE_DIFFERS;
         return true;
      case SMB_URL_OK:
         break;
   }
   return false;
}

/* Why the smb:// folder @dir, which a stat did not find, cannot be
 * read: its share's recorded connect failure, or MSG_UNKNOWN when
 * nothing is known (the server answered, the folder is not there). */
static enum msg_hash_enums scan_smb_failure_reason(const char *dir)
{
   switch (smb_url_failure(dir))
   {
      case SMB_FAILURE_RESOLVE:
         return MSG_SCAN_SMB_CANNOT_RESOLVE;
      case SMB_FAILURE_CONNECT:
         return MSG_SCAN_SMB_CANNOT_CONNECT;
      case SMB_FAILURE_LOGIN:
         return MSG_SCAN_SMB_LOGIN_FAILED;
      case SMB_FAILURE_SHARE:
         return MSG_SCAN_SMB_NO_SHARE;
      case SMB_FAILURE_UNKNOWN:
      case SMB_FAILURE_CONNECTED:
         break;
   }
   return MSG_UNKNOWN;
}

/* False when the smb:// folder @dir cannot be scanned: @reason is then
 * the MSG_SCAN_SMB_* that says why, or MSG_UNKNOWN when nothing is
 * known, and @detail the setting a host or share mismatch names, else
 * "".  Not for the main thread. */
static bool scan_smb_folder_ok(const char *dir,
      enum msg_hash_enums *reason, char *detail, size_t len)
{
   if (scan_smb_url_refused(dir, reason, detail, len))
      return false;
   if (path_is_valid(dir))
      return true;
   *reason = scan_smb_failure_reason(dir);
   return false;
}

/* Tells why the smb:// folder @dir cannot be scanned: the menu
 * notification and the log line; @fail gets the --scan text. */
static void scan_smb_tell(const char *dir, enum msg_hash_enums reason,
      const char *detail, char *fail, size_t len)
{
   size_t _len;
   char *s;
   const char *_msg;

   if (reason == MSG_UNKNOWN)
   {
      _msg = msg_hash_to_str(MSG_MANUAL_CONTENT_SCAN_INVALID_CONTENT);
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      /* As a missing local path reads */
      strlcpy(fail, "not found", len);
      return;
   }
   /* English for --scan and the log, whatever the UI language */
   if (*detail)
      snprintf(fail, len, "%s %s", msg_hash_to_str_us(reason), detail);
   else
      strlcpy(fail, msg_hash_to_str_us(reason), len);
   RARCH_ERR("[Scanner] %s: %s\n", dir, fail);
   _msg = msg_hash_to_str(reason);
   _len = strlen(_msg) + strlen(detail) + strlen(dir) + 4;
   if ((s = (char*)malloc(_len)))
   {
      if (*detail)
         snprintf(s, _len, "%s %s: %s", _msg, detail, dir);
      else
         snprintf(s, _len, "%s: %s", _msg, dir);
      runloop_msg_queue_push(s, strlen(s), 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      free(s);
   }
}

/* True, with the reason told, when the smb:// content folder cannot
 * be scanned. */
static bool manual_scan_smb_refused(manual_scan_handle_t *manual_scan)
{
   enum msg_hash_enums reason;
   char detail[256];
   const char *dir = manual_scan->task_config->content_dir;

   if (scan_smb_folder_ok(dir, &reason, detail, sizeof(detail)))
      return false;
   scan_smb_tell(dir, reason, detail, manual_scan->smb_fail,
         sizeof(manual_scan->smb_fail));
   manual_scan->fail_msg = manual_scan->smb_fail;
   return true;
}
#endif

#ifdef HAVE_LIBRETRODB
/* Group names are playlist stems; a specific selection replaces its
 * existing extension. Build each result in the scan list's path block. */
static bool manual_scan_append_database(struct scan_paths *list,
      const char *dir, const char *name, bool replace_extension)
{
   const char *dot = replace_extension ? path_get_extension_mutable(name) : NULL;
   size_t stem = dot ? (size_t)(dot - name) : strlen(name);
   size_t cap = MIN(PATH_MAX_LENGTH, MIN(strlen(dir), PATH_MAX_LENGTH)
         + MIN(stem, PATH_MAX_LENGTH) + sizeof("/.rdb"));
   char *path = scan_paths_reserve(list, cap, 0);
   size_t used;

   if (!path)
      return false;
   used = fill_pathname_join(path, dir, "", cap);
   stem = MIN(stem, cap - used - 1);
   memcpy(path + used, name, stem);
   used += stem;
   strlcpy(path + used, ".rdb", cap - used);
   return true;
}
#endif

static bool manual_scan_begin_setup(retro_task_t *task,
      manual_scan_handle_t *manual_scan)
{
   /* Initialize scan results accumulation */
   if (!scan_results_init(&manual_scan->scan_results, 1024))
   {
      RARCH_ERR("[Scanner] Failed to initialize scan results\n");
      return true;
   }

#ifdef HAVE_SMBCLIENT
   /* Before the split: an unreachable folder would scan as a single
    * file or a one-entry list. */
   if (   string_starts_with_size(manual_scan->task_config->content_dir,
             "smb://", STRLEN_CONST("smb://"))
       && manual_scan_smb_refused(manual_scan))
      return true;
#endif

#ifdef HAVE_LIBRETRODB
   if ((manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_STRICT ||
        manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_LOOSE) &&
       !(manual_scan->flags & DB_HANDLE_FLAG_SCAN_STARTED))
   {
      database_state_handle_t *dbstate = &manual_scan->state;

      manual_scan->flags       |= DB_HANDLE_FLAG_SCAN_STARTED;

      /* No content dir: nothing to scan. */
      if (!*manual_scan->task_config->content_dir)
         return true;

      if (manual_scan->flags & DB_HANDLE_FLAG_IS_DIRECTORY)
      {
         core_info_list_t *core_info_list = NULL;
         char *file_exts                  =
               manual_scan->task_config->file_exts;

         if (!file_exts || !*file_exts)
            core_info_get_list(&core_info_list);

         if ((manual_scan->content_list = scan_paths_new()))
            manual_scan->content_iter = scan_paths_walk(
                  manual_scan->task_config->content_dir,
                  core_info_list ? core_info_list->all_ext : file_exts,
                  manual_scan->flags & DB_HANDLE_FLAG_SHOW_HIDDEN_FILES,
                  manual_scan->task_config->search_archives,
                  manual_scan->task_config->search_recursively,
                  manual_scan->content_list);

         if (!manual_scan->content_iter)
         {
            const char *_msg = msg_hash_to_str(MSG_MANUAL_CONTENT_SCAN_INVALID_CONTENT);
            runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
            manual_scan->fail_msg = _msg;
            return true;
         }
      }
      else
      {

         manual_scan->content_list = scan_paths_new();
         if (!manual_scan->content_list ||
               !scan_paths_append(manual_scan->content_list,
                     manual_scan->task_config->content_dir, 0))
            return true;
         manual_scan->handle.type   = DATABASE_TYPE_ITERATE;
         manual_scan->handle.status = DATABASE_STATUS_ITERATE_START;
      }

      if (dbstate && !dbstate->list)
      {
         if (manual_scan->content_database_path && *manual_scan->content_database_path)
         {
            if (manual_scan->group || manual_scan->task_config->db_selection
                  == MANUAL_CONTENT_SCAN_SELECT_DB_SPECIFIC)
            {
               size_t i;
               size_t count = manual_scan->group ? manual_scan->group->size : 1;
               if (!(dbstate->list = scan_paths_new()))
                  return true;
               for (i = 0; i < count; i++)
               {
                  const char *name = manual_scan->group
                        ? manual_scan->group->rows[i].path
                        : manual_scan->task_config->database_name;
                  if (!manual_scan_append_database(dbstate->list,
                           manual_scan->content_database_path, name, !manual_scan->group))
                     return true;
               }
            }
            else
            {
               dbstate->list        = scan_paths_list_dir(
                     manual_scan->content_database_path,
                     "rdb", manual_scan->flags & DB_HANDLE_FLAG_SHOW_HIDDEN_FILES);
            }

            /* Size the per-database size/flag caches to the
             * database list we just built.  Both branches
             * above land here. */
            if (   dbstate->list
                && !task_database_state_alloc_arrays(dbstate))
            {
               RARCH_ERR("[Scanner] Out of memory allocating database state\n");
               return true;
            }
         }

         /* A missing or unset folder holds no database, as an empty
          * one does: the end step reports it. */
         if (!dbstate->list && !(dbstate->list = scan_paths_new()))
            return true;
      }
   }
   else
#endif
   {
      /* Get allowed file extensions list */
      if (*manual_scan->task_config->file_exts)
         manual_scan->clean_exts = manual_scan->task_config->file_exts;

      if (!manual_content_scan_content_list_iter_new(
               manual_scan->task_config,
               &manual_scan->content_list,
               &manual_scan->content_iter))
      {
         const char *_msg = msg_hash_to_str(MSG_MANUAL_CONTENT_SCAN_INVALID_CONTENT);
         runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,\
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
         manual_scan->fail_msg = _msg;
         return true;
      }
      RARCH_LOG("[Scanner] %s\"%s\"...\n", msg_hash_to_str(MSG_MANUAL_CONTENT_SCAN_START), manual_scan->task_config->content_dir);
      if (manual_scan->task_config->cli_scan_output)
         printf("%s\"%s\"...\n", msg_hash_to_str(MSG_MANUAL_CONTENT_SCAN_START), manual_scan->task_config->content_dir);
   }

   /* Log the folder being scanned on every path; plain (non-database)
    * scans used to log nothing. */
   {
      const char *scan_start  = msg_hash_to_str(MSG_MANUAL_CONTENT_SCAN_START);
      const char *content_dir = manual_scan->task_config->content_dir;
      RARCH_LOG("[Scanner] %s\"%s\"...\n", scan_start, content_dir);
      if (manual_scan->task_config->cli_scan_output)
         printf("%s\"%s\"...\n", scan_start, content_dir);
   }

   manual_scan->status = MANUAL_SCAN_BEGIN_DIR_LIST;
   return false;
}

static bool manual_scan_begin_dir_list(retro_task_t *task,
      manual_scan_handle_t *manual_scan, nbio_budget_t *b)
{
#ifdef HAVE_LIBRETRODB
   bool is_db_scan =
         (manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_STRICT ||
          manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_LOOSE);
#endif

   (void)task;

   if (manual_scan->content_iter)
   {
      int r = dir_list_iter_step(manual_scan->content_iter,
            manual_scan_walk_within_budget, b);

      if (r == 0)   /* window spent - resume next gather */
         return false;

      /* Overwriting would drop the entries of the files not seen */
      if (     manual_scan->task_config->overwrite_playlist
            && dir_list_iter_incomplete(manual_scan->content_iter))
      {
         RARCH_ERR("[Scanner] Could not read all of \"%s\", its playlist is left as it is.\n",
               manual_scan->task_config->content_dir);
         r = -1;
      }

      dir_list_iter_free(manual_scan->content_iter);
      manual_scan->content_iter = NULL;

      if (r < 0)
      {
         /* Out of memory, or cut short: the end a folder that cannot
          * be opened comes to */
         const char *_msg = msg_hash_to_str(MSG_MANUAL_CONTENT_SCAN_INVALID_CONTENT);
         runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
         manual_scan->fail_msg = _msg;
         return true;
      }
   }

   /* Walk complete (or was never needed): finalize per branch. */
#ifdef HAVE_LIBRETRODB
   if (is_db_scan)
   {
      if (  (manual_scan->flags & DB_HANDLE_FLAG_IS_DIRECTORY)
          && manual_scan->handle.status == DATABASE_STATUS_NONE)
      {
         if (  !manual_scan->content_list
             || manual_scan->content_list->size < 1)
         {
            const char *_msg = msg_hash_to_str(MSG_MANUAL_CONTENT_SCAN_INVALID_CONTENT);
            runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
            manual_scan->fail_msg = _msg;
            return true;
         }

         manual_content_scan_sort_disc_first(manual_scan->content_list);
         manual_scan->handle.type   = DATABASE_TYPE_ITERATE;
         manual_scan->handle.status = DATABASE_STATUS_ITERATE_START;
      }
   }
   else
#endif
   {
      /* The blocking getter rejected an empty listing before the
       * task ever saw it; apply the same rule, then the same
       * alphabetical sort (task status messages would be
       * unintuitive in readdir order). */
      if (  !manual_scan->content_list
          || manual_scan->content_list->size < 1)
      {
         const char *_msg = msg_hash_to_str(MSG_MANUAL_CONTENT_SCAN_INVALID_CONTENT);
         runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,\
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
         manual_scan->fail_msg = _msg;
         return true;
      }
      scan_paths_sort(manual_scan->content_list);
   }

   /* content_list is now complete and will not be reordered again;
    * freeze its size as the progress denominator before either scan
    * path gets a chance to append any archive member to it. A failed
    * allocation here just means the two percent call sites fall back
    * to their plain computation - never a reason to fail the scan. */
   manual_scan->progress_total     = manual_scan->content_list->size;
   manual_scan->progress_last_size = manual_scan->content_list->size;
   manual_scan->progress_owed      = (size_t*)calloc(
         manual_scan->content_list->size, sizeof(size_t));

   manual_scan->status = MANUAL_SCAN_BEGIN_DAT_LOAD;
   return false;
}

static bool manual_scan_begin_dat_load(retro_task_t *task,
      manual_scan_handle_t *manual_scan, nbio_budget_t *b)
{
   bool first = true;

   (void)task;

   if (!((manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_DAT_STRICT ||
          manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_DAT_LOOSE) &&
         *manual_scan->task_config->dat_file_path))
   {
      manual_scan->status = MANUAL_SCAN_BEGIN_PLAYLIST;
      return false;
   }

   if (manual_scan->dat_parse)
      goto parse_phase;

   if (!manual_scan->dat_stream)
   {
      /* Validate path and size up front through the same
       * predicate the menu applied when the path was chosen, so
       * the task cannot drift from the menu's acceptance rules,
       * and size the destination buffer once. */
      uint64_t dat_file_size = 0;
      int64_t _len           = 0;

      if (   !manual_content_scan_dat_path_is_valid(
                manual_scan->task_config->dat_file_path, &dat_file_size)
          /* Reject any size that would not fit in size_t on this
           * platform (mirrors rxml_load_document's guard). */
          || dat_file_size >= (uint64_t)((size_t)-1))
         goto error;
      _len = (int64_t)dat_file_size;

      if (!(manual_scan->dat_buf = (char*)malloc((size_t)(_len + 1))))
         goto error;

      if (!(manual_scan->dat_stream = filestream_open(
            manual_scan->task_config->dat_file_path,
            RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE)))
         goto error;

      manual_scan->dat_size = _len;
      manual_scan->dat_read = 0;
   }

   /* Budgeted fill.  The floor guarantees one chunk per gather even
    * when the shared window is already spent, so progress is made
    * whatever the concurrent load. */
   while (manual_scan->dat_read < manual_scan->dat_size)
   {
      int64_t want = manual_scan->dat_size - manual_scan->dat_read;
      int64_t got;

      if (!first && !task_nbio_slice_within_budget(b, 0, 0))
         return false;   /* resume next gather */
      first = false;

      if (want > MANUAL_SCAN_DAT_CHUNK)
         want = MANUAL_SCAN_DAT_CHUNK;

      got = filestream_read(manual_scan->dat_stream,
            manual_scan->dat_buf + manual_scan->dat_read, want);

      if (got <= 0)   /* truncated underneath us, or a read error */
         goto error;

      manual_scan->dat_read += got;
   }

   filestream_close(manual_scan->dat_stream);
   manual_scan->dat_stream = NULL;

   /* Hand the completed document to the incremental parser.
    * Ownership of the buffer transfers unconditionally: on failure
    * logiqx_dat_parse_begin_owned() frees it. */
   manual_scan->dat_buf[manual_scan->dat_size] = '\0';
   manual_scan->dat_parse = logiqx_dat_parse_begin_owned(
         manual_scan->dat_buf, (size_t)manual_scan->dat_size);
   manual_scan->dat_buf   = NULL;

   if (!manual_scan->dat_parse)
      goto error_no_cleanup;

parse_phase:
   /* Budgeted parse and index build: one step per gather whatever
    * the window says (the floor), then further steps while it
    * lasts.  A resumed gather jumps straight back here. */
   for (;;)
   {
      int r = logiqx_dat_parse_step(manual_scan->dat_parse,
            MANUAL_SCAN_DAT_PARSE_STEP);

      if (r < 0)
      {
         logiqx_dat_parse_end(manual_scan->dat_parse);   /* discards */
         manual_scan->dat_parse = NULL;
         goto error_no_cleanup;
      }
      if (r > 0)
         break;
      if (!task_nbio_slice_within_budget(b, 0, 0))
         return false;   /* resume next gather */
   }

   manual_scan->dat_file  = logiqx_dat_parse_end(manual_scan->dat_parse);
   manual_scan->dat_parse = NULL;

   if (!manual_scan->dat_file)
      goto error_no_cleanup;

   manual_scan->status = MANUAL_SCAN_BEGIN_PLAYLIST;
   return false;

error:
   if (manual_scan->dat_stream)
   {
      filestream_close(manual_scan->dat_stream);
      manual_scan->dat_stream = NULL;
   }
   if (manual_scan->dat_buf)
   {
      free(manual_scan->dat_buf);
      manual_scan->dat_buf = NULL;
   }
error_no_cleanup:
   {
      const char *_msg = msg_hash_to_str(MSG_MANUAL_CONTENT_SCAN_DAT_FILE_LOAD_ERROR);
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      manual_scan->fail_msg = _msg;
   }
   return true;
}

/* Readies @playlist as a refresh of it would: cleared when the scan
 * overwrites, then given the scan's default core and settings, with
 * @database_name. */
static void manual_scan_playlist_setup(
      const manual_scan_handle_t *manual_scan, playlist_t *playlist,
      const char *database_name)
{
   /* Reset playlist, if required */
   if (manual_scan->task_config->overwrite_playlist)
      playlist_clear(playlist);

   /* Set default core, if required.
    * A file is only added: the playlist keeps its own. */
   if (    manual_scan->task_config->core_set
       && !manual_scan->task_config->content_is_file)
   {
      playlist_set_default_core_path(playlist,
            manual_scan->task_config->core_path);
      playlist_set_default_core_name(playlist,
            manual_scan->task_config->core_name);
   }

   /* Record remaining scan parameters to enable
    * subsequent 'refresh playlist' operations.
    * A file is only added, so the playlist keeps its folder's scan
    * settings. */
   if (!manual_scan->task_config->content_is_file)
   {
      playlist_set_scan_content_dir(playlist,
            manual_scan->task_config->content_dir);
      playlist_set_scan_file_exts(playlist,
            manual_scan->task_config->file_exts_custom_set ?
                  manual_scan->task_config->file_exts : NULL);
      if (manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_DAT_LOOSE ||
          manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_DAT_STRICT)
         playlist_set_scan_dat_file_path(playlist,
               manual_scan->task_config->dat_file_path);
      playlist_set_scan_database_name(playlist, database_name);
      playlist_set_scan_search_recursively(playlist,
            manual_scan->task_config->search_recursively);
      playlist_set_scan_search_archives(playlist,
            manual_scan->task_config->search_archives);
      playlist_set_scan_filter_dat_content(playlist,
            manual_scan->task_config->filter_dat_content);
      playlist_set_scan_overwrite_playlist(playlist,
            manual_scan->task_config->overwrite_playlist);
      playlist_set_scan_db_usage(playlist,
            manual_scan->task_config->db_usage);
      playlist_set_scan_omit_db_ref(playlist,
            manual_scan->task_config->omit_db_reference);
   }
}

/* Opens the group's next member and readies it; false if it cannot
 * be opened. */
static bool manual_scan_group_open(manual_scan_handle_t *manual_scan)
{
   playlist_t *playlist;
   char *path = manual_scan->playlist_config.path;

   if (!manual_scan->playlist_directory)
      return false;
   manual_scan_group_path(manual_scan, manual_scan->group_index, path,
         sizeof(manual_scan->playlist_config.path));
   if (!(playlist = playlist_init(&manual_scan->playlist_config)))
      return false;
   manual_scan->group_playlists[manual_scan->group_index++] = playlist;
   /* "<name>.lpl", as its own refresh saves */
   manual_scan_playlist_setup(manual_scan, playlist,
         path_basename_nocompression(path));
   return true;
}

/* Moves the CLEAN pass to the group's next member; false after the
 * last, or for any other scan. */
static bool manual_scan_group_next(manual_scan_handle_t *manual_scan)
{
   if (!manual_scan->group)
      return false;
   if (++manual_scan->group_index >= manual_scan->group->size)
   {
      manual_scan->group_index = 0;
      return false;
   }
   manual_scan->playlist       =
         manual_scan->group_playlists[manual_scan->group_index];
   manual_scan->playlist_index = 0;
   manual_scan->playlist_size  = playlist_size(manual_scan->playlist);
   return true;
}

static bool manual_scan_begin_playlist(retro_task_t *task,
      manual_scan_handle_t *manual_scan, nbio_budget_t *b)
{
   (void)task;

   if (manual_scan->group)
   {
      /* The members while the window lasts: a gather that resumes
       * here opens at least one, on the window's floor */
      while (manual_scan->group_index < manual_scan->group->size)
      {
         if (!task_nbio_slice_within_budget(b, 0, 0))
            return false;
         if (!manual_scan_group_open(manual_scan))
            return true;
      }
      manual_scan->group_index = 0;
      manual_scan->playlist    = manual_scan->group_playlists[0];
   }
   else
   {
      /* Open playlist */
      if (manual_scan->task_config->target_is_single_determined_playlist &&
          !(manual_scan->playlist =
               playlist_init(&manual_scan->playlist_config)))
         return true;
      manual_scan_playlist_setup(manual_scan, manual_scan->playlist,
            manual_scan->task_config->database_name);
   }

   /* Get initial playlist size */
   manual_scan->playlist_size =
      playlist_size(manual_scan->playlist);

   /* All good - can start iterating
    * > If playlist has content and 'validate
    *   entries' is enabled, go to clean-up phase
    *   (a file is only added, so its scan prunes nothing)
    * > Otherwise go straight to content scan phase */
   if (    manual_scan->task_config->validate_entries
       && !manual_scan->task_config->content_is_file
       && (manual_scan->playlist_size > 0 || manual_scan->group))
      manual_scan->status = MANUAL_SCAN_ITERATE_CLEAN;
   else
   {
#ifdef HAVE_LIBRETRODB
      if (manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_LOOSE ||
          manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_STRICT)
         manual_scan->status = DATABASE_SCAN_ITERATE_START;
      else
#endif
         manual_scan->status = MANUAL_SCAN_ITERATE_CONTENT;
   }
   return false;
}

/* One gather's worth of BEGIN-family work.  Opens a share of the
 * per-frame window once, then runs sub-states back to back while they
 * complete inside it - so a small library still finishes the whole
 * BEGIN sequence (and often the whole scan setup) in a single tick.
 * Returns true when the task must finish. */
static bool task_manual_scan_begin_tick(retro_task_t *task,
      manual_scan_handle_t *manual_scan)
{
   nbio_budget_t b;
   bool error = false;

   task_nbio_slice_open(&b);

   for (;;)
   {
      enum manual_scan_status entry_status = manual_scan->status;

      switch (manual_scan->status)
      {
         case MANUAL_SCAN_BEGIN:
            error = manual_scan_begin_setup(task, manual_scan);
            break;
         case MANUAL_SCAN_BEGIN_DIR_LIST:
            error = manual_scan_begin_dir_list(task, manual_scan, &b);
            break;
         case MANUAL_SCAN_BEGIN_DAT_LOAD:
            error = manual_scan_begin_dat_load(task, manual_scan, &b);
            break;
         case MANUAL_SCAN_BEGIN_PLAYLIST:
            error = manual_scan_begin_playlist(task, manual_scan, &b);
            break;
         default:
            /* Left the BEGIN family: done for this gather. */
            task_nbio_slice_close(&b);
            return false;
      }

      if (error)
         break;
      /* A sub-state that kept its status yielded on the window. */
      if (manual_scan->status == entry_status)
         break;
      /* Collapse into the next sub-state only while budget lasts. */
      if (!task_nbio_slice_within_budget(&b, 0, 0))
         break;
   }

   task_nbio_slice_close(&b);
   return error;
}

/* Whether @path lies under @dir. */
static bool manual_scan_path_in_dir(const char *path, const char *dir)
{
   const char *d = dir;

   for (; *d; path++, d++)
   {
      if (PATH_CHAR_IS_SLASH(*path) && PATH_CHAR_IS_SLASH(*d))
         continue;
#ifdef _WIN32
      if (tolower((unsigned char)*path) != tolower((unsigned char)*d))
#else
      if (*path != *d)
#endif
         return false;
   }
   return d > dir && (PATH_CHAR_IS_SLASH(d[-1]) || PATH_CHAR_IS_SLASH(*path));
}

static enum manual_scan_dir_state manual_scan_probe_dir(const char *dir)
{
   enum manual_scan_dir_state state = MANUAL_SCAN_DIR_EMPTY;
   struct RDIR *rdir = retro_opendir_include_hidden(dir, true);

   if (!rdir)
      return MANUAL_SCAN_DIR_MISSING;
   while (retro_readdir(rdir))
   {
      const char *name = retro_dirent_get_name(rdir);

      if (   name && *name
          && !string_is_equal(name, ".")
          && !string_is_equal(name, ".."))
      {
         state = MANUAL_SCAN_DIR_FILLED;
         break;
      }
   }
   retro_closedir(rdir);
   return state;
}

/* Whether the CLEAN pass drops the entry at @path.  A missing file
 * goes only when its folder - the content folder for an entry inside
 * it - holds something, so entries on a drive that is not there stay;
 * the extension filter applies inside the content folder only. */
static bool manual_scan_clean_drop(manual_scan_handle_t *manual_scan,
      const char *path)
{
   const char *dir = manual_scan->task_config->content_dir;
   const char *ext = NULL;
   char *s         = NULL;
   char *root      = NULL;
   char *last_dir  = NULL;
   char *delim     = NULL;
   bool inside     = false;
   bool valid      = false;
   int there       = 0;

   if (!path || !*path)
      return true;

   /* Nearly every entry stops here, with no copy of its path and no
    * look at the content folder. */
   if ((there = playlist_content_path_presence(path)) < 0)
   {
      RARCH_WARN("[Scanner] Kept, its share does not answer: \"%s\".\n", path);
      return false;
   }
   valid = there > 0;
   if (   valid
       && (   !manual_scan->clean_exts
           || !(ext = path_get_extension(path))
           ||  manual_scan_ext_matches(manual_scan->clean_exts, ext)))
      return false;

   if (!manual_scan->clean_buf)
   {
      if (!(manual_scan->clean_buf = (char*)calloc(3, PATH_MAX_LENGTH)))
         return false;
      /* Entries are saved with their symlinks resolved */
      root = manual_scan->clean_buf + PATH_MAX_LENGTH;
      strlcpy(root, dir, PATH_MAX_LENGTH);
      if (   !path_resolve_realpath(root, PATH_MAX_LENGTH, true)
          ||  string_is_equal(root, dir))
         *root = '\0';
   }
   s        = manual_scan->clean_buf;
   root     = s    + PATH_MAX_LENGTH;
   last_dir = root + PATH_MAX_LENGTH;
   fill_pathname_expand_special(s, path, PATH_MAX_LENGTH);
   if ((delim = (char*)path_get_archive_delim(s)))
      *delim = '\0';
   inside =    manual_scan_path_in_dir(s, dir)
            || manual_scan_path_in_dir(s, root);

   /* There, with an extension the scan does not list */
   if (valid)
      return inside;

   /* Inside entries interleave with outside ones in a sorted
    * playlist, so the content folder keeps its own state. */
   if (inside)
   {
      if (manual_scan->clean_content_state == MANUAL_SCAN_DIR_UNKNOWN)
         manual_scan->clean_content_state = manual_scan_probe_dir(dir);
      if (manual_scan->clean_content_state != MANUAL_SCAN_DIR_FILLED)
         return false;
      /* A folder in it may still be a drive's or a share's */
      if (playlist_content_is_gone(&manual_scan->clean_look, s,
               manual_scan_path_in_dir(s, dir) ? dir : root))
         return true;
      RARCH_WARN("[Scanner] Kept, its drive or share is not available: \"%s\".\n",
            path);
      return false;
   }
   path_basedir(s);
   if (!string_is_equal(s, last_dir))
   {
      strlcpy(last_dir, s, PATH_MAX_LENGTH);
      manual_scan->clean_dir_state = manual_scan_probe_dir(s);
   }
   return manual_scan->clean_dir_state == MANUAL_SCAN_DIR_FILLED;
}

/* What an ITERATE step leaves for the tick to do. */
enum scan_step
{
   SCAN_STEP_NEXT = 0,
   SCAN_STEP_FINISHED,
   SCAN_STEP_WAIT
};

/* One step of the ITERATE family: a cleanup entry, a database probe or
 * a playlist add. */
static enum scan_step task_manual_scan_iterate_step(retro_task_t *task,
      manual_scan_handle_t *manual_scan, nbio_budget_t *b,
      struct manual_scan_progress *progress)
{
#ifdef HAVE_LIBRETRODB
   database_info_handle_t  *dbinfo  = &manual_scan->handle;
   database_state_handle_t *dbstate = &manual_scan->state;
#else
   (void)b;
#endif

#ifndef SCAN_HAVE_READERS
   (void)task;
#else
   switch (manual_scan->status)
   {
      case DATABASE_SCAN_ITERATE_START:
      case DATABASE_SCAN_ITERATE_CONTENT:
      case DATABASE_SCAN_ITERATE_NEXT:
         scan_readers_fill(manual_scan);
         break;
      default:
         break;
   }
#endif

   switch (manual_scan->status)
   {
      case MANUAL_SCAN_ITERATE_CLEAN:
         {
            const struct playlist_entry *entry = NULL;
            bool delete_entry                  = false;

            /* Get current entry */
            playlist_get_index(manual_scan->playlist,
                  manual_scan->playlist_index, &entry);

            if (entry)
            {
               size_t _len;
               const char *entry_file     = NULL;

               progress->file = NULL;
               _len = strlcpy(progress->title,
                     msg_hash_to_str(MSG_MANUAL_CONTENT_SCAN_PLAYLIST_CLEANUP),
                     sizeof(progress->title));

               if (   _len < sizeof(progress->title)
                   && entry->path && *entry->path
                   && (entry_file = path_basename(entry->path)))
                  strlcpy(progress->title + _len, entry_file,
                        sizeof(progress->title) - _len);

               progress->percent = (manual_scan->playlist_index * 100) /
                     manual_scan->playlist_size;

               delete_entry = manual_scan_clean_drop(manual_scan,
                     entry->path);

               if (delete_entry)
               {
                  /* Invalid content - delete entry */
                  playlist_delete_index(manual_scan->playlist,
                        manual_scan->playlist_index);

                  /* Update playlist_size */
                  manual_scan->playlist_size = playlist_size(manual_scan->playlist);
               }
            }

            /* Increment entry index *if* current entry still
             * exists (i.e. if entry was deleted, current index
             * will already point to the *next* entry) */
            if (!delete_entry)
               manual_scan->playlist_index++;

            if (manual_scan->playlist_index >=
                  manual_scan->playlist_size)
            {
               if (manual_scan_group_next(manual_scan))
                  break;
#ifdef HAVE_LIBRETRODB
               if (manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_LOOSE ||
                   manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_STRICT)
                  manual_scan->status = DATABASE_SCAN_ITERATE_START;
               else
#endif
                  manual_scan->status = MANUAL_SCAN_ITERATE_CONTENT;
               }
         }
         break;

#ifdef HAVE_LIBRETRODB
      /* Start of main loop. Each file in the list will be checked against all databases, 
         unless some scan configuration restricts this.
         This first stage sets up the necessary iterators. */
      case DATABASE_SCAN_ITERATE_START:
         {
            const char *content_path = manual_scan->content_list->rows[
                  manual_scan->content_list_index].path;

#ifdef SCAN_HAVE_READERS
            if (   !manual_scan->readers_tried
                && manual_scan->content_list->size
                   - manual_scan->content_list_index >= 2)
            {
               if (!task_database_setfp_eager(manual_scan, b))
                  break;
               scan_readers_start(task, manual_scan);
            }
#endif
            /* Check if this is an M3U file and add to list for post-processing */
            if (rm3u_is_m3u_filestream(content_path))
               manual_scan_queue_m3u(manual_scan, content_path);
            task_database_cleanup_state(dbstate);
            dbstate->list_index  = 0;
            dbstate->entry_index = 0;
            task_database_iterate_start(manual_scan, progress, content_path);
            manual_scan->status = DATABASE_SCAN_ITERATE_CONTENT;
            dbinfo->type = DATABASE_TYPE_ITERATE;
         }
         break;
         
      /* Content match iteration, reusing earlier autoscan code. */
      case DATABASE_SCAN_ITERATE_CONTENT:
         {
            bool path_contains_compressed_file = false;
            const char *content_path = manual_scan->content_list->rows[
                  manual_scan->content_list_index].path;
            enum scan_verdict current_verdict;
            if (!content_path)
               return SCAN_STEP_FINISHED;

            path_contains_compressed_file      = path_contains_compressed_file(content_path);
            /* Reminder - remove this shortcut when serial scan inside zip is solved */
            if (path_contains_compressed_file && dbinfo->type == DATABASE_TYPE_ITERATE)
            {
               task_database_take_member_crc(dbstate,
                     &manual_scan->content_list->rows[manual_scan->content_list_index]);
               dbinfo->type = DATABASE_TYPE_ITERATE_ARCHIVE;
            }

            current_verdict = (enum scan_verdict)task_database_iterate(manual_scan, content_path, dbstate, dbinfo,
                     path_contains_compressed_file, b);
#ifdef DEBUG
            RARCH_DBG("[Scanner] Scan verdict is %d for %s\n", current_verdict, content_path);
#endif
            switch (current_verdict)
            {
               case SCAN_VERDICT_MATCHED_DB:
                  manual_scan->status = DATABASE_SCAN_ITERATE_NEXT;
                  break;
               case SCAN_VERDICT_NO_DB_MATCH:
                  if (manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_LOOSE)
                     manual_scan->status = MANUAL_SCAN_ITERATE_CONTENT;
                  else
                  {
                     /* An m3u is counted in the m3u pass. */
                     if (!rm3u_is_m3u_filestream(content_path))
                        manual_scan_unmatched(manual_scan, content_path);
                     manual_scan->status = DATABASE_SCAN_ITERATE_NEXT;
                  }
                  break;
               case SCAN_VERDICT_ARCHIVE_CONTENTS_ADDED:
                     manual_scan->status = DATABASE_SCAN_ITERATE_NEXT;
                  break;
               case SCAN_VERDICT_ERROR:
                  /* An error verdict leaves the per-file state where
                   * it was, so treating it like CONTINUE re-ran the
                   * same failing step every tick.  Give up on this
                   * file and go to the next one. */
                  RARCH_ERR("[Scanner] Scanning of content unexpectedly failed for \"%s\"\n", content_path);
                  /* Counted here, so not again in the m3u pass. */
                  if (manual_scan->m3us_size.count)
                  {
                     struct scan_m3u *last = &manual_scan->m3us[manual_scan->m3us_size.count - 1];
                     if (string_is_equal(last->path, content_path))
                        last->counted = true;
                  }
                  manual_scan->result.errors++;
                  if (manual_scan->task_config->cli_scan_output)
                     task_database_scan_console_output(stderr,
                           content_path, NULL, SCAN_CONSOLE_ERROR);
#ifdef SCAN_HAVE_READERS
                  if (dbstate->crc_pass != DB_CRC_PASS_FILE)
                     scan_readers_whole_ahead(manual_scan, 0);
#endif
                  task_database_crc_reset(dbstate);
                  manual_scan->status = DATABASE_SCAN_ITERATE_NEXT;
                  break;
               case SCAN_VERDICT_CONTINUE:
                  break;
               case SCAN_VERDICT_WAIT:
                  return SCAN_STEP_WAIT;
            }
         }
         break;
      case DATABASE_SCAN_ITERATE_NEXT:
         /* skip any pruned entries */
         increase_content_list_index(manual_scan);

         if (manual_scan->content_list_index < manual_scan->content_list->size)
         {
            dbinfo->status = DATABASE_STATUS_ITERATE_START;
            manual_scan->status = DATABASE_SCAN_ITERATE_START;
            dbinfo->type   = DATABASE_TYPE_ITERATE;
         }
         else if (manual_scan->m3us_size.count > 0)
            manual_scan->status = MANUAL_SCAN_ITERATE_M3U;
         else
            manual_scan->status = MANUAL_SCAN_END;
         break;
#endif
      case MANUAL_SCAN_ITERATE_CONTENT:
         {
            const char *content_path = manual_scan->content_list->rows[
                  manual_scan->content_list_index].path;
            int content_type         = manual_scan->content_list->rows[
                  manual_scan->content_list_index].type;

            if (content_path && *content_path)
            {
               const char *content_file = path_basename(content_path);
               /* todo: prob not here? */
               char label[NAME_MAX_LENGTH];

               {
                  size_t prog_index, prog_count;

                  manual_scan_progress_fraction(manual_scan,
                        &prog_index, &prog_count);

                  progress->file = content_file ? content_file : "";
                  progress->percent = manual_scan_progress_percent_clamp(
                        manual_scan,
                        (int)((prog_index * 100) / prog_count));
                  if (manual_scan_cli_lines(manual_scan))
                     printf(STRING_REP_USIZE "/" STRING_REP_USIZE ": \"%s\"...\n",
                           prog_index + 1, prog_count,
                           path_basename_nocompression(content_path));
               }

               /* If "search archives" is enabled, but compressed files are not in the list,    *
                * do not add the compressed file itself, just add the contents to the end.      *
                * This can also conflict with DAT scanning which looks for zip files typically, *
                * so it is restricted for the full-manual scan case. DB match does its own      *
                * archive addition. */
               if (manual_scan->task_config->search_archives &&
                   path_is_compressed_file(content_path) && 
                   ((*manual_scan->task_config->file_exts
                   && string_find_index_substring_string(manual_scan->task_config->file_exts,path_get_extension(content_file)) < 0)
                   || manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_NONE))
               {
                  add_files_from_archive(manual_scan,content_path);
               }
               else
               {
                  if (!manual_content_scan_get_playlist_content_path(
                        manual_scan->task_config, content_path, content_type,
                        NULL, 0))
                     RARCH_WARN("[Scanner] Could not add manual scan result %s\n", content_path);
                  else
                  {
                     /* Get entry label */
                     const char *db_name = 
                        *manual_scan->task_config->database_name
                        ? manual_scan->task_config->database_name
                        : manual_scan->task_config->dat_file_path;
                     /* Skip Database References, as for a match */
                     if (   manual_scan->task_config->omit_db_reference
                         && *manual_scan->task_config->playlist_file)
                        db_name = path_basename_nocompression(
                              manual_scan->task_config->playlist_file);
                     label[0] = '\0';
                     if (!manual_content_scan_get_playlist_content_label(
                           content_path, manual_scan->dat_file,
                           manual_scan->task_config->filter_dat_content,
                           label, sizeof(label)))
                     {
                        label[0] = '\0';
                        if (!rm3u_is_m3u_filestream(content_path))
                           manual_scan_unmatched(manual_scan, content_path);
#ifdef DEBUG
                        RARCH_DBG("[Scanner] Rejecting item: %s\n",content_path);
#endif
                     }
                     else
                     {
                        RARCH_DBG("[Scanner] Adding item: %s\n",content_path);
                        scan_results_add_borrowed(&manual_scan->scan_results,
                                         content_path, label,
                                         (char*)"00000000|crc",
                                         db_name);
                     }
                  }
               }
               /* If this is an M3U file, add it to the
                * M3U list for later processing */
               if (rm3u_is_m3u_filestream(content_path))
                  manual_scan_queue_m3u(manual_scan, content_path);
            }

            /* Increment content index, move to the end if finished */
            increase_content_list_index(manual_scan);
            if (manual_scan->content_list_index >=
                  manual_scan->content_list->size)
            {
               /* Check whether we have any M3U files
                * to process */
               if (manual_scan->m3us_size.count > 0)
                  manual_scan->status = MANUAL_SCAN_ITERATE_M3U;
               else
                  manual_scan->status = MANUAL_SCAN_END;
            }
            else
#ifdef HAVE_LIBRETRODB
               if (manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_LOOSE ||
                   manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_STRICT)
                  manual_scan->status = DATABASE_SCAN_ITERATE_START;
               else
#endif
                  manual_scan->status = MANUAL_SCAN_ITERATE_CONTENT;
         }
         break;
      default:
         break;
   }

   return SCAN_STEP_NEXT;
}

static bool manual_scan_status_is_iterate(enum manual_scan_status status)
{
   switch (status)
   {
      case MANUAL_SCAN_ITERATE_CLEAN:
#ifdef HAVE_LIBRETRODB
      case DATABASE_SCAN_ITERATE_START:
      case DATABASE_SCAN_ITERATE_CONTENT:
      case DATABASE_SCAN_ITERATE_NEXT:
#endif
      case MANUAL_SCAN_ITERATE_CONTENT:
         return true;
      default:
         break;
   }
   return false;
}

/* Runs ITERATE steps while the shared window lasts, timed rather than
 * counted; its floor pays for the first, so every call makes progress. */
static bool task_manual_scan_iterate_tick(retro_task_t *task,
      manual_scan_handle_t *manual_scan)
{
   struct manual_scan_progress progress;
   nbio_budget_t b;
   enum scan_step step = SCAN_STEP_NEXT;

   progress.percent = -1;
   progress.file    = NULL;
   task_nbio_slice_open(&b);
   while (task_nbio_slice_within_budget(&b, 0, 0))
   {
      step = task_manual_scan_iterate_step(task, manual_scan, &b, &progress);

      if (   step != SCAN_STEP_NEXT
          || !manual_scan_status_is_iterate(manual_scan->status))
         break;
   }
   if (progress.percent >= 0)
   {
      if (progress.file)
      {
         size_t len = strlcpy(progress.title,
               msg_hash_to_str(MSG_MANUAL_CONTENT_SCAN_IN_PROGRESS),
               sizeof(progress.title));
         if (len < sizeof(progress.title))
            strlcpy(progress.title + len, progress.file,
                  sizeof(progress.title) - len);
      }
      task_free_title(task);
      task_set_title(task, strdup(progress.title));
      task_set_progress(task, progress.percent);
   }
   /* Publish the current filename before parking for a reader. */
   if (step == SCAN_STEP_WAIT)
      task_queue_park(task, SCAN_READER_PARK_USEC);
   task_nbio_slice_close(&b);
#ifdef SCAN_HAVE_READERS
   /* The list is done: M3U and END run without the readers. */
   if (!manual_scan_status_is_iterate(manual_scan->status))
      scan_readers_stop(manual_scan);
#endif
   return step == SCAN_STEP_FINISHED;
}

static const char *manual_scan_cli_name(
      const manual_scan_handle_t *manual_scan)
{
   return manual_scan->cli_name
      ? manual_scan->cli_name : manual_scan->task_config->content_dir;
}

static void task_manual_content_scan_handler(retro_task_t *task)
{
   uint8_t flg;
   manual_scan_handle_t *manual_scan = NULL;
#ifdef HAVE_LIBRETRODB
   database_state_handle_t *dbstate  = NULL;
#endif

   if (!task)
      goto task_finished;

   if (!(manual_scan = (manual_scan_handle_t*)task->state))
      goto task_finished;

#ifdef HAVE_LIBRETRODB
   dbstate = &manual_scan->state;
#endif

   flg = task_get_flags(task);

   if ((flg & RETRO_TASK_FLG_CANCELLED) > 0)
      goto task_finished;

#ifdef DEBUG
   RARCH_DBG("[Scanner] Task handler started, status %d\n",manual_scan->status);
#endif

/* Improvements / shortcomings:
- default extension list could be the core supported list, instead
- pushing "scan" twice on the same file in the file browser will freeze, if there is still task feedback widget on screen (?)
    this also happened before rework, prob menu related
- test with desktop menu
*/

   if (manual_scan_status_is_iterate(manual_scan->status))
   {
      if (task_manual_scan_iterate_tick(task, manual_scan))
         goto task_finished;
      return;
   }

   switch (manual_scan->status)
   {
      case MANUAL_SCAN_BEGIN:
      case MANUAL_SCAN_BEGIN_DIR_LIST:
      case MANUAL_SCAN_BEGIN_DAT_LOAD:
      case MANUAL_SCAN_BEGIN_PLAYLIST:
         if (task_manual_scan_begin_tick(task, manual_scan))
         {
            manual_scan->result.failed = true;
            if (manual_scan->task_config->cli_scan_output)
            {
               fprintf(stderr, "%s: %s\n",
                     manual_scan_cli_name(manual_scan),
                     manual_scan->fail_msg ? manual_scan->fail_msg
                     : msg_hash_to_str(MSG_MANUAL_CONTENT_SCAN_INVALID_CONFIG));
               fflush(stdout);
            }
            goto task_finished;
         }
         break;
      case MANUAL_SCAN_ITERATE_M3U:
         {
            const char *m3u_path = manual_scan->m3us[manual_scan->m3u_index].path;

            if (m3u_path && *m3u_path)
            {
               size_t _len;
               char task_title[128];
               const char *m3u_name = path_basename_nocompression(m3u_path);

               /* Update progress display */
               task_free_title(task);

               _len = strlcpy(task_title,
                     msg_hash_to_str(MSG_MANUAL_CONTENT_SCAN_M3U_CLEANUP),
                     sizeof(task_title));

               if (_len < sizeof(task_title) && m3u_name && *m3u_name)
                  strlcpy(task_title       + _len,
                        m3u_name,
                        sizeof(task_title) - _len);

               task_set_title(task, strdup(task_title));
               task_set_progress(task, (manual_scan->m3u_index * 100) /
                     manual_scan->m3us_size.count);

               task_database_iterate_m3u(manual_scan, m3u_path,
                     manual_scan->m3us[manual_scan->m3u_index].counted);
            }

            /* Increment M3U file index */
            manual_scan->m3u_index++;
            if (manual_scan->m3u_index >= manual_scan->m3us_size.count)
               manual_scan->status = MANUAL_SCAN_END;
         }
         break;
      case MANUAL_SCAN_END:
         {
            const char *msg  = NULL;
            bool failed      = false;
            char unsaved[NAME_MAX_LENGTH + 64];

            /* Batch update all playlists with accumulated results,
             * spread across gathers under the shared window. */
            if (manual_scan->scan_results.count > 0)
            {
               if (!manual_scan_end_flush_tick(manual_scan,
                     manual_scan->task_config->target_is_single_determined_playlist))
                  break;   /* more results next gather */
            }
            /* If no results, still write an empty playlist, if it is specified. */
            else if (manual_scan->task_config->target_is_single_determined_playlist)
            {
               playlist_write_file(manual_scan->playlist);
               manual_scan_written(manual_scan, manual_scan->playlist);
            }
            if (   manual_scan->group
                && !manual_scan_group_write_tick(manual_scan))
               break;   /* more members next gather */

            /* Update progress display */
#ifdef HAVE_LIBRETRODB
            if (dbstate && dbstate->list && dbstate->list->size == 0 &&
                (manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_LOOSE ||
                 manual_scan->task_config->db_usage == MANUAL_CONTENT_SCAN_USE_DB_STRICT))
            {
               msg = msg_hash_to_str(MSG_SCANNING_NO_DATABASE);
               task_set_error(task, strdup(msg));
               failed = true;
            }
            else 
            {
               if (manual_scan->flags & DB_HANDLE_FLAG_IS_DIRECTORY)
                  msg = msg_hash_to_str(MSG_SCANNING_OF_DIRECTORY_FINISHED);
               else
                  msg = msg_hash_to_str(MSG_SCANNING_OF_FILE_FINISHED);
            }
#else
            msg = msg_hash_to_str(MSG_SCANNING_OF_DIRECTORY_FINISHED);
#endif
            if (manual_scan->scan_unsaved && !failed)
            {
               snprintf(unsaved, sizeof(unsaved), "%s \"%s\".",
                     msg_hash_to_str(MSG_FAILED_TO_SAVE),
                     manual_scan->scan_unsaved);
               msg    = unsaved;
               task_set_error(task, strdup(msg));
               failed = true;
            }
            task_free_title(task);
            task_set_title(task, strdup(msg));
            task_set_progress(task, 100);
            RARCH_LOG("[Scanner] %s\n", msg);
            if (manual_scan->task_config->cli_scan_output)
            {
               if (failed)
                  fprintf(stderr, "%s: %s\n",
                        manual_scan_cli_name(manual_scan), msg);
               else
               {
                  printf("%s\n", msg);
                  printf("%s: %u added, %u duplicates, %u unmatched, %u errors\n",
                        manual_scan_cli_name(manual_scan),
                        manual_scan->result.added,
                        manual_scan->result.duplicates,
                        manual_scan->result.unmatched,
                        manual_scan->result.errors);
               }
               /* With --menu the process goes on: hand each scan's
                * lines to a pipe or file as it ends. */
               fflush(stdout);
            }

            RARCH_DBG("[Scanner] Scan settings were:\n");
            RARCH_DBG("[Scanner]    Content dir:       \"%s\"\n",manual_scan->task_config->content_dir);
            RARCH_DBG("[Scanner]    Database name:     \"%s\"\n",manual_scan->task_config->database_name);
            RARCH_DBG("[Scanner]    DAT / fallback db: \"%s\"\n",manual_scan->task_config->dat_file_path);
            RARCH_DBG("[Scanner]    Target playlist:   \"%s\"\n",manual_scan->task_config->playlist_file);
            RARCH_DBG("[Scanner]    Core name:         \"%s\"\n",manual_scan->task_config->core_name);
            RARCH_DBG("[Scanner]    File ext %s \"%s\"\n",
                      manual_scan->task_config->file_exts_custom_set ? "(custom):" : "(auto):  ",
                      manual_scan->task_config->file_exts);
            RARCH_DBG("[Scanner]    DB usage, DB selection: %d / %d\n",manual_scan->task_config->db_usage,manual_scan->task_config->db_selection);
            RARCH_DBG("[Scanner]    Recursive, archives, single target: %s / %s / %s\n",
                      manual_scan->task_config->search_recursively  ? "yes" : "no",
                      manual_scan->task_config->search_archives     ? "yes" : "no",
                      manual_scan->task_config->target_is_single_determined_playlist ? "yes" : "no");
            RARCH_DBG("[Scanner]    Overwrite, validate, omit DB reference: %s / %s / %s\n",
                      manual_scan->task_config->overwrite_playlist ? "yes" : "no", 
                      manual_scan->task_config->validate_entries   ? "yes" : "no",
                      manual_scan->task_config->omit_db_reference  ? "yes" : "no");
         }
         /* fall-through */
      default:
         task_set_progress(task, 100);
         goto task_finished;
   }

   return;

task_finished:
#ifdef SCAN_HAVE_READERS
   if (manual_scan)
      scan_readers_stop(manual_scan);
#endif
#ifdef DEBUG
   RARCH_DBG("[Scanner] Task finished\n");
#endif
   if (task)
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static bool task_manual_content_scan_finder(retro_task_t *task, void *user_data)
{
   manual_scan_handle_t *manual_scan = NULL;

   if (!task || !user_data)
      return false;
   if (task->handler != task_manual_content_scan_handler)
      return false;
   /* Still findable while its callback runs, which may push the
    * next scan. */
   if (task_get_flags(task) & RETRO_TASK_FLG_FINISHED)
      return false;
   if (!(manual_scan = (manual_scan_handle_t*)task->state))
      return false;
   /* Every member: its list and folder are fixed once pushed */
   if (manual_scan->group)
   {
      size_t i;
      char member[PATH_MAX_LENGTH];

      if (!manual_scan->playlist_directory)
         return false;
      for (i = 0; i < manual_scan->group->size; i++)
      {
         manual_scan_group_path(manual_scan, i, member, sizeof(member));
         if (string_is_equal((const char*)user_data, member))
            return true;
      }
      return false;
   }
   return string_is_equal(
         (const char*)user_data, manual_scan->playlist_config.path);
}

/* @cli_name: what the --scan lines call the scan, NULL for its
 * content folder.  @group: the playlists a group scan fills, NULL for
 * any other scan. */
static bool task_manual_content_scan_push(
      bool do_menu_refresh, const char *cli_name,
      const struct scan_paths *group,
      retro_task_callback_t user_cb, void *user_data)
{
   size_t _len, dir_size, state_size;
   size_t name_size = cli_name ? strlen(cli_name) + 1 : 0;
#ifdef HAVE_LIBRETRODB
   size_t db_size;
#endif
   task_finder_data_t find_data;
   char task_title[128];
   char *strings;
   retro_task_t *task;
   struct manual_scan_task_state *state;
   manual_scan_handle_t *manual_scan;
   settings_t *settings = config_get_ptr();
   const char *playlist_dir = settings->paths.directory_playlist;

   if (!*playlist_dir)
      return false;

   /* The worker needs its own snapshot of the directory settings and
    * optional CLI name. Keep their bytes after the fixed task state. */
   dir_size = strlen(playlist_dir) + 1;
   state_size = sizeof(*state) + dir_size;
#ifdef HAVE_LIBRETRODB
   db_size = strlen(settings->paths.path_content_database) + 1;
   state_size += db_size;
#endif
   if (name_size > SIZE_MAX - state_size ||
         !(task = task_init_with_state(state_size + name_size)))
      return false;
   state = (struct manual_scan_task_state*)task->state;
   memset(state, 0, sizeof(*state));
   manual_scan = &state->handle;
   manual_scan->task_config = &state->config;
   manual_scan->status = MANUAL_SCAN_BEGIN;
   strings = (char*)(state + 1);
   manual_scan->playlist_directory = strings;
   memcpy(strings, playlist_dir, dir_size);
   strings += dir_size;
#ifdef HAVE_LIBRETRODB
   manual_scan->content_database_path = strings;
   memcpy(strings, settings->paths.path_content_database, db_size);
   strings += db_size;
#endif
   if (cli_name)
   {
      manual_scan->cli_name = strings;
      memcpy(strings, cli_name, name_size);
   }

   manual_scan->playlist_config.capacity            = COLLECTION_SIZE;
   manual_scan->playlist_config.old_format          = settings->bools.playlist_use_old_format;
   manual_scan->playlist_config.compress            = settings->bools.playlist_compression;
   manual_scan->playlist_config.fuzzy_archive_match = settings->bools.playlist_fuzzy_archive_match;
   playlist_config_set_base_content_directory(&manual_scan->playlist_config, settings->bools.playlist_portable_paths ? settings->paths.directory_menu_content : NULL);

#ifdef HAVE_LIBRETRODB

   if (settings->bools.scan_without_core_match)
      manual_scan->flags |= DB_HANDLE_FLAG_SCAN_WITHOUT_CORE_MATCH;

   if (settings->bools.show_hidden_files)
      manual_scan->flags |= DB_HANDLE_FLAG_SHOW_HIDDEN_FILES;

   if (do_menu_refresh)
      manual_scan->flags |= DB_HANDLE_FLAG_DO_MENU_REFRESH;

#endif

   if (!manual_content_scan_get_task_config(
         manual_scan->task_config, playlist_dir))
   {
      const char *_msg = msg_hash_to_str(MSG_MANUAL_CONTENT_SCAN_INVALID_CONFIG);
      RARCH_ERR("[Scanner] Invalid scan config\n");
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      goto error;
   }

   if (group)
   {
      /* Only a strict database scan matches each file to a member */
      if (manual_scan->task_config->db_usage
            != MANUAL_CONTENT_SCAN_USE_DB_STRICT)
         goto error;
      /* Each match goes to its own database's playlist */
      manual_scan->task_config->target_is_single_determined_playlist = false;
      manual_scan->task_config->playlist_file[0]                     = '\0';
      manual_scan->task_config->database_name[0]                     = '\0';
      if (   !(manual_scan->group = scan_paths_clone(group))
          || !(manual_scan->group_playlists = (playlist_t**)
               calloc(group->size, sizeof(playlist_t*))))
         goto error;
   }

#ifdef HAVE_LIBRETRODB
   if (manual_scan->task_config->db_selection == MANUAL_CONTENT_SCAN_SELECT_DB_AUTO_FIRST_MATCH)
      manual_scan->flags |= DB_HANDLE_FLAG_USE_FIRST_MATCH_ONLY;

   if (!manual_scan->task_config->content_is_file)
      manual_scan->flags |= DB_HANDLE_FLAG_IS_DIRECTORY;
#endif 

   playlist_config_set_path(
         &manual_scan->playlist_config,
         manual_scan->task_config->playlist_file);

   /* Concurrent scanning of content to the same
    * playlist is not allowed */
   find_data.func     = task_manual_content_scan_finder;
   find_data.userdata = (void*)manual_scan->playlist_config.path;

   if (task_queue_find(&find_data))
      goto error;
   if (manual_scan->group)
   {
      size_t i;

      if (!manual_scan->playlist_directory)
         goto error;
      for (i = 0; i < manual_scan->group->size; i++)
      {
         manual_scan_group_path(manual_scan, i,
               manual_scan->playlist_config.path,
               sizeof(manual_scan->playlist_config.path));
         if (task_queue_find(&find_data))
            goto error;
      }
      manual_scan->playlist_config.path[0] = '\0';
   }

   /* > Get task title
    *
    * strlcpy() returns the length of its source, so _len can exceed
    * the buffer when the (translated) message does not fit.  The
    * append would then form an out-of-bounds pointer and pass a
    * wrapped size_t as the bound.  The shipped strings leave a wide
    * margin - the longest of these four is 26 bytes into 128 - so
    * this is hardening rather than a live overflow, but it is the
    * same misuse of the return value that overflowed the serial
    * query buffer, and translations come from Crowdin. */
   _len = strlcpy(
         task_title, msg_hash_to_str(MSG_MANUAL_CONTENT_SCAN_START),
         sizeof(task_title));
   if (_len < sizeof(task_title))
      strlcpy(task_title       + _len,
            manual_scan->group
            ? manual_scan_cli_name(manual_scan)
            : manual_scan->task_config->system_name,
            sizeof(task_title) - _len);

   /* > Configure task */
   task->handler                 = task_manual_content_scan_handler;
   task->title                   = strdup(task_title);
   task->progress                = 0;
#ifdef HAVE_LIBRETRODB
   task->progress_cb             = task_window_progress_cb;
#else
   task->progress_cb             = NULL;
#endif

   manual_scan->user_cb          = user_cb;
   manual_scan->user_data        = user_data;
   task->callback                = cb_task_manual_content_scan;
   task->cleanup                 = task_manual_content_scan_free;
   task->flags                  |= RETRO_TASK_FLG_ALTERNATIVE_LOOK;

   if (task_queue_push(task))
      return true;

error:
   manual_scan_release_resources(manual_scan);
   free(task->title);
   free(task);
   RARCH_ERR("[Scanner] Task creation failed\n");

   return false;
}

bool task_push_manual_content_scan(
      bool do_menu_refresh,
      retro_task_callback_t user_cb, void *user_data)
{
   return task_manual_content_scan_push(do_menu_refresh, NULL, NULL,
         user_cb, user_data);
}

#ifdef HAVE_LIBRETRODB
bool task_push_manual_content_scan_group(const struct scan_paths *group,
      const char *cli_name, retro_task_callback_t user_cb, void *user_data)
{
   if (!group || !group->size)
      return false;
   return task_manual_content_scan_push(false, cli_name, group,
         user_cb, user_data);
}
#endif

/* --- The scan chain ----------------------------------------------- */

enum dbscan_prep_kind
{
   DBSCAN_PREP_DBS = 0, /* the database folder */
   DBSCAN_PREP_LIST,    /* the playlist folder */
   DBSCAN_PREP_LOAD,    /* one playlist */
   DBSCAN_PREP_PATH     /* a --scan path */
};

enum dbscan_load_status
{
   DBSCAN_LOAD_OK = 0,
   DBSCAN_LOAD_NO_PLAYLIST,
   DBSCAN_LOAD_AMBIGUOUS,
   DBSCAN_LOAD_NO_SETTINGS,
   DBSCAN_LOAD_FOLDER_MISSING,
   DBSCAN_LOAD_FOLDER_EMPTY,
   DBSCAN_LOAD_OUTSIDE,     /* a --scan-refresh path not in the folder */
   DBSCAN_LOAD_NO_MEMORY
};

/* A prep task's state: the handler fills it, and the callback takes
 * what it needs on the main thread once the task finished. */
typedef struct
{
   playlist_config_t config; /* LOAD: the playlist */
   char *dir;                /* LOAD: owned folder for case resolution */
   char *name;               /* LOAD: transferable playlist name */
   const char *directory;    /* settings snapshot in the task allocation */
   /* Chain items stay alive and immutable until after the worker finishes. */
   const char *arg;
   const char *ov_core;
   const char *ov_dat;
   char *path;               /* PATH: resolved, NULL when not there */
   char *detail;             /* LOAD: OUTSIDE's folder, for its line */
   manual_content_scan_fs_t *fs; /* PATH, LOAD: what the file system said */
   dir_list_iter_t *iter;
   struct scan_paths *list;
   playlist_parse_t *parse;
   playlist_t *playlist;
   enum dbscan_prep_kind kind;
   enum dbscan_load_status load;
   unsigned matches;         /* LOAD: files in another case, if ambiguous */
#ifdef HAVE_SMBCLIENT
   enum msg_hash_enums smb_reason; /* LOAD, PATH: why its smb:// path fails */
   char smb_detail[256];     /* LOAD, PATH: the setting a mismatch names */
#endif
   bool include_hidden;
   bool begun;
   bool failed;              /* LIST, PATH: out of memory */
#ifdef HAVE_SMBCLIENT
   /* LOAD, PATH: the chain's, lent: a chain runs one task at a time
    * and changes it only in that task's callback. */
   const struct scan_paths *smb_down;
   char smb_share[256];      /* LOAD: the share it found down */
   bool smb_up;              /* LOAD: the chain's, then what it found */
   bool smb_root;            /* LOAD: a refresh-all's first load */
#endif
} dbscan_prep_t;

/* What a refresh-all keeps of a playlist's first load to group it;
 * the playlist is loaded again to run. */
typedef struct
{
   char *name;
   char *dir;            /* its saved content folder */
   char *key;            /* NULL: it runs alone */
#ifdef HAVE_SMBCLIENT
   char *smb_detail;     /* what a refused share names, or NULL */
   enum msg_hash_enums smb_reason; /* why its smb:// folder is not there */
#endif
   enum dbscan_load_status load;
   bool done;            /* ran in an earlier playlist's group */
} dbscan_refresh_t;

typedef struct
{
   task_dbscan_item_t *items;
   struct scan_paths *rdb_list;
   struct scan_paths *playlists; /* the running refresh-all's */
   dbscan_refresh_t *refreshes;   /* one per playlist */
   struct scan_paths *group;     /* the running scan's playlists */
   char *name;   /* the running scan's, or its label while it loads */
   task_dbscan_item_cb_t item_cb;
   task_dbscan_chain_cb_t done_cb;
   void *user_data;
   size_t count;
   size_t next;
   size_t all_next;
   task_dbscan_chain_result_t totals;
   /* the Manual Scan settings the chain found, put back when it ends */
   manual_content_scan_saved_t *saved;
#ifdef HAVE_SMBCLIENT
   /* The shares found down, "" for all: a dead server costs two
    * timeouts a share, not one a playlist. */
   struct scan_paths *smb_down;
   bool smb_up;                  /* a share's root answered */
#endif
   bool all_running;
   bool all_counted; /* a playlist of the refresh-all had settings */
   bool all_loaded;  /* every playlist of the refresh-all loaded */
   bool cli_output;
} dbscan_chain_t;

/* Main thread only, as every step of the chain. */
static dbscan_chain_t *dbscan_chain_running = NULL;

static void dbscan_chain_free_items(task_dbscan_item_t *items,
      size_t count)
{
   size_t i;

   if (!items)
      return;
   for (i = 0; i < count; i++)
   {
      free(items[i].arg);
      manual_content_scan_overrides_free(items[i].overrides);
   }
   free(items);
}

static void dbscan_chain_free_refreshes(dbscan_chain_t *chain)
{
   size_t i;

   if (!chain->refreshes)
      return;
   for (i = 0; i < chain->playlists->size; i++)
   {
      free(chain->refreshes[i].name);
      free(chain->refreshes[i].dir);
      free(chain->refreshes[i].key);
#ifdef HAVE_SMBCLIENT
      free(chain->refreshes[i].smb_detail);
#endif
   }
   free(chain->refreshes);
   chain->refreshes = NULL;
}

/* Ends the chain: what it found in the Manual Scan settings goes back,
 * and it is no longer running when @done_cb hears the totals, so that
 * callback may start another. */
static void dbscan_chain_finish(dbscan_chain_t *chain)
{
   manual_content_scan_restore_settings(chain->saved);
   chain->saved         = NULL;
   dbscan_chain_running = NULL;
   if (chain->done_cb)
      chain->done_cb(&chain->totals, chain->user_data);
   dbscan_chain_free_items(chain->items, chain->count);
   dbscan_chain_free_refreshes(chain);
   scan_paths_free(chain->group);
   if (chain->rdb_list)
      scan_paths_free(chain->rdb_list);
   if (chain->playlists)
      scan_paths_free(chain->playlists);
#ifdef HAVE_SMBCLIENT
   scan_paths_free(chain->smb_down);
#endif
   free(chain->name);
   free(chain);
}

static void dbscan_chain_fold(dbscan_chain_t *chain, const char *name,
      enum task_dbscan_outcome outcome, const task_dbscan_result_t *res)
{
   /* A group counts as its playlists. */
   unsigned n = chain->group ? (unsigned)chain->group->size : 1;

   switch (outcome)
   {
      case TASK_DBSCAN_RAN:
         chain->totals.ran += n;
         if (res && res->added)
            chain->totals.added += n;
         break;
      case TASK_DBSCAN_FAILED:
         chain->totals.failed += n;
         break;
      case TASK_DBSCAN_SKIPPED:
         chain->totals.skipped += n;
         break;
   }
   if (chain->item_cb)
      chain->item_cb(name, outcome, res, chain->user_data);
}

/* @in with '~' expanded, made absolute if relative; NULL on
 * allocation failure.  Free the result. */
static char *dbscan_chain_expand(const char *in)
{
   char *s = (char*)malloc(PATH_MAX_LENGTH);

   if (!s)
      return NULL;
   fill_pathname_expand_special(s, in, PATH_MAX_LENGTH);
   /* "" would resolve to the working directory.  Consoles resolve
    * nothing, so a relative path stays as it is there. */
#ifndef RARCH_CONSOLE
   if (   *s && !path_is_absolute(s)
       && !path_resolve_realpath(s, PATH_MAX_LENGTH, false))
      *s = '\0';
#endif
   return s;
}

#ifdef HAVE_SMBCLIENT
/* True if the SMB share of @path is in @down. */
static bool dbscan_smb_down(const struct scan_paths *down,
      const char *path)
{
   const char *p;
   size_t i;
   size_t _len = 0;

   if (   !down
       || !string_starts_with_size(path, "smb://", STRLEN_CONST("smb://")))
      return false;
   /* The client talks to the configured server whatever the host. */
   if ((p = strchr(path + STRLEN_CONST("smb://"), '/')))
      _len = strcspn(++p, "/");
   for (i = 0; i < down->size; i++)
   {
      const char *share = down->rows[i].path;
      if (   !*share
          || (_len && strlen(share) == _len && !strncmp(p, share, _len)))
         return true;
   }
   return false;
}
#endif

/* Resolves a --scan path and reads what its scan will ask of the
 * file system: on a threaded queue's worker, else at once on the main
 * thread, as a stat is one call. */
static void dbscan_path_handler(retro_task_t *task)
{
   dbscan_prep_t *prep = (dbscan_prep_t*)task->state;

   if (!(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
   {
      char *s = dbscan_chain_expand(prep->arg);

      if (!s)
         prep->failed = true;
      else if (!*s)
         free(s);
#ifdef HAVE_SMBCLIENT
      /* Never stat'd: no server, or another share */
      else if (   string_starts_with_size(s, "smb://", STRLEN_CONST("smb://"))
               && scan_smb_url_refused(s, &prep->smb_reason,
                     prep->smb_detail, sizeof(prep->smb_detail)))
         free(s);
      /* No stat on a share found down */
      else if (dbscan_smb_down(prep->smb_down, s))
      {
         prep->smb_reason = scan_smb_failure_reason(s);
         free(s);
      }
#endif
      else if (!(prep->fs = manual_content_scan_fs_read(s, NULL,
            prep->ov_core, prep->ov_dat)))
      {
         prep->failed = true;
         free(s);
      }
      /* The stat the content folder's setter takes */
      else if (!(prep->fs->content_stat & RETRO_VFS_STAT_IS_VALID))
      {
#ifdef HAVE_SMBCLIENT
         if (string_starts_with_size(s, "smb://", STRLEN_CONST("smb://")))
            prep->smb_reason = scan_smb_failure_reason(s);
#endif
         free(s);
      }
      else
         prep->path = s;
   }
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

/* @name: the item, for the one error the overrides cannot name. */
static void dbscan_chain_override_error(const dbscan_chain_t *chain,
      const char *name, const manual_content_scan_overrides_t *ov,
      enum manual_content_scan_override_status st, unsigned count)
{
   if (!chain->cli_output)
      return;
   switch (st)
   {
      case MANUAL_CONTENT_SCAN_OVR_NO_SUCH_CORE:
         fprintf(stderr, "%s: no such core\n", ov->core);
         break;
      case MANUAL_CONTENT_SCAN_OVR_AMBIGUOUS_CORE:
         fprintf(stderr, "%s: %u cores with this name, give the path\n",
               ov->core, count);
         break;
      case MANUAL_CONTENT_SCAN_OVR_NO_SUCH_DATABASE:
         fprintf(stderr, "%s: no such database\n", ov->database);
         break;
      case MANUAL_CONTENT_SCAN_OVR_NOT_A_DAT:
         fprintf(stderr, "%s: not a DAT file\n", ov->dat);
         break;
      case MANUAL_CONTENT_SCAN_OVR_DAT_TOO_LARGE:
         fprintf(stderr, "%s: DAT file too large\n", ov->dat);
         break;
      case MANUAL_CONTENT_SCAN_OVR_DAT_WITHOUT_MATCH:
         fprintf(stderr,
               "%s: --scan-dat cannot be used with --scan-match=none\n",
               name);
         break;
      case MANUAL_CONTENT_SCAN_OVR_OK:
         break;
   }
}

/* A refresh that does not run: logged, and its line with --scan.
 * @detail, when not NULL, follows in brackets. */
static void dbscan_chain_refresh_error(const dbscan_chain_t *chain,
      const char *name, const char *reason, const char *detail)
{
   if (detail)
   {
      RARCH_ERR("[Playlist Refresh] %s: %s (%s).\n", name, reason, detail);
      if (chain->cli_output)
         fprintf(stderr, "%s: %s (%s)\n", name, reason, detail);
   }
   else
   {
      RARCH_ERR("[Playlist Refresh] %s: %s.\n", name, reason);
      if (chain->cli_output)
         fprintf(stderr, "%s: %s\n", name, reason);
   }
}

/* Why a load or a kept record found its folder not there. */
#ifdef HAVE_SMBCLIENT
#define DBSCAN_SMB_WHY(s) (s)->smb_reason, (s)->smb_detail
#else
#define DBSCAN_SMB_WHY(s) MSG_UNKNOWN, NULL
#endif

/* The line for a refresh whose folder @dir is not there: @reason, an
 * MSG_SCAN_SMB_* with @detail, says why when anything is known. */
static void dbscan_chain_skip_missing(const dbscan_chain_t *chain,
      const char *name, const char *dir, enum msg_hash_enums reason,
      const char *detail)
{
#ifdef HAVE_SMBCLIENT
   if (reason != MSG_UNKNOWN)
   {
      char text[320];

      /* English, whatever the UI language; the folder takes the
       * brackets. */
      if (detail && *detail)
         snprintf(text, sizeof(text), "skipped: %s %s",
               msg_hash_to_str_us(reason), detail);
      else
         snprintf(text, sizeof(text), "skipped: %s",
               msg_hash_to_str_us(reason));
      dbscan_chain_refresh_error(chain, name, text, dir);
      return;
   }
#else
   (void)reason;
   (void)detail;
#endif
   dbscan_chain_refresh_error(chain, name,
         "skipped: content folder not found", dir);
}

static void dbscan_chain_next(dbscan_chain_t *chain);

static void dbscan_chain_scan_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   dbscan_chain_t *chain           = (dbscan_chain_t*)user_data;
   const task_dbscan_result_t *res = (const task_dbscan_result_t*)task_data;
   char *name                      = chain->name;

   chain->name = NULL;
   dbscan_chain_fold(chain, name,
         res->failed ? TASK_DBSCAN_FAILED : TASK_DBSCAN_RAN, res);
   free(name);
   scan_paths_free(chain->group);
   chain->group = NULL;
   /* Cancelled, as on quit: start no more. */
   if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
   {
      chain->totals.cancelled = true;
      dbscan_chain_finish(chain);
   }
   else
      dbscan_chain_next(chain);
}

/* --scan-overwrite, --scan-validate and --scan-omit-db-ref act on one
 * playlist only: warns of those in @flags when the applied settings
 * give none. */
static void dbscan_chain_single_warn(const dbscan_chain_t *chain,
      const char *name, unsigned flags)
{
   if (!chain->cli_output || manual_content_scan_is_single_playlist())
      return;
   if (flags & MANUAL_CONTENT_SCAN_OVR_OVERWRITE)
      fprintf(stderr, "%s: --scan-overwrite needs one playlist, ignored\n",
            name);
   if (flags & MANUAL_CONTENT_SCAN_OVR_VALIDATE)
      fprintf(stderr, "%s: --scan-validate needs one playlist, ignored\n",
            name);
   if (flags & MANUAL_CONTENT_SCAN_OVR_OMIT_DB_REF)
      fprintf(stderr, "%s: --scan-omit-db-ref needs one playlist, ignored\n",
            name);
}

/* True once the item's scan is pushed, @prep's path and what the file
 * system said of it in hand; otherwise it is folded as failed. */
static bool dbscan_chain_push_scan(dbscan_chain_t *chain,
      const task_dbscan_item_t *item, dbscan_prep_t *prep)
{
   enum manual_content_scan_override_status st;
   unsigned count = 0;
   char *path     = prep->path;

   if (!path)
   {
      if (prep->failed)
         fprintf(stderr, "out of memory\n");
#ifdef HAVE_SMBCLIENT
      else if (prep->smb_reason != MSG_UNKNOWN)
      {
         char fail[320];

         scan_smb_tell(item->arg, prep->smb_reason, prep->smb_detail,
               fail, sizeof(fail));
         if (chain->cli_output)
            fprintf(stderr, "%s: %s\n", item->arg, fail);
      }
#endif
      else
         fprintf(stderr, "%s: not found\n", item->arg);
      dbscan_chain_fold(chain, item->arg, TASK_DBSCAN_FAILED, NULL);
      return false;
   }
   prep->path = NULL;
   manual_content_scan_reset_settings();
   manual_content_scan_set_menu_content_dir_fs(path, prep->fs);
   if ((st = manual_content_scan_apply_overrides_fs(item->overrides,
         chain->rdb_list, &count, prep->fs)) != MANUAL_CONTENT_SCAN_OVR_OK)
      dbscan_chain_override_error(chain, item->arg, item->overrides, st,
            count);
   else
   {
      unsigned flags = item->overrides ? item->overrides->flags : 0;

      if (   chain->cli_output
          && (flags & MANUAL_CONTENT_SCAN_OVR_OVERWRITE)
          && !(prep->fs->content_stat & RETRO_VFS_STAT_IS_DIRECTORY))
      {
         fprintf(stderr, "%s: --scan-overwrite ignored for a single file\n",
               path);
         flags &= ~(unsigned)MANUAL_CONTENT_SCAN_OVR_OVERWRITE;
      }
      dbscan_chain_single_warn(chain, path, flags);
      if (task_push_manual_content_scan(false, dbscan_chain_scan_cb, chain))
      {
         chain->name = path;
         return true;
      }
      if (chain->cli_output)
         fprintf(stderr, "%s: the scan could not start\n", path);
   }
   dbscan_chain_fold(chain, path, TASK_DBSCAN_FAILED, NULL);
   free(path);
   return false;
}

/* Sets the loaded playlist's saved settings, @item's overrides over
 * them, and pushes its scan, of chain->group if set, labelled @name;
 * otherwise folds it as failed.  Frees the playlist; takes @name once
 * pushed. */
static bool dbscan_chain_push_refreshed(dbscan_chain_t *chain,
      const task_dbscan_item_t *item, dbscan_prep_t *prep, char **name)
{
   enum manual_content_scan_override_status st;
   unsigned count     = 0;
   const char *reason = NULL;
   const char *detail = NULL;
   playlist_t *pl     = prep->playlist;

   manual_content_scan_reset_settings();
   switch (manual_content_scan_set_menu_from_playlist_list_fs(pl,
         chain->rdb_list, prep->fs))
   {
      case MANUAL_CONTENT_SCAN_PLAYLIST_REFRESH_OK:
         break;
      case MANUAL_CONTENT_SCAN_PLAYLIST_REFRESH_INVALID_CONTENT_DIR:
         reason = "invalid content folder";
         detail = playlist_get_scan_content_dir(pl);
         break;
      case MANUAL_CONTENT_SCAN_PLAYLIST_REFRESH_INVALID_SYSTEM_NAME:
         reason = "invalid playlist name";
         break;
      case MANUAL_CONTENT_SCAN_PLAYLIST_REFRESH_INVALID_CORE:
         reason = "saved core not found";
         detail = playlist_get_default_core_name(pl);
         break;
      case MANUAL_CONTENT_SCAN_PLAYLIST_REFRESH_INVALID_DAT_FILE:
         reason = "not a DAT file";
         detail = playlist_get_scan_dat_file_path(pl);
         break;
      case MANUAL_CONTENT_SCAN_PLAYLIST_REFRESH_DAT_FILE_TOO_LARGE:
         reason = "DAT file too large";
         detail = playlist_get_scan_dat_file_path(pl);
         break;
      case MANUAL_CONTENT_SCAN_PLAYLIST_REFRESH_MISSING_CONFIG:
      default:
         reason = "no saved scan settings";
         break;
   }
   if (reason)
      dbscan_chain_refresh_error(chain, *name, reason, detail);
   playlist_free(pl);
   prep->playlist = NULL;
   if (!reason)
   {
      if ((st = manual_content_scan_apply_overrides_fs(item->overrides,
            chain->rdb_list, &count, prep->fs))
            != MANUAL_CONTENT_SCAN_OVR_OK)
         dbscan_chain_override_error(chain, *name, item->overrides,
               st, count);
      else
      {
         dbscan_chain_single_warn(chain, *name,
               item->overrides ? item->overrides->flags : 0);
         if (task_manual_content_scan_push(false, *name, chain->group,
               dbscan_chain_scan_cb, chain))
         {
            chain->name = *name;
            *name       = NULL;
            return true;
         }
         dbscan_chain_refresh_error(chain, *name,
               "the scan could not start", NULL);
      }
   }
   dbscan_chain_fold(chain, *name, TASK_DBSCAN_FAILED, NULL);
   return false;
}

/* Drops what Manage Playlists does not list: the histories and the
 * favorites. */
static void dbscan_prep_filter(struct scan_paths *list)
{
   size_t i;
   size_t n = 0;

   for (i = 0; i < list->size; i++)
   {
      const char *path = list->rows[i].path;

      if (   string_ends_with_size(path, "_history.lpl", strlen(path),
                  STRLEN_CONST("_history.lpl"))
          || string_is_equal(path_basename_nocompression(path),
                  FILE_PATH_CONTENT_FAVORITES))
         continue;
      list->rows[n++] = list->rows[i];
   }
   list->size = n;
}

/* Lists the database or playlist folder: to the end on a threaded
 * queue's worker, else under the shared window. */
static void dbscan_prep_handler(retro_task_t *task)
{
   dbscan_prep_t *prep = (dbscan_prep_t*)task->state;
   int r               = 1;

   if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
   {
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }
   if (!prep->begun)
   {
      prep->begun = true;
      if (prep->directory && (prep->list = scan_paths_new()))
         prep->iter = scan_paths_walk(prep->directory,
               prep->kind == DBSCAN_PREP_LIST ? "lpl" : "rdb",
               prep->include_hidden, false, false, prep->list);
   }
   if (prep->iter)
   {
      if (task_queue_is_threaded())
         r = dir_list_iter_step(prep->iter, NULL, NULL);
      else
      {
         nbio_budget_t b;
         task_nbio_slice_open(&b);
         r = dir_list_iter_step(prep->iter,
               manual_scan_walk_within_budget, &b);
         task_nbio_slice_close(&b);
         if (!r)
            return;
      }
   }
   prep->failed = r < 0 || (prep->directory && !prep->list);
   /* No listing, as dir_list_new() gives none. */
   if ((!prep->iter || r < 0) && prep->list)
   {
      scan_paths_free(prep->list);
      prep->list = NULL;
   }
   /* In the order Manage Playlists shows. */
   if (prep->kind == DBSCAN_PREP_LIST && prep->list)
   {
      dbscan_prep_filter(prep->list);
      scan_paths_sort(prep->list);
   }
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void dbscan_prep_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   dbscan_chain_t *chain = (dbscan_chain_t*)user_data;
   dbscan_prep_t *prep   = (dbscan_prep_t*)task->state;

   if (prep->kind == DBSCAN_PREP_LIST)
   {
      if (   prep->list && prep->list->size
          && !(chain->refreshes = (dbscan_refresh_t*)calloc(
               prep->list->size, sizeof(*chain->refreshes))))
      {
         scan_paths_free(prep->list);
         prep->list   = NULL;
         prep->failed = true;
      }
      chain->playlists   = prep->list;
      chain->all_next    = 0;
      chain->all_running = !prep->failed;
      chain->all_counted = false;
      chain->all_loaded  = false;
   }
   else
      chain->rdb_list = prep->list;
   prep->list = NULL;
   if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
   {
      chain->totals.cancelled = true;
      dbscan_chain_finish(chain);
      return;
   }
   if (prep->kind == DBSCAN_PREP_LIST && prep->failed)
   {
      if (chain->cli_output)
         fprintf(stderr, "out of memory\n");
      dbscan_chain_fold(chain, prep->directory, TASK_DBSCAN_FAILED, NULL);
   }
   dbscan_chain_next(chain);
}

/* Names ignore case, as the file system may: the name and the path
 * come from the folder's listing, the exact name first, since a save
 * onto the path as typed can rename the file.  Two in other cases are
 * ambiguous.  False while the listing needs another step. */
static bool dbscan_load_name_step(dbscan_prep_t *prep)
{
   size_t i;
   int r;
   unsigned matches  = 0;
   const char *want  = path_basename(prep->config.path);
   const char *match = NULL;

   if (task_queue_is_threaded())
      r = dir_list_iter_step(prep->iter, NULL, NULL);
   else
   {
      nbio_budget_t b;
      task_nbio_slice_open(&b);
      r = dir_list_iter_step(prep->iter,
            manual_scan_walk_within_budget, &b);
      task_nbio_slice_close(&b);
      if (!r)
         return false;
   }
   for (i = 0; r > 0 && i < prep->list->size; i++)
   {
      const char *path = prep->list->rows[i].path;

      if (string_is_equal(path_basename(path), want))
      {
         match   = path;
         matches = 1;
         break;
      }
      if (   string_is_equal_case_insensitive(path_basename(path), want)
          && !matches++)
         match = path;
   }
   if (matches > 1)
   {
      prep->matches = matches;
      prep->load    = DBSCAN_LOAD_AMBIGUOUS;
   }
   else if (match)
   {
      fill_pathname(prep->name, path_basename(match), "", NAME_MAX_LENGTH);
      playlist_config_set_path(&prep->config, match);
   }
   dir_list_iter_free(prep->iter);
   prep->iter = NULL;
   return true;
}

/* @prep loads @path: its name, the path, and, when @list_dir, the
 * folder to list for the name's case.  Strings only, any thread. */
static void dbscan_prep_set_playlist(dbscan_prep_t *prep,
      const char *path, bool list_dir)
{
   fill_pathname(prep->name, path_basename(path), "", NAME_MAX_LENGTH);
   if (list_dir && (prep->dir = (char*)malloc(PATH_MAX_LENGTH)))
   {
      fill_pathname_basedir(prep->dir, path, PATH_MAX_LENGTH);
#ifdef _WIN32
      pathname_conform_slashes_to_os(prep->dir);
#endif
   }
   playlist_config_set_path(&prep->config, path);
}

/* The playlist a --scan-refresh's @prep->arg names in @prep->directory:
 * false, with the status set, when it names none there.  On the
 * load's worker, as the realpaths ask the file system. */
static bool dbscan_prep_refresh_resolve(dbscan_prep_t *prep)
{
   const char *arg = prep->arg;
   size_t _len     = strlen(arg);
   char *path      = NULL;
   char *dir       = NULL;
   char *want      = NULL;
   bool ok         = false;

   /* A playlist name cannot hold a slash; a file name is one too. */
   if (!find_last_slash(arg))
   {
      if ((path = (char*)malloc(PATH_MAX_LENGTH)))
      {
         fill_pathname_join_special(path, prep->directory, arg,
               PATH_MAX_LENGTH);
         if (!(   _len >= STRLEN_CONST(".lpl")
               && string_is_equal_case_insensitive(
                     arg + _len - STRLEN_CONST(".lpl"), ".lpl")))
            strlcat(path, ".lpl", PATH_MAX_LENGTH);
         dbscan_prep_set_playlist(prep, path, true);
         ok = true;
      }
      else
         prep->load = DBSCAN_LOAD_NO_MEMORY;
      free(path);
      return ok;
   }
   path = dbscan_chain_expand(arg);
   dir  = dbscan_chain_expand(prep->directory);
   want = (char*)malloc(PATH_MAX_LENGTH);
   if (path && dir && want)
   {
      /* "//", "/./" and ".." would fail the comparison; @dir stays
       * as configured for the line. */
      path_resolve_realpath(path, PATH_MAX_LENGTH, false);
      /* The scan writes into the playlist folder, whatever the path. */
      fill_pathname_join_special(want, dir, path_basename(path),
            PATH_MAX_LENGTH);
      path_resolve_realpath(want, PATH_MAX_LENGTH, false);
#ifdef _WIN32
      pathname_conform_slashes_to_os(path);
      pathname_conform_slashes_to_os(want);
      if (string_is_equal_case_insensitive(path, want))
#else
      if (string_is_equal(path, want))
#endif
      {
         dbscan_prep_set_playlist(prep, path, true);
         ok = true;
      }
      else
      {
         prep->load   = DBSCAN_LOAD_OUTSIDE;
         prep->detail = dir;
         dir          = NULL;
      }
   }
   else
      prep->load = DBSCAN_LOAD_NO_MEMORY;
   free(path);
   free(dir);
   free(want);
   return ok;
}

/* What a refresh of the loaded @prep scans with, @ov over it: the
 * folder, then after its NUL the rest.  NULL unless it can share a
 * scan: named after a database in @rdb_list it is matched against
 * alone, strictly, with no DAT, its saved database name empty or its
 * own.  Strings only: it runs in the load's callback. */
static char *dbscan_refresh_key(const dbscan_prep_t *prep,
      const struct scan_paths *rdb_list,
      const manual_content_scan_overrides_t *ov)
{
   char own[NAME_MAX_LENGTH];
   size_t i, dlen, _len;
   size_t name_len   = strlen(prep->name);
   playlist_t *pl    = prep->playlist;
   unsigned flags    = ov ? ov->flags : 0;
   bool recursive    = playlist_get_scan_search_recursively(pl)
         && !(flags & MANUAL_CONTENT_SCAN_OVR_NO_RECURSIVE);
   bool archives     = playlist_get_scan_search_archives(pl)
         && !(flags & MANUAL_CONTENT_SCAN_OVR_NO_ARCHIVES);
   bool omit         = playlist_get_scan_omit_db_ref(pl)
         || (flags & MANUAL_CONTENT_SCAN_OVR_OMIT_DB_REF);
   bool overwrite    = playlist_get_scan_overwrite_playlist(pl)
         || (flags & MANUAL_CONTENT_SCAN_OVR_OVERWRITE);
   int usage         = playlist_get_scan_db_usage(pl);
   const char *saved = playlist_get_scan_database_name(pl);
   const char *dat   = playlist_get_scan_dat_file_path(pl);
   const char *exts  = playlist_get_scan_file_exts(pl);
   const char *core  = playlist_get_default_core_name(pl);
   char *dir         = NULL;
   char *key         = NULL;
   bool installed    = false;

   /* Once per playlist on the main thread: compared in place */
   for (i = 0; !installed && i < rdb_list->size; i++)
   {
      const char *base = path_basename(rdb_list->rows[i].path);
      installed        = !strncmp(base, prep->name, name_len)
            && string_is_equal_case_insensitive(base + name_len, ".rdb");
   }
   /* As a group saves it; fill_pathname() would cut a dotted name. */
   strlcpy(own, prep->name, sizeof(own));
   strlcat(own, ".lpl", sizeof(own));
   if (flags & MANUAL_CONTENT_SCAN_OVR_MATCH)
      usage = ov->match;
   /* Another database, or the first that matches, renames it. */
   if (   !installed
       || (saved && *saved && !string_is_equal(saved, own))
       || usage != MANUAL_CONTENT_SCAN_USE_DB_STRICT
       || (dat && *dat)
       || (ov && (   ov->dat
                  || (ov->database
                        ? !string_is_equal(ov->database, prep->name)
                        : (flags & MANUAL_CONTENT_SCAN_OVR_FIRST_DB))))
       || !(dir = (char*)malloc(PATH_MAX_LENGTH)))
      return NULL;
   if (ov && ov->exts)
      exts = ov->exts;
   else if (!exts)
      exts = "";
   if (ov && ov->core)
      core = ov->core;
   else if (!core || string_is_equal(core, FILE_PATH_DETECT))
      core = "";
   /* As manual_content_scan_set_menu_content_dir() stores it. */
   fill_pathname_expand_special(dir, playlist_get_scan_content_dir(pl),
         PATH_MAX_LENGTH);
   dlen = strlen(dir);
   if (dlen && dir[dlen - 1] == PATH_DEFAULT_SLASH_C())
      dir[--dlen] = '\0';
   _len = dlen + strlen(exts) + strlen(core) + 9;
   if (dlen && (key = (char*)malloc(_len)))
   {
      memcpy(key, dir, dlen + 1);
#ifdef _WIN32
      pathname_conform_slashes_to_os(key);
#endif
      snprintf(key + dlen + 1, _len - dlen - 1, "%s\n%s\n%d%d%d%d%d",
            exts, core, recursive, archives,
            playlist_get_scan_filter_dat_content(pl), omit, overwrite);
   }
   free(dir);
   return key;
}

#ifdef HAVE_SMBCLIENT
/* The stat found the saved folder @dir not there.  In a refresh-all's
 * first loads, until a share's root answers, an smb:// @dir is cut to
 * its share, smb://host/share/, and that is stat'd: a dead server
 * fails it too. */
static void dbscan_load_smb_root(dbscan_prep_t *prep, const char *dir)
{
   char *s;
   char *share;
   char *root;
   size_t _len;

   if (   !prep->smb_root || prep->smb_up
       || !string_starts_with_size(dir, "smb://", STRLEN_CONST("smb://"))
       || !(root = (char*)malloc(PATH_MAX_LENGTH)))
      return;
   strlcpy(root, dir, PATH_MAX_LENGTH);
   if ((share = strchr(root + STRLEN_CONST("smb://"), '/')))
   {
      _len = (s = strchr(++share, '/')) ? (size_t)(s - share)
            : strlen(share);
      if (_len && _len < sizeof(prep->smb_share))
      {
         if (s)
            s[1] = '\0';
         else
            strlcat(root, "/", PATH_MAX_LENGTH);
         if (path_is_valid(root))
            prep->smb_up = true;
         else
            strlcpy(prep->smb_share, share, _len + 1);
      }
   }
   free(root);
}
#endif

/* Loads one playlist and tells whether it can be refreshed: to the end
 * on a threaded queue's worker, else under the shared window. */
static void dbscan_load_handler(retro_task_t *task)
{
   dbscan_prep_t *prep = (dbscan_prep_t*)task->state;

   if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
   {
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }
   if (!prep->begun)
   {
      prep->begun = true;
      /* A --scan-refresh: its path first. */
      if (prep->arg && !dbscan_prep_refresh_resolve(prep))
      {
         task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
         return;
      }
      /* The parse waits for the listed path. */
      if (prep->dir && (prep->list = scan_paths_new()))
         prep->iter = scan_paths_walk(prep->dir, "lpl", true,
               false, false, prep->list);
      if (prep->iter)
         return;
      if (!path_is_valid(prep->config.path))
         prep->load  = DBSCAN_LOAD_NO_PLAYLIST;
      else
         /* The header alone: the saved settings, never the entries,
          * and nothing written. */
         prep->parse = playlist_parse_begin_header(&prep->config);
   }
   /* One window per call on the main thread. */
   if (prep->iter)
   {
      if (!dbscan_load_name_step(prep))
         return;
      if (prep->load == DBSCAN_LOAD_OK)
      {
         if (!path_is_valid(prep->config.path))
            prep->load  = DBSCAN_LOAD_NO_PLAYLIST;
         else
            /* The header alone: the saved settings, never the entries,
             * and nothing written. */
            prep->parse = playlist_parse_begin_header(&prep->config);
      }
      if (!task_queue_is_threaded())
         return;
   }
   if (prep->parse)
   {
      int r;

      if (task_queue_is_threaded())
         r = playlist_parse_step(prep->parse, NULL, NULL);
      else
      {
         nbio_budget_t b;
         task_nbio_slice_open(&b);
         r = playlist_parse_step(prep->parse,
               manual_scan_walk_within_budget, &b);
         task_nbio_slice_close(&b);
         if (!r)
            return;
      }
      if (r < 0)
         playlist_parse_abort(prep->parse);
      else
         prep->playlist = playlist_parse_end(prep->parse);
      prep->parse = NULL;
   }
   if (prep->load == DBSCAN_LOAD_OK)
   {
      const char *dir = playlist_get_scan_content_dir(prep->playlist);

      /* A playlist that does not parse has no settings to read. */
      if (!playlist_scan_refresh_enabled(prep->playlist))
         prep->load = DBSCAN_LOAD_NO_SETTINGS;
#ifdef HAVE_SMBCLIENT
      /* Never stat'd: no server, or another share */
      else if (   string_starts_with_size(dir, "smb://",
                     STRLEN_CONST("smb://"))
               && scan_smb_url_refused(dir, &prep->smb_reason,
                     prep->smb_detail, sizeof(prep->smb_detail)))
         prep->load = DBSCAN_LOAD_FOLDER_MISSING;
      /* No stat on a share found down */
      else if (dbscan_smb_down(prep->smb_down, dir))
      {
         prep->load       = DBSCAN_LOAD_FOLDER_MISSING;
         prep->smb_reason = scan_smb_failure_reason(dir);
      }
#endif
      /* Here, so that the refresh asks the file system nothing on the
       * main thread: the folder, the saved DAT, the overrides'. */
      else if (!(prep->fs = manual_content_scan_fs_read(dir,
            playlist_get_scan_dat_file_path(prep->playlist),
            prep->ov_core, prep->ov_dat)))
         prep->load = DBSCAN_LOAD_NO_MEMORY;
      else if (!(prep->fs->content_stat & RETRO_VFS_STAT_IS_VALID))
      {
         prep->load = DBSCAN_LOAD_FOLDER_MISSING;
#ifdef HAVE_SMBCLIENT
         dbscan_load_smb_root(prep, dir);
         if (string_starts_with_size(dir, "smb://", STRLEN_CONST("smb://")))
            prep->smb_reason = scan_smb_failure_reason(dir);
#endif
      }
      /* A file has no contents to count */
      else if (prep->fs->content_stat & RETRO_VFS_STAT_IS_DIRECTORY)
      {
         char expanded[PATH_MAX_LENGTH];

         fill_pathname_expand_special(expanded, dir, sizeof(expanded));
         /* A mount point left behind with its drive unplugged */
         if (manual_scan_probe_dir(expanded) == MANUAL_SCAN_DIR_EMPTY)
            prep->load = DBSCAN_LOAD_FOLDER_EMPTY;
      }
   }
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

/* True if @m, not yet run, shares @r's key and load status. */
static bool dbscan_refresh_joins(const dbscan_refresh_t *r,
      const dbscan_refresh_t *m)
{
   if (m->done || !m->key || m->load != r->load)
      return false;
   /* Folders compare as dbscan_prep_refresh_resolve() compares them. */
#ifdef _WIN32
   if (!string_is_equal_case_insensitive(r->key, m->key))
#else
   if (!string_is_equal(r->key, m->key))
#endif
      return false;
   return string_is_equal(r->key + strlen(r->key) + 1,
         m->key + strlen(m->key) + 1);
}

/* Sets chain->group to the names of the refresh-all's playlist @i and
 * of the later ones that share its key, in run order, and marks those
 * run; returns its label, "<folder> (A, B)".  NULL, and no group, if
 * it runs alone, as each of them does when out of memory. */
static char *dbscan_chain_group(dbscan_chain_t *chain, size_t i)
{
   size_t j;

   dbscan_refresh_t *r       = &chain->refreshes[i];
   struct scan_paths *group = NULL;
   bool ok                   = false;

   if (!r->key)
      return NULL;

   ok     = (group = scan_paths_new())
         && scan_paths_append(group, r->name, 0);
   for (j = i + 1; ok && j < chain->playlists->size; j++)
      if (dbscan_refresh_joins(r, &chain->refreshes[j]))
         ok = scan_paths_append(group, chain->refreshes[j].name, 0);
   if (ok && group->size > 1)
   {
      size_t _len = strlen(r->dir) + 4;
      char *label;

      for (j = 0; j < group->size; j++)
         _len += strlen(group->rows[j].path) + 2;
      if ((label = (char*)malloc(_len)))
      {
         strlcpy(label, r->dir, _len);
         strlcat(label, " (", _len);
         for (j = 0; j < group->size; j++)
         {
            if (j)
               strlcat(label, ", ", _len);
            strlcat(label, group->rows[j].path, _len);
         }
         strlcat(label, ")", _len);
         for (j = i + 1; j < chain->playlists->size; j++)
            if (dbscan_refresh_joins(r, &chain->refreshes[j]))
               chain->refreshes[j].done = true;
         chain->group = group;
         return label;
      }
   }
   scan_paths_free(group);
   return NULL;
}

/* Keeps the refresh-all's record of the loaded @prep: its name, its
 * saved folder and its key.  The prep task frees the playlist. */
static void dbscan_chain_keep_loaded(dbscan_chain_t *chain,
      dbscan_prep_t *prep)
{
   dbscan_refresh_t *r = &chain->refreshes[chain->all_next - 1];
   const char *dir     = playlist_get_scan_content_dir(prep->playlist);

   r->load = prep->load;
   if (r->load == DBSCAN_LOAD_NO_SETTINGS)
      return;
#ifdef HAVE_SMBCLIENT
   r->smb_reason = prep->smb_reason;
   if (*prep->smb_detail)
      r->smb_detail = strdup(prep->smb_detail);
#endif
   /* Out of memory it runs alone.  A missing or empty folder keeps it:
    * its group skips with one line, and without a second load. */
   if (   dir && (r->dir = strdup(dir))
       && chain->rdb_list
       && (   r->load == DBSCAN_LOAD_OK
           || r->load == DBSCAN_LOAD_FOLDER_MISSING
           || r->load == DBSCAN_LOAD_FOLDER_EMPTY))
      r->key = dbscan_refresh_key(prep, chain->rdb_list,
            chain->items[chain->next - 1].overrides);
   r->name    = prep->name;
   prep->name = NULL;
}

static void dbscan_load_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   dbscan_chain_t *chain          = (dbscan_chain_t*)user_data;
   dbscan_prep_t *prep            = (dbscan_prep_t*)task->state;
   const task_dbscan_item_t *item = &chain->items[chain->next - 1];
   char *label                    = NULL;
   char **name                    = &prep->name;
   /* A --scan-refresh's own failures name it as typed. */
   const char *arg                = item->kind == TASK_DBSCAN_ITEM_REFRESH
      ? item->arg : prep->name;

   if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
   {
      chain->totals.cancelled = true;
      dbscan_chain_finish(chain);
      return;
   }
#ifdef HAVE_SMBCLIENT
   /* A root answered: the shares found down are checked again, so a
    * waking NAS recovers and a missing share fails fast.  With a share
    * set, a failed root lists "", after which none is tried. */
   if (prep->smb_up && !chain->smb_up)
   {
      scan_paths_free(chain->smb_down);
      chain->smb_down = NULL;
   }
   chain->smb_up = prep->smb_up;
   if (*prep->smb_share)
   {

      if (!chain->smb_down)
         chain->smb_down = scan_paths_new();
      /* With a share set, every smb:// path is on it. */
      if (chain->smb_down)
         scan_paths_append(chain->smb_down,
                 *config_get_ptr()->arrays.smb_client_share
               ? "" : prep->smb_share, 0);
   }
#endif
   if (prep->load != DBSCAN_LOAD_NO_SETTINGS)
      chain->all_counted = true;
   /* A refresh-all loads every playlist before it runs one. */
   if (item->kind == TASK_DBSCAN_ITEM_REFRESH_ALL && !chain->all_loaded)
   {
      dbscan_chain_keep_loaded(chain, prep);
      dbscan_chain_next(chain);
      return;
   }
   /* Loaded again to run a group: under its label. */
   if ((label = chain->name))
   {
      chain->name = NULL;
      name        = &label;
      arg         = label;
   }
   switch (prep->load)
   {
      case DBSCAN_LOAD_NO_PLAYLIST:
         dbscan_chain_refresh_error(chain, arg, "no such playlist", NULL);
         dbscan_chain_fold(chain, arg, TASK_DBSCAN_FAILED, NULL);
         break;
      case DBSCAN_LOAD_AMBIGUOUS:
         {
            char reason[80];
            snprintf(reason, sizeof(reason),
                  "%u playlists with this name in other cases, "
                  "give the exact name",
                  prep->matches);
            dbscan_chain_refresh_error(chain, arg, reason, NULL);
            dbscan_chain_fold(chain, arg, TASK_DBSCAN_FAILED, NULL);
         }
         break;
      case DBSCAN_LOAD_NO_SETTINGS:
         dbscan_chain_refresh_error(chain, arg, "no saved scan settings",
               NULL);
         dbscan_chain_fold(chain, arg, TASK_DBSCAN_FAILED, NULL);
         break;
      case DBSCAN_LOAD_OUTSIDE:
         dbscan_chain_refresh_error(chain, arg,
               "not in the playlist folder", prep->detail);
         dbscan_chain_fold(chain, arg, TASK_DBSCAN_FAILED, NULL);
         break;
      case DBSCAN_LOAD_NO_MEMORY:
         if (chain->cli_output)
            fprintf(stderr, "out of memory\n");
         dbscan_chain_fold(chain, arg, TASK_DBSCAN_FAILED, NULL);
         break;
      case DBSCAN_LOAD_FOLDER_MISSING:
         dbscan_chain_skip_missing(chain, *name,
               playlist_get_scan_content_dir(prep->playlist),
               DBSCAN_SMB_WHY(prep));
         dbscan_chain_fold(chain, *name, TASK_DBSCAN_SKIPPED, NULL);
         break;
      case DBSCAN_LOAD_FOLDER_EMPTY:
         dbscan_chain_refresh_error(chain, *name,
               "skipped: content folder empty",
               playlist_get_scan_content_dir(prep->playlist));
         dbscan_chain_fold(chain, *name, TASK_DBSCAN_SKIPPED, NULL);
         break;
      case DBSCAN_LOAD_OK:
         if (dbscan_chain_push_refreshed(chain, item, prep, name))
            return;
         break;
   }
   free(label);
   scan_paths_free(chain->group);
   chain->group = NULL;
   dbscan_chain_next(chain);
}

static void dbscan_prep_free(retro_task_t *task)
{
   dbscan_prep_t *prep = (dbscan_prep_t*)task->state;
   dir_list_iter_free(prep->iter);
   if (prep->list)
      scan_paths_free(prep->list);
   playlist_parse_abort(prep->parse);
   playlist_free(prep->playlist);
   manual_content_scan_fs_free(prep->fs);
   free(prep->name);
   free(prep->dir);
   free(prep->path);
   free(prep->detail);
}

static retro_task_t *dbscan_prep_new(enum dbscan_prep_kind kind,
      const char *directory, const task_dbscan_item_t *item)
{
   size_t bytes = directory ? strlen(directory) + 1 : 0;
   retro_task_t *task = task_init_with_state(sizeof(dbscan_prep_t) + bytes);
   dbscan_prep_t *prep;
   if (!task)
      return NULL;
   prep = (dbscan_prep_t*)task->state;
   memset(prep, 0, sizeof(*prep));
   prep->kind = kind;
   if (directory)
   {
      char *copy = (char*)(prep + 1);
      memcpy(copy, directory, bytes);
      prep->directory = copy;
   }
   if (item)
   {
      if (kind == DBSCAN_PREP_PATH || directory)
         prep->arg = item->arg;
      if (item->overrides)
      {
         prep->ov_core = item->overrides->core;
         prep->ov_dat = item->overrides->dat;
      }
   }
   /* Silent: no title, no notifications.  Each handler by name, so the
    * thread-read audit takes them all as worker entries. */
   switch (prep->kind)
   {
      case DBSCAN_PREP_LOAD:
         task->handler = dbscan_load_handler;
         break;
      case DBSCAN_PREP_PATH:
         task->handler = dbscan_path_handler;
         break;
      default:
         task->handler = dbscan_prep_handler;
         break;
   }
   task->cleanup = dbscan_prep_free;
   return task;
}

static bool dbscan_chain_push_prep(dbscan_chain_t *chain,
      retro_task_t *task, retro_task_callback_t cb)
{
   if (!task)
      return false;
   task->user_data = chain;
   task->callback  = cb;
   if (task_queue_push(task))
      return true;
   dbscan_prep_free(task);
   free(task);
   return false;
}

/* The callback may transfer the playlist name to the chain. */
static retro_task_t *dbscan_prep_load_new(dbscan_chain_t *chain, const char *directory)
{
   settings_t *settings = config_get_ptr();
   retro_task_t *task = dbscan_prep_new(DBSCAN_PREP_LOAD, directory,
         &chain->items[chain->next - 1]);
   dbscan_prep_t *prep;
   if (!task)
      return NULL;
   prep = (dbscan_prep_t*)task->state;
#ifdef HAVE_SMBCLIENT
   prep->smb_down = chain->smb_down;
#endif
   if (!(prep->name = (char*)malloc(NAME_MAX_LENGTH)))
   {
      free(task);
      return NULL;
   }
   *prep->name = '\0';
   {
      /* As Manage Playlists opens it. */
      prep->config.capacity            = COLLECTION_SIZE;
      prep->config.old_format          = settings->bools.playlist_use_old_format;
      prep->config.compress            = settings->bools.playlist_compression;
      prep->config.fuzzy_archive_match = settings->bools.playlist_fuzzy_archive_match;
      playlist_config_set_base_content_directory(&prep->config,
              settings->bools.playlist_portable_paths
            ? settings->paths.directory_menu_content : NULL);
#ifdef HAVE_SMBCLIENT
      prep->smb_up   = chain->smb_up;
      prep->smb_root = chain->all_running && !chain->all_loaded;
#endif
   }
   return task;
}

/* Loads a refresh-all's playlist at @path off the main thread;
 * otherwise folds it as failed, under @label if set.  Its names come
 * from its listing already. */
static bool dbscan_chain_push_load(dbscan_chain_t *chain,
      const char *path, const char *label)
{
   char name[NAME_MAX_LENGTH];
   retro_task_t *task = dbscan_prep_load_new(chain, NULL);

   if (task)
      dbscan_prep_set_playlist((dbscan_prep_t*)task->state, path, false);
   if (dbscan_chain_push_prep(chain, task, dbscan_load_cb))
      return true;
   fill_pathname(name, path_basename(path), "", sizeof(name));
   if (!label)
      label = name;
   dbscan_chain_refresh_error(chain, label, "the scan could not start",
         NULL);
   dbscan_chain_fold(chain, label, TASK_DBSCAN_FAILED, NULL);
   return false;
}

/* True once @item's playlist is loading; otherwise it is folded as
 * failed. */
static bool dbscan_chain_push_refresh(dbscan_chain_t *chain,
      const task_dbscan_item_t *item)
{
   retro_task_t *task = dbscan_prep_load_new(chain, config_get_ptr()->paths.directory_playlist);
   if (dbscan_chain_push_prep(chain, task, dbscan_load_cb))
      return true;
   dbscan_chain_refresh_error(chain, item->arg, "the scan could not start",
         NULL);
   dbscan_chain_fold(chain, item->arg, TASK_DBSCAN_FAILED, NULL);
   return false;
}

static void dbscan_path_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   dbscan_chain_t *chain = (dbscan_chain_t*)user_data;
   dbscan_prep_t *prep   = (dbscan_prep_t*)task->state;

   if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
   {
      chain->totals.cancelled = true;
      dbscan_chain_finish(chain);
      return;
   }
   if (!dbscan_chain_push_scan(chain, &chain->items[chain->next - 1], prep))
      dbscan_chain_next(chain);
}

/* True once @item's path is being read; otherwise it is folded as
 * failed. */
static bool dbscan_chain_push_path(dbscan_chain_t *chain,
      const task_dbscan_item_t *item)
{
   retro_task_t *task = dbscan_prep_new(DBSCAN_PREP_PATH, NULL, item);
#ifdef HAVE_SMBCLIENT
   if (task)
      ((dbscan_prep_t*)task->state)->smb_down = chain->smb_down;
#endif
   if (dbscan_chain_push_prep(chain, task, dbscan_path_cb))
      return true;
   fprintf(stderr, "out of memory\n");
   dbscan_chain_fold(chain, item->arg, TASK_DBSCAN_FAILED, NULL);
   return false;
}

/* Lists the playlist folder off the main thread when a refresh-all is
 * reached, so it takes what earlier items wrote. */
static bool dbscan_chain_push_list(dbscan_chain_t *chain)
{
   settings_t *settings = config_get_ptr();
   const char *directory = settings->paths.directory_playlist;
   retro_task_t *task = dbscan_prep_new(DBSCAN_PREP_LIST, *directory ? directory : NULL, NULL);
   if (task)
      ((dbscan_prep_t*)task->state)->include_hidden = settings->bools.show_hidden_files;
   return dbscan_chain_push_prep(chain, task, dbscan_prep_cb);
}

/* Runs the refresh-all's playlist @i, in one scan with the later ones
 * that share its key, or folds them; true once its second load is
 * pushed, a group's label in chain->name. */
static bool dbscan_chain_run_refresh(dbscan_chain_t *chain, size_t i)
{
   dbscan_refresh_t *r = &chain->refreshes[i];
   char *label         = NULL;
   const char *name    = r->name;

   /* A refresh-all neither lists nor counts one without settings. */
   if (r->done || r->load == DBSCAN_LOAD_NO_SETTINGS)
      return false;
   if ((label = dbscan_chain_group(chain, i)))
      name = label;
   switch (r->load)
   {
      case DBSCAN_LOAD_NO_PLAYLIST:
         dbscan_chain_refresh_error(chain, name, "no such playlist", NULL);
         dbscan_chain_fold(chain, name, TASK_DBSCAN_FAILED, NULL);
         break;
      case DBSCAN_LOAD_FOLDER_MISSING:
         dbscan_chain_skip_missing(chain, name, r->dir,
               DBSCAN_SMB_WHY(r));
         dbscan_chain_fold(chain, name, TASK_DBSCAN_SKIPPED, NULL);
         break;
      case DBSCAN_LOAD_FOLDER_EMPTY:
         dbscan_chain_refresh_error(chain, name,
               "skipped: content folder empty", r->dir);
         dbscan_chain_fold(chain, name, TASK_DBSCAN_SKIPPED, NULL);
         break;
      default:
         /* Loaded again to run, as a lone refresh loads it. */
         if (dbscan_chain_push_load(chain,
               chain->playlists->rows[i].path, label))
         {
            chain->name = label;
            return true;
         }
         break;
   }
   free(label);
   scan_paths_free(chain->group);
   chain->group = NULL;
   return false;
}

/* Runs items, and a refresh-all's playlists, until one pushes a task;
 * after the last, finishes. */
static void dbscan_chain_next(dbscan_chain_t *chain)
{
   for (;;)
   {
      const task_dbscan_item_t *item;

      if (chain->all_running)
      {
         if (   chain->playlists
             && chain->all_next < chain->playlists->size)
         {
            size_t i = chain->all_next++;

            if (!chain->all_loaded)
            {
               if (dbscan_chain_push_load(chain,
                     chain->playlists->rows[i].path, NULL))
                  return;
               chain->refreshes[i].done = true;
            }
            else if (dbscan_chain_run_refresh(chain, i))
               return;
            continue;
         }
         if (chain->playlists && !chain->all_loaded)
         {
            chain->all_loaded = true;
            chain->all_next   = 0;
            continue;
         }
         if (!chain->all_counted && chain->cli_output)
            fprintf(stderr, "no playlists with saved scan settings\n");
         dbscan_chain_free_refreshes(chain);
         if (chain->playlists)
            scan_paths_free(chain->playlists);
         chain->playlists   = NULL;
         chain->all_running = false;
      }
      if (chain->next >= chain->count)
         break;
      item = &chain->items[chain->next++];
      switch (item->kind)
      {
         case TASK_DBSCAN_ITEM_PATH:
            if (dbscan_chain_push_path(chain, item))
               return;
            break;
         case TASK_DBSCAN_ITEM_REFRESH:
            if (dbscan_chain_push_refresh(chain, item))
               return;
            break;
         case TASK_DBSCAN_ITEM_REFRESH_ALL:
            if (dbscan_chain_push_list(chain))
               return;
            if (chain->cli_output)
               fprintf(stderr, "out of memory\n");
            dbscan_chain_fold(chain,
                  config_get_ptr()->paths.directory_playlist,
                  TASK_DBSCAN_FAILED, NULL);
            break;
      }
   }
   dbscan_chain_finish(chain);
}

/* Any unfinished scan, whatever its playlist. */
static bool dbscan_chain_scan_finder(retro_task_t *task, void *user_data)
{
   return    task->handler == task_manual_content_scan_handler
          && !(task_get_flags(task) & RETRO_TASK_FLG_FINISHED);
}

static void dbscan_chain_refusal(void)
{
   const char *_msg = msg_hash_to_str(MSG_MANUAL_CONTENT_SCAN_ALREADY_RUNNING);
   runloop_msg_queue_push(_msg, strlen(_msg), 1, 150, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
}

bool task_dbscan_chain_refuse(void)
{
   if (!dbscan_chain_running)
      return false;
   dbscan_chain_refusal();
   return true;
}

bool task_dbscan_chain_refuse_start(void)
{
   if (task_dbscan_chain_can_start())
      return false;
   dbscan_chain_refusal();
   return true;
}

bool task_dbscan_chain_can_start(void)
{
   task_finder_data_t find_data;

   find_data.func     = dbscan_chain_scan_finder;
   find_data.userdata = NULL;
   return !dbscan_chain_running && !task_queue_find(&find_data);
}

bool task_push_dbscan_chain(task_dbscan_item_t *items, size_t count,
      task_dbscan_item_cb_t item_cb, task_dbscan_chain_cb_t done_cb,
      void *user_data)
{
   dbscan_chain_t *chain = NULL;
   retro_task_t *task = NULL;
   const char *directory = NULL;
   settings_t *settings = config_get_ptr();

   if (!task_dbscan_chain_can_start())
      goto error;
#ifdef HAVE_LIBRETRODB
   if (*settings->paths.path_content_database)
      directory = settings->paths.path_content_database;
#endif
   if (   !(chain = (dbscan_chain_t*)calloc(1, sizeof(*chain)))
       || !(task = dbscan_prep_new(DBSCAN_PREP_DBS, directory, NULL)))
      goto error;
   ((dbscan_prep_t*)task->state)->include_hidden = settings->bools.show_hidden_files;

   chain->items      = items;
   chain->count      = count;
   chain->item_cb    = item_cb;
   chain->done_cb    = done_cb;
   chain->user_data  = user_data;
   chain->cli_output = retroarch_override_setting_is_set(
         RARCH_OVERRIDE_SETTING_DATABASE_SCAN, NULL);
   if (!(chain->saved = manual_content_scan_save_settings()))
      goto error;

   dbscan_chain_running = chain;
   if (dbscan_chain_push_prep(chain, task, dbscan_prep_cb))
      return true;
   dbscan_chain_running = NULL;
   task = NULL;

error:
   free(task);
   if (chain)
      free(chain->saved);
   free(chain);
   dbscan_chain_free_items(items, count);
   return false;
}

bool task_dbscan_chain_is_running(void)
{
   return dbscan_chain_running != NULL;
}
