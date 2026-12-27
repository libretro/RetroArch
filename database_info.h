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

#ifndef DATABASE_INFO_H_
#define DATABASE_INFO_H_

#include <stdint.h>
#include <stddef.h>

#include <file/archive_file.h>
#include <retro_common_api.h>
#include <queues/task_queue.h>

RETRO_BEGIN_DECLS

enum database_status
{
   DATABASE_STATUS_NONE = 0,
   DATABASE_STATUS_ITERATE,
   DATABASE_STATUS_ITERATE_BEGIN,
   DATABASE_STATUS_ITERATE_START,
   DATABASE_STATUS_ITERATE_NEXT,
   DATABASE_STATUS_FREE
};

enum database_type
{
   DATABASE_TYPE_NONE = 0,
   DATABASE_TYPE_ITERATE,
   DATABASE_TYPE_ITERATE_ARCHIVE,
   DATABASE_TYPE_ITERATE_LUTRO,
   DATABASE_TYPE_SERIAL_LOOKUP,
   DATABASE_TYPE_SERIAL_LOOKUP_SIZEHINT,
   DATABASE_TYPE_CRC_LOOKUP
};

enum database_query_type
{
   DATABASE_QUERY_NONE = 0,
   DATABASE_QUERY_ENTRY,
   DATABASE_QUERY_ENTRY_PUBLISHER,
   DATABASE_QUERY_ENTRY_DEVELOPER,
   DATABASE_QUERY_ENTRY_ORIGIN,
   DATABASE_QUERY_ENTRY_FRANCHISE,
   DATABASE_QUERY_ENTRY_RATING,
   DATABASE_QUERY_ENTRY_BBFC_RATING,
   DATABASE_QUERY_ENTRY_ELSPA_RATING,
   DATABASE_QUERY_ENTRY_ESRB_RATING,
   DATABASE_QUERY_ENTRY_PEGI_RATING,
   DATABASE_QUERY_ENTRY_CERO_RATING,
   DATABASE_QUERY_ENTRY_ENHANCEMENT_HW,
   DATABASE_QUERY_ENTRY_EDGE_MAGAZINE_RATING,
   DATABASE_QUERY_ENTRY_EDGE_MAGAZINE_ISSUE,
   DATABASE_QUERY_ENTRY_FAMITSU_MAGAZINE_RATING,
   DATABASE_QUERY_ENTRY_RELEASEDATE_MONTH,
   DATABASE_QUERY_ENTRY_RELEASEDATE_YEAR,
   DATABASE_QUERY_ENTRY_MAX_USERS,
   DATABASE_QUERY_ENTRY_GENRE,
   DATABASE_QUERY_ENTRY_REGION
};

typedef struct
{
   enum database_status status;
   enum database_type type;
} database_info_handle_t;

typedef struct
{
   char *name;
   char *rom_name;
   char *serial;
   char *description;
   char *genre;
   char *category;
   char *language;
   char *region;
   char *score;
   char *media;
   char *controls;
   char *artstyle;
   char *gameplay;
   char *narrative;
   char *pacing;
   char *perspective;
   char *setting;
   char *visual;
   char *vehicular;
   char *tags;
   char *publisher;
   char *developer;
   char *origin;
   char *franchise;
   char *edge_magazine_review;
   char *bbfc_rating;
   char *elspa_rating;
   char *esrb_rating;
   char *pegi_rating;
   char *cero_rating;
   char *enhancement_hw;
   char *sha1;
   char *md5;
   void *userdata;
   int achievements;
   int console_exclusive;
   int platform_exclusive;
   int analog_supported;
   int rumble_supported;
   int coop_supported;
   uint32_t crc32;
   uint64_t size;
   unsigned famitsu_magazine_rating;
   unsigned edge_magazine_rating;
   unsigned edge_magazine_issue;
   unsigned max_users;
   unsigned releasemonth;
   unsigned releaseyear;
   unsigned tgdb_rating;
} database_info_t;

typedef struct
{
   database_info_t *list;
   size_t count;
} database_info_list_t;

/* Field selection flags for database_info_list_new_filtered.
 * Controls which fields are extracted from each record.
 * 0 = extract all fields. */
#define DB_EXTRACT_NAME     (1 << 0)
#define DB_EXTRACT_CRC      (1 << 1)
#define DB_EXTRACT_SERIAL   (1 << 2)
#define DB_EXTRACT_SIZE     (1 << 3)
#define DB_EXTRACT_MD5      (1 << 4)
#define DB_EXTRACT_SHA1     (1 << 5)
#define DB_EXTRACT_ROM_NAME (1 << 6)
#define DB_EXTRACT_REGION   (1 << 7)

/* Preset used by the ROM scanner */
#define DB_EXTRACT_SCAN_FIELDS \
   (DB_EXTRACT_NAME | DB_EXTRACT_CRC | DB_EXTRACT_SERIAL | DB_EXTRACT_SIZE)

database_info_list_t *database_info_list_new(const char *rdb_path,
      const char *query);

/* Browse rows own only their name and original position for stable ties. */
typedef struct
{
   char *name;
   size_t index;
} database_info_name_t;

typedef struct
{
   database_info_name_t *list;
   size_t count;
   bool needs_sort;
   struct rmsgpack_string_pool *pool;
} database_info_names_t;

/* One-slot cache of the most recent async database scan result
 * (see tasks/task_database_info.c). The cache retains ownership
 * of the returned list - callers must not free it. */
const database_info_names_t *menu_dbinfo_cache_names(const char *path);
database_info_list_t *menu_dbinfo_cache_get(const char *path,
      const char *query);
bool menu_dbinfo_cache_has(const char *path, const char *query);

/* A crc -> record-offset index over one database, built in a single
 * pass.  The scanner otherwise walks a whole database per content
 * file; with an index it walks once and binary-searches thereafter.
 * Costs 8 bytes per indexed record - a 32-bit offset beside the key -
 * and lives for as long as the caller keeps it. */
typedef struct database_info_crc_index database_info_crc_index_t;

/* Bytes the index actually holds, for a caller tracking a budget
 * across several databases. */
size_t database_info_crc_index_bytes(const database_info_crc_index_t *idx);
void database_info_crc_index_free(database_info_crc_index_t *idx);
size_t database_info_crc_index_count(const database_info_crc_index_t *idx);

/* Size range of the records the index covers, collected during the
 * same walk that built it.  False when no record carried a size. */
bool database_info_crc_index_size_range(
      const database_info_crc_index_t *idx, int64_t *min, int64_t *max);

/* False only when every record whose rom_name ends in ".@ext" carries
 * a size and none is @size.  True when the index was built without
 * those sizes, so a caller reads such an archive as it would without
 * an index; also for a type it keeps no sizes for, an unknown @size of
 * 0 and a @size of 2^61 or more. */
bool database_info_crc_index_may_hold_archive(
      const database_info_crc_index_t *idx, const char *ext, uint64_t size);

/* Records whose crc is @crc or @archive_crc, in file order, with
 * @fields extracted - the same list database_info_list_new_filtered()
 * returns for "{crc:or(...)}".  NULL if the lookup could not be
 * served, so the caller falls back to the query path. */
/* @rdb_path is the database the caller believes @idx describes; the
 * lookup refuses if it does not match, so an index paired with the
 * wrong database degrades to the query path instead of answering with
 * another system's records.  Pass NULL to skip the check. */
database_info_list_t *database_info_list_new_crc(
      database_info_crc_index_t *idx, const char *rdb_path,
      uint32_t crc, uint32_t archive_crc, unsigned fields);

/* As above with a caller-owned result container. Pass an unused list.
 * True includes an empty result on a miss. False requests query fallback.
 * Release the contents with database_info_list_free(). */
bool database_info_list_lookup_crc(database_info_list_t *list,
      database_info_crc_index_t *idx, const char *rdb_path,
      uint32_t crc, uint32_t archive_crc, unsigned fields);

/* The same treatment for the serial lookup disc content uses.  A
 * serial is variable-length, so the index keeps a hash and the
 * candidate records are read back and compared exactly: a collision
 * costs an extra read, never a wrong match. */
typedef struct database_info_serial_index database_info_serial_index_t;

size_t database_info_serial_index_bytes(
      const database_info_serial_index_t *idx);
void database_info_serial_index_free(database_info_serial_index_t *idx);
size_t database_info_serial_index_count(
      const database_info_serial_index_t *idx);

database_info_list_t *database_info_list_new_serial(
      database_info_serial_index_t *idx, const char *rdb_path,
      const char *serial, unsigned fields);

/* Caller-owned serial result, with the same lifetime and fallback rules
 * as database_info_list_lookup_crc(). */
bool database_info_list_lookup_serial(database_info_list_t *list,
      database_info_serial_index_t *idx, const char *rdb_path,
      const char *serial, unsigned fields);

/* Same lookup/fallback rules as above. Pass an unused list and row buffer;
 * capacity counts records. Results use the buffer when candidates fit,
 * otherwise own allocated rows. The buffer must outlive the result.
 * Release either form with database_info_list_free_buffered(), passing
 * the same buffer. */
bool database_info_list_lookup_crc_buffered(database_info_list_t *list,
      database_info_crc_index_t *idx, const char *rdb_path,
      uint32_t crc, uint32_t archive_crc, unsigned fields,
      database_info_t *buffer, size_t capacity);
bool database_info_list_lookup_serial_buffered(database_info_list_t *list,
      database_info_serial_index_t *idx, const char *rdb_path,
      const char *serial, unsigned fields,
      database_info_t *buffer, size_t capacity);
void database_info_list_free_buffered(database_info_list_t *list,
      database_info_t *buffer);

/* What database_info_index_job_new() builds. */
enum database_info_index_want
{
   DATABASE_INFO_INDEX_CRC        = (1 << 0),
   DATABASE_INFO_INDEX_SERIAL     = (1 << 1),
   /* Whether any record carries a serial, without the serial index. */
   DATABASE_INFO_INDEX_HAS_SERIAL = (1 << 2),
   /* With CRC: the sizes of the records named for an archive, for
    * database_info_crc_index_may_hold_archive(). */
   DATABASE_INFO_INDEX_ARCHIVE_SIZES = (1 << 3),
   /* With CRC: the crc index keyed on the set fingerprints
    * (set_fp1, set_fpm1) instead of crc, with no sizes. */
   DATABASE_INFO_INDEX_SETFP      = (1 << 4)
};

/* Builds the crc index of a database and its serial index in one
 * walk, spread over as many calls as it takes, so that no call walks
 * or sorts a whole database. */
typedef struct database_info_index_job database_info_index_job_t;

/* NULL when @rdb_path cannot be opened or @want names no index.
 * @max_bytes caps the crc index's entry table; its archive sizes, then
 * the serial index, get what that leaves.  An index that cannot be
 * built whole comes back NULL, because a partial index would miss
 * matches without saying so; sizes that do not fit are dropped, and
 * the archives they would have gated are read whole.  Zero means no
 * limit. */
database_info_index_job_t *database_info_index_job_new(
      const char *rdb_path, size_t max_bytes, unsigned want);

/* Walks up to @records records or merges up to @entries index
 * entries; both must be non-zero.  Unlike finish and free, it takes no
 * NULL job.  True once the job is done, built or failed. */
bool database_info_index_job_step(database_info_index_job_t *job,
      unsigned records, size_t entries);

/* Hands over what a done job built and frees the job.  Only what the
 * job was asked for comes back; the other pointers may be NULL.
 * @has_serial says whether any record carries a serial the serial
 * index keys on; it is complete whenever an index comes back. */
void database_info_index_job_finish(database_info_index_job_t *job,
      database_info_crc_index_t **crc,
      database_info_serial_index_t **serial, bool *has_serial);

/* Frees a job, done or not. */
void database_info_index_job_free(database_info_index_job_t *job);

database_info_list_t *database_info_list_new_filtered(const char *rdb_path,
      const char *query, unsigned fields);

/* database_info_list_new_filtered() a record at a time, for a task
 * that must not hold a frame for a large database. _begin() opens it,
 * or returns NULL as the one-shot read would fail. _step() reads
 * records, consulting @budget_cb between them (at least one a call):
 * 1 when all are read, 0 to be called again, -1 on failure. _end()
 * hands the list over (NULL where the one-shot read gave NULL) and
 * frees the read; _abort() frees it with what it read. */
typedef struct database_info_list_read database_info_list_read_t;

database_info_list_read_t *database_info_list_read_begin(
      const char *rdb_path, const char *query, unsigned fields);

int database_info_list_read_step(database_info_list_read_t *r,
      bool (*budget_cb)(void *userdata), void *userdata);

database_info_list_t *database_info_list_read_end(
      database_info_list_read_t *r);

void database_info_list_read_abort(database_info_list_read_t *r);

/* Compact unfiltered browse. Use the same read_step and read_abort.
 * names_free releases the entire returned list, including its wrapper. */
database_info_list_read_t *database_info_names_read_begin(const char *path);
database_info_names_t *database_info_names_read_end(database_info_list_read_t *r);
void database_info_names_free(database_info_names_t *names);

void database_info_list_free(database_info_list_t *list);

/* Puts a list's records into a new order, in place: the index at
 * @order + j * @stride (a size_t) is the record that belongs at j, and
 * becomes (size_t)-1 once j holds it. Each record moves once, cycle by
 * cycle, @budget_cb (NULL: none) asked every batch of moves whether to
 * go on; true once all are in place. @r starts zeroed. Stopped inside a
 * cycle, one record is out of the list in @r: before the list is used
 * or freed without finishing, _reorder_abort() puts it back, so each
 * record is in the list once, if not in order. */
typedef struct database_info_reorder
{
   database_info_t held;
   size_t start;
   size_t at;
   bool in_cycle;
} database_info_reorder_t;

bool database_info_list_reorder_step(database_info_list_t *list,
      database_info_reorder_t *r, size_t *order, size_t stride,
      bool (*budget_cb)(void *userdata), void *userdata);

void database_info_list_reorder_abort(database_info_list_t *list,
      database_info_reorder_t *r);

int database_info_build_query_enum(
      char *query, size_t len, enum database_query_type type, const char *path);

/* Uppercase hexadecimal. out needs 2 * len + 1 bytes, including NUL. */
void bin_to_hex(const uint8_t *data, size_t len, char *out);

/* NOTE: Allocates memory, it is the caller's responsibility to free the
 * memory after it is no longer required. */
char *bin_to_hex_alloc(const uint8_t *data, size_t len);

RETRO_END_DECLS

#endif /* CORE_INFO_H_ */
