/* Copyright  (C) 2010-2017 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (libretrodb.c).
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

#include <sys/types.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif
#include <string.h>
#include <sys/stat.h>
#include <stdlib.h>

#include <streams/file_stream.h>
#include <retro_endianness.h>
#include <string/stdstring.h>
#include <compat/strl.h>

#include "libretrodb.h"
#include "rmsgpack_dom.h"
#include "rmsgpack.h"
#include "query.h"
#include "libretrodb.h"

#define MAGIC_NUMBER "RARCHDB"

/* Must match MAX_ERROR_LEN in query.c */
#define LIBRETRODB_QUERY_ERR_LEN 256

/* Sliding window used for the cursor walk.  Has to comfortably exceed
 * the largest backwards jump the cursor makes - a rewind to the start
 * of the record being inspected - so that the rewind stays inside the
 * window and costs nothing. */
#ifndef LIBRETRODB_WINDOW_SIZE
#define LIBRETRODB_WINDOW_SIZE (64 * 1024)
#endif

struct libretrodb
{
   intfstream_t *fd;
   /* Scratch for libretrodb_query_compile()'s error text.  It used to
    * be a function-scope static, so the pointer handed back through
    * err_string was shared by every caller in the process and two
    * concurrent compiles overwrote each other's message.  Tying it to
    * the db handle keeps the pointer valid for as long as the caller
    * can meaningfully use it while making it per-handle. */
   char query_err[LIBRETRODB_QUERY_ERR_LEN];
   char *path;
   bool can_write;
   uint64_t root;
   uint64_t count;
   uint64_t first_index_offset;
};

/* Widest index key the format is expected to carry (SHA-1 is 20
 * bytes).  Used to reject nonsense key sizes from a malformed index
 * header before they reach binsearch(). */
#define LIBRETRODB_MAX_KEY_SIZE 256

struct libretrodb_index
{
   char name[50];
   uint64_t key_size;
   uint64_t next;
   uint64_t count;
};

typedef struct libretrodb_metadata
{
   uint64_t count;
} libretrodb_metadata_t;

typedef struct libretrodb_header
{
   char magic_number[sizeof(MAGIC_NUMBER)];
   uint64_t metadata_offset;
} libretrodb_header_t;

struct libretrodb_cursor
{
   intfstream_t *fd;
   libretrodb_query_t *query;
   libretrodb_t *db;
   /* libretrodb_cursor_set_budget(): consulted between the records a
    * query passes over */
   bool (*budget_cb)(void *userdata);
   void *budget_ud;
   int is_valid;
   int eof;
};

void libretrodb_cursor_set_budget(libretrodb_cursor_t *cursor,
      bool (*budget_cb)(void *userdata), void *userdata)
{
   if (!cursor)
      return;
   cursor->budget_cb = budget_cb;
   cursor->budget_ud = userdata;
}

static int libretrodb_validate_document(const struct rmsgpack_dom_value *doc)
{
   unsigned i;

   if (doc->type != RDT_MAP)
      return -1;

   for (i = 0; i < doc->val.map.len; i++)
   {
      int rv                          = 0;
      struct rmsgpack_dom_value key   = doc->val.map.items[i].key;
      struct rmsgpack_dom_value value = doc->val.map.items[i].value;

      if (key.type != RDT_STRING)
         return -1;

      if (key.val.string.len <= 0)
         return -1;

      if (key.val.string.buff[0] == '$')
         return -1;

      if (value.type != RDT_MAP)
         continue;

      if ((rv = libretrodb_validate_document(&value)) != 0)
         return rv;
   }

   return 0;
}

static bool libretrodb_write_all(intfstream_t *fd, const void *data, size_t len)
{
   const uint8_t *p = (const uint8_t*)data;
   while (len)
   {
      int64_t n = intfstream_write(fd, p, len);
      if (n <= 0 || (uint64_t)n > len)
         return false;
      p += n;
      len -= (size_t)n;
   }
   return true;
}

int libretrodb_create(intfstream_t *fd, libretrodb_value_provider value_provider,
      void *ctx)
{
   int rv;
   /* MessagePack nil terminates the records. The metadata starts
    * one byte later with a one-entry map and the fixstr "count". */
   static const uint8_t trailer[] = {0xc0, 0x81, 0xa5, 'c','o','u','n','t'};
   int64_t end;
   struct rmsgpack_dom_value item;
   uint64_t item_count        = 0;
   libretrodb_header_t header = {{0}};
   int64_t root               = intfstream_tell(fd);

   memcpy(header.magic_number, MAGIC_NUMBER, sizeof(MAGIC_NUMBER)-1);

   /* We write the header in the end because we need to know the size of
    * the db first */

   if (root < 0 || intfstream_seek(fd, sizeof(header),
            RETRO_VFS_SEEK_POSITION_CURRENT) < 0)
      return -1;

   item.type = RDT_NULL;
   while ((rv = value_provider(ctx, &item)) == 0)
   {
      if ((rv = libretrodb_validate_document(&item)) < 0)
         goto clean;

      if ((rv = rmsgpack_dom_write(fd, &item)) < 0)
         goto clean;

      rmsgpack_dom_value_free(&item);
      item.type = RDT_NULL;
      item_count++;
   }

   if (rv < 0)
      goto clean;

   rv = -1;
   if ((end = intfstream_tell(fd)) < 0 ||
         !libretrodb_write_all(fd, trailer, sizeof(trailer)) ||
         rmsgpack_write_uint(fd, item_count) < 0 ||
         intfstream_seek(fd, root, RETRO_VFS_SEEK_POSITION_START) < 0)
      goto clean;

   header.metadata_offset = swap_if_little64((uint64_t)end + 1);
   if (libretrodb_write_all(fd, &header, sizeof(header)))
      rv = 1;
clean:
   rmsgpack_dom_value_free(&item);
   return rv;
}

void libretrodb_close(libretrodb_t *db)
{
   /* intfstream_close closes the inner file but does not free
    * the intfstream_t struct itself (existing libretro-common
    * convention).  Match the cleanup pattern used by
    * core_info.c / core_backup.c / cdfs.c / rpng_encode.c which
    * also free the struct after closing. */
   if (db->fd)
   {
      intfstream_close(db->fd);
      free(db->fd);
   }
   if (db->path && *db->path)
      free(db->path);
   db->path = NULL;
   db->fd   = NULL;
}

int libretrodb_open(const char *path, libretrodb_t *db, bool write)
{
   libretrodb_header_t header;
   libretrodb_metadata_t md;
   int64_t       file_size;
   unsigned mode = write ? RETRO_VFS_FILE_ACCESS_READ_WRITE | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING : RETRO_VFS_FILE_ACCESS_READ;
   intfstream_t *fd = intfstream_open_file(path, mode, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   db->can_write = write;
   if (!fd)
     return -1;

   if (db->path && *db->path)
      free(db->path);

   db->path  = strdup(path);
   db->root  = intfstream_tell(fd);

   /* intfstream_read() signals EOF as a short read, not as -1, so a
    * file smaller than the header used to leave the tail of 'header'
    * uninitialised and then feed it to strncmp() below.  Require the
    * full header. */
   if (intfstream_read(fd, &header, sizeof(header)) != (int64_t)sizeof(header))
      goto error;

   if (strncmp(header.magic_number, MAGIC_NUMBER, sizeof(MAGIC_NUMBER)) != 0)
      goto error;

   header.metadata_offset = swap_if_little64(header.metadata_offset);

   /* Pre-patch the metadata_offset field was an attacker-
    * controlled uint64 from the .rdb header, cast to ssize_t and
    * fed straight to intfstream_seek without any bounds check.
    * On 32-bit that cast truncates; on 64-bit a value past EOF
    * left the stream in a state where the subsequent
    * rmsgpack_dom_read_into either failed cleanly or, depending
    * on the VFS implementation's seek-past-EOF semantics, read
    * stale buffered bytes.
    *
    * Reject metadata_offset that doesn't fit in the actual file
    * (must leave room for at least the 1-byte fixmap header). */
   file_size = intfstream_get_size(fd);
   if (file_size < 0)
      goto error;

   /* A zero metadata_offset is a legacy file: the writers that
    * produced the 2015-2016 era .rdb set never rewrote the header,
    * so their files carry the placeholder written before the records
    * and have neither a metadata map nor index blocks.  Such files
    * are still shipped by users whose database directory predates
    * upstream renames (the online updater does not delete removed
    * files), and their records are readable - the cursor walks from
    * the header to the RDT_NULL sentinel and never consults the
    * count.  Reading metadata at offset 0 would decode the header's
    * own bytes, which rmsgpack_dom_read_into() now correctly
    * rejects, so accept the file with no count and no indexes
    * rather than failing the open. */
   if (header.metadata_offset == 0)
   {
      db->count              = 0;
      db->first_index_offset = 0;
      db->fd                 = fd;
      return 0;
   }

   if (header.metadata_offset >= (uint64_t)file_size)
      goto error;
   if (intfstream_seek(fd, (ssize_t)header.metadata_offset,
         RETRO_VFS_SEEK_POSITION_START) < 0)
      goto error;

   if (rmsgpack_dom_read_into(fd, "count", RDF_UINT, &md.count, NULL) < 0)
      goto error;

   db->count              = md.count;
   db->first_index_offset = intfstream_tell(fd);
   db->fd                 = fd;
   return 0;

error:
   /* Free the strdup'd path (assigned at line 209) on the error
    * path: pre-this-commit it was leaked unconditionally on bad
    * magic, bad metadata_offset, or any rmsgpack_dom_read_into
    * failure.  Reachable on any malformed .rdb the user has, so
    * the leak compounds across a directory scan.
    *
    * Also free the intfstream_t struct itself.  intfstream_close
    * intentionally only closes the inner file (existing libretro-
    * common convention -- see the trailing 'free(file)' calls in
    * core_info.c, core_backup.c, cdfs.c, rpng_encode.c which
    * compensate for this), but libretrodb_open didn't.  This was
    * a 48-byte leak per failed open. */
   if (db->path)
   {
      free(db->path);
      db->path = NULL;
   }
   if (fd)
   {
      intfstream_close(fd);
      free(fd);
   }
   return -1;
}

/* A missing index (-1) may be appended. A failed walk (-2) may not. */
static int libretrodb_find_index(libretrodb_t *db, const char *index_name,
      libretrodb_index_t *idx)
{
   /* Legacy file without a metadata block (see libretrodb_open):
    * there are no index blocks to find. */
   if (db->first_index_offset == 0)
      return -1;

   if (db->first_index_offset > INT64_MAX ||
         intfstream_seek(db->fd, (int64_t)db->first_index_offset,
               RETRO_VFS_SEEK_POSITION_START) < 0)
      return -2;

   while (!intfstream_eof(db->fd))
   {
      uint64_t name_len = 50;
      /* Read index header */
      if (rmsgpack_dom_read_into(db->fd,
            "name",     RDF_STRING, idx->name, &name_len,
            "key_size", RDF_UINT,   &idx->key_size,
            "next",     RDF_UINT,   &idx->next,
            "count",    RDF_UINT,   &idx->count,
                                    NULL) < 0)
      {
         return -2;
      }

      if (strcmp(index_name, idx->name) == 0)
         return 0;

      /* idx->next is a file-supplied relative seek.  Zero re-reads
       * the same header forever and a value that wraps negative
       * seeks backwards, so intfstream_eof() is never reached and
       * the lookup hangs.  Require forward progress. */
      if (idx->next == 0 || idx->next > (uint64_t)INT64_MAX)
         return -2;

      if (intfstream_seek(db->fd, (int64_t)idx->next,
            RETRO_VFS_SEEK_POSITION_CURRENT) < 0)
         return -2;
   }

   return -1;
}

/**
 * binsearch:
 *
 * Locate @item in the @count fixed-size entries at @buff and return
 * the record offset stored alongside it.  Each entry is @field_size
 * key bytes followed by a uint64 offset.
 *
 * The previous recursive form had three defects, all reachable from
 * a malformed index header:
 *
 *  - the memcmp() ran before the "count == 0" test, so an empty
 *    sub-range was compared against buff[0..field_size) - a read past
 *    the end of the allocation whenever the search narrowed to
 *    nothing;
 *  - the tail call passed "count - mid", and mid is 0 when count is
 *    1, so a one-element range recursed on itself forever, walking
 *    further past the buffer on each step until it faulted;
 *  - the offset was read with *(uint64_t*)(current + field_size).
 *    field_size comes from the file, so unless it is a multiple of
 *    eight every entry after the first is misaligned - undefined
 *    behaviour that UBSan flags and that faults outright on
 *    strict-alignment targets.
 *
 * Iterative, half-open [lo, hi), and the offset is assembled with
 * memcpy so alignment never matters.
 */
static int binsearch(const void *buff, const void *item,
      uint64_t count, uint64_t field_size, uint64_t *offset)
{
   uint64_t lo        = 0;
   uint64_t hi        = count;
   uint64_t item_size = field_size + sizeof(uint64_t);

   if (field_size == 0)
      return -1;

   while (lo < hi)
   {
      uint64_t mid           = lo + ((hi - lo) / 2);
      const uint8_t *current = (const uint8_t *)buff + (mid * item_size);
      int rv                 = memcmp(current, item, (size_t)field_size);

      if (rv == 0)
      {
         memcpy(offset, current + field_size, sizeof(uint64_t));
         return 0;
      }

      if (rv > 0)
         hi = mid;
      else
         lo = mid + 1;
   }

   return -1;
}

/* Keep positional probes out of the sequential read-ahead buffer.
 * Without positional I/O, seek at most once per block. */
static bool index_read(intfstream_t *fd, uint8_t *dst, size_t len,
      int64_t pos, bool positioned)
{
   bool direct = true;
   while (len)
   {
      int64_t n = direct ? intfstream_read_at_direct(fd, dst, len, pos)
                         : intfstream_read(fd, dst, len);
      if (direct && n < 0)
      {
         if (!positioned &&
               intfstream_seek(fd, pos, RETRO_VFS_SEEK_POSITION_START) < 0)
            return false;
         direct = false;
         continue;
      }
      positioned = false;
      if (n <= 0 || (uint64_t)n > len)
         return false;
      dst += n;
      pos += n;
      len -= (size_t)n;
   }
   return true;
}

static int index_search(intfstream_t *fd, const libretrodb_index_t *idx,
      const void *key, uint64_t *offset)
{
   const uint8_t *loan = NULL;
   uint64_t width = idx->key_size;
   uint64_t stride = width + sizeof(uint64_t);
   uint64_t count = idx->count;
   uint64_t bytes;
   int64_t start, size, got;
   uint8_t *buf;
   int rv = -1;
   bool positioned = true;

   if (!width || width > LIBRETRODB_MAX_KEY_SIZE || !count ||
         count > idx->next / stride)
      return -1;
   start = intfstream_tell(fd);
   size  = intfstream_get_size(fd);
   if (start < 0 || size < start || idx->next > (uint64_t)(size - start))
      return -1;

   bytes = count * stride;
   got = bytes <= SIZE_MAX ? intfstream_view(fd, bytes, &loan) : -1;
   if (!got || (got > 0 && (!loan || (uint64_t)got > bytes)))
      return -1;
   if (got > 0)
   {
      uint64_t full = (uint64_t)got / stride;
      size_t used = (size_t)(full * stride);
      if (full == count || (full &&
            memcmp(loan + used - stride, key, (size_t)width) >= 0))
         return binsearch(loan, key, full, width, offset);
      /* Only a split entry can still matter. */
      count -= full;
      bytes -= used;
      start += (int64_t)used;
      loan  += used;
      got   -= (int64_t)used;
   }
   else
      got = 0;

   /* Narrow a large index before allocating scratch. Each probe
    * excludes the tested entry, including on an unsuccessful search. */
   if (bytes > 64 * 1024)
   {
      uint8_t entry[LIBRETRODB_MAX_KEY_SIZE + sizeof(uint64_t)];
      uint64_t lo = 0, hi = count;
      while ((hi - lo) * stride > 32 * 1024)
      {
         uint64_t mid = lo + (hi - lo) / 2;
         int cmp;
         if (!index_read(fd, entry, (size_t)stride,
                  start + (int64_t)(mid * stride), false))
            return -1;
         cmp = memcmp(entry, key, (size_t)width);
         if (!cmp)
         {
            memcpy(offset, entry + width, sizeof(*offset));
            return 0;
         }
         if (cmp < 0)
            lo = mid + 1;
         else
            hi = mid;
      }
      start += (int64_t)(lo * stride);
      positioned = false;
      count = hi - lo;
      bytes = count * stride;
      got = 0;
      loan = NULL;
   }
   if (!(buf = (uint8_t*)malloc((size_t)bytes)))
      return -1;
   if (got)
      memcpy(buf, loan, (size_t)got);
   if (index_read(fd, buf + got, (size_t)bytes - (size_t)got,
            start + got, positioned))
      rv = binsearch(buf, key, count, width, offset);
   free(buf);
   return rv;
}

int libretrodb_find_entry(libretrodb_t *db, const char *index_name,
      const void *key, struct rmsgpack_dom_value *out)
{
   libretrodb_index_t idx;
   uint64_t offset;
   if (!db || !index_name || !key || !out ||
         libretrodb_find_index(db, index_name, &idx) < 0 ||
         index_search(db->fd, &idx, key, &offset) < 0 ||
         offset < db->root + sizeof(libretrodb_header_t) ||
         offset >= db->first_index_offset ||
         intfstream_seek(db->fd, (int64_t)offset,
            RETRO_VFS_SEEK_POSITION_START) < 0)
      return -1;
   return rmsgpack_dom_read(db->fd, out);
}

/**
 * libretrodb_cursor_reset:
 * @cursor              : Handle to database cursor.
 *
 * Resets cursor.
 *
 * Returns: ???.
 **/
int libretrodb_cursor_reset(libretrodb_cursor_t *cursor)
{
   cursor->eof = 0;
   return (int)intfstream_seek(cursor->fd,
         (ssize_t)(cursor->db->root + sizeof(libretrodb_header_t)),
         RETRO_VFS_SEEK_POSITION_START);
}

/* Maximum number of map fields in a single record for the
 * fast path. Typical .rdb records have 10-15 fields. */
#define CURSOR_MAX_MAP_FIELDS    24

struct libretrodb_scan
{
   intfstream_t *fd;
   const char   *field;
   const char   *field2;
   const char   *aux_field;
   const char   *name_field;
   size_t        field_len;
   size_t        field2_len;
   size_t        aux_len;
   size_t        name_len;
   uint64_t      count;   /* the metadata's; 0 for a legacy file */
   uint64_t      records;
};

libretrodb_scan_t *libretrodb_scan_begin(libretrodb_t *db,
      const char *field, const char *field2, const char *aux_field,
      const char *name_field)
{
   libretrodb_scan_t *scan;

   if (!db || !db->path || !*db->path)
      return NULL;
   if (!(scan = (libretrodb_scan_t*)calloc(1, sizeof(*scan))))
      return NULL;

   if (field && *field)
      scan->field_len  = strlen(field);
   if (field2 && *field2)
      scan->field2_len = strlen(field2);
   if (aux_field && *aux_field)
      scan->aux_len    = strlen(aux_field);
   if (name_field && *name_field)
      scan->name_len   = strlen(name_field);
   scan->field     = field;
   scan->field2    = field2;
   scan->aux_field = aux_field;
   scan->name_field = name_field;
   scan->count     = db->count;

   if (!scan->field_len && !scan->field2_len)
   {
      free(scan);
      return NULL;
   }

   if (!(scan->fd = intfstream_open_buffered(db->path,
               LIBRETRODB_WINDOW_SIZE)))
      if (!(scan->fd = intfstream_open_file(db->path,
                  RETRO_VFS_FILE_ACCESS_READ,
                  RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      {
         free(scan);
         return NULL;
      }

   if (intfstream_seek(scan->fd,
            (int64_t)(db->root + sizeof(libretrodb_header_t)),
            RETRO_VFS_SEEK_POSITION_START) < 0)
   {
      libretrodb_scan_end(scan);
      return NULL;
   }
   return scan;
}

void libretrodb_scan_end(libretrodb_scan_t *scan)
{
   if (!scan)
      return;
   intfstream_close(scan->fd);
   free(scan->fd);
   free(scan);
}

/* One record of the index walk: the fields it reports, first of each */
typedef struct libretrodb_scan_record
{
   const libretrodb_scan_t *scan;
   uint8_t  key_val[LIBRETRODB_MAX_KEY_SIZE];
   uint8_t  key2_val[LIBRETRODB_MAX_KEY_SIZE];
   char     name_val[LIBRETRODB_MAX_KEY_SIZE];
   uint64_t key_val_len;
   uint64_t key2_val_len;
   uint64_t name_val_len;
   uint64_t aux_val;
   int      want;   /* which field the key just asked about names */
   int      have_key;
   int      have_key2;
   int      have_name;
   int      have_aux;
} libretrodb_scan_record_t;

enum
{
   LIBRETRODB_SCAN_KEY = 1,
   LIBRETRODB_SCAN_KEY2,
   LIBRETRODB_SCAN_NAME,
   LIBRETRODB_SCAN_AUX
};

static int libretrodb_scan_want(void *ud, const char *key, size_t key_len)
{
   libretrodb_scan_record_t *r = (libretrodb_scan_record_t*)ud;
   const libretrodb_scan_t *sc = r->scan;
   if (     sc->field_len && !r->have_key && key_len == sc->field_len
         && !memcmp(key, sc->field, key_len))
      r->want = LIBRETRODB_SCAN_KEY;
   else if (sc->field2_len && !r->have_key2 && key_len == sc->field2_len
         && !memcmp(key, sc->field2, key_len))
      r->want = LIBRETRODB_SCAN_KEY2;
   else if (sc->name_len && !r->have_name && key_len == sc->name_len
         && !memcmp(key, sc->name_field, key_len))
      r->want = LIBRETRODB_SCAN_NAME;
   else if (sc->aux_len && !r->have_aux && key_len == sc->aux_len
         && !memcmp(key, sc->aux_field, key_len))
      r->want = LIBRETRODB_SCAN_AUX;
   else
      return 0;
   return 1;
}

/* A field the walk reports: read in place. Not binary (or not a
 * string, or not unsigned), or wider than any key indexed: stepped
 * over, as if the record lacked it */
static int libretrodb_scan_take(void *ud, const char *key, size_t key_len,
      rmsgpack_reader_t *rd)
{
   libretrodb_scan_record_t *r = (libretrodb_scan_record_t*)ud;
   int rv;
   (void)key;
   (void)key_len;
   switch (r->want)
   {
      case LIBRETRODB_SCAN_KEY:
         if ((rv = rmsgpack_reader_bin(rd, r->key_val, sizeof(r->key_val),
                  &r->key_val_len)) == 0)
            r->have_key = 1;
         break;
      case LIBRETRODB_SCAN_KEY2:
         if ((rv = rmsgpack_reader_bin(rd, r->key2_val,
                  sizeof(r->key2_val), &r->key2_val_len)) == 0)
            r->have_key2 = 1;
         break;
      case LIBRETRODB_SCAN_NAME:
         if ((rv = rmsgpack_reader_str(rd, r->name_val,
                  sizeof(r->name_val), &r->name_val_len)) == 0)
            r->have_name = 1;
         break;
      default:
         if ((rv = rmsgpack_reader_uint(rd, &r->aux_val)) == 0)
            r->have_aux = 1;
         break;
   }
   return rv < 0 ? -1 : 0;
}

int libretrodb_scan_step(libretrodb_scan_t *scan, unsigned max_records,
      libretrodb_scan2_cb cb, void *ctx)
{
   unsigned n;

   if (!scan || !cb)
      return -1;

   /* Every record is read from its start to its end, over the window
    * the stream lends, so the stream's position is all that carries
    * over to the next call. */
   for (n = 0; n < max_records; n++)
   {
      libretrodb_scan_record_t r;
      int64_t record_start = intfstream_tell(scan->fd);
      int     stop         = 0;

      if (record_start < 0)
         return -1;

      r.scan      = scan;
      r.have_key  = 0;
      r.have_key2 = 0;
      r.have_name = 0;
      r.have_aux  = 0;
      switch (rmsgpack_read_map_select(scan->fd, ~(uint64_t)0,
               libretrodb_scan_want, libretrodb_scan_take, &r))
      {
         case 0:
            break;
         case 1:   /* nil sentinel: end of records */
            return 0;
         default:  /* not a map, or a read error */
            return -1;
      }
      scan->records++;

      /* A record carrying the companion field but not the key is still
       * reported, with a zero-length key, so a caller accumulating
       * something over the companion - a size range, say - sees every
       * record rather than only the ones it can index.  Reporting only
       * on the key gave a range narrower than the data, which is the
       * wrong direction for a range used to decide what to skip. */
      if (r.have_key || r.have_key2 || r.have_name || r.have_aux)
      {
         int64_t resume = intfstream_tell(scan->fd);

         if (cb(ctx, r.have_key ? r.key_val : NULL,
                  r.have_key ? (size_t)r.key_val_len : 0,
                  r.have_key2 ? r.key2_val : NULL,
                  r.have_key2 ? (size_t)r.key2_val_len : 0,
                  r.have_name ? r.name_val : NULL,
                  r.have_name ? (size_t)r.name_val_len : 0,
                  (uint64_t)record_start, r.have_aux ? &r.aux_val : NULL))
            stop = 1;

         if (resume < 0
               || intfstream_seek(scan->fd, resume,
                  RETRO_VFS_SEEK_POSITION_START) < 0)
            return -1;
         if (stop)
            return 0;
      }
   }
   return 1;
}

bool libretrodb_scan_complete(const libretrodb_scan_t *scan)
{
   return scan && scan->records == scan->count;
}

/**
 * libretrodb_read_at:
 *
 * Read the record beginning at @offset, which must have come from
 * libretrodb_scan_step().  Lets a caller that kept only offsets
 * fetch a record without walking to it.
 */
int libretrodb_read_at(libretrodb_t *db, uint64_t offset,
      struct rmsgpack_dom_value *out)
{
   intfstream_t *fd;
   int rv = -1;

   if (!db || !db->path || !*db->path || !out)
      return -1;

   if (!(fd = intfstream_open_buffered(db->path, LIBRETRODB_WINDOW_SIZE)))
      if (!(fd = intfstream_open_file(db->path,
                  RETRO_VFS_FILE_ACCESS_READ,
                  RETRO_VFS_FILE_ACCESS_HINT_NONE)))
         return -1;

   if (intfstream_seek(fd, (int64_t)offset,
            RETRO_VFS_SEEK_POSITION_START) >= 0)
      rv = (rmsgpack_dom_read(fd, out) < 0) ? -1 : 0;

   intfstream_close(fd);
   free(fd);
   return rv;
}

int libretrodb_cursor_read_string_field(libretrodb_cursor_t *cursor,
      const char *field, char **out)
{
   return libretrodb_cursor_read_string_field_len(cursor, field, strlen(field), out);
}

int libretrodb_cursor_read_string_field_len(libretrodb_cursor_t *cursor,
      const char *field, size_t field_len, char **out)
{
   *out = NULL;
   if (cursor->eof)
      return EOF;

   /* A query reads the record whole */
   if (cursor->query)
   {
      struct rmsgpack_dom_value item;
      uint32_t i;
      int rv = libretrodb_cursor_read_item(cursor, &item);
      if (rv != 0)
         return rv;
      if (item.type == RDT_MAP)
         for (i = 0; i < item.val.map.len; i++)
         {
            struct rmsgpack_dom_value *k = &item.val.map.items[i].key;
            struct rmsgpack_dom_value *v = &item.val.map.items[i].value;
            if (     k->type == RDT_STRING
                  && k->val.string.len == field_len
                  && !memcmp(k->val.string.buff, field, field_len)
                  && v->type == RDT_STRING
                  && v->val.string.buff
                  && *v->val.string.buff)
            {
               *out = strdup(v->val.string.buff);
               break;
            }
         }
      rmsgpack_dom_value_free(&item);
      return 0;
   }

   return libretrodb_cursor_read_string_field_pool(cursor, field, field_len,
         out, NULL);
}

int libretrodb_cursor_read_string_field_pool(libretrodb_cursor_t *cursor,
      const char *field, size_t field_len, char **out,
      struct rmsgpack_string_pool **pool)
{
   *out = NULL;
   if (cursor->eof)
      return EOF;
   if (cursor->query)
      return -1;
   switch (rmsgpack_read_string_field_pool(cursor->fd, field, field_len, out, pool))
   {
      case 1:
         cursor->eof = 1;
         return EOF;
      case -1:
         return -1;
      default:
         break;
   }
   return 0;
}

/* The query's fields, for the record walk: up to this many by name
 * here, past it by asking the query */
#define LIBRETRODB_SELECT_MAX_FIELDS 8

typedef struct libretrodb_cursor_select
{
   libretrodb_query_t *query;
   const char *names[LIBRETRODB_SELECT_MAX_FIELDS];
   uint32_t lens[LIBRETRODB_SELECT_MAX_FIELDS];
   int num_qfields;
   int conditions_met;
   int rejected;
} libretrodb_cursor_select_t;

/* Whether the query names @key: what libretrodb_query_eval_field()
 * says with no value, without a call per key */
static int libretrodb_select_want(void *ud, const char *key, size_t key_len)
{
   libretrodb_cursor_select_t *sel = (libretrodb_cursor_select_t*)ud;
   int i;
   if (sel->num_qfields > LIBRETRODB_SELECT_MAX_FIELDS)
      return libretrodb_query_eval_field(sel->query, key,
            (uint32_t)key_len, NULL) == 1;
   for (i = 0; i < sel->num_qfields; i++)
      if (     sel->lens[i] == key_len
            && !memcmp(sel->names[i], key, key_len))
         return 1;
   return 0;
}

/* A field the query names: its value evaluated. 1 once the record is
 * decided either way, so the rest of it is stepped over */
static int libretrodb_select_take(void *ud, const char *key, size_t key_len,
      rmsgpack_reader_t *rd)
{
   libretrodb_cursor_select_t *sel = (libretrodb_cursor_select_t*)ud;
   struct rmsgpack_dom_value field_val;
   int eval_result;
   if (rmsgpack_dom_read_from(rd, &field_val) < 0)
      return -1;
   eval_result = libretrodb_query_eval_field(sel->query, key,
         (uint32_t)key_len, &field_val);
   rmsgpack_dom_value_free(&field_val);
   if (eval_result == 0)
   {
      /* Condition failed - reject this record */
      sel->rejected = 1;
      return 1;
   }
   /* All conditions satisfied: the remaining fields are not
    * query-relevant */
   if (eval_result == 1 && ++sel->conditions_met >= sel->num_qfields)
      return 1;
   return 0;
}

int libretrodb_cursor_read_item(libretrodb_cursor_t *cursor,
      struct rmsgpack_dom_value *out)
{
   int rv;

   if (cursor->eof)
      return EOF;

   /* If no query is active, use the original full-DOM path */
   if (!cursor->query)
   {
      if ((rv = rmsgpack_dom_read(cursor->fd, out)) < 0)
         return rv;
      if (out->type == RDT_NULL)
      {
         cursor->eof = 1;
         return EOF;
      }
      return 0;
   }

   /* --- Fast path: field-level scan + inline evaluation --- */
   {
      libretrodb_cursor_select_t sel;

      sel.query       = cursor->query;
      sel.num_qfields = libretrodb_query_get_filter_fields(
            cursor->query, sel.names, sel.lens,
            LIBRETRODB_SELECT_MAX_FIELDS);

      /* If we can't extract field names (non-table query),
       * fall back to the full DOM path */
      if (sel.num_qfields <= 0)
         goto slow_path;

      for (;;)
      {
         /* Remember where this record starts so we can rewind
          * if the query matches */
         int64_t record_start = intfstream_tell(cursor->fd);
         if (record_start < 0)
            return -1;

         /* Each field is read over the stream's window: the keys
          * the query names have their values parsed and evaluated
          * inline, the rest are stepped over */
         sel.conditions_met = 0;
         sel.rejected       = 0;
         switch (rmsgpack_read_map_select(cursor->fd,
                  CURSOR_MAX_MAP_FIELDS, libretrodb_select_want,
                  libretrodb_select_take, &sel))
         {
            case 1:
               /* nil sentinel - end of records */
               cursor->eof = 1;
               return EOF;
            case 2:
               /* Not a map, or too many fields for the fast path:
                * this one record the slow way, then on as before */
               intfstream_seek(cursor->fd, record_start,
                     RETRO_VFS_SEEK_POSITION_START);
               goto slow_path_single;
            case 0:
               break;
            default:
               return -1;
         }

         /* Reject: all conditions not met, or explicit mismatch */
         if (sel.rejected || sel.conditions_met < sel.num_qfields)
         {
            /* A sparse query passes over most of the database: a
             * caller with a budget gets the call back between them */
            if (     cursor->budget_cb
                  && !cursor->budget_cb(cursor->budget_ud))
               return LIBRETRODB_CURSOR_YIELD;
            continue;
         }

         /* Match! Rewind and do a full DOM parse so the caller
          * gets the complete record */
         intfstream_seek(cursor->fd, record_start,
               RETRO_VFS_SEEK_POSITION_START);

         if ((rv = rmsgpack_dom_read(cursor->fd, out)) < 0)
            return rv;

         return 0;
      }
   }

slow_path:
   /* Original full-DOM path — used when no query, or when the query
    * structure isn't a simple table filter */
   for (;;)
   {
slow_path_single:
      if ((rv = rmsgpack_dom_read(cursor->fd, out)) < 0)
         return rv;

      if (out->type == RDT_NULL)
      {
         cursor->eof = 1;
         return EOF;
      }

      if (cursor->query)
      {
         if (!libretrodb_query_filter(cursor->query, out))
         {
            rmsgpack_dom_value_free(out);
            if (     cursor->budget_cb
                  && !cursor->budget_cb(cursor->budget_ud))
               return LIBRETRODB_CURSOR_YIELD;
            continue;
         }
      }

      return 0;
   }
}

/**
 * libretrodb_cursor_close:
 * @cursor              : Handle to database cursor.
 *
 * Closes cursor and frees up allocated memory.
 **/
void libretrodb_cursor_close(libretrodb_cursor_t *cursor)
{
   if (!cursor)
      return;

   /* See libretrodb_close: intfstream_close does not free the
    * struct.  Match the convention. */
   if (cursor->fd)
   {
      intfstream_close(cursor->fd);
      free(cursor->fd);
   }

   if (cursor->query)
      libretrodb_query_free(cursor->query);

   cursor->is_valid = 0;
   cursor->eof      = 1;
   cursor->fd       = NULL;
   cursor->db       = NULL;
   cursor->query    = NULL;
}

/**
 * libretrodb_cursor_open:
 * @db                  : Handle to database.
 * @cursor              : Handle to database cursor.
 * @q                   : Query to execute.
 *
 * Opens cursor to database based on query @q.
 *
 * Returns: 0 if successful, otherwise negative.
 **/
int libretrodb_cursor_open(libretrodb_t *db,
      libretrodb_cursor_t *cursor,
      libretrodb_query_t *q)
{
   intfstream_t *fd = NULL;

   if (!db || !db->path || !*db->path)
      return -1;

   /* Walking the record stream is what a content scan spends its time
    * on, and most of that is the per-read trip through
    * filestream/VFS/fread rather than parsing.  A sliding window turns
    * those reads into a memcpy while keeping the resident cost fixed
    * at LIBRETRODB_WINDOW_SIZE instead of the size of the database. */
   if (!(fd = intfstream_open_buffered(db->path, LIBRETRODB_WINDOW_SIZE)))
      if (!(fd = intfstream_open_file(db->path,
                  RETRO_VFS_FILE_ACCESS_READ,
                  RETRO_VFS_FILE_ACCESS_HINT_NONE)))
         return -1;

   cursor->fd       = fd;
   cursor->db       = db;
   cursor->is_valid = 1;
   libretrodb_cursor_reset(cursor);
   cursor->query    = q;

   if (q)
   {
      libretrodb_query_inc_ref(q);
      /* min()/max() accumulate across the rows a cursor yields, so
       * their state belongs to the walk, not to the compiled query.
       * Reset it here as well as at compile time: a query outlives
       * the cursor that references it, and a second walk over the
       * same query used to inherit the first walk's extreme. */
      libretrodb_query_reset_accumulator(q);
   }

   return 0;
}

/* Each temporary entry carries key_size - 1 so qsort needs no global
 * comparator state. Strip that byte before writing the index. */
static int index_compare(const void *a, const void *b)
{
   const uint8_t *key = (const uint8_t*)a;
   return memcmp(key + 1, (const uint8_t*)b + 1, key[0] + 1);
}

int libretrodb_create_index(libretrodb_t *db,
      const char *name, const char *field_name)
{
   struct rmsgpack_dom_value key, item;
   libretrodb_cursor_t cur = {0};
   uint8_t *entries = NULL;
   size_t count = 0, capacity = 0, width = 0, stride = 0, i;
   int64_t start;
   int rval = -1;
   bool sorted = true;
   libretrodb_index_t idx;

   if (!name || !*name || strlen(name) >= sizeof(idx.name) || !field_name)
      return -1;
   switch (libretrodb_find_index(db, name, &idx))
   {
      case 0:
         return 1;
      case -1:
         break;
      default:
         return -1;
   }
   if (!db->can_write || !db->first_index_offset ||
         libretrodb_cursor_open(db, &cur, NULL) != 0)
      return -1;

   key.type            = RDT_STRING;
   key.val.string.len  = (uint32_t)strlen(field_name);
   key.val.string.buff = (char*)field_name;
   item.type           = RDT_NULL;

   for (;;)
   {
      struct rmsgpack_dom_value *field;
      uint8_t *entry;
      int64_t pos = intfstream_tell(cur.fd);
      if (pos < 0)
         goto clean;
      if (libretrodb_cursor_read_item(&cur, &item) != 0)
         break;
      if (item.type != RDT_MAP)
         goto clean;
      field = rmsgpack_dom_value_map_value(&item, &key);
      if (field)
      {
         if (field->type != RDT_BINARY || !field->val.binary.len ||
               field->val.binary.len > LIBRETRODB_MAX_KEY_SIZE ||
               (width && width != field->val.binary.len))
            goto clean;
         width  = field->val.binary.len;
         stride = 1 + width + sizeof(uint64_t);
         if (count == capacity)
         {
            size_t next = capacity ? capacity * 2 : 32;
            uint8_t *grown;
            if (next <= capacity || next > SIZE_MAX / stride ||
                  !(grown = (uint8_t*)realloc(entries, next * stride)))
               goto clean;
            entries = grown;
            capacity = next;
         }
         entry = entries + count * stride;
         entry[0] = (uint8_t)(width - 1);
         memcpy(entry + 1, field->val.binary.buff, width);
         memcpy(entry + 1 + width, &pos, sizeof(pos));
         if (sorted && count && index_compare(entry - stride, entry) >= 0)
            sorted = false;
         count++;
      }
      rmsgpack_dom_value_free(&item);
   }
   if (!cur.eof || !count)
      goto clean;

   if (!sorted)
      qsort(entries, count, stride, index_compare);
   for (i = 0; i < count; i++)
   {
      uint8_t *entry = entries + i * stride;
      uint8_t *dst   = entries + i * (stride - 1);
      if (!sorted && i && !memcmp(dst - (stride - 1), entry + 1, width))
         goto clean;
      memmove(dst, entry + 1, stride - 1);
   }

   if (intfstream_seek(db->fd, 0, RETRO_VFS_SEEK_POSITION_END) < 0 ||
         (start = intfstream_tell(db->fd)) < 0)
      goto clean;
   idx.next = count * (stride - 1);
   if (rmsgpack_write_map_header(db->fd, 4) < 0 ||
         rmsgpack_write_string(db->fd, "name", 4) < 0 ||
         rmsgpack_write_string(db->fd, name, (uint32_t)strlen(name)) < 0 ||
         rmsgpack_write_string(db->fd, "key_size", 8) < 0 ||
         rmsgpack_write_uint(db->fd, width) < 0 ||
         rmsgpack_write_string(db->fd, "next", 4) < 0 ||
         rmsgpack_write_uint(db->fd, idx.next) < 0 ||
         rmsgpack_write_string(db->fd, "count", 5) < 0 ||
         rmsgpack_write_uint(db->fd, count) < 0 ||
         !libretrodb_write_all(db->fd, entries, (size_t)idx.next) ||
         intfstream_flush(db->fd) != 0)
   {
      /* Best effort on filesystems that support truncation. */
      intfstream_truncate(db->fd, (uint64_t)start);
      goto clean;
   }
   rval = 0;
clean:
   rmsgpack_dom_value_free(&item);
   free(entries);
   libretrodb_cursor_close(&cur);
   return rval;
}

libretrodb_cursor_t *libretrodb_cursor_new(void)
{
   libretrodb_cursor_t *dbc = (libretrodb_cursor_t*)
      malloc(sizeof(*dbc));

   if (!dbc)
      return NULL;

   dbc->is_valid            = 0;
   dbc->fd                  = NULL;
   dbc->eof                 = 0;
   dbc->query               = NULL;
   dbc->db                  = NULL;
   /* No budget until one is set: a query read before
    * libretrodb_cursor_set_budget() called whatever was here */
   dbc->budget_cb           = NULL;
   dbc->budget_ud           = NULL;

   return dbc;
}

void libretrodb_cursor_free(libretrodb_cursor_t *dbc)
{
   if (dbc)
      free(dbc);
}

libretrodb_t *libretrodb_new(void)
{
   libretrodb_t *db = (libretrodb_t*)malloc(sizeof(*db));

   if (!db)
      return NULL;

   db->fd                 = NULL;
   db->root               = 0;
   db->count              = 0;
   db->first_index_offset = 0;
   db->path               = NULL;

   return db;
}

void libretrodb_free(libretrodb_t *db)
{
   if (db)
      free(db);
}

/* Accessor for query.c, which owns the formatting but not the
 * storage.  Returns NULL when there is no db handle to borrow from;
 * the caller then falls back to a fixed message. */
char *libretrodb_query_err_buf(libretrodb_t *db, size_t *len)
{
   if (!db)
      return NULL;
   if (len)
      *len = sizeof(db->query_err);
   return db->query_err;
}
