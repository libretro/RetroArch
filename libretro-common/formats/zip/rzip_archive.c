/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rzip_archive.c).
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

/*
 * What it implements: ZIP/ZIP64 central-directory reads and
 * stored/deflated member extraction from memory or positioned reads.
 *
 * What it does not implement: ZIP writing, encrypted members, multi-
 * disk archives or compression methods other than stored/deflate.
 */

#include <stdlib.h>
#include <string.h>

#include <encodings/crc32.h>
#include <encodings/deflate.h>
#include <retro_atomic.h>
#include <zip/rzip_archive.h>

#define SIG_LOCAL        0x04034b50u
#define SIG_CENTRAL      0x02014b50u
#define SIG_EOCD         0x06054b50u
#define SIG_EOCD64       0x06064b50u
#define SIG_EOCD64_LOC   0x07064b50u

#define EOCD_LEN         22
#define EOCD_MAX_TAIL    (EOCD_LEN + 0xffff)   /* a comment may follow */
/* Read first through the callback, on the stack: an archive with no
 * comment, or a short one, ends its record within it, and only a
 * longer comment costs the read of the whole possible tail. */
#define EOCD_PROBE_TAIL  1024
#define CENTRAL_LEN      46
#define LOCAL_LEN        30
#define EXTRA_ZIP64      0x0001
/* In data_off of a member of an archive read through the callback
 * whose local header has not been read yet: data_off then holds the
 * local header's offset. Only the metadata accessor skips location. */
#define RZIP_UNLOCATED   ((uint64_t)1 << 63)

/* Compressed input is pulled in pieces of this size when the archive is
 * read through the callback; it is the inflater's window, not a limit
 * on member size. */
#define READ_CHUNK       (64 * 1024)
/* A member compressed to no more than this is inflated from the stack
 * when read through the callback, in one read. rzip_inflate() is
 * reached from task threads, which have 8 KiB of stack on PSP and GX:
 * its frame stays under tools/stack_budget.py's 2048 bytes. */
#define READ_CHUNK_STACK 1536

struct rzip_archive
{
   const uint8_t *data;
   rzip_read_t    read_cb;
   rzip_view_t    view_cb;
   void          *ud;
   rzip_entry_t  *entries;
   retro_atomic_int_t *located;
   char          *names;
   uint64_t       len;
   uint32_t       num_entries;
   uint64_t       directory_offset;
   uint64_t       data_start; /* absolute start of the supplied bytes */
};

static uint32_t rzip_rd16(const uint8_t *p)
{
   return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t rzip_rd32(const uint8_t *p)
{
   return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rzip_rd64(const uint8_t *p)
{
   return (uint64_t)rzip_rd32(p) | ((uint64_t)rzip_rd32(p + 4) << 32);
}

/* [off, off + n) of the archive: in place from memory, or read into
 * @buf. NULL when the range is outside the archive or the read fails. */
static const uint8_t *rzip_bytes(const rzip_archive_t *a, uint64_t off,
      size_t n, uint8_t *buf)
{
   if (off < a->data_start || off > a->len || n > a->len - off)
      return NULL;
   if (a->data)
      return a->data + (size_t)(off - a->data_start);
   if (a->view_cb)
   {
      const uint8_t *view = a->view_cb(a->ud, off, n);
      if (view)
         return view;
   }
   if (!buf || !a->read_cb || a->read_cb(a->ud, off, buf, n) != (int64_t)n)
      return NULL;
   return buf;
}

/* Looks for the end-of-central-directory record in @tail, the last
 * @tail_len bytes of the archive, honouring the zip64 record when the
 * 32-bit one defers to it. RZIP_ERROR_DATA when @tail holds none. The
 * scan runs from the end, so a shorter tail finds the record a longer
 * one would, when it holds it. */
static int rzip_scan_tail(rzip_archive_t *a, const uint8_t *tail,
      size_t tail_len, uint64_t *cd_off, uint64_t *cd_size,
      uint64_t *cd_count)
{
   uint64_t tail_off = a->len - tail_len;
   size_t   i;

   for (i = tail_len - EOCD_LEN + 1; i-- > 0; )
   {
      const uint8_t *e = tail + i;
      uint64_t       eocd_off;

      if (rzip_rd32(e) != SIG_EOCD)
         continue;
      /* the comment must fit between the record and the end */
      if (rzip_rd16(e + 20) > tail_len - EOCD_LEN - i)
         continue;

      eocd_off  = tail_off + i;
      *cd_count = rzip_rd16(e + 10);
      *cd_size  = rzip_rd32(e + 12);
      *cd_off   = rzip_rd32(e + 16);

      if ((*cd_count == 0xffff || *cd_size == 0xffffffffu
               || *cd_off == 0xffffffffu) && eocd_off >= 20)
      {
         uint8_t        loc_buf[20];
         uint8_t        rec_buf[56];
         const uint8_t *loc;
         const uint8_t *rec;

         if (!(loc = rzip_bytes(a, eocd_off - 20, 20, loc_buf))
               || rzip_rd32(loc) != SIG_EOCD64_LOC)
            return RZIP_OK;
         if (!(rec = rzip_bytes(a, rzip_rd64(loc + 8), 56, rec_buf))
               || rzip_rd32(rec) != SIG_EOCD64)
            return RZIP_OK;
         *cd_count = rzip_rd64(rec + 32);
         *cd_size  = rzip_rd64(rec + 40);
         *cd_off   = rzip_rd64(rec + 48);
      }
      return RZIP_OK;
   }
   return RZIP_ERROR_DATA;
}

/* Finds the end-of-central-directory record. In memory the whole
 * possible tail is scanned in place; through the callback a short
 * probe is read first, and the whole tail only when it falls short. */
static int rzip_find_directory(rzip_archive_t *a, uint64_t *cd_off,
      uint64_t *cd_size, uint64_t *cd_count)
{
   uint8_t        probe_buf[EOCD_PROBE_TAIL];
   uint8_t       *tail_buf = NULL;
   const uint8_t *tail;
   size_t         tail_len;
   uint64_t       available = a->len - a->data_start;
   int            res;

   if (available < EOCD_LEN)
      return RZIP_ERROR_DATA;
   tail_len = available < EOCD_MAX_TAIL
         ? (size_t)available : EOCD_MAX_TAIL;

   if (a->data)
      return rzip_scan_tail(a, a->data + (size_t)(available - tail_len),
            tail_len, cd_off, cd_size, cd_count);

   if (tail_len > EOCD_PROBE_TAIL)
   {
      if (!(tail = rzip_bytes(a, a->len - EOCD_PROBE_TAIL,
                  EOCD_PROBE_TAIL, probe_buf)))
         return RZIP_ERROR_IO;
      if ((res = rzip_scan_tail(a, tail, EOCD_PROBE_TAIL,
                  cd_off, cd_size, cd_count)) == RZIP_OK)
         return RZIP_OK;
   }
   else
      tail_buf = probe_buf;

   if (!tail_buf && !(tail_buf = (uint8_t*)malloc(tail_len)))
      return RZIP_ERROR_MEM;
   if (!(tail = rzip_bytes(a, a->len - tail_len, tail_len, tail_buf)))
      res = RZIP_ERROR_IO;
   else
      res = rzip_scan_tail(a, tail, tail_len, cd_off, cd_size, cd_count);
   if (tail_buf != probe_buf)
      free(tail_buf);
   return res;
}

/* The zip64 extra field carries, in this order, only the fields whose
 * 32-bit slots are saturated. */
static void rzip_parse_zip64(const uint8_t *extra, size_t extra_len,
      uint64_t *size, uint64_t *csize, uint64_t *local)
{
   while (extra_len >= 4)
   {
      size_t flen = rzip_rd16(extra + 2);

      if (flen > extra_len - 4)
         return;
      if (rzip_rd16(extra) == EXTRA_ZIP64)
      {
         const uint8_t *q   = extra + 4;
         const uint8_t *end = q + flen;

         if (*size == 0xffffffffu && end - q >= 8)
         {
            *size = rzip_rd64(q);
            q    += 8;
         }
         if (*csize == 0xffffffffu && end - q >= 8)
         {
            *csize = rzip_rd64(q);
            q     += 8;
         }
         if (*local == 0xffffffffu && end - q >= 8)
            *local = rzip_rd64(q);
         return;
      }
      extra     += 4 + flen;
      extra_len -= 4 + flen;
   }
}

/* A member's data follows its local header, whose name and extra
 * fields need not be the central directory's. A member whose local
 * header cannot be read keeps data_off at the end of the archive, so
 * no range can be served from it. */
static void rzip_locate(rzip_archive_t *a, rzip_entry_t *e, uint64_t local)
{
   uint8_t        hdr_buf[LOCAL_LEN];
   const uint8_t *hdr = rzip_bytes(a, local, LOCAL_LEN, hdr_buf);

   e->data_off = a->len;
   if (hdr && rzip_rd32(hdr) == SIG_LOCAL)
      e->data_off = local + LOCAL_LEN + rzip_rd16(hdr + 26) + rzip_rd16(hdr + 28);
}

/* Member @index, located. Through the callback a member's local header
 * is read the first time the member is asked for rather than at open,
 * so opening an archive of thousands of members to reach one reads the
 * directory and that one header, not a header per member. */
static rzip_entry_t *rzip_entry_at(const rzip_archive_t *a, uint32_t index)
{
   /* The table is the archive's own, allocated by it */
   rzip_entry_t *e = (rzip_entry_t*)&a->entries[index];
   if (a->located)
   {
      retro_atomic_int_t *state = a->located + index;
      if (retro_atomic_load_acquire_int(state) != 2)
      {
         /* Resolve outside the publication step. Concurrent readers
          * may fault the same page, but never spin on file I/O. */
         rzip_entry_t tmp;
         rzip_locate((rzip_archive_t*)a, &tmp, e->local_off);
         if (retro_atomic_cas_int(state, 0, 1))
         {
            e->data_off = tmp.data_off;
            retro_atomic_store_release_int(state, 2);
         }
         else
            while (retro_atomic_load_acquire_int(state) != 2) {}
      }
   }
   else if (e->data_off & RZIP_UNLOCATED)
      rzip_locate((rzip_archive_t*)a, e, e->data_off & ~RZIP_UNLOCATED);
   return e;
}

static int rzip_open_internal(rzip_archive_t **out, const uint8_t *data,
      uint64_t len, rzip_read_t read_cb, void *ud, bool lazy, rzip_view_t view_cb,
      uint64_t data_start)
{
   rzip_archive_t *a;
   uint8_t        *cd_buf = NULL;
   const uint8_t  *cd;
   const uint8_t  *p;
   uint64_t        cd_off, cd_size, cd_count;
   size_t          name_bytes = 0;
   uint32_t        n = 0, i;
   char           *name_out;
   int             res;

   if (!out || (!data && !read_cb))
      return RZIP_ERROR_PARAM;
   *out = NULL;

   if (!(a = (rzip_archive_t*)calloc(1, sizeof(*a))))
      return RZIP_ERROR_MEM;
   a->data    = data;
   a->read_cb = read_cb;
   a->view_cb = view_cb;
   a->ud      = ud;
   a->len     = len;
   a->data_start = data_start;

   if ((res = rzip_find_directory(a, &cd_off, &cd_size, &cd_count)) != RZIP_OK)
      goto fail;

   res = RZIP_ERROR_DATA;
   if (cd_size > (uint64_t)((size_t)-1) - 1 || cd_count > 0x7fffffffu)
      goto fail;
   cd = rzip_bytes(a, cd_off, (size_t)cd_size, NULL);
   if (!cd && !read_cb)
      goto fail;
   if (!cd && !(cd_buf = (uint8_t*)malloc((size_t)cd_size + 1)))
   {
      res = RZIP_ERROR_MEM;
      goto fail;
   }
   if (!cd && !(cd = rzip_bytes(a, cd_off, (size_t)cd_size, cd_buf)))
   {
      res = RZIP_ERROR_IO;
      goto fail;
   }

   /* Count the records that fit and size the name pool. Add lengths in
    * the directory size type so a record cannot wrap a 32-bit offset. */
   for (p = cd; (uint64_t)(size_t)(p - cd) + CENTRAL_LEN <= cd_size
         && n < cd_count; n++)
   {
      size_t vlen;

      if (rzip_rd32(p) != SIG_CENTRAL)
         break;
      vlen = rzip_rd16(p + 28) + rzip_rd16(p + 30) + rzip_rd16(p + 32);
      if ((uint64_t)(size_t)(p - cd) + CENTRAL_LEN + vlen > cd_size)
         break;
      name_bytes += rzip_rd16(p + 28) + 1;
      p          += CENTRAL_LEN + vlen;
   }

   res = RZIP_ERROR_MEM;
   /* The parse loop initializes every entry and lazy location flag. */
   if ((n && (size_t)-1 / n < sizeof(*a->entries))
         || !(a->entries = (rzip_entry_t*)malloc((n ? n : 1) * sizeof(*a->entries))))
      goto fail;
   if (!(a->names = (char*)malloc(name_bytes ? name_bytes : 1)))
      goto fail;
   a->num_entries = n;
   if (lazy && n && ((size_t)-1 / n < sizeof(*a->located)
         || !(a->located = (retro_atomic_int_t*)malloc(n * sizeof(*a->located)))))
      goto fail;

   name_out = a->names;
   for (i = 0, p = cd; i < n; i++)
   {
      rzip_entry_t *e         = &a->entries[i];
      size_t        name_len  = rzip_rd16(p + 28);
      size_t        extra_len = rzip_rd16(p + 30);
      uint64_t size, csize, local;

      /* Two fixed copies cover common asset names without reading
       * outside the name, even when the ranges overlap. */
      if (name_len >= 32 && name_len <= 64)
      {
         memcpy(name_out, p + CENTRAL_LEN, 32);
         memcpy(name_out + name_len - 32, p + CENTRAL_LEN + name_len - 32, 32);
      }
      else if (name_len >= 16 && name_len < 32)
      {
         memcpy(name_out, p + CENTRAL_LEN, 16);
         memcpy(name_out + name_len - 16, p + CENTRAL_LEN + name_len - 16, 16);
      }
      else if (name_len >= 65 && name_len <= 128)
      {
         memcpy(name_out, p + CENTRAL_LEN, 64);
         memcpy(name_out + name_len - 64, p + CENTRAL_LEN + name_len - 64, 64);
      }
      else
         memcpy(name_out, p + CENTRAL_LEN, name_len);
      name_out[name_len] = '\0';
      e->name            = name_out;
      name_out          += name_len + 1;

      size  = rzip_rd32(p + 24);
      csize = rzip_rd32(p + 20);
      local = rzip_rd32(p + 42);
      /* A zero bit shared by all three fields rules out ZIP64 sentinels. */
      if ((size | csize | local) == 0xffffffffu)
         rzip_parse_zip64(p + CENTRAL_LEN + name_len, extra_len,
               &size, &csize, &local);

      e->size   = size;
      e->csize  = csize;
      e->crc    = rzip_rd32(p + 16);
      e->method = rzip_rd16(p + 10);
      e->flags  = rzip_rd16(p + 8);
      e->local_off = local;
      e->is_dir = name_len > 0
         && (e->name[name_len - 1] == '/' || e->name[name_len - 1] == '\\');
      if (lazy)
      {
         e->data_off = a->len;
         retro_atomic_int_init(a->located + i,
               e->is_dir || local >= a->len ? 2 : 0);
      }
      else if (data_start || e->is_dir || local >= RZIP_UNLOCATED)
         e->data_off = a->len;
      else if (a->data)
         rzip_locate(a, e, local);
      else
         e->data_off = local | RZIP_UNLOCATED;

      p += CENTRAL_LEN + name_len + extra_len + rzip_rd16(p + 32);
   }

   a->directory_offset = n == cd_count && (uint64_t)(p - cd) == cd_size
         ? cd_off : UINT64_MAX;
   /* Names and directory metadata are now owned. Do not retain the
    * network buffer or expose a partial archive as a payload source. */
   if (data_start)
      a->data = NULL;
   free(cd_buf);
   *out = a;
   return RZIP_OK;

fail:
   free(cd_buf);
   rzip_archive_close(a);
   return res;
}

int rzip_archive_open(rzip_archive_t **out, const uint8_t *data,
      uint64_t len, rzip_read_t read_cb, void *ud)
{
   return rzip_open_internal(out, data, len, read_cb, ud, false, NULL, 0);
}

int rzip_archive_open_tail(rzip_archive_t **out, const uint8_t *tail,
      size_t size, uint64_t total)
{
   if (!out)
      return RZIP_ERROR_PARAM;
   *out = NULL;
   if (!tail || !size || size >= total)
      return RZIP_ERROR_PARAM;
   return rzip_open_internal(out, tail, total, NULL, NULL, false, NULL,
         total - size);
}

int rzip_archive_open_lazy(rzip_archive_t **out, const uint8_t *data,
      uint64_t len)
{
   return rzip_open_internal(out, data, len, NULL, NULL, true, NULL, 0);
}

int rzip_archive_open_segmented(rzip_archive_t **out, uint64_t len,
      rzip_read_t read_cb, rzip_view_t view_cb, void *ud)
{
   return rzip_open_internal(out, NULL, len, read_cb, ud, true, view_cb, 0);
}

const rzip_entry_t *rzip_archive_metadata(const rzip_archive_t *a,
      uint32_t index)
{
   return a && index < a->num_entries ? a->entries + index : NULL;
}

void rzip_archive_close(rzip_archive_t *a)
{
   if (!a)
      return;
   free(a->entries);
   free((void*)a->located);
   free(a->names);
   free(a);
}

uint64_t rzip_archive_directory_offset(const rzip_archive_t *a)
{
   return a ? a->directory_offset : UINT64_MAX;
}

bool rzip_archive_record_matches(const rzip_archive_t *a, uint32_t index,
      uint64_t end)
{
   const rzip_entry_t *e;
   const uint8_t *p;
   uint8_t hdr[LOCAL_LEN];
   size_t n;
   if (!a || index >= a->num_entries || end > a->len)
      return false;
   e = a->entries + index;
   if (e->local_off >= end || end - e->local_off < LOCAL_LEN
         || (e->flags & ~0x806u) || e->csize > end - e->local_off - LOCAL_LEN)
      return false;
   p = rzip_bytes(a, e->local_off, LOCAL_LEN, hdr);
   if (!p || rzip_rd32(p) != SIG_LOCAL || rzip_rd16(p + 6) != e->flags
         || rzip_rd16(p + 8) != e->method || rzip_rd32(p + 14) != e->crc
         || rzip_rd32(p + 18) != e->csize || rzip_rd32(p + 22) != e->size)
      return false;
   n = rzip_rd16(p + 26);
   if (end - e->local_off != LOCAL_LEN + n + rzip_rd16(p + 28) + e->csize
         || strlen(e->name) != n)
      return false;
   if (a->data)
      return !memcmp(p + LOCAL_LEN, e->name, n);
   /* A delta may split even the name across two source ranges. */
   {
      uint8_t buf[128];
      size_t pos = 0;
      while (pos < n)
      {
         size_t take = n - pos < sizeof(buf) ? n - pos : sizeof(buf);
         p = rzip_bytes(a, e->local_off + LOCAL_LEN + pos, take, buf);
         if (!p || memcmp(p, e->name + pos, take))
            return false;
         pos += take;
      }
   }
   return true;
}

uint32_t rzip_archive_num_entries(const rzip_archive_t *a)
{
   return a ? a->num_entries : 0;
}

const rzip_entry_t *rzip_archive_entry(const rzip_archive_t *a,
      uint32_t index)
{
   if (!a || index >= a->num_entries)
      return NULL;
   return rzip_entry_at(a, index);
}

int rzip_archive_find(const rzip_archive_t *a, const char *name)
{
   uint32_t i;

   if (!a || !name)
      return -1;
   for (i = 0; i < a->num_entries; i++)
      if (!a->entries[i].is_dir && !strcmp(a->entries[i].name, name))
         return (int)i;
   return -1;
}

/* True when the member's bytes lie inside the archive. */
static int rzip_entry_in_range(const rzip_archive_t *a, const rzip_entry_t *e)
{
   return (a->data || a->read_cb)
      && e->data_off <= a->len && e->csize <= a->len - e->data_off;
}

const uint8_t *rzip_archive_entry_view(const rzip_archive_t *a,
      uint32_t index, size_t *len)
{
   const rzip_entry_t *e;

   if (!a || (!a->data && !a->view_cb) || index >= a->num_entries)
      return NULL;
   e = rzip_entry_at(a, index);
   if (e->is_dir || e->method != RZIP_METHOD_STORED || e->size != e->csize
         || e->size > (uint64_t)((size_t)-1) || !rzip_entry_in_range(a, e))
      return NULL;
   if (len)
      *len = (size_t)e->size;
   return a->data ? a->data + (size_t)e->data_off
         : a->view_cb(a->ud, e->data_off, (size_t)e->size);
}

/* Inflates @e into @out, which holds @e->size bytes, from memory or in
 * chunks through the callback. */
static int rzip_inflate(rzip_archive_t *a, const rzip_entry_t *e,
      uint8_t *out, void **inflater)
{
   uint8_t  chunk_stack[READ_CHUNK_STACK];
   void    *inf;
   uint8_t *chunk     = NULL;
   uint64_t in_off    = e->data_off;
   uint64_t in_left   = e->csize;
   /* No bigger than the member: a small one is read whole, from the
    * stack, and a large one in READ_CHUNK pieces */
   size_t   chunk_len = e->csize < READ_CHUNK ? (size_t)e->csize : READ_CHUNK;
   size_t   out_pos   = 0;
   int      res       = RZIP_ERROR_DATA;

   const uint8_t *input = a->data ? a->data + (size_t)in_off : NULL;
   if (!input && a->view_cb && in_left <= SIZE_MAX)
      input = a->view_cb(a->ud, in_off, (size_t)in_left);
   if (inflater && *inflater)
   {
      inf = *inflater;
      rinflate_reset(inf, -15);
   }
   else if (!(inf = rinflate_new(-15)))
      return RZIP_ERROR_MEM;
   if (!input)
   {
      if (chunk_len <= sizeof(chunk_stack))
         chunk = chunk_stack;
      else if (!(chunk = (uint8_t*)malloc(chunk_len)))
      {
         if (inflater) *inflater = NULL;
         rinflate_free(inf);
         return RZIP_ERROR_MEM;
      }
   }

   rinflate_set_out(inf, out, (size_t)e->size);
   for (;;)
   {
      size_t take, rd, wr;
      int    st;

      if (input)
      {
         take = (size_t)in_left;
         rinflate_set_in(inf, input, take);
      }
      else
      {
         take = in_left < chunk_len ? (size_t)in_left : chunk_len;
         if (take && a->read_cb(a->ud, in_off, chunk, take) != (int64_t)take)
         {
            res = RZIP_ERROR_IO;
            break;
         }
         rinflate_set_in(inf, chunk, take);
      }
      in_off  += take;
      in_left -= take;

      st       = rinflate_process(inf, &rd, &wr);
      out_pos += wr;
      if (st == RDEFLATE_PROCESS_ERROR)
         break;
      if (st == RDEFLATE_PROCESS_END)
      {
         res = out_pos == (size_t)e->size ? RZIP_OK : RZIP_ERROR_DATA;
         break;
      }
      /* more input wanted, and there is none */
      if (!in_left)
         break;
   }

   if (chunk != chunk_stack)
      free(chunk);
   if (inflater)
      *inflater = inf;
   else
      rinflate_free(inf);
   return res;
}

int rzip_archive_extract_into_reuse(rzip_archive_t *a, uint32_t index,
      uint8_t *dst, size_t dst_size, size_t *out_len, void **inflater)
{
   const rzip_entry_t *e;
   int                 res;

   if (!a || !dst || !out_len || index >= a->num_entries)
      return RZIP_ERROR_PARAM;
   e        = rzip_entry_at(a, index);
   *out_len = 0;

   if (e->is_dir)
      return RZIP_ERROR_PARAM;
   if (e->method != RZIP_METHOD_STORED && e->method != RZIP_METHOD_DEFLATE)
      return RZIP_ERROR_UNSUPPORTED;
   if (e->size > (uint64_t)((size_t)-1) || !rzip_entry_in_range(a, e))
      return RZIP_ERROR_DATA;
   if (e->method == RZIP_METHOD_STORED && e->csize != e->size)
      return RZIP_ERROR_DATA;
   if (e->size > (uint64_t)dst_size)
      return RZIP_ERROR_PARAM;

   if (e->method == RZIP_METHOD_STORED)
   {
      if (a->data)
         memcpy(dst, a->data + (size_t)e->data_off, (size_t)e->size);
      else if (e->size && a->read_cb(a->ud, e->data_off, dst,
               (size_t)e->size) != (int64_t)e->size)
         return RZIP_ERROR_IO;
      res = RZIP_OK;
   }
   else
      res = rzip_inflate(a, e, dst, inflater);

   if (res == RZIP_OK
         && encoding_crc32(0, dst, (size_t)e->size) != e->crc)
      res = RZIP_ERROR_CRC;
   if (res != RZIP_OK)
      return res;
   *out_len = (size_t)e->size;
   return RZIP_OK;
}

int rzip_archive_extract_into(rzip_archive_t *a, uint32_t index,
      uint8_t *dst, size_t dst_size, size_t *out_len)
{
   return rzip_archive_extract_into_reuse(a, index, dst, dst_size, out_len, NULL);
}

int rzip_archive_extract(rzip_archive_t *a, uint32_t index,
      uint8_t **out, size_t *out_len)
{
   return rzip_archive_extract_reuse(a, index, out, out_len, NULL);
}

int rzip_archive_extract_reuse(rzip_archive_t *a, uint32_t index,
      uint8_t **out, size_t *out_len, void **inflater)
{
   const rzip_entry_t *e;
   uint8_t            *buf;
   size_t              size;
   int                 res;

   if (!a || !out || !out_len || index >= a->num_entries)
      return RZIP_ERROR_PARAM;
   e        = rzip_entry_at(a, index);
   *out     = NULL;
   *out_len = 0;

   if (e->is_dir)
      return RZIP_ERROR_PARAM;
   if (a->data_start || e->size > (uint64_t)((size_t)-1))
      return RZIP_ERROR_DATA;
   size = e->size ? (size_t)e->size : 1;
   if (!(buf = (uint8_t*)malloc(size)))
      return RZIP_ERROR_MEM;
   if ((res = rzip_archive_extract_into_reuse(a, index, buf, size, out_len,
               inflater)) != RZIP_OK)
   {
      free(buf);
      return res;
   }
   *out = buf;
   return RZIP_OK;
}

/* ------------------------------------------------------------------ */
/* A deflated member read at any offset: see rzip_archive.h            */
/* ------------------------------------------------------------------ */

#define RZIP_SEEK_WINDOW 32768
#define RZIP_SEEK_WORK   (256 * 1024)
#define RZIP_SEEK_CACHE  8

typedef struct
{
   uint64_t out_off;    /* where in the member decoding can start */
   uint64_t in_bit;     /* and where that is in its compressed bytes */
   uint8_t *window;     /* the member's bytes before it, up to 32 KiB */
   uint32_t window_len;
} rzip_seek_point_t;

typedef struct
{
   uint8_t *data;
   size_t   len;
   size_t   cap;
   uint32_t age;
   int32_t  point;      /* the span from this point to the next; -1 none */
} rzip_seek_span_t;

struct rzip_seek
{
   rzip_archive_t     *a;
   const rzip_entry_t *e;
   rzip_seek_point_t  *points;
   uint32_t            max_points;
   uint32_t            span;
   /* What the builder has published. Points below num_points are never
    * written again; state is 0 while there is more to index, 1 when the
    * member is indexed to its end, negative when the stream is bad. */
   retro_atomic_int_t  num_points;
   retro_atomic_int_t  state;

   /* The builder's. Output goes to b_buf after a 32 KiB prefix that
    * holds the end of what came before, so the 32 KiB before any
    * position are always in one piece. */
   void     *b_inf;
   uint8_t  *b_buf;
   uint8_t  *b_chunk;       /* compressed bytes, when they are read in */
   size_t    b_fill;
   uint64_t  b_out;
   uint64_t  b_in_off;      /* of the compressed bytes, how many are fed */
   uint64_t  b_in_base;     /* and where the current input window starts */
   size_t    b_in_take;
   uint32_t  b_crc;
   int       b_in_set;

   /* The reader's. */
   void            *r_inf;
   uint8_t         *r_chunk;
   uint32_t         r_clock;
   rzip_seek_span_t r_span[RZIP_SEEK_CACHE];
};

rzip_seek_t *rzip_seek_new(rzip_archive_t *a, uint32_t index, uint32_t span)
{
   rzip_seek_t        *s;
   const rzip_entry_t *e;
   unsigned            i;

   if (!a || index >= a->num_entries)
      return NULL;
   e = rzip_entry_at(a, index);
   if (     e->is_dir || e->method != RZIP_METHOD_DEFLATE
         || !rzip_entry_in_range(a, e))
      return NULL;
   if (!span)
      span = RZIP_SEEK_SPAN_DEFAULT;
   if (span < RZIP_SEEK_WINDOW)
      span = RZIP_SEEK_WINDOW;
   /* a point is at least a span after the one before it */
   if (e->size / span >= 0x7ffffff0u)
      return NULL;
   if (!(s = (rzip_seek_t*)calloc(1, sizeof(*s))))
      return NULL;
   s->a          = a;
   s->e          = e;
   s->span       = span;
   s->max_points = (uint32_t)(e->size / span) + 2;
   s->points     = (rzip_seek_point_t*)calloc(s->max_points, sizeof(*s->points));
   s->b_inf      = rinflate_new(-15);
   s->r_inf      = rinflate_new(-15);
   s->b_buf      = (uint8_t*)malloc(RZIP_SEEK_WINDOW + RZIP_SEEK_WORK);
   if (!a->data)
   {
      s->b_chunk = (uint8_t*)malloc(READ_CHUNK);
      s->r_chunk = (uint8_t*)malloc(READ_CHUNK);
   }
   if (     !s->points || !s->b_inf || !s->r_inf || !s->b_buf
         || (!a->data && (!s->b_chunk || !s->r_chunk)))
   {
      rzip_seek_free(s);
      return NULL;
   }
   for (i = 0; i < RZIP_SEEK_CACHE; i++)
      s->r_span[i].point = -1;
   rinflate_set_stop_at_block(s->b_inf, 1);
   /* the first point is the start of the stream */
   retro_atomic_int_init(&s->num_points, 1);
   retro_atomic_int_init(&s->state, 0);
   return s;
}

void rzip_seek_free(rzip_seek_t *s)
{
   unsigned i;

   if (!s)
      return;
   if (s->points)
   {
      for (i = 0; i < s->max_points; i++)
         free(s->points[i].window);
      free(s->points);
   }
   for (i = 0; i < RZIP_SEEK_CACHE; i++)
      free(s->r_span[i].data);
   if (s->b_inf)
      rinflate_free(s->b_inf);
   if (s->r_inf)
      rinflate_free(s->r_inf);
   free(s->b_buf);
   free(s->b_chunk);
   free(s->r_chunk);
   free(s);
}

uint64_t rzip_seek_size(const rzip_seek_t *s)
{
   return s ? s->e->size : 0;
}

uint64_t rzip_seek_covered(const rzip_seek_t *s)
{
   /* state after the count: a count read first is never ahead of it */
   int n;

   if (!s)
      return 0;
   n = retro_atomic_load_acquire_int((retro_atomic_int_t*)&s->num_points);
   if (retro_atomic_load_acquire_int((retro_atomic_int_t*)&s->state) == 1)
      return s->e->size;
   return s->points[n - 1].out_off;
}

int rzip_seek_state(const rzip_seek_t *s)
{
   if (!s)
      return RZIP_ERROR_PARAM;
   return retro_atomic_load_acquire_int((retro_atomic_int_t*)&s->state);
}

int rzip_seek_build(rzip_seek_t *s, uint64_t upto)
{
   const rzip_entry_t *e;
   int                 n;
   int                 state;

   if (!s)
      return RZIP_ERROR_PARAM;
   if ((state = retro_atomic_load_acquire_int(&s->state)) != 0)
      return state;
   e = s->e;
   n = retro_atomic_load_acquire_int(&s->num_points);

   while (s->points[n - 1].out_off < upto)
   {
      size_t rd = 0;
      size_t wr = 0;
      int    st;

      /* More compressed bytes: all of them at once from a mapping, a
       * chunk at a time through the callback. */
      if (s->a->data)
      {
         if (!s->b_in_set)
         {
            rinflate_set_in(s->b_inf, s->a->data + (size_t)e->data_off,
                  (size_t)e->csize);
            s->b_in_set  = 1;
            s->b_in_take = (size_t)e->csize;
            s->b_in_off  = e->csize;
         }
      }
      else if (!s->b_in_set)
      {
         size_t take = (e->csize - s->b_in_off) < READ_CHUNK
            ? (size_t)(e->csize - s->b_in_off) : READ_CHUNK;

         if (take && s->a->read_cb(s->a->ud, e->data_off + s->b_in_off,
                  s->b_chunk, take) != (int64_t)take)
         {
            retro_atomic_store_release_int(&s->state, RZIP_ERROR_IO);
            return RZIP_ERROR_IO;
         }
         rinflate_set_in(s->b_inf, s->b_chunk, take);
         s->b_in_base  = s->b_in_off;
         s->b_in_off  += take;
         s->b_in_take  = take;
         s->b_in_set   = 1;
      }

      rinflate_set_out(s->b_inf, s->b_buf + RZIP_SEEK_WINDOW + s->b_fill,
            RZIP_SEEK_WORK - s->b_fill);
      st = rinflate_process(s->b_inf, &rd, &wr);
      if (wr)
      {
         s->b_crc   = encoding_crc32(s->b_crc,
               s->b_buf + RZIP_SEEK_WINDOW + s->b_fill, wr);
         s->b_fill += wr;
         s->b_out  += wr;
      }

      if (st == RDEFLATE_PROCESS_ERROR || s->b_out > e->size)
      {
         retro_atomic_store_release_int(&s->state, RZIP_ERROR_DATA);
         return RZIP_ERROR_DATA;
      }
      if (st == RDEFLATE_PROCESS_END)
      {
         state = (s->b_out == e->size && s->b_crc == e->crc)
            ? 1 : (s->b_out == e->size ? RZIP_ERROR_CRC : RZIP_ERROR_DATA);
         retro_atomic_store_release_int(&s->state, state);
         return state;
      }
      if (     st == RDEFLATE_PROCESS_BLOCK
            && s->b_out - s->points[n - 1].out_off >= s->span
            && (uint32_t)n < s->max_points)
      {
         /* A place decoding can start from: here, with what came before */
         rzip_seek_point_t *pt = &s->points[n];
         uint32_t           wl = s->b_out < RZIP_SEEK_WINDOW
            ? (uint32_t)s->b_out : RZIP_SEEK_WINDOW;

         if (!(pt->window = (uint8_t*)malloc(wl)))
         {
            retro_atomic_store_release_int(&s->state, RZIP_ERROR_MEM);
            return RZIP_ERROR_MEM;
         }
         memcpy(pt->window,
               s->b_buf + RZIP_SEEK_WINDOW + s->b_fill - wl, wl);
         pt->window_len = wl;
         pt->out_off    = s->b_out;
         pt->in_bit     = s->b_in_base * 8 + rinflate_tell_bits(s->b_inf);
         n++;
         retro_atomic_store_release_int(&s->num_points, n);
      }
      /* The buffer is full: its last 32 KiB go in front, and it is
       * filled from its start again. */
      if (s->b_fill == RZIP_SEEK_WORK)
      {
         memmove(s->b_buf, s->b_buf + RZIP_SEEK_WORK, RZIP_SEEK_WINDOW);
         s->b_fill = 0;
      }
      /* All of the input window taken: the next chunk, if there is one */
      if (st == RDEFLATE_PROCESS_NEXT && !wr && rd == 0)
      {
         if (s->a->data || s->b_in_off >= e->csize)
         {
            /* it wants more and there is none */
            retro_atomic_store_release_int(&s->state, RZIP_ERROR_DATA);
            return RZIP_ERROR_DATA;
         }
         s->b_in_set = 0;
      }
   }
   return 0;
}

/* Use a cached span if present. A full-span read can inflate a miss
 * directly into @dst without evicting any random-access data. */
static int rzip_seek_span(rzip_seek_t *s, uint32_t p, uint64_t end,
      uint8_t *dst, const uint8_t **data)
{
   const rzip_seek_point_t *pt   = &s->points[p];
   const rzip_entry_t      *e    = s->e;
   size_t                   len  = (size_t)(end - pt->out_off);
   rzip_seek_span_t        *slot = &s->r_span[0];
   uint64_t                 in_off;
   size_t                   out_pos = 0;
   unsigned                 i;

   for (i = 0; i < RZIP_SEEK_CACHE; i++)
   {
      if (s->r_span[i].point == (int32_t)p)
      {
         s->r_span[i].age = ++s->r_clock;
         *data            = s->r_span[i].data;
         return RZIP_OK;
      }
      if (s->r_span[i].age < slot->age)
         slot = &s->r_span[i];
   }

   if (!dst)
   {
      slot->point = -1;
      if (len > slot->cap)
      {
         free(slot->data);
         slot->cap = 0;
         if (!(slot->data = (uint8_t*)malloc(len)))
            return RZIP_ERROR_MEM;
         slot->cap = len;
      }
   }

   rinflate_reset(s->r_inf, -15);
   if (pt->window_len)
      rinflate_set_dictionary(s->r_inf, pt->window, pt->window_len);
   rinflate_set_start_bit(s->r_inf, (int)(pt->in_bit & 7));
   rinflate_set_out(s->r_inf, dst ? dst : slot->data, len);
   in_off = pt->in_bit >> 3;
   if (in_off > e->csize)
      return RZIP_ERROR_DATA;

   while (out_pos < len)
   {
      size_t take, rd = 0, wr = 0;
      int    st;

      if (s->a->data)
      {
         take = (size_t)(e->csize - in_off);
         rinflate_set_in(s->r_inf,
               s->a->data + (size_t)(e->data_off + in_off), take);
      }
      else
      {
         take = (e->csize - in_off) < READ_CHUNK
            ? (size_t)(e->csize - in_off) : READ_CHUNK;
         if (take && s->a->read_cb(s->a->ud, e->data_off + in_off,
                  s->r_chunk, take) != (int64_t)take)
            return RZIP_ERROR_IO;
         rinflate_set_in(s->r_inf, s->r_chunk, take);
      }
      in_off  += take;
      st       = rinflate_process(s->r_inf, &rd, &wr);
      out_pos += wr;
      if (st == RDEFLATE_PROCESS_ERROR)
         return RZIP_ERROR_DATA;
      if (out_pos >= len)
         break;
      /* the end of the stream, or of its bytes, before the span's */
      if (st == RDEFLATE_PROCESS_END || in_off >= e->csize)
         return RZIP_ERROR_DATA;
   }

   if (dst)
   {
      *data = dst;
      return RZIP_OK;
   }
   slot->len   = len;
   slot->point = (int32_t)p;
   slot->age   = ++s->r_clock;
   *data       = slot->data;
   return RZIP_OK;
}

/* The span that holds @offset, decoded: its bytes, where it starts and
 * where it ends. RZIP_ERROR_PARAM when the index has not got that far. */
static int rzip_seek_span_at(rzip_seek_t *s, uint64_t offset,
      uint8_t *dst, size_t room, const uint8_t **span,
      uint64_t *start, uint64_t *end)
{
   uint32_t lo = 0;
   uint32_t hi;
   int      n;
   int      complete;

   /* the count, then whether it is the last: see rzip_seek_covered() */
   n        = retro_atomic_load_acquire_int(&s->num_points);
   complete = retro_atomic_load_acquire_int(&s->state) == 1;
   if (complete)
      n     = retro_atomic_load_acquire_int(&s->num_points);
   hi       = (uint32_t)n;

   /* the last point at or before the offset */
   while (hi - lo > 1)
   {
      uint32_t mid = lo + (hi - lo) / 2;
      if (s->points[mid].out_off <= offset)
         lo = mid;
      else
         hi = mid;
   }
   if (lo + 1 < (uint32_t)n)
      *end = s->points[lo + 1].out_off;
   else if (complete)
      *end = s->e->size;
   else
      return RZIP_ERROR_PARAM;
   *start = s->points[lo].out_off;
   if (offset != *start || *end - offset > room)
      dst = NULL;
   return rzip_seek_span(s, lo, *end, dst, span);
}

int rzip_seek_read(rzip_seek_t *s, uint64_t offset, uint8_t *dst, size_t len)
{
   if (!s || (!dst && len))
      return RZIP_ERROR_PARAM;
   if (offset > s->e->size || len > s->e->size - offset)
      return RZIP_ERROR_PARAM;

   while (len)
   {
      const uint8_t *span;
      uint64_t       start, end;
      size_t         take;
      int            res;

      if ((res = rzip_seek_span_at(s, offset, dst, len,
               &span, &start, &end)) != RZIP_OK)
         return res;
      take = (size_t)(end - offset) < len ? (size_t)(end - offset) : len;
      if (span != dst)
         memcpy(dst, span + (size_t)(offset - start), take);
      dst    += take;
      offset += take;
      len    -= take;
   }
   return RZIP_OK;
}

int rzip_seek_view(rzip_seek_t *s, uint64_t offset, size_t len,
      const uint8_t **data)
{
   const uint8_t *span;
   uint64_t       start, end;
   int            res;

   if (!s || !data)
      return RZIP_ERROR_PARAM;
   *data = NULL;
   if (!len || offset >= s->e->size || len > s->e->size - offset)
      return RZIP_ERROR_PARAM;
   if ((res = rzip_seek_span_at(s, offset, NULL, 0,
            &span, &start, &end)) != RZIP_OK)
      return res;
   if (len <= end - offset)
      *data = span + (size_t)(offset - start);
   return RZIP_OK;
}
