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

#include <stdlib.h>
#include <string.h>

#include <stddef.h>
#include <boolean.h>
#include <compat/strl.h>
#include <encodings/crc32.h>
#include <file/file_path.h>
#include <formats/rjson.h>
#include <memmap.h>
#include <queues/task_queue.h>
#include <retro_dirent.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "tasks_internal.h"
#include "../file_path_special.h"
#include "../playlist.h"
#include "../gfx/gfx_thumbnail_match.h"
#include "../gfx/gfx_thumbnail_results.h"
#include "../ui/ui_companion_driver.h"
#ifdef HAVE_LIBRETRODB
#include "../libretro-db/libretrodb.h"
#endif
#if defined(RARCH_INTERNAL) && defined(HAVE_MENU)
#include "../menu/menu_driver.h"
#endif

/* Bytes read or written per work item */
#define PL_THUMB_MATCH_CHUNK     65536
#define PL_THUMB_MATCH_RELEASE   (4 * PL_THUMB_MATCH_CHUNK)
#define PL_THUMB_MATCH_MAX_CACHE (64 * 1024 * 1024)
#define PL_THUMB_MATCH_VERSION   "1"
#define PL_THUMB_MATCH_NONE      ((size_t)-1)
/* rdb records read per work item, about a chunk */
#define PL_THUMB_MATCH_RECORDS   256

enum pl_thumb_match_status
{
   PL_THUMB_MATCH_CACHE_OPEN = 0,
   PL_THUMB_MATCH_CACHE_READ,
   PL_THUMB_MATCH_CACHE_PARSE,
   PL_THUMB_MATCH_CACHE_SORT,
   PL_THUMB_MATCH_PLAYLIST,
   PL_THUMB_MATCH_KEYS,
   PL_THUMB_MATCH_WANT_SORT,
   PL_THUMB_MATCH_RDB,
   PL_THUMB_MATCH_HIT_SORT,
   PL_THUMB_MATCH_LIST,
   PL_THUMB_MATCH_FINALIZE,
   PL_THUMB_MATCH_RESOLVE,
   PL_THUMB_MATCH_SORT,
   PL_THUMB_MATCH_SERIALIZE,
   PL_THUMB_MATCH_CHECK_PREFIX,
   PL_THUMB_MATCH_SUM,
   PL_THUMB_MATCH_FLUSH,
   PL_THUMB_MATCH_WRITE,
   PL_THUMB_MATCH_DONE
};

enum pl_thumb_match_flags
{
   /* Resolve the playlist; without it, only load the cache */
   PL_THUMB_MATCH_FLAG_RESOLVE       = (1 << 0),
   /* A load whose callback pushes the resolve */
   PL_THUMB_MATCH_FLAG_THEN_RESOLVE  = (1 << 1),
   PL_THUMB_MATCH_FLAG_ALLOW_NON_PNG = (1 << 2),
   /* Not history or favourites */
   PL_THUMB_MATCH_FLAG_COLLECTION    = (1 << 3),
   PL_THUMB_MATCH_FLAG_CACHE_FOUND   = (1 << 4),
   /* The resolved table differs from the cache */
   PL_THUMB_MATCH_FLAG_CHANGED       = (1 << 5),
   /* The load handed its cache_crc over */
   PL_THUMB_MATCH_FLAG_SUMMED        = (1 << 6),
   /* Writes a pushed-out playlist's notes beside its table */
   PL_THUMB_MATCH_FLAG_SAVE          = (1 << 7),
   PL_THUMB_MATCH_FLAG_OTHER_REGIONS = (1 << 8),
   PL_THUMB_MATCH_FLAG_RESERVED      = (1 << 9)
};

#ifdef HAVE_LIBRETRODB
/* A scanned crc or serial, looked up in an rdb */
typedef struct pl_thumb_match_anchor
{
   const char *serial; /* not terminated; NULL for a crc */
   size_t serial_len;
   uint32_t crc;       /* 0 for a serial */
   unsigned rdb;
} pl_thumb_match_anchor_t;

/* An rdb record's name for an anchor of the playlist */
typedef struct pl_thumb_match_hit
{
   const pl_thumb_match_anchor_t *anchor; /* Borrowed from fixed playlist entries. */
   const char *name;
} pl_thumb_match_hit_t;

typedef struct pl_thumb_title_block
{
   struct pl_thumb_title_block *prev;
   size_t used;
   char data[4096];
} pl_thumb_title_block_t;
#endif

/* Pointers borrow from the task's own playlist. */
typedef struct pl_thumb_match_entry
{
   const playlist_lend_row_t *row; /* Retained through the last artwork pass. */
#ifdef HAVE_LIBRETRODB
   pl_thumb_match_anchor_t anchor; /* a serial borrows crc32 */
#endif
   unsigned system;
} pl_thumb_match_entry_t;

/* History and favourites: the db_name core info gives a core's entries
 * that have none, read on the main thread at push. */
typedef struct pl_thumb_match_core
{
   char *core_path;    /* "" for an entry without one */
   const char *db_name; /* After core_path in the same allocation, or NULL */
} pl_thumb_match_core_t;

typedef struct pl_thumb_match
{
   playlist_config_t playlist_config;
   /* Both paths follow the task state in its allocation. */
   const char *dir_thumbnails;
   const char *cache_path;
   RFILE *file;
   char *buf;
   const char *out;
   /* Cache parsing, playlist anchor collection and writing run in order. */
   union
   {
      const char *item[4];
      int dir_offset[GFX_THUMBNAIL_RESULT_TYPES + 1];
#ifdef HAVE_LIBRETRODB
      const pl_thumb_match_anchor_t *anchors[4];
#endif
   } pending;
   rjson_t *json;
   rjsonwriter_t *writer;
   playlist_parse_t *parse;
   /* The entries' strings: lent by the menu's playlist at the push,
    * or by the task's own parse when it had none */
   playlist_lend_t *lend;
   pl_thumb_match_entry_t *entries;
   char **systems;
   char *first_system;
   const char *collection_db; /* Borrowed from playlist_config.path once resolved */
   const char *explicit_db;   /* Borrowed from the held playlist rows */
   unsigned collection_system;
   unsigned explicit_system;
   unsigned core_system; /* Task-local index, never transferred with cores */
   const pl_thumb_match_core_t *resolved_core;
   const pl_thumb_match_core_t *folder_core; /* Cache the core, never its folder */
   pl_thumb_match_core_t *cores;
   struct RDIR *dir;
   gfx_thumbnail_match_index_t *index;
   gfx_thumbnail_match_query_t *query;
   gfx_thumbnail_results_t *results;
   gfx_thumbnail_results_t *notes;
#ifdef HAVE_LIBRETRODB
   const pl_thumb_match_anchor_t **want; /* the entries' anchors */
   pl_thumb_match_hit_t *hits;
   pl_thumb_title_block_t *titles;
   size_t title_offset; /* Next free byte after the terminated database path. */
   pl_thumb_title_block_t *rdb_titles;
   size_t rdb_used;
   char **rdbs;
   char *first_rdb;
   const char *last_db_name; /* Borrowed during the key pass */
   unsigned last_db_index;
   unsigned cur_rdb;
   uint8_t *system_art; /* PL_THUMB_ART_* during the key pass */
   uint8_t first_art;
   uint16_t stem_used;
   uint16_t inline_rdbs;
   void *scratch;
   libretrodb_scan_t *scan;
   gfx_thumbnail_match_sort_t sort;
   size_t want_count;
   size_t want_begin;
   size_t want_crc; /* First CRC after the current database's serials. */
   size_t want_end;
   size_t hit_count;
   size_t hit_cap;
   size_t rdb_count;
   size_t rdb_first;   /* the first hit of the current rdb */
#endif
   size_t buf_len;
   size_t buf_pos;
   size_t entry_count;
   size_t system_count;
   size_t core_count;
   size_t index_count;
   size_t pos;
   size_t item_rec;
   uint32_t cache_crc;
   /* Cumulative CRCs at 64 KiB, 128 KiB, ... through 64 MiB. */
   uint32_t prefix_crc[11];
   uint32_t out_crc;
   unsigned cur_system;
   unsigned cur_type;
   unsigned folder_offset;
   uint16_t name_used;
   uint16_t inline_systems;
   unsigned depth;
   int member;
   enum pl_thumb_match_status status;
   uint16_t path_used;
   uint16_t flags;
   uint8_t item_keys;
   uint8_t prefix_count;
   uint8_t prefix_index;
   bool version_ok;
   bool regions_ok;
   bool listed;        /* a record is serialized */
   /* Written before use. Task creation clears only the fields above. */
   char dir_database[DIR_MAX_LENGTH];
   char path[PATH_MAX_LENGTH];
   char name[NAME_MAX_LENGTH];
   char stem[NAME_MAX_LENGTH];
} pl_thumb_match_t;

/* Both the availability check and directory listing visit types from
 * zero in order. Only the type suffix changes within each pass. */
static void pl_thumb_match_folder_path(pl_thumb_match_t *m,
      const char *system_name, unsigned type)
{
   if (!type)
   {
      fill_pathname_join_special(m->path, m->dir_thumbnails, system_name,
            sizeof(m->path));
      /* Use the actual prefix length even if the join truncated it. */
      m->folder_offset = *m->path
            ? (unsigned)fill_pathname_slash(m->path, sizeof(m->path)) : 0;
   }
   strlcpy(m->path + m->folder_offset, gfx_thumbnail_result_type_dir(type),
         sizeof(m->path) - m->folder_offset);
}

#define PL_THUMB_KEY_PATH   "path"
#define PL_THUMB_KEY_LABEL  "label"
#define PL_THUMB_KEY_CRC    "crc32"
#define PL_THUMB_KEY_SYSTEM "system"

static const char *const pl_thumb_match_keys[4] =
{
   PL_THUMB_KEY_PATH,
   PL_THUMB_KEY_LABEL,
   PL_THUMB_KEY_CRC,
   PL_THUMB_KEY_SYSTEM
};

static bool pl_thumb_match_push(const playlist_config_t *config,
      const char *dir_thumbnails, const char *dir_database, uint16_t flags,
      const pl_thumb_match_t *load, pl_thumb_match_core_t *cores, size_t core_count,
      playlist_lend_t *lend, gfx_thumbnail_results_save_t *save);

static void pl_thumb_match_cores_free(pl_thumb_match_core_t *cores,
      size_t count)
{
   size_t i;
   for (i = 0; i < count; i++)
      free(cores[i].core_path);
   free(cores);
}

static bool pl_thumb_match_within(void *ud)
{
   return task_nbio_slice_within_budget(ud, 0, 0);
}

/* A write cut short leaves no temporary file. */
static void pl_thumb_match_close(pl_thumb_match_t *m)
{
   if (!m->file)
      return;
   /* A temporary output can stay open between serialized batches. */
   if (m->writer)
      filestream_commit_atomic(m->file, m->cache_path, false);
   else
      filestream_close(m->file);
   m->file = NULL;
}

#ifdef HAVE_LIBRETRODB
/* What only the keys and the rdb pass read */
static void pl_thumb_match_drop_rdbs(pl_thumb_match_t *m)
{
   size_t i;
   libretrodb_scan_end(m->scan);
   m->scan       = NULL;
   for (i = m->inline_rdbs; i < m->rdb_count; i++)
      free(m->rdbs[i]);
   m->inline_rdbs = 0;
   m->stem_used   = 0;
   if (m->rdbs != &m->first_rdb)
      free(m->rdbs);
   m->first_rdb  = NULL;
   m->rdbs       = NULL;
   m->last_db_name = NULL;
   m->rdb_count  = 0;
   if (m->want != m->pending.anchors)
      free((void*)m->want);
   m->want       = NULL;
   m->want_count = 0;
   m->want_begin = m->want_crc = m->want_end = 0;
   if (m->system_art != &m->first_art)
      free(m->system_art);
   m->system_art = NULL;
}

/* Roll back a partial scan or release all titles, even mid-merge. */
static void pl_thumb_match_drop_titles(pl_thumb_match_t *m,
      pl_thumb_title_block_t *keep, size_t used)
{
   while (m->titles != keep)
   {
      pl_thumb_title_block_t *block = m->titles;
      m->titles = block->prev;
      free(block);
   }
   if (keep)
      keep->used = used;
   else
      m->title_offset = used;
}
#endif

/* The table holds its own copies of what it took from the playlist. */
static void pl_thumb_match_drop_playlist(pl_thumb_match_t *m)
{
#ifdef HAVE_LIBRETRODB
   pl_thumb_match_drop_rdbs(m);
   pl_thumb_match_drop_titles(m, NULL, 0);
   m->hit_count = 0;
   m->rdb_titles = NULL;
   free(m->hits);
   m->hits      = NULL;
   m->hit_cap   = 0;
   free(m->scratch);
   m->scratch   = NULL;
#endif
   if (m->parse)
      playlist_parse_abort(m->parse);
   m->parse = NULL;
   gfx_thumbnail_match_query_free(m->query);
   m->query = NULL;
   playlist_lend_free(m->lend);
   m->lend  = NULL;
   free(m->entries);
   m->entries     = NULL;
   m->entry_count = 0;
}

static void pl_thumb_match_drop_folder(pl_thumb_match_t *m)
{
   if (m->dir)
   {
      retro_closedir(m->dir);
      m->dir = NULL;
   }
   if (m->index)
   {
      gfx_thumbnail_match_index_free(m->index);
      m->index = NULL;
   }
}

/* On the handler's thread, so cleanup has little left to free. */
static void pl_thumb_match_fail(pl_thumb_match_t *m)
{
   pl_thumb_match_close(m);
   pl_thumb_match_drop_folder(m);
   pl_thumb_match_drop_playlist(m);
   gfx_thumbnail_results_free(m->results);
   gfx_thumbnail_results_free(m->notes);
   m->results = NULL;
   m->notes   = NULL;
   m->status  = PL_THUMB_MATCH_DONE;
}

static void pl_thumb_match_drop_cache(pl_thumb_match_t *m)
{
   if (m->flags & PL_THUMB_MATCH_FLAG_RESERVED)
   {
      memrelease(m->buf, m->buf_len);
      m->flags &= ~PL_THUMB_MATCH_FLAG_RESERVED;
   }
   else
      free(m->buf);
   m->buf = NULL;
}

/* Large loads can give back the pages behind the parser while the
 * table grows. A resolve only needs one chunk for its checksum. */
static char *pl_thumb_match_cache_buffer(pl_thumb_match_t *m, size_t size)
{
   if (m->flags & PL_THUMB_MATCH_FLAG_RESOLVE)
      size = size > PL_THUMB_MATCH_CHUNK ? PL_THUMB_MATCH_CHUNK : size;
   else if (size >= 4 * PL_THUMB_MATCH_RELEASE)
   {
      size_t page = mempagesize();
      if (page && !(PL_THUMB_MATCH_RELEASE % page))
      {
         char *buf = (char*)memreserve(size);
         if (buf)
         {
            if (memcommit(buf, size))
            {
               m->flags |= PL_THUMB_MATCH_FLAG_RESERVED;
               return buf;
            }
            memrelease(buf, size);
         }
      }
   }
   return (char*)malloc(size);
}

/* A load ends here; a resolve goes on to the playlist. */
static void pl_thumb_match_cache_done(pl_thumb_match_t *m)
{
   if (m->file)
   {
      filestream_close(m->file);
      m->file = NULL;
   }
   pl_thumb_match_drop_cache(m);
   m->status = (m->flags & PL_THUMB_MATCH_FLAG_RESOLVE)
      ? PL_THUMB_MATCH_PLAYLIST : PL_THUMB_MATCH_DONE;
}

static void pl_thumb_match_cache_open(pl_thumb_match_t *m)
{
   int64_t size;
   if (!(m->file = filestream_open(m->cache_path,
         RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE)))
   {
      pl_thumb_match_cache_done(m);
      return;
   }
   m->flags |= PL_THUMB_MATCH_FLAG_CACHE_FOUND;
   size      = filestream_get_size(m->file);
   if (     size <= 0
         || size > PL_THUMB_MATCH_MAX_CACHE
         || !(m->buf = pl_thumb_match_cache_buffer(m, (size_t)size)))
   {
      pl_thumb_match_cache_done(m);
      return;
   }
   m->buf_len = (size_t)size;
   m->buf_pos = 0;
   m->status  = PL_THUMB_MATCH_CACHE_READ;
}

static void pl_thumb_match_cache_read(pl_thumb_match_t *m)
{
   int64_t got;
   size_t want = m->buf_len - m->buf_pos;
   char *dst   = (m->flags & PL_THUMB_MATCH_FLAG_RESOLVE)
      ? m->buf : m->buf + m->buf_pos;

   if (want > PL_THUMB_MATCH_CHUNK)
      want = PL_THUMB_MATCH_CHUNK;
   got = filestream_read(m->file, dst, (int64_t)want);
   if (got > 0)
   {
      m->cache_crc = encoding_crc32(m->cache_crc, (const uint8_t*)dst,
            (size_t)got);
      m->buf_pos  += (size_t)got;
      /* A short read can skip a boundary. The full CRC still applies. */
      if (m->prefix_count < sizeof(m->prefix_crc) / sizeof(m->prefix_crc[0])
            && m->buf_pos == ((size_t)PL_THUMB_MATCH_CHUNK << m->prefix_count))
         m->prefix_crc[m->prefix_count++] = m->cache_crc;
      if (m->buf_pos < m->buf_len)
         return;
   }
   filestream_close(m->file);
   m->file = NULL;
   /* A resolve wants only the CRC. A load can now lend the entire
    * writable cache to the parser, including across task slices. */
   if (     m->buf_pos < m->buf_len
         || (m->flags & PL_THUMB_MATCH_FLAG_RESOLVE)
         || !(m->json = rjson_open_lent(m->buf, m->buf_len)))
   {
      pl_thumb_match_cache_done(m);
      return;
   }
   m->buf_pos = 0; /* First page still committed during parsing. */
   m->depth  = 0;
   m->member = -1;
   m->status = PL_THUMB_MATCH_CACHE_PARSE;
}

/* The region rule, as the cache spells it */
static const char *pl_thumb_match_regions(const pl_thumb_match_t *m)
{
   return (m->flags & PL_THUMB_MATCH_FLAG_OTHER_REGIONS) ? "any" : "strict";
}

/* One token: 1 at the end, -1 when the file is not ours. */
static int pl_thumb_match_cache_token(pl_thumb_match_t *m)
{
   size_t _len;
   const char *str;

   switch (rjson_next(m->json))
   {
      case RJSON_OBJECT:
      case RJSON_ARRAY:
         if (++m->depth == 3)
         {
            m->item_keys = 0;
            m->item_rec  = PL_THUMB_MATCH_NONE;
         }
         return 0;
      case RJSON_OBJECT_END:
      case RJSON_ARRAY_END:
         m->depth--;
         return 0;
      case RJSON_STRING:
      case RJSON_NUMBER:
         break;
      case RJSON_DONE:
         return (m->version_ok && m->regions_ok) ? 1 : -1;
      case RJSON_ERROR:
         return -1;
      default:
         return 0;
   }

   str = rjson_get_string(m->json, &_len);
   if (     rjson_get_context_type(m->json) == RJSON_OBJECT
         && (rjson_get_context_count(m->json) & 1))
   {
      unsigned i;
      m->member = -1;
      if (m->depth == 1 && string_is_equal(str, "version"))
         m->member = 0;
      else if (m->depth == 1 && string_is_equal(str, "regions"))
         m->member = 5 + GFX_THUMBNAIL_RESULT_TYPES;
      else if (m->depth == 3)
      {
         /* The parser advances in place. Earlier values have already
          * been copied to the table. Never retire the current key. */
         if ((m->flags & PL_THUMB_MATCH_FLAG_RESERVED) && !m->item_keys)
         {
            const char *key = rjson_get_lent_string(m->json, NULL);
            if (key && (size_t)(key - m->buf) >= m->buf_pos + PL_THUMB_MATCH_RELEASE)
            {
               memdecommit(m->buf + m->buf_pos, PL_THUMB_MATCH_RELEASE, false);
               m->buf_pos += PL_THUMB_MATCH_RELEASE;
            }
         }
         for (i = 0; i < 4; i++)
            if (string_is_equal(str, pl_thumb_match_keys[i]))
            {
               m->member = 1 + (int)i;
               return 0;
            }
         if ((i = gfx_thumbnail_result_type_of(str))
               < GFX_THUMBNAIL_RESULT_TYPES)
            m->member = 5 + (int)i;
      }
      return 0;
   }

   if (m->member == 0)
   {
      m->version_ok = string_is_equal(str, PL_THUMB_MATCH_VERSION);
      return m->version_ok ? 0 : -1;
   }
   if (m->member == 5 + GFX_THUMBNAIL_RESULT_TYPES)
   {
      m->regions_ok = string_is_equal(str, pl_thumb_match_regions(m));
      return m->regions_ok ? 0 : -1;
   }
   if (m->member >= 1 && m->member <= 4)
   {
      unsigned k = (unsigned)m->member - 1;
      /* Into the table as read: the record takes them as they are */
      if (!(m->pending.item[k] = gfx_thumbnail_results_keep_len(m->results, k, str, _len)))
         return 0;
      m->item_keys |= (uint8_t)(1 << k);
      if (m->item_keys == 0xF && m->item_rec == PL_THUMB_MATCH_NONE)
         m->item_rec = gfx_thumbnail_results_add_kept(m->results, m->pending.item);
   }
   else if (m->member >= 5 && m->item_rec != PL_THUMB_MATCH_NONE)
      gfx_thumbnail_results_set_len(m->results, m->item_rec,
            (unsigned)m->member - 5, str, _len);
   return 0;
}

static void pl_thumb_match_cache_parse(pl_thumb_match_t *m)
{
   int r = pl_thumb_match_cache_token(m);
   if (!r)
      return;
   rjson_free(m->json);
   m->json = NULL;
   /* The results table owns the strings. Drop the cache before sort
    * scratch is allocated. */
   pl_thumb_match_drop_cache(m);
   if (r < 0)
   {
      gfx_thumbnail_results_free(m->results);
      m->results = gfx_thumbnail_results_new();
   }
   m->status = PL_THUMB_MATCH_CACHE_SORT;
}

static void pl_thumb_match_cache_sort(pl_thumb_match_t *m)
{
   if (!gfx_thumbnail_results_sort_step(m->results))
      pl_thumb_match_cache_done(m);
}

static void pl_thumb_match_playlist(pl_thumb_match_t *m, nbio_budget_t *b)
{
   /* Lent at the push: no read and no parse */
   if (!m->lend)
   {
      int r;
      playlist_t *playlist;
      if (     !m->parse
            && !(m->parse = playlist_parse_begin(&m->playlist_config)))
      {
         pl_thumb_match_fail(m);
         return;
      }
      if (!(r = playlist_parse_step(m->parse, pl_thumb_match_within, b)))
         return;
      playlist = playlist_parse_end(m->parse);
      m->parse = NULL;
      /* The lend holds the parsed strings on; the rest goes now */
      if (r > 0 && playlist)
         m->lend = playlist_lend(playlist);
      playlist_free(playlist);
   }
   if (     !m->lend
         || !(m->entries = (pl_thumb_match_entry_t*)calloc(
               m->lend->count ? m->lend->count : 1, sizeof(*m->entries))))
   {
      pl_thumb_match_fail(m);
      return;
   }
   m->pos    = 0;
   m->status = PL_THUMB_MATCH_KEYS;
}

/* Each list starts with a slot in the task. Growth may be retried
 * before the caller has committed its next string. */
static char **pl_thumb_match_grow_names(char **items, char **first,
      size_t count)
{
   char **grown;
   bool promote = items == first;
   if (!count)
      return first;
   /* After the inline slot, double at powers of two. Both name
    * counts are bounded by the larger playlist entry allocation. */
   if (count & (count - 1))
      return items;
   grown = (char**)realloc(promote ? NULL : items,
         2 * count * sizeof(*grown));
   if (grown && promote)
      grown[0] = *first;
   return grown;
}

#ifdef HAVE_LIBRETRODB
static int pl_thumb_match_serial_cmp(const pl_thumb_match_anchor_t *a,
      const void *serial, size_t len)
{
   size_t n = a->serial_len < len ? a->serial_len : len;
   int r = n ? memcmp(a->serial, serial, n) : 0;
   return r ? r : (a->serial_len > len) - (a->serial_len < len);
}

/* (rdb, crc, serial) order */
static int pl_thumb_match_anchor_cmp(const pl_thumb_match_anchor_t *a,
      const pl_thumb_match_anchor_t *b)
{
   if (a->rdb != b->rdb)
      return (a->rdb < b->rdb) ? -1 : 1;
   if (a->crc != b->crc)
      return (a->crc < b->crc) ? -1 : 1;
   return pl_thumb_match_serial_cmp(a, b->serial, b->serial_len);
}

/* At most four borrowed pointers. Shift only strictly larger keys so
 * equal anchors retain playlist order without a merge buffer. */
static void pl_thumb_match_sort_inline(pl_thumb_match_t *m)
{
   size_t i;
   for (i = 1; i < m->want_count; i++)
   {
      const pl_thumb_match_anchor_t *anchor = m->want[i];
      size_t j = i;
      while (j && pl_thumb_match_anchor_cmp(m->want[j - 1], anchor) > 0)
      {
         m->want[j] = m->want[j - 1];
         j--;
      }
      if (j != i)
         m->want[j] = anchor;
   }
   m->cur_rdb = 0;
   m->status  = PL_THUMB_MATCH_RDB;
}

static int pl_thumb_match_want_cmp(const void *a, const void *b)
{
   return pl_thumb_match_anchor_cmp(
         *(const pl_thumb_match_anchor_t * const *)a,
         *(const pl_thumb_match_anchor_t * const *)b);
}

/* Anchor order, then name order */
static int pl_thumb_match_hit_cmp(const void *a, const void *b)
{
   const pl_thumb_match_hit_t *x = (const pl_thumb_match_hit_t*)a;
   const pl_thumb_match_hit_t *y = (const pl_thumb_match_hit_t*)b;
   int r = pl_thumb_match_anchor_cmp(x->anchor, y->anchor);
   return r ? r : strcmp(x->name, y->name);
}

/* Sorts @base in steps under @status. Out of memory fails the resolve,
 * as the engine's does. */
static void pl_thumb_match_sort_begin(pl_thumb_match_t *m, void *base,
      size_t count, size_t capacity, size_t size,
      int (*cmp)(const void *a, const void *b),
      enum pl_thumb_match_status status)
{
   /* Neither array grows during its sort. Only separately allocated
    * storage belongs in m->scratch. */
   void *tail = count <= capacity / 2 ? (char*)base + count * size : NULL;
   /* Both sorts run after the key pass has compacted qualifying entries.
    * The unused records follow all live anchors and stay unused until
    * the playlist is dropped. Neither sort outlives that allocation. */
   if (!tail && count && m->entries && m->lend
         && m->entry_count < m->lend->count
         && count * size <= (m->lend->count - m->entry_count)
               * sizeof(*m->entries))
      tail = m->entries + m->entry_count;
   gfx_thumbnail_match_sort_begin(&m->sort, base, tail, count, size,
         cmp);
   m->status = status;
}

/* One step; true once sorted, with the scratch freed */
static bool pl_thumb_match_sort_done(pl_thumb_match_t *m)
{
   /* Ordered CRC lists can complete the scan without a merge buffer. */
   if (m->sort.width == 1 && m->sort.count > 1 && !m->sort.dst)
   {
      if (!(m->scratch = malloc(m->sort.count * m->sort.size)))
      {
         pl_thumb_match_fail(m);
         return false;
      }
      m->sort.dst = (char*)m->scratch;
   }
   if (gfx_thumbnail_match_sort_step(&m->sort))
      return false;
   free(m->scratch);
   m->scratch = NULL;
   return true;
}

enum { PL_THUMB_ART_UNKNOWN, PL_THUMB_ART_MISSING, PL_THUMB_ART_PRESENT };

static bool pl_thumb_match_has_art(pl_thumb_match_t *m, const char *name)
{
   unsigned t;
   for (t = 0; t < GFX_THUMBNAIL_RESULT_TYPES; t++)
   {
      pl_thumb_match_folder_path(m, name, t);
      if (path_is_directory(m->path))
         return true;
   }
   return false;
}

/* Validate and decode the eight digits together. Zero also denotes
 * the placeholder written by a manual scan. */
static uint32_t pl_thumb_match_crc(const char *s, size_t len)
{
   uint32_t crc = 0;
   size_t i;
   if (len != 8)
      return 0;
   for (i = 0; i < 8; i++)
   {
      unsigned c = (unsigned char)s[i];
      unsigned digit = c - '0';
      if (digit > 9)
      {
         digit = (c | 0x20u) - 'a';
         if (digit > 5)
            return 0;
         digit += 10;
      }
      crc = (crc << 4) | digit;
   }
   return crc;
}

/* The entry's crc or serial, kept for the rdb named after its database.
 * false on OOM. */
static bool pl_thumb_match_anchor(pl_thumb_match_t *m,
      pl_thumb_match_entry_t *e, const char *db_name)
{
   unsigned i;
   const char *bar;
   const char *crc32 = e->row->crc32;
   char *ext;
   size_t path_len;

   if (!crc32 || !db_name || !*m->dir_database
         || m->system_art[e->system] == PL_THUMB_ART_MISSING)
      return true;
   bar = strchr(crc32, '|');
   /* The cached name already passed the single-database check. */
   if (!bar || (db_name != m->last_db_name && strchr(db_name, '|')))
      return true;
   if (string_is_equal(bar + 1, "crc"))
      e->anchor.crc = pl_thumb_match_crc(crc32, (size_t)(bar - crc32));
   else if (string_is_equal(bar + 1, "serial") && bar > crc32)
   {
      e->anchor.serial     = crc32;
      e->anchor.serial_len = (size_t)(bar - crc32);
   }
   /* A manual scan writes 00000000 */
   if (!e->anchor.crc && !e->anchor.serial)
      return true;
   /* Only probe folders on the first usable anchor for this system. */
   if (m->system_art[e->system] == PL_THUMB_ART_UNKNOWN)
   {
      if (!pl_thumb_match_has_art(m, m->systems[e->system]))
      {
         m->system_art[e->system] = PL_THUMB_ART_MISSING;
         memset(&e->anchor, 0, sizeof(e->anchor));
         return true;
      }
      m->system_art[e->system] = PL_THUMB_ART_PRESENT;
   }
   /* Compare the raw database name, since multiple databases can
    * share a normalized thumbnail system (e.g. MAME). */
   if (m->last_db_name && string_is_equal(db_name, m->last_db_name))
   {
      i = m->last_db_index;
      goto rdb_ready;
   }
   path_len = fill_pathname_join_special(m->path, m->dir_database, db_name,
         sizeof(m->path));
   /* Replace in place and keep the stored length for the copy.
    * Both the join and strlcpy can report more than fits. */
   ext = path_get_extension_mutable(m->path);
   if (ext)
      path_len = ext - m->path;
   if (path_len < sizeof(m->path))
      path_len += strlcpy(m->path + path_len, ".rdb",
            sizeof(m->path) - path_len);
   if (path_len >= sizeof(m->path))
      path_len = sizeof(m->path) - 1;
   for (i = 0; i < m->rdb_count; i++)
      if (string_is_equal(m->rdbs[i], m->path))
         break;
   if (i == m->rdb_count)
   {
      char *copy;
      char **rdbs = pl_thumb_match_grow_names(m->rdbs, &m->first_rdb,
            m->rdb_count);
      if (!rdbs)
         return false;
      m->rdbs = rdbs;
      /* Resolution only starts using stem after the database pass. */
      if (m->rdb_count == m->inline_rdbs
            && path_len < sizeof(m->stem) - m->stem_used)
      {
         copy = m->stem + m->stem_used;
         m->stem_used += (uint16_t)(path_len + 1);
         m->inline_rdbs++;
      }
      else if (!(copy = (char*)malloc(path_len + 1)))
         return false;
      memcpy(copy, m->path, path_len + 1);
      m->rdbs[m->rdb_count++] = copy;
   }
   m->last_db_name  = db_name;
   m->last_db_index = i;
rdb_ready:
   e->anchor.rdb = i;
   /* Only the lookup list needs unique keys. Keep each row's own
    * anchor for title resolution and bound the scan to four slots. */
   if (m->want == m->pending.anchors)
   {
      size_t j;
      for (j = 0; j < m->want_count; j++)
         if (!pl_thumb_match_anchor_cmp(m->want[j], &e->anchor))
            return true;
   }
   if (!m->want)
      m->want = m->pending.anchors;
   else if (m->want_count == ARRAY_SIZE(m->pending.anchors))
   {
      const pl_thumb_match_anchor_t **want =
            (const pl_thumb_match_anchor_t**)malloc(
                  m->lend->count * sizeof(*m->want));
      if (!want)
         return false;
      memcpy((void*)want, (const void*)m->pending.anchors,
            sizeof(m->pending.anchors));
      m->want = want;
   }
   m->want[m->want_count++] = &e->anchor;
   return true;
}

static void pl_thumb_match_want_sort(pl_thumb_match_t *m)
{
   if (!pl_thumb_match_sort_done(m))
      return;
   m->cur_rdb = 0;
   m->status  = PL_THUMB_MATCH_RDB;
}

/* Both the sorted keys and the scan advance in database order.
 * Select the next range even if opening its database later fails. */
static void pl_thumb_match_select_rdb(pl_thumb_match_t *m)
{
   size_t lo = m->cur_rdb ? m->want_end : 0;
   size_t hi = m->want_count;
   m->want_begin = lo;
   if (m->cur_rdb + 1 < m->rdb_count)
      while (lo < hi)
      {
         size_t mid = lo + (hi - lo) / 2;
         if (m->want[mid]->rdb <= m->cur_rdb)
            lo = mid + 1;
         else
            hi = mid;
      }
   m->want_end = hi;

   /* Serials have CRC zero. Only mixed databases need a second search. */
   lo = m->want_begin;
   if (lo < hi && !m->want[lo]->crc)
   {
      if (!m->want[hi - 1]->crc)
         lo = hi;
      else
         while (lo < hi)
         {
            size_t mid = lo + (hi - lo) / 2;
            if (m->want[mid]->crc)
               hi = mid;
            else
               lo = mid + 1;
         }
   }
   m->want_crc = lo;
}

static const pl_thumb_match_anchor_t *pl_thumb_match_find_crc(
      const pl_thumb_match_t *m, uint32_t crc)
{
   size_t lo = m->want_crc;
   size_t hi = m->want_end;
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      uint32_t value = m->want[mid]->crc;
      if (value == crc)
         return m->want[mid];
      if (value < crc)
         lo = mid + 1;
      else
         hi = mid;
   }
   return NULL;
}

static const pl_thumb_match_anchor_t *pl_thumb_match_find_serial(
      const pl_thumb_match_t *m, const uint8_t *serial, size_t len)
{
   size_t lo = m->want_begin;
   size_t hi = m->want_crc;
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      int r      = pl_thumb_match_serial_cmp(m->want[mid], serial, len);
      if (!r)
         return m->want[mid];
      if (r < 0)
         lo = mid + 1;
      else
         hi = mid;
   }
   return NULL;
}

/* Both keys of one scan record share a single stable title. */
static bool pl_thumb_match_add_hit(pl_thumb_match_t *m, const char *name,
      size_t len, const char **title, const pl_thumb_match_anchor_t *anchor)
{
   pl_thumb_match_hit_t *h;

   if (!anchor)
      return true;
   if (m->hit_count == m->hit_cap)
   {
      size_t cap                 = m->hit_cap ? m->hit_cap * 2 : 64;
      pl_thumb_match_hit_t *hits = (pl_thumb_match_hit_t*)realloc(m->hits,
            cap * sizeof(*hits));
      if (!hits)
         return false;
      m->hits    = hits;
      m->hit_cap = cap;
   }
   if (!*title)
   {
      pl_thumb_title_block_t *block = m->titles;
      char *dst;
      if (len >= sizeof(block->data))
         return false;
      /* Database paths are fixed before scanning. Keep the directory
       * intact for rematches and lend only the bytes past its NUL. */
      if (!block && len < sizeof(m->dir_database) - m->title_offset)
      {
         dst = m->dir_database + m->title_offset;
         m->title_offset += len + 1;
      }
      else
      {
         if (!block || len >= sizeof(block->data) - block->used)
         {
            if (!(block = (pl_thumb_title_block_t*)malloc(sizeof(*block))))
               return false;
            block->prev = m->titles;
            block->used = 0;
            m->titles = block;
         }
         dst = block->data + block->used;
         block->used += len + 1;
      }
      memcpy(dst, name, len + 1);
      *title = dst;
   }
   h = &m->hits[m->hit_count];
   h->name = *title;
   h->anchor = anchor;
   m->hit_count++;
   return true;
}

typedef struct
{
   pl_thumb_match_t *m;
   bool oom;
} pl_thumb_match_rdb_ctx_t;

/* An rdb record's names for the playlist's anchors; stops on OOM */
static int pl_thumb_match_rdb_record(void *ctx, const uint8_t *key,
      size_t key_len, const uint8_t *key2, size_t key2_len,
      const char *name, size_t name_len, uint64_t offset,
      const uint64_t *aux)
{
   uint32_t crc = 0;
   pl_thumb_match_rdb_ctx_t *c = (pl_thumb_match_rdb_ctx_t*)ctx;
   pl_thumb_match_t *m = c->m;
   /* Absent or too long to read: "" leaves the anchor's names unknown. */
   const char *title = name && name_len ? NULL : "";

   if (key_len == 4)
      crc = ((uint32_t)key[0] << 24) | ((uint32_t)key[1] << 16)
          | ((uint32_t)key[2] << 8)  |  (uint32_t)key[3];
   if (     (crc && !pl_thumb_match_add_hit(m, name, name_len, &title,
                  pl_thumb_match_find_crc(m, crc)))
         || (key2_len && !pl_thumb_match_add_hit(m, name, name_len, &title,
                  pl_thumb_match_find_serial(m, key2, key2_len))))
      c->oom = true;
   return c->oom;
}

/* A run of rdb records per call; a missing rdb names nothing, nor does
 * one that fails to read or cannot be shown complete (short of its
 * count, or legacy with none), which may have lost a CRC's other
 * names. */
static void pl_thumb_match_rdb(pl_thumb_match_t *m)
{
   int r;
   pl_thumb_match_rdb_ctx_t c;
   if (m->cur_rdb >= m->rdb_count)
   {
      m->status = PL_THUMB_MATCH_LIST;
      if (m->hit_count)
      {
         pl_thumb_match_sort_begin(m, m->hits, m->hit_count,
               m->hit_cap, sizeof(*m->hits), pl_thumb_match_hit_cmp,
               PL_THUMB_MATCH_HIT_SORT);
         /* Hits point into the entries, not the lookup array. When the
          * unused tails are too small, give its allocation to the sort. */
         if (!m->sort.dst && m->want && m->want != m->pending.anchors
               && m->lend && m->hit_count * sizeof(*m->hits)
                  <= m->lend->count * sizeof(*m->want))
         {
            m->scratch  = (void*)m->want;
            m->sort.dst = (char*)m->scratch;
            m->want     = NULL;
         }
      }
      pl_thumb_match_drop_rdbs(m);
      return;
   }
   if (!m->scan)
   {
      libretrodb_t *db;
      pl_thumb_match_select_rdb(m);
      if (m->want_begin == m->want_end)
      {
         m->cur_rdb++;
         return;
      }
      db = libretrodb_new();
      /* The scan reads through a stream of its own */
      if (db && libretrodb_open(m->rdbs[m->cur_rdb], db, false) == 0)
      {
         m->scan = libretrodb_scan_begin(db,
               m->want_crc < m->want_end ? "crc" : NULL,
               m->want_begin < m->want_crc ? "serial" : NULL, NULL, "name");
         libretrodb_close(db);
      }
      libretrodb_free(db);
      m->rdb_first = m->hit_count;
      m->rdb_titles = m->titles;
      m->rdb_used = m->titles ? m->titles->used : m->title_offset;
      if (!m->scan)
         m->cur_rdb++;
      return;
   }
   c.m   = m;
   c.oom = false;
   r     = libretrodb_scan_step(m->scan, PL_THUMB_MATCH_RECORDS,
         pl_thumb_match_rdb_record, &c);
   if (c.oom)
   {
      pl_thumb_match_fail(m);
      return;
   }
   if (r > 0)
      return;
   if (r < 0 || !libretrodb_scan_complete(m->scan))
   {
      m->hit_count = m->rdb_first;
      pl_thumb_match_drop_titles(m, m->rdb_titles, m->rdb_used);
   }
   libretrodb_scan_end(m->scan);
   m->scan = NULL;
   m->cur_rdb++;
}

static void pl_thumb_match_hit_sort(pl_thumb_match_t *m)
{
   if (pl_thumb_match_sort_done(m))
      m->status = PL_THUMB_MATCH_LIST;
}

/* The one name the rdb gives the entry's anchor, or the one equal to
 * its label */
static const char *pl_thumb_match_t1(const pl_thumb_match_t *m,
      const pl_thumb_match_entry_t *e)
{
   size_t lo = 0;
   size_t hi = m->hit_count;
   size_t first;
   if (!e->anchor.crc && !e->anchor.serial)
      return NULL;
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      if (pl_thumb_match_anchor_cmp(m->hits[mid].anchor, &e->anchor) < 0)
         lo = mid + 1;
      else
         hi = mid;
   }
   /* An unknown name, "", sorts first */
   if (lo == m->hit_count || !*m->hits[lo].name
         || pl_thumb_match_anchor_cmp(m->hits[lo].anchor, &e->anchor))
      return NULL;
   first = lo++;
   if (lo == m->hit_count
         || pl_thumb_match_anchor_cmp(m->hits[lo].anchor, &e->anchor))
      return m->hits[first].name;
   /* Only duplicate keys need an upper bound. */
   lo++;
   hi = m->hit_count;
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      if (pl_thumb_match_anchor_cmp(m->hits[mid].anchor, &e->anchor))
         hi = mid;
      else
         lo = mid + 1;
   }
   /* In name order: one name when the first and last agree */
   if (string_is_equal(m->hits[first].name, m->hits[hi - 1].name))
      return m->hits[first].name;
   if (string_is_empty(e->row->label))
      return NULL;
   lo = first;
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      int r = strcmp(m->hits[mid].name, e->row->label);
      if (!r)
         return m->hits[mid].name;
      if (r < 0)
         lo = mid + 1;
      else
         hi = mid;
   }
   return NULL;
}
#endif

static void pl_thumb_match_key(pl_thumb_match_t *m)
{
   unsigned i;
   pl_thumb_match_entry_t *e;
   const char *db_name;
   const playlist_lend_row_t *entry;
   const pl_thumb_match_core_t *core = NULL;
   bool explicit_system;
   char *name;
   size_t len;

   if (m->pos >= m->lend->count)
   {
      m->cur_system = 0;
      m->cur_type   = 0;
      m->status     = PL_THUMB_MATCH_LIST;
#ifdef HAVE_LIBRETRODB
      if (m->want == m->pending.anchors && m->want_count)
         pl_thumb_match_sort_inline(m);
      else if (m->want_count)
         /* The pointer array is mutable. Its borrowed anchors are const. */
         pl_thumb_match_sort_begin(m, (void*)m->want, m->want_count,
               m->lend->count,
               sizeof(*m->want), pl_thumb_match_want_cmp,
               PL_THUMB_MATCH_WANT_SORT);
      else
         pl_thumb_match_drop_rdbs(m);
#endif
      return;
   }
   entry = &m->lend->rows[m->pos++];
   if (string_is_empty(entry->path))
      return;
   db_name = entry->db_name;
   explicit_system = !string_is_empty(db_name);
   if (explicit_system)
   {
      if (m->explicit_db && string_is_equal(db_name, m->explicit_db))
      {
         db_name = m->explicit_db;
         i = m->explicit_system;
         goto system_ready;
      }
   }
   else if (m->flags & PL_THUMB_MATCH_FLAG_COLLECTION)
   {
      if (m->collection_db)
      {
         db_name = m->collection_db;
         i       = m->collection_system;
         goto system_ready;
      }
      db_name = path_basename_nocompression(m->playlist_config.path);
   }
   else
   {
      const char *path = entry->core_path ? entry->core_path : "";
      size_t j;
      if (m->resolved_core && string_is_equal(m->resolved_core->core_path, path))
      {
         db_name = m->resolved_core->db_name;
         i       = m->core_system;
         goto system_ready;
      }
      if (m->folder_core && string_is_equal(m->folder_core->core_path, path))
      {
         db_name = m->folder_core->db_name;
         name = m->system_count ? m->path : m->name;
         goto resolve_folder;
      }
      for (j = 0; j < m->core_count; j++)
         if (string_is_equal(m->cores[j].core_path, path))
            break;
      if (j == m->core_count)
         return;
      core = &m->cores[j];
      db_name = core->db_name;
   }
   /* Only history/favourites without an explicit database can fall
    * back to the content folder. That result depends on the row. */
   name = m->system_count ? m->path : m->name;
   len = gfx_thumbnail_system_name(name, sizeof(m->name), db_name);
   if (!len)
   {
      if (!core)
         return;
      m->folder_core = core;
resolve_folder:
      len = fill_pathname_parent_dir_name(name, entry->path, sizeof(m->name));
      if (!len)
         return;
      core = NULL;
   }
   for (i = 0; i < m->system_count; i++)
      if (string_is_equal(m->systems[i], name))
         break;
   if (i == m->system_count)
   {
      char *copy;
      char **systems = pl_thumb_match_grow_names(m->systems, &m->first_system,
            m->system_count);
      if (!systems)
         return;
      m->systems = systems;
#ifdef HAVE_LIBRETRODB
      if (*m->dir_database)
      {
         if (!m->system_count)
            m->system_art = &m->first_art;
         else if (!(m->system_count & (m->system_count - 1)))
         {
            bool first = m->system_art == &m->first_art;
            uint8_t *art = (uint8_t*)realloc(first ? NULL : m->system_art,
                  2 * m->system_count * sizeof(*art));
            if (!art)
               return;
            if (first)
               art[0] = m->first_art;
            m->system_art = art;
         }
         m->system_art[m->system_count] = PL_THUMB_ART_UNKNOWN;
      }
#endif
      /* The first name is already in place. Keep a prefix of the
       * system list here until the writer takes over this buffer. */
      if (m->system_count == m->inline_systems
            && len < sizeof(m->name) - m->name_used)
      {
         copy = m->name + m->name_used;
         m->name_used += (uint16_t)(len + 1);
         m->inline_systems++;
      }
      /* The task owns this path through the last artwork pass. Its
       * terminator stays in place for cache writes and rematches. */
      else if (m->system_count == m->inline_systems && m->path_used
            && len < sizeof(m->playlist_config.path) - m->path_used)
      {
         copy = m->playlist_config.path + m->path_used;
         m->path_used += (uint16_t)(len + 1);
         m->inline_systems++;
      }
      else if (!(copy = (char*)malloc(len + 1)))
         return;
      if (copy != name)
         memcpy(copy, name, len + 1);
      m->systems[m->system_count++] = copy;
   }
   if (explicit_system)
   {
      m->explicit_db     = db_name;
      m->explicit_system = i;
   }
   else if (m->flags & PL_THUMB_MATCH_FLAG_COLLECTION)
   {
      m->collection_db     = db_name;
      m->collection_system = i;
   }
   else if (core)
   {
      m->resolved_core = core;
      m->core_system   = i;
   }
system_ready:
   e         = &m->entries[m->entry_count++];
   e->row    = entry;
   e->system = i;
#ifdef HAVE_LIBRETRODB
   if (entry->crc32 && !pl_thumb_match_anchor(m, e, db_name))
      pl_thumb_match_fail(m);
#endif
}

static void pl_thumb_match_next_system(pl_thumb_match_t *m)
{
   pl_thumb_match_drop_folder(m);
   m->cur_type = 0;
   m->cur_system++;
   m->status   = PL_THUMB_MATCH_LIST;
}

/* The system's next art folder; once all are listed, its one index of
 * every folder's names is finalized. */
static void pl_thumb_match_next_folder(pl_thumb_match_t *m)
{
   if (m->dir)
   {
      retro_closedir(m->dir);
      m->dir = NULL;
   }
   if (++m->cur_type < GFX_THUMBNAIL_RESULT_TYPES)
      return;
   if (!(m->index_count = gfx_thumbnail_match_index_count(m->index)))
   {
      pl_thumb_match_next_system(m);
      return;
   }
   m->status = PL_THUMB_MATCH_FINALIZE;
}

/* One folder entry per call; a missing folder has no candidates. */
static void pl_thumb_match_list(pl_thumb_match_t *m)
{
   if (m->cur_system >= m->system_count)
   {
      pl_thumb_match_drop_playlist(m);
      m->status = PL_THUMB_MATCH_SORT;
      return;
   }
   if (!m->index && !(m->index = gfx_thumbnail_match_index_new()))
   {
      pl_thumb_match_fail(m);
      return;
   }
   if (!m->dir)
   {
      pl_thumb_match_folder_path(m, m->systems[m->cur_system], m->cur_type);
      if (     !(m->dir = retro_opendir(m->path))
            || retro_dirent_error(m->dir))
         pl_thumb_match_next_folder(m);
      return;
   }
   if (retro_readdir(m->dir))
   {
      const char *name = retro_dirent_get_name(m->dir);
      if (     name
            && !retro_dirent_is_dir(m->dir, NULL)
            && gfx_thumbnail_name_allowed(name,
               (m->flags & PL_THUMB_MATCH_FLAG_ALLOW_NON_PNG) != 0)
            && !gfx_thumbnail_match_index_add_types(m->index, name,
               1u << m->cur_type))
         pl_thumb_match_fail(m);
      return;
   }
   pl_thumb_match_next_folder(m);
}

/* Out of memory, the engine finds nothing: keep the cache rather than
 * write a poorer one. */
static void pl_thumb_match_finalize(pl_thumb_match_t *m)
{
   if (gfx_thumbnail_match_index_finalize_step(m->index))
      return;
   if (gfx_thumbnail_match_index_count(m->index) != m->index_count)
   {
      pl_thumb_match_fail(m);
      return;
   }
   m->pos    = 0;
   m->status = PL_THUMB_MATCH_RESOLVE;
}

/* @s, or its copy in @buf cut where the menu cuts its own */
static const char *pl_thumb_match_cut(const char *s, char *buf, size_t len)
{
   if (strlen(s) < len)
      return s;
   /* The prefix is known to fit in the source. Avoid rescanning it. */
   if (len)
   {
      memcpy(buf, s, len - 1);
      buf[len - 1] = '\0';
   }
   return buf;
}

/* Keep the path length before the menu truncates the basename and
 * removes its extension. Only archive members can still contain paths. */
static const char *pl_thumb_match_stem_prefix(const char *path, char *buf,
      size_t size, size_t *len, size_t *path_len)
{
   const char *base = path_basename(path);
   const char *dot;
   bool member = base != path && base[-1] == '#';
   *len = strlen(base);
   *path_len = (size_t)(base - path) + *len;
   if (*len >= size)
   {
      *len = size - 1;
      if (!member && !memchr(base, '.', *len))
         return base;
      memcpy(buf, base, *len);
      buf[*len] = '\0';
      base = buf;
   }
   dot = strrchr(member ? path_basename(base) : base, '.');
   if (dot)
      *len = dot - base;
   return base;
}

/* Manual artwork selection needs a terminated stem for its notes. */
static const char *pl_thumb_match_stem(const char *path, char *buf, size_t size)
{
   size_t len, path_len;
   const char *base = pl_thumb_match_stem_prefix(path, buf, size, &len, &path_len);
   if (!base[len])
      return base;
   if (base != buf)
      memcpy(buf, base, len);
   buf[len] = '\0';
   return buf;
}

/* One entry of the current system per call, for every type: its
 * queries are parsed once. */
static void pl_thumb_match_resolve(pl_thumb_match_t *m)
{
   size_t lengths[3], stem_len, label_len, path_len;
   const char *queries[3];
   const char *label;
   const char *stem;
   unsigned label_idx = 0;
   unsigned stem_idx;
   unsigned query_count;
   unsigned type;
   const char *matches[GFX_THUMBNAIL_MATCH_TYPES];
   const pl_thumb_match_entry_t *e;
   size_t rec = PL_THUMB_MATCH_NONE;

   if (m->pos >= m->entry_count)
   {
      pl_thumb_match_next_system(m);
      return;
   }
   e = &m->entries[m->pos++];
   if (e->system != m->cur_system)
      return;
   /* The file name without its extension, as the menu's label */
   stem = pl_thumb_match_stem_prefix(e->row->path, m->stem,
         sizeof(m->stem), &stem_len, &path_len);
   label = e->row->label;
   if (string_is_empty(label))
   {
      label = stem;
      label_len = stem_len;
   }
   else if ((label_len = strlen(label)) >= sizeof(m->name))
      label_len = sizeof(m->name) - 1;
#ifdef HAVE_LIBRETRODB
   queries[0] = pl_thumb_match_t1(m, e);
   if (queries[0])
   {
      lengths[0] = strlen(queries[0]);
      if (lengths[0] != label_len || memcmp(queries[0], label, label_len))
         label_idx = 1;
   }
#endif
   queries[label_idx] = label;
   lengths[label_idx] = label_len;
   query_count = label_idx + 1;
   if (label_len == stem_len && (label == stem || !memcmp(label, stem, stem_len)))
      stem_idx = label_idx;
   else if (label_idx && lengths[0] == stem_len && !memcmp(queries[0], stem, stem_len))
      stem_idx = 0;
   else
   {
      stem_idx = query_count;
      lengths[query_count] = stem_len;
      queries[query_count++] = stem;
   }
   if (     (!m->query && !(m->query = gfx_thumbnail_match_query_new()))
         || !gfx_thumbnail_match_query_set_prefixes(m->query, queries, lengths, query_count,
               (m->flags & PL_THUMB_MATCH_FLAG_OTHER_REGIONS) != 0))
   {
      pl_thumb_match_fail(m);
      return;
   }
   gfx_thumbnail_match_query_find_types(m->index, m->query, matches);
   for (type = 0; type < GFX_THUMBNAIL_RESULT_TYPES; type++)
   {
      const char *found = matches[type];
      if (     !found
            || gfx_thumbnail_match_query_is_exact(m->query, label_idx, found)
            || (stem_idx != label_idx &&
                gfx_thumbnail_match_query_is_exact(m->query, stem_idx, found)))
         continue;
      if (rec == PL_THUMB_MATCH_NONE)
      {
         if (path_len >= sizeof(m->path))
            path_len = sizeof(m->path) - 1;
         rec = gfx_thumbnail_results_add_prefixes(m->results,
               e->row->path, path_len, label, label_len,
               e->row->crc32, m->systems[e->system]);
         if (rec == PL_THUMB_MATCH_NONE)
         {
            pl_thumb_match_fail(m);
            return;
         }
      }
      if (!gfx_thumbnail_results_set(m->results, rec, type, found))
      {
         pl_thumb_match_fail(m);
         return;
      }
   }
}

static void pl_thumb_match_sort(pl_thumb_match_t *m)
{
   if (gfx_thumbnail_results_sort_step(m->results))
      return;
   m->pos    = 0;
   m->status = PL_THUMB_MATCH_SERIALIZE;
}

/* Only fixed JSON syntax and literal keys go through this macro.
 * Values still need the writer's string escaping. */
#define PL_THUMB_RAW(w, s) rjsonwriter_raw(w, "" s, (int)STRLEN_CONST(s))

/* Leaves out a note's names its own table covers, as lookup does.
 * Returns how many are left. */
static unsigned pl_thumb_match_uncovered(const pl_thumb_match_t *m,
      const char **key, const char **names)
{
   unsigned i;
   const char *own;
   unsigned left = 0;
   for (i = 0; i < GFX_THUMBNAIL_RESULT_TYPES; i++)
   {
      if (!names[i])
         continue;
      if (     (own = gfx_thumbnail_results_find(m->results, key[0], key[1],
                  key[3], i))
            && gfx_thumbnail_name_allowed(own,
                  (m->flags & PL_THUMB_MATCH_FLAG_ALLOW_NON_PNG) != 0))
         names[i] = NULL;
      else
         left++;
   }
   return left;
}

static bool pl_thumb_match_any_uncovered(const pl_thumb_match_t *m)
{
   size_t rec;
   const char *key[4];
   const char *names[GFX_THUMBNAIL_RESULT_TYPES];
   for (rec = 0; rec < gfx_thumbnail_results_count(m->notes); rec++)
   {
      gfx_thumbnail_results_get(m->notes, rec, key, names);
      if (pl_thumb_match_uncovered(m, key, names))
         return true;
   }
   return false;
}

/* One record per call. Keep the output only while it can still match
 * the existing cache. A mismatching prefix allows streaming the rest.
 * A save's notes come first: the load's sort keeps them first for their
 * entry, so its find meets them before the table's names. */
static void pl_thumb_match_serialize(pl_thumb_match_t *m)
{
   unsigned i;
   int _len = 0;
   const char *key[4];
   const char *names[GFX_THUMBNAIL_RESULT_TYPES];
   size_t notes = gfx_thumbnail_results_count(m->notes);
   bool compare = (m->flags & (PL_THUMB_MATCH_FLAG_CACHE_FOUND
         | PL_THUMB_MATCH_FLAG_CHANGED)) == PL_THUMB_MATCH_FLAG_CACHE_FOUND;

   if (!m->writer)
   {
      if (     ((m->flags & PL_THUMB_MATCH_FLAG_SAVE)
               && !pl_thumb_match_any_uncovered(m))
            || !(m->writer = rjsonwriter_open_memory()))
      {
         m->status = PL_THUMB_MATCH_DONE;
         return;
      }
      /* Encode the four artwork keys once in the idle name buffer.
       * Keep dynamic filenames on the normal string escaping path. */
      m->pending.dir_offset[0] = 0;
      for (i = 0; i < GFX_THUMBNAIL_RESULT_TYPES; i++)
      {
         PL_THUMB_RAW(m->writer, ", ");
         rjsonwriter_add_string(m->writer, gfx_thumbnail_result_type_dir(i));
         PL_THUMB_RAW(m->writer, ": ");
         m->pending.dir_offset[i + 1] = rjsonwriter_count_memory_buffer(m->writer);
      }
      {
         const char *keys = rjsonwriter_get_memory_buffer(m->writer, &_len);
         if (!keys || (size_t)_len > sizeof(m->name))
         {
            m->status = PL_THUMB_MATCH_DONE;
            return;
         }
         memcpy(m->name, keys, _len);
         rjsonwriter_erase_memory_buffer(m->writer, 0);
      }
      m->buf_pos = 0;
      PL_THUMB_RAW(m->writer, "{\n  \"version\": \"" PL_THUMB_MATCH_VERSION
            "\",\n  \"regions\": ");
      rjsonwriter_add_string(m->writer, pl_thumb_match_regions(m));
      PL_THUMB_RAW(m->writer, ",\n  \"items\": [");
      return;
   }
   if (m->pos < notes + gfx_thumbnail_results_count(m->results))
   {
      if (m->pos >= notes)
         gfx_thumbnail_results_get(m->results, m->pos - notes, key, names);
      else
      {
         gfx_thumbnail_results_get(m->notes, m->pos, key, names);
         if (!pl_thumb_match_uncovered(m, key, names))
         {
            m->pos++;
            return;
         }
      }
      if (m->listed)
         PL_THUMB_RAW(m->writer, ",\n    {\"" PL_THUMB_KEY_PATH "\": ");
      else
         PL_THUMB_RAW(m->writer, "\n    {\"" PL_THUMB_KEY_PATH "\": ");
      m->listed = true;
      rjsonwriter_add_string(m->writer, key[0]);
      PL_THUMB_RAW(m->writer, ", \"" PL_THUMB_KEY_LABEL "\": ");
      rjsonwriter_add_string(m->writer, key[1]);
      PL_THUMB_RAW(m->writer, ", \"" PL_THUMB_KEY_CRC "\": ");
      rjsonwriter_add_string(m->writer, key[2]);
      PL_THUMB_RAW(m->writer, ", \"" PL_THUMB_KEY_SYSTEM "\": ");
      rjsonwriter_add_string(m->writer, key[3]);
      for (i = 0; i < GFX_THUMBNAIL_RESULT_TYPES; i++)
         if (names[i])
         {
            int start = m->pending.dir_offset[i];
            rjsonwriter_raw(m->writer, m->name + start,
                  m->pending.dir_offset[i + 1] - start);
            rjsonwriter_add_string(m->writer, names[i]);
         }
      PL_THUMB_RAW(m->writer, "}");
      m->pos++;
      if (compare)
      {
         if (m->prefix_index >= m->prefix_count
               || rjsonwriter_count_memory_buffer(m->writer)
                  < (PL_THUMB_MATCH_CHUNK << m->prefix_index))
            return;
         m->status = PL_THUMB_MATCH_CHECK_PREFIX;
      }
      else
      {
         if (rjsonwriter_count_memory_buffer(m->writer) < PL_THUMB_MATCH_CHUNK)
            return;
         m->status = PL_THUMB_MATCH_FLUSH;
      }
   }
   else
   {
      PL_THUMB_RAW(m->writer, "\n  ]\n}\n");
      m->status = compare ? PL_THUMB_MATCH_SUM : PL_THUMB_MATCH_WRITE;
   }
   if (!(m->out = rjsonwriter_get_memory_buffer(m->writer, &_len)))
   {
      pl_thumb_match_close(m);
      m->status = PL_THUMB_MATCH_DONE;
      return;
   }
   if (!compare && !m->file)
   {
      if (!m->listed)
      {
         m->status = PL_THUMB_MATCH_DONE;
         return;
      }
      m->flags |= PL_THUMB_MATCH_FLAG_CHANGED;
   }
   m->buf_len = (size_t)_len;
   if (!compare)
      m->buf_pos = 0;
}

#undef PL_THUMB_RAW

/* The new bytes' crc, a chunk per call */
static void pl_thumb_match_sum(pl_thumb_match_t *m)
{
   bool prefix = m->status == PL_THUMB_MATCH_CHECK_PREFIX;
   size_t end = prefix ? (size_t)PL_THUMB_MATCH_CHUNK << m->prefix_index
         : m->buf_len;
   size_t want = end - m->buf_pos;

   if (want > PL_THUMB_MATCH_CHUNK)
      want = PL_THUMB_MATCH_CHUNK;
   m->out_crc = encoding_crc32(m->out_crc,
         (const uint8_t*)m->out + m->buf_pos, want);
   if ((m->buf_pos += want) < end)
      return;
   if (prefix)
   {
      if (m->out_crc == m->prefix_crc[m->prefix_index++])
      {
         /* The next append can move the buffer. Keep only the offset. */
         m->out = NULL;
         m->status = PL_THUMB_MATCH_SERIALIZE;
         return;
      }
      m->status = PL_THUMB_MATCH_FLUSH;
   }
   else if (m->out_crc == m->cache_crc)
   {
      m->status = PL_THUMB_MATCH_DONE;
      return;
   }
   else
      m->status = PL_THUMB_MATCH_WRITE;
   m->flags |= PL_THUMB_MATCH_FLAG_CHANGED;
   m->buf_pos = 0;
}

/* Temporary file, a chunk per call, renamed into place. */
static void pl_thumb_match_write(pl_thumb_match_t *m)
{
   int ret;
   int64_t want;
   if (!m->file)
   {
      /* A read-only folder keeps the table in memory only */
      if (!path_is_valid(m->playlist_config.path)
            || !(m->file = filestream_open_atomic(m->cache_path)))
         m->status = PL_THUMB_MATCH_DONE;
      return;
   }
   if (m->buf_pos < m->buf_len)
   {
      want = (int64_t)(m->buf_len - m->buf_pos);
      if (want > PL_THUMB_MATCH_CHUNK)
         want = PL_THUMB_MATCH_CHUNK;
      if (filestream_write(m->file, m->out + m->buf_pos, want) == want)
      {
         m->buf_pos += (size_t)want;
         return;
      }
      filestream_commit_atomic(m->file, m->cache_path, false);
      m->file   = NULL;
      m->status = PL_THUMB_MATCH_DONE;
      return;
   }
   if (m->status == PL_THUMB_MATCH_FLUSH)
   {
      /* All writes borrowed the writer's buffer. Reuse it only after
       * the last byte of this batch has reached the temporary file. */
      m->out = NULL;
      rjsonwriter_erase_memory_buffer(m->writer, 0);
      m->status = PL_THUMB_MATCH_SERIALIZE;
      return;
   }
   /* Nor for one deleted while this was written */
   ret       = filestream_commit_atomic(m->file, m->cache_path,
         path_is_valid(m->playlist_config.path));
   m->file   = NULL;
   m->status = PL_THUMB_MATCH_DONE;
   if (ret > 0)
   {
      filestream_atomic_temp_name(m->path, sizeof(m->path), m->cache_path);
      filestream_delete(m->path);
   }
   /* or between that check and the rename */
   else if (!ret && !path_is_valid(m->playlist_config.path))
      filestream_delete(m->cache_path);
}

static void pl_thumb_match_step(pl_thumb_match_t *m, nbio_budget_t *b)
{
   switch (m->status)
   {
      case PL_THUMB_MATCH_CACHE_OPEN:
         pl_thumb_match_cache_open(m);
         break;
      case PL_THUMB_MATCH_CACHE_READ:
         pl_thumb_match_cache_read(m);
         break;
      case PL_THUMB_MATCH_CACHE_PARSE:
         pl_thumb_match_cache_parse(m);
         break;
      case PL_THUMB_MATCH_CACHE_SORT:
         pl_thumb_match_cache_sort(m);
         break;
      case PL_THUMB_MATCH_PLAYLIST:
         pl_thumb_match_playlist(m, b);
         break;
      case PL_THUMB_MATCH_KEYS:
         pl_thumb_match_key(m);
         break;
#ifdef HAVE_LIBRETRODB
      case PL_THUMB_MATCH_WANT_SORT:
         pl_thumb_match_want_sort(m);
         break;
      case PL_THUMB_MATCH_RDB:
         pl_thumb_match_rdb(m);
         break;
      case PL_THUMB_MATCH_HIT_SORT:
         pl_thumb_match_hit_sort(m);
         break;
#endif
      case PL_THUMB_MATCH_LIST:
         pl_thumb_match_list(m);
         break;
      case PL_THUMB_MATCH_FINALIZE:
         pl_thumb_match_finalize(m);
         break;
      case PL_THUMB_MATCH_RESOLVE:
         pl_thumb_match_resolve(m);
         break;
      case PL_THUMB_MATCH_SORT:
         pl_thumb_match_sort(m);
         break;
      case PL_THUMB_MATCH_SERIALIZE:
         pl_thumb_match_serialize(m);
         break;
      case PL_THUMB_MATCH_CHECK_PREFIX:
      case PL_THUMB_MATCH_SUM:
         pl_thumb_match_sum(m);
         break;
      case PL_THUMB_MATCH_FLUSH:
      case PL_THUMB_MATCH_WRITE:
         pl_thumb_match_write(m);
         break;
      default:
         break;
   }
}

static void pl_thumb_match_drop_writer(pl_thumb_match_t *m)
{
   if (m->writer)
   {
      rjsonwriter_free(m->writer);
      m->writer = NULL;
      m->out    = NULL;
   }
}

static void pl_thumb_match_deinit(pl_thumb_match_t *m)
{
   size_t i;
   if (!m)
      return;
   pl_thumb_match_close(m);
   pl_thumb_match_drop_folder(m);
   if (m->json)
      rjson_free(m->json);
   pl_thumb_match_drop_writer(m);
   pl_thumb_match_drop_playlist(m);
   for (i = m->inline_systems; i < m->system_count; i++)
      free(m->systems[i]);
   if (m->systems != &m->first_system)
      free(m->systems);
   pl_thumb_match_cores_free(m->cores, m->core_count);
   pl_thumb_match_drop_cache(m);
   gfx_thumbnail_results_free(m->results);
   gfx_thumbnail_results_free(m->notes);
}

static void task_pl_thumbnail_match_handler(retro_task_t *task)
{
   nbio_budget_t b;
   pl_thumb_match_t *m = (pl_thumb_match_t*)task->state;

   if (!m || (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
   {
      if (m)
      {
         pl_thumb_match_fail(m);
         pl_thumb_match_drop_writer(m);
      }
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }
   task_nbio_slice_open(&b);
   while (     m->status != PL_THUMB_MATCH_DONE
         && task_nbio_slice_within_budget(&b, 0, 0))
      pl_thumb_match_step(m, &b);
   task_nbio_slice_close(&b);
   if (m->status == PL_THUMB_MATCH_DONE)
   {
      /* The install callback needs the table, not the serialized cache. */
      pl_thumb_match_drop_writer(m);
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
   }
}

static void pl_thumb_match_refresh(const char *playlist_path)
{
#if defined(RARCH_INTERNAL) && defined(HAVE_MENU)
   struct menu_state *menu_st = menu_state_get_ptr();
   playlist_t *current        = playlist_get_cached();
   const char *path           = current
      ? playlist_get_conf_path(current) : NULL;
   if (     path
         && string_is_equal(path, playlist_path)
         && menu_st->driver_ctx
         && menu_st->driver_ctx->refresh_thumbnail_image)
      menu_st->driver_ctx->refresh_thumbnail_image(menu_st->userdata,
            menu_st->selection_ptr, MENU_THUMBNAIL_REFRESH_CONTENT);
#else
   (void)playlist_path;
#endif
}

static bool task_pl_thumbnail_match_finder(retro_task_t *task,
      void *user_data)
{
   pl_thumb_match_t *m;
   if (     !task || !user_data
         || task->handler != task_pl_thumbnail_match_handler
         || !(m = (pl_thumb_match_t*)task->state))
      return false;
   return string_is_equal((const char*)user_data, m->playlist_config.path);
}

typedef struct
{
   const char *playlist_path;
   const retro_task_t *self;
} pl_thumb_match_busy_t;

/* Not @self: a finished task stays findable while its callback runs. */
static bool pl_thumb_match_busy_finder(retro_task_t *task, void *user_data)
{
   const pl_thumb_match_busy_t *busy = (const pl_thumb_match_busy_t*)
      user_data;
   return task != busy->self && task_pl_thumbnail_match_finder(task,
         (void*)busy->playlist_path);
}

static bool pl_thumb_match_busy(const char *playlist_path, void *user_data)
{
   task_finder_data_t find_data;
   pl_thumb_match_busy_t busy;
   busy.playlist_path = playlist_path;
   busy.self          = (const retro_task_t*)user_data;
   find_data.func     = pl_thumb_match_busy_finder;
   find_data.userdata = &busy;
   return task_queue_find(&find_data);
}

/* One writer per cache file: a save waits for its playlist's task. */
static void pl_thumb_match_drain(bool allow_non_png, retro_task_t *self)
{
   gfx_thumbnail_results_save_t save;
   while (gfx_thumbnail_results_take(&save, pl_thumb_match_busy, self))
      pl_thumb_match_push(NULL, "", NULL, (uint16_t)(PL_THUMB_MATCH_FLAG_SAVE
            | (allow_non_png ? PL_THUMB_MATCH_FLAG_ALLOW_NON_PNG : 0)
            | (gfx_thumbnail_results_other_regions()
               ? PL_THUMB_MATCH_FLAG_OTHER_REGIONS : 0)),
            NULL, NULL, 0, NULL, &save);
}

/* Matched under a region rule the store has dropped since. A push for
 * the reopened playlist found this task running and was refused. */
static void pl_thumb_match_rematch(pl_thumb_match_t *m)
{
   if (     (m->flags & PL_THUMB_MATCH_FLAG_SAVE)
         || !gfx_thumbnail_results_hold(m->playlist_config.path, 0))
      return;
   pl_thumb_match_push(&m->playlist_config, m->dir_thumbnails,
         m->dir_database,
         (uint16_t)((m->flags & (PL_THUMB_MATCH_FLAG_ALLOW_NON_PNG
                               | PL_THUMB_MATCH_FLAG_COLLECTION))
                 | ((m->flags & (PL_THUMB_MATCH_FLAG_RESOLVE
                               | PL_THUMB_MATCH_FLAG_THEN_RESOLVE))
                    ? PL_THUMB_MATCH_FLAG_THEN_RESOLVE : 0)
                 | (gfx_thumbnail_results_other_regions()
                    ? PL_THUMB_MATCH_FLAG_OTHER_REGIONS : 0)),
         NULL, m->cores, m->core_count, m->lend, NULL);
   m->cores      = NULL;
   m->core_count = 0;
   m->lend       = NULL;
}

static void pl_thumb_match_install(pl_thumb_match_t *m)
{
   gfx_thumbnail_results_t *results;
   gfx_thumbnail_results_t *notes;
   bool changed;

   if (!(results = m->results))
      return;
   notes      = m->notes;
   m->results = NULL;
   m->notes   = NULL;
   if (     ((m->flags & PL_THUMB_MATCH_FLAG_OTHER_REGIONS) != 0)
         != gfx_thumbnail_results_other_regions())
   {
      gfx_thumbnail_results_free(results);
      gfx_thumbnail_results_free(notes);
      pl_thumb_match_rematch(m);
      return;
   }
   /* Before the load the menu found nothing here; a save's table
    * comes back to a playlist reopened while it ran */
   if (m->flags & PL_THUMB_MATCH_FLAG_SAVE)
      changed = true;
   else
      changed = (m->flags & PL_THUMB_MATCH_FLAG_RESOLVE)
         ? (m->flags & PL_THUMB_MATCH_FLAG_CHANGED) != 0
         : gfx_thumbnail_results_count(results) > 0;
   if (!gfx_thumbnail_results_install(m->playlist_config.path, results,
         notes, (m->flags & PL_THUMB_MATCH_FLAG_RESOLVE) != 0))
      return;
   if (m->flags & PL_THUMB_MATCH_FLAG_THEN_RESOLVE)
   {
      /* The resolve takes the cores, the lend and the cache's crc over */
      pl_thumb_match_push(&m->playlist_config, m->dir_thumbnails,
            m->dir_database,
            (uint16_t)((m->flags & (PL_THUMB_MATCH_FLAG_ALLOW_NON_PNG
                                  | PL_THUMB_MATCH_FLAG_OTHER_REGIONS
                                  | PL_THUMB_MATCH_FLAG_COLLECTION
                                  | PL_THUMB_MATCH_FLAG_CACHE_FOUND))
                    | PL_THUMB_MATCH_FLAG_RESOLVE
                    | PL_THUMB_MATCH_FLAG_SUMMED),
            m, m->cores, m->core_count, m->lend, NULL);
      m->cores      = NULL;
      m->core_count = 0;
      m->lend       = NULL;
   }
   if (changed)
   {
      pl_thumb_match_refresh(m->playlist_config.path);
      ui_companion_driver_notify_thumbnails(m->playlist_config.path);
   }
}

static void cb_task_pl_thumbnail_match(retro_task_t *task,
      void *task_data, void *user_data, const char *err)
{
   pl_thumb_match_t *m = task ? (pl_thumb_match_t*)task->state : NULL;

   if (!m)
      return;
   pl_thumb_match_install(m);
   /* Cancelled at quit: no new save, deinit drops the notes */
   if (!(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
      pl_thumb_match_drain(
            (m->flags & PL_THUMB_MATCH_FLAG_ALLOW_NON_PNG) != 0, task);
}

static void task_pl_thumbnail_match_cleanup(retro_task_t *task)
{
   if (task)
      pl_thumb_match_deinit((pl_thumb_match_t*)task->state);
}

static retro_task_t *pl_thumb_match_task_new(const char *path,
      const char *dir_thumbnails)
{
   size_t path_len = strlen(path);
   size_t dir_len  = strlen(dir_thumbnails);
   retro_task_t *task;
   pl_thumb_match_t *m;
   char *cache, *dir;

   if (path_len > PATH_MAX_LENGTH - sizeof(FILE_PATH_THUMBS_EXTENSION))
      return NULL;
   if (dir_len >= DIR_MAX_LENGTH)
      dir_len = DIR_MAX_LENGTH - 1;

   task = task_init_with_state(sizeof(*m) + path_len
         + sizeof(FILE_PATH_THUMBS_EXTENSION) + dir_len + 1);
   if (!task)
      return NULL;

   m = (pl_thumb_match_t*)task->state;
   memset(m, 0, offsetof(pl_thumb_match_t, dir_database));
   m->dir_database[0] = m->path[0] = m->name[0] = m->stem[0] = 0;
   cache = (char*)(m + 1);
   dir   = cache + path_len + sizeof(FILE_PATH_THUMBS_EXTENSION);
   memcpy(cache, path, path_len);
   memcpy(cache + path_len, FILE_PATH_THUMBS_EXTENSION,
         sizeof(FILE_PATH_THUMBS_EXTENSION));
   memcpy(dir, dir_thumbnails, dir_len);
   dir[dir_len] = '\0';
   m->path_used      = (uint16_t)(path_len + 1);
   m->cache_path     = cache;
   m->dir_thumbnails = dir;
   return task;
}

static void pl_thumb_match_database_dir(pl_thumb_match_t *m, const char *dir)
{
   size_t len = strlcpy(m->dir_database, dir ? dir : "", sizeof(m->dir_database));
#ifdef HAVE_LIBRETRODB
   m->title_offset = len < sizeof(m->dir_database)
         ? len + 1 : sizeof(m->dir_database);
#else
   (void)len;
#endif
}

/* Takes @cores, @lend and @save's contents over, also on failure. A
 * save needs no @config: it never reads the playlist. */
static bool pl_thumb_match_push(const playlist_config_t *config,
      const char *dir_thumbnails, const char *dir_database, uint16_t flags,
      const pl_thumb_match_t *load, pl_thumb_match_core_t *cores, size_t core_count,
      playlist_lend_t *lend, gfx_thumbnail_results_save_t *save)
{
   retro_task_t *task = pl_thumb_match_task_new(
         save ? save->playlist_path : config->path, dir_thumbnails);
   pl_thumb_match_t *m = task ? (pl_thumb_match_t*)task->state : NULL;

   if (save)
   {
      if (m)
      {
         playlist_config_set_path(&m->playlist_config, save->playlist_path);
         m->results = save->table;
         m->notes   = save->notes;
      }
      else
      {
         gfx_thumbnail_results_free(save->table);
         gfx_thumbnail_results_free(save->notes);
      }
      free(save->playlist_path);
   }
   if (     !m
         || (!save && (!playlist_config_copy(config, &m->playlist_config)
            || !(m->results = gfx_thumbnail_results_new()))))
      goto error;
   /* An autofix write would race the main thread's playlist writes */
   m->playlist_config.autofix_paths = false;
   pl_thumb_match_database_dir(m, dir_database);
   m->item_rec    = PL_THUMB_MATCH_NONE;
   m->member      = -1;
   if (save)
      m->status   = PL_THUMB_MATCH_SERIALIZE;
   else
      m->status   = (flags & PL_THUMB_MATCH_FLAG_SUMMED)
         ? PL_THUMB_MATCH_PLAYLIST : PL_THUMB_MATCH_CACHE_OPEN;
   m->flags       = flags;
   if (load)
   {
      m->cache_crc    = load->cache_crc;
      m->prefix_count = load->prefix_count;
      memcpy(m->prefix_crc, load->prefix_crc, sizeof(m->prefix_crc));
   }
   m->cores       = cores;
   m->core_count  = core_count;
   m->lend        = lend;

   task->handler  = task_pl_thumbnail_match_handler;
   task->callback = cb_task_pl_thumbnail_match;
   task->cleanup  = task_pl_thumbnail_match_cleanup;
   task->flags   |= RETRO_TASK_FLG_MUTE;
   task_queue_push(task);
   return true;

error:
   pl_thumb_match_cores_free(cores, core_count);
   playlist_lend_free(lend);
   if (m)
   {
      gfx_thumbnail_results_free(m->results);
      gfx_thumbnail_results_free(m->notes);
   }
   free(task);
   return false;
}

/* History and favourites: playlist_get_db_name falls back to core info
 * for entries without a db_name. Core info is main-thread state, so it
 * is read here, once per core; history is bounded. */
static size_t pl_thumb_match_cores(playlist_t *playlist,
      pl_thumb_match_core_t **out)
{
   size_t i, j;
   size_t last                  = 0;
   size_t capacity              = 0;
   size_t count                 = 0;
   size_t size                  = playlist_size(playlist);
   pl_thumb_match_core_t *cores = NULL;

   for (i = 0; i < size; i++)
   {
      const char *core_path;
      size_t path_size, db_size;
      char *copy;
      const char *db_name                = NULL;
      const struct playlist_entry *entry = NULL;

      playlist_get_index(playlist, i, &entry);
      if (!entry || !string_is_empty(entry->db_name))
         continue;
      core_path = entry->core_path ? entry->core_path : "";
      /* Start with the previous core for runs of related content.
       * Keep an index since growing cores can move the array. */
      for (j = last; j < count; j++)
         if (string_is_equal(cores[j].core_path, core_path))
            break;
      if (j == count)
      {
         for (j = 0; j < last; j++)
            if (string_is_equal(cores[j].core_path, core_path))
               break;
         if (j == last)
            j = count;
      }
      last = j;
      if (last < count)
         continue;
      if (count == capacity)
      {
         /* Grow by distinct cores, capped by the remaining rows. */
         size_t extra = count ? count : 1;
         pl_thumb_match_core_t *grown = NULL;
         if (extra > size - i)
            extra = size - i;
         if (extra > 1 && count + extra <= (size_t)-1 / sizeof(*cores))
            grown = (pl_thumb_match_core_t*)realloc(cores,
                  (count + extra) * sizeof(*cores));
         if (!grown)
         {
            extra = 1;
            if (count == (size_t)-1 / sizeof(*cores)
                  || !(grown = (pl_thumb_match_core_t*)realloc(cores,
                     (count + 1) * sizeof(*cores))))
               break;
         }
         cores = grown;
         capacity += extra;
      }
      /* A rematch can keep the cores beyond the playlist lend. Keep
       * both strings together so they survive a move of the array. */
      playlist_get_db_name(playlist, i, &db_name);
      path_size = strlen(core_path) + 1;
      db_size   = string_is_empty(db_name) ? 0 : strlen(db_name) + 1;
      copy = db_size <= (size_t)-1 - path_size
         ? (char*)malloc(path_size + db_size) : NULL;
      if (!copy)
      {
         /* Retain the folder fallback if only the path fits. */
         if (!db_size || !(copy = (char*)malloc(path_size)))
            break;
         db_size = 0;
      }
      memcpy(copy, core_path, path_size);
      if (db_size)
         memcpy(copy + path_size, db_name, db_size);
      cores[count].core_path = copy;
      cores[count].db_name   = db_size ? copy + path_size : NULL;
      count++;
   }
   *out = cores;
   return count;
}

bool task_push_pl_thumbnail_match(const playlist_config_t *playlist_config,
      playlist_t *playlist, const char *dir_thumbnails,
      const char *dir_database, bool allow_non_png, bool other_regions)
{
   task_finder_data_t find_data;
   const char *name;
   unsigned need;
   bool collection;
   uint16_t flags               = 0;
   size_t core_count            = 0;
   pl_thumb_match_core_t *cores = NULL;
   playlist_lend_t *lend        = NULL;

   if (     !playlist_config || !*playlist_config->path
         || !dir_thumbnails  || !*dir_thumbnails)
      return false;
   name       = path_basename_nocompression(playlist_config->path);
   collection =    !string_is_equal(name, FILE_PATH_CONTENT_HISTORY)
                && !string_is_equal(name, FILE_PATH_CONTENT_FAVORITES);
   /* Image, music and video history */
   if (collection && string_ends_with_size(name, "_history.lpl",
         strlen(name), STRLEN_CONST("_history.lpl")))
      return false;
   gfx_thumbnail_results_set_other_regions(other_regions);
   need = gfx_thumbnail_results_open(playlist_config->path);
   /* Without the cores a resolve would drop the db-less rows; the
    * next push with the playlist resolves */
   if (!collection && !playlist)
      need &= ~GFX_THUMBNAIL_RESULTS_RESOLVE;
   pl_thumb_match_drain(allow_non_png, NULL);
   if (!need)
      return false;
   find_data.func     = task_pl_thumbnail_match_finder;
   find_data.userdata = (void*)playlist_config->path;
   if (task_queue_find(&find_data))
      return false;
   if (collection)
      flags |= PL_THUMB_MATCH_FLAG_COLLECTION;
   if (allow_non_png)
      flags |= PL_THUMB_MATCH_FLAG_ALLOW_NON_PNG;
   if (other_regions)
      flags |= PL_THUMB_MATCH_FLAG_OTHER_REGIONS;
   if (!(need & GFX_THUMBNAIL_RESULTS_LOAD))
      flags |= PL_THUMB_MATCH_FLAG_RESOLVE;
   else if (need & GFX_THUMBNAIL_RESULTS_RESOLVE)
      flags |= PL_THUMB_MATCH_FLAG_THEN_RESOLVE;
   if (     playlist
         && (flags & (PL_THUMB_MATCH_FLAG_RESOLVE
                    | PL_THUMB_MATCH_FLAG_THEN_RESOLVE)))
   {
      if (!collection)
         core_count = pl_thumb_match_cores(playlist, &cores);
      /* The resolve borrows the strings the menu already read, instead
       * of reading and parsing the file a second time. A playlist
       * other than this one leaves it to the parse. */
      if (string_is_equal(playlist_get_conf_path(playlist),
            playlist_config->path))
         lend = playlist_lend(playlist);
   }
   return pl_thumb_match_push(playlist_config, dir_thumbnails,
         dir_database, flags, NULL, cores, core_count, lend, NULL);
}

bool task_pl_thumbnail_match_note_downloads(const char *playlist_path,
      const char *content_path, const char *label, const char *system,
      unsigned types, const char *file_name, bool allow_non_png,
      bool other_regions)
{
   char stem_buf[NAME_MAX_LENGTH];
   char cut[NAME_MAX_LENGTH];
   const char *stem;
   const char *queries[2];
   const char *name;
   unsigned type;
   unsigned pending = 0;

   if (     string_is_empty(content_path)
         || other_regions != gfx_thumbnail_results_other_regions()
         || !gfx_thumbnail_name_allowed(file_name, allow_non_png))
      return false;
   stem = pl_thumb_match_stem(content_path, stem_buf, sizeof(stem_buf));
   name = string_is_empty(label) ? stem
      : pl_thumb_match_cut(label, cut, sizeof(cut));
   queries[0] = name;
   queries[1] = stem;
   for (type = 0; type < GFX_THUMBNAIL_RESULT_TYPES; type++)
   {
      const char *match;
      if (!(types & (1u << type)))
         continue;
      /* A closer folder match takes precedence only for this type. */
      match = gfx_thumbnail_results_lookup(content_path, name, system, type,
            allow_non_png);
      if (match && gfx_thumbnail_name_allowed(match, allow_non_png))
         continue;
      pending |= 1u << type;
   }
   return pending && gfx_thumbnail_match_single(file_name, queries,
            name == stem ? 1 : 2, other_regions)
         && gfx_thumbnail_results_note_types(playlist_path, content_path,
               name, system, pending, file_name);
}
