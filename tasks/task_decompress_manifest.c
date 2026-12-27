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

/* What an archive's last extraction into a folder wrote: one line per
 * member, "crc size mtime name".  A member whose line still matches,
 * and whose file still has the line's mtime, need not be written again.
 * The manifest can only save work: any doubt means extract. */

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "tasks_internal.h"

#define DECOMPRESS_MANIFEST_HEADER "decompress_manifest 1"
/* Room for the names of lines a walk adds, a chunk at a time */
#define DECOMPRESS_MANIFEST_CHUNK  (16 * 1024)

/* Both loaded and newly written names are shorter than PATH_MAX_LENGTH.
 * Leave room for the seen flag without another word of padding. */
#if PATH_MAX_LENGTH <= 65536
typedef uint16_t decompress_manifest_length_t;
#else
typedef uint32_t decompress_manifest_length_t;
#endif

typedef struct
{
   int64_t  mtime;
   uint64_t size;
   const char *name;   /* borrowed from the read file or a chunk */
   uint32_t crc;
   decompress_manifest_length_t name_len;
   bool     seen;   /* asked about, or written, by this walk */
} decompress_manifest_line_t;

typedef struct decompress_manifest_chunk
{
   struct decompress_manifest_chunk *next;
   size_t   used;
   size_t   size;
   char     data[1];
} decompress_manifest_chunk_t;

#define DECOMPRESS_MANIFEST_INLINE 8

struct decompress_manifest
{
   /* Keep small walks in the manifest allocation. Only records and
    * indices move on growth; stored name pointers must stay valid. */
   decompress_manifest_line_t local_lines[DECOMPRESS_MANIFEST_INLINE];
   uint32_t local_map[2 * DECOMPRESS_MANIFEST_INLINE];
   char local_names[256];
   size_t local_used;
   uint64_t pending_size;
   char    *path;            /* allocated with the manifest */
   char    *text;            /* owned until the manifest is freed */
   const char *next_line;    /* newline before the next ordered record */
   char    *end;
   decompress_manifest_chunk_t *chunks;   /* names of lines added */
   decompress_manifest_line_t *lines;     /* in file order */
   uint32_t *map;            /* one-based line indices; zero is empty */
   size_t   map_capacity;
   size_t   count;
   size_t   cap;
   size_t   cursor;          /* the line after the last hit */
   uint32_t pending_crc;
   uint32_t pending_name_len;
   /* Saving commits or drops the pending member first. Stored names
    * live in the input text or chunks, so both buffers can be reused. */
   union
   {
      struct
      {
         char name[PATH_MAX_LENGTH];
         char path[PATH_MAX_LENGTH];
      } member;
      /* The archive iterator keeps both strings stable until commit.
       * No lookup or map growth intervenes while this member decodes. */
      struct
      {
         const char *path;
         const char *name;
         ptrdiff_t index;
         size_t slot;
         size_t fields_at; /* offset of the ordered record in text */
      } loan;
      char output[2 * PATH_MAX_LENGTH];
   } scratch;
   bool     pending;         /* pending_*: a member with no line yet */
   bool     borrowed;
   bool     loaded;
   bool     dirty;
   bool     no_mtime;        /* a written member had none: stop recording */
   bool     failed;          /* the walk stopped on a failed member */
};

/* A copy of @name that lives as long as @m; NULL on no memory */
static const char *decompress_manifest_keep(decompress_manifest_t *m,
      const char *name, size_t len)
{
   char *copy;
   decompress_manifest_chunk_t *c = m->chunks;

   if (!c && len < sizeof(m->local_names) - m->local_used)
   {
      copy = m->local_names + m->local_used;
      m->local_used += len + 1;
      memcpy(copy, name, len + 1);
      return copy;
   }

   if (!c || c->size - c->used <= len)
   {
      size_t size = (len < DECOMPRESS_MANIFEST_CHUNK)
         ? DECOMPRESS_MANIFEST_CHUNK : len + 1;
      if (!(c = (decompress_manifest_chunk_t*)malloc(
               offsetof(decompress_manifest_chunk_t, data) + size)))
         return NULL;
      c->next   = m->chunks;
      c->used   = 0;
      c->size   = size;
      m->chunks = c;
   }

   copy     = c->data + c->used;
   memcpy(copy, name, len);
   copy[len] = '\0';
   c->used += len + 1;
   return copy;
}

/* The digits of @base up to @end; NULL on none or on overflow */
static const char *decompress_manifest_parse_u64(const char *s,
      const char *end, unsigned base, uint64_t *out)
{
   const char *start = s;
   uint64_t v        = 0;

   for (; s < end; s++)
   {
      unsigned d;
      if (base == 16)
      {
         /* ASCII '0' through 'f'. Values of 16 stop the parser. */
         static const unsigned char hex[] = {
            0,1,2,3,4,5,6,7,8,9,16,16,16,16,16,16,
            16,10,11,12,13,14,15,16,16,16,16,16,16,16,16,16,
            16,16,16,16,16,16,16,16,16,16,16,16,16,16,16,16,
            16,10,11,12,13,14,15
         };
         unsigned n = (unsigned char)*s - '0';
         if (n >= sizeof(hex) || (d = hex[n]) == 16)
            break;
      }
      else if ((d = (unsigned char)*s - '0') > 9)
         break;
      if (v > (~(uint64_t)0 - d) / base)
         return NULL;
      v = v * base + d;
   }
   if (s == start)
      return NULL;
   *out = v;
   return s;
}

static size_t decompress_manifest_decimal(char *text, uint64_t value)
{
   char digits[20];
   size_t start = sizeof(digits);

   do
   {
      digits[--start] = (char)('0' + value % 10);
      value /= 10;
   } while (value);
   memcpy(text, digits + start, sizeof(digits) - start);
   return sizeof(digits) - start;
}

/* Eight CRC digits, two decimal fields of up to 20 digits and three
 * spaces. The name and its newline follow these bytes. */
static size_t decompress_manifest_fields(char *text, uint32_t crc,
      uint64_t size, int64_t mtime)
{
   static const char hex[] = "0123456789abcdef";
   size_t len;
   for (len = 0; len < 8; len++)
   {
      text[len] = hex[crc >> 28];
      crc <<= 4;
   }
   text[len++] = ' ';
   len += decompress_manifest_decimal(text + len, size);
   text[len++] = ' ';
   len += decompress_manifest_decimal(text + len, (uint64_t)mtime);
   text[len++] = ' ';
   return len;
}

/* @name must live as long as @m */
static bool decompress_manifest_append(decompress_manifest_t *m,
      const char *name, size_t name_len, uint64_t size, int64_t mtime,
      uint32_t crc)
{
   decompress_manifest_line_t *line;

   if (m->count == m->cap)
   {
      bool local = m->lines == m->local_lines;
      size_t cap = local ? 64 : m->cap * 2;
      decompress_manifest_line_t *lines;
      if (cap > SIZE_MAX / sizeof(*lines))
         return false;
      lines = (decompress_manifest_line_t*)realloc(local ? NULL : m->lines,
            cap * sizeof(*lines));
      if (!lines)
         return false;
      if (local)
         memcpy(lines, m->local_lines, sizeof(m->local_lines));
      m->lines = lines;
      m->cap   = cap;
   }

   line        = &m->lines[m->count++];
   line->mtime = mtime;
   line->size  = size;
   line->name     = name;
   line->crc      = crc;
   line->name_len = (decompress_manifest_length_t)name_len;
   line->seen     = false;
   return true;
}

/* A missing, unreadable or foreign file is an empty manifest */
static void decompress_manifest_load(decompress_manifest_t *m)
{
   void *buf   = NULL;
   int64_t len = 0;
   char *p;
   char *end;
   size_t hlen = STRLEN_CONST(DECOMPRESS_MANIFEST_HEADER);

   if (m->loaded)
      return;
   m->loaded = true;
   if (!filestream_read_file(m->path, &buf, &len) || !buf)
      return;

   /* Kept: the names are cut in place where they stand, the NUL
    * filestream_read_file() puts after the data ending the last one */
   p   = (char*)buf;
   end = p + len;

   if (     (size_t)(end - p) < hlen
         || memcmp(p, DECOMPRESS_MANIFEST_HEADER, hlen)
         || (p + hlen < end && p[hlen] != '\n' && p[hlen] != '\r'))
   {
      free(buf);
      return;
   }
   m->text      = p;
   m->next_line = p + hlen;
   m->end       = end;
}

/* On the first change, replay the matched prefix into editable records.
 * Only the text is revisited, never the files already checked. */
static void decompress_manifest_expand(decompress_manifest_t *m)
{
   char *p;
   char *end;
   if (!m->next_line)
      return;
   p = m->text + STRLEN_CONST(DECOMPRESS_MANIFEST_HEADER);
   end = m->end;
   m->next_line = NULL;

   while (p < end)
   {
      uint64_t crc, size, mtime;
      char *line_end;
      char *name;
      size_t name_len;

      while (p < end && (*p == '\n' || *p == '\r'))
         p++;
      if (p >= end)
         break;
      line_end = (char*)memchr(p, '\n', (size_t)(end - p));
      if (!line_end)
         line_end = end;

      /* Malformed lines are skipped, not trusted */
      if (     !(p = (char*)decompress_manifest_parse_u64(p, line_end, 16,
                  &crc))
            || p >= line_end || *p++ != ' '
            || !(p = (char*)decompress_manifest_parse_u64(p, line_end, 10,
                  &size))
            || p >= line_end || *p++ != ' '
            || !(p = (char*)decompress_manifest_parse_u64(p, line_end, 10,
                  &mtime))
            || p >= line_end || *p++ != ' ')
      {
         p = line_end;
         continue;
      }

      name     = p;
      name_len = (size_t)(line_end - name);
      if (name_len > 0 && name[name_len - 1] == '\r')
         name_len--;
      /* Past the newline: the name's terminator may be written over it */
      p        = (line_end < end) ? line_end + 1 : end;

      if (     name_len == 0
            || name_len >= PATH_MAX_LENGTH
            || crc > 0xFFFFFFFFu
            || (mtime >> 63)
            || memchr(name, '\0', name_len)
            || memchr(name, '\r', name_len))
         continue;

      name[name_len] = '\0';
      if (!decompress_manifest_append(m, name, name_len, size,
               (int64_t)mtime, (uint32_t)crc))
         break;
      m->lines[m->count - 1].seen = m->count <= m->cursor;
   }
   if (m->cursor > m->count)
      m->cursor = m->count;
}

/* Probe by the line's existing name. Only its index lives in the table. */
static size_t decompress_manifest_slot(const decompress_manifest_t *m,
      const char *name)
{
   const unsigned char *p = (const unsigned char*)name;
   uint32_t hash = 2166136261U;
   size_t slot;
   while (*p)
      hash = (hash ^ *p++) * 16777619U;
   slot = hash & (m->map_capacity - 1);
   while (m->map[slot] && strcmp(m->lines[m->map[slot] - 1].name, name))
      slot = (slot + 1) & (m->map_capacity - 1);
   return slot;
}

/* Rebuild at half load. The first occurrence of a duplicate name stays. */
static bool decompress_manifest_map_reserve(decompress_manifest_t *m,
      size_t needed)
{
   size_t i, kept = 0, cursor = m->cursor;
   size_t capacity = m->map_capacity;
   uint32_t *map;

   if (needed <= capacity / 2 && capacity)
      return true;
   if (needed > UINT32_MAX)
      return false;
   if (!capacity)
      capacity = ARRAY_SIZE(m->local_map);
   while (needed > capacity / 2)
   {
      if (capacity > SIZE_MAX / sizeof(*map) / 2)
         return false;
      capacity *= 2;
   }
   if (capacity == ARRAY_SIZE(m->local_map))
   {
      map = m->local_map;
      memset(map, 0, sizeof(m->local_map));
   }
   else if (!(map = (uint32_t*)calloc(capacity, sizeof(*map))))
      return false;
   if (m->map != m->local_map)
      free(m->map);
   m->map          = map;
   m->map_capacity = capacity;
   for (i = 0; i < m->count; i++)
   {
      size_t slot = decompress_manifest_slot(m, m->lines[i].name);
      if (map[slot])
      {
         if (i < m->cursor)
            cursor--;
         continue;
      }
      if (i != kept)
         m->lines[kept] = m->lines[i];
      map[slot] = (uint32_t)++kept;
   }
   m->count  = kept;
   m->cursor = cursor;
   return true;
}

/* The index of @name's line, or -1 */
static ptrdiff_t decompress_manifest_find(decompress_manifest_t *m,
      const char *name, size_t *slot)
{
   uint32_t index;

   /* Members keep their order from one archive to the next */
   if (     m->cursor < m->count
         && !strcmp(m->lines[m->cursor].name, name))
      return (ptrdiff_t)m->cursor++;

   if (!decompress_manifest_map_reserve(m, m->count))
      return -1;
   *slot = decompress_manifest_slot(m, name);
   index = m->map[*slot];
   if (!index)
      return -1;
   m->cursor = index;
   return (ptrdiff_t)(index - 1);
}

/* An mtime of 0 is none: some platforms' stat leaves it 0 (the 3DS's) */
static bool decompress_manifest_get_mtime(const char *path, int64_t *mtime)
{
   return path_get_mtime(path, mtime) && *mtime;
}

/* The pending member is finished: it becomes a line */
void decompress_manifest_commit(decompress_manifest_t *m)
{
   ptrdiff_t idx;
   int64_t mtime    = 0;
   const char *name;
   const char *path;
   size_t slot = 0;
   size_t capacity;

   if (!m || !m->pending)
      return;
   m->pending = false;

   path = m->borrowed ? m->scratch.loan.path : m->scratch.member.path;
   if (!decompress_manifest_get_mtime(path, &mtime))
      m->no_mtime = true;
   else if (mtime >= 0)
   {
      if (m->next_line)
      {
         /* The member still occupies the same line. Update the owned
          * text only after extraction succeeds, without moving any
          * following record. A width change needs the normal writer. */
         char fields[51];
         char *dst = m->text + m->scratch.loan.fields_at;
         size_t len = decompress_manifest_fields(fields, m->pending_crc,
               m->pending_size, mtime);
         if ((size_t)(m->next_line - dst) == len + m->pending_name_len)
         {
            memcpy(dst, fields, len);
            m->dirty = true;
            return;
         }
         idx = (ptrdiff_t)(m->cursor - 1);
         decompress_manifest_expand(m);
         if ((size_t)idx >= m->count)
            return;
         name = m->scratch.loan.name;
      }
      else if (m->borrowed)
      {
         name = m->scratch.loan.name;
         idx  = m->scratch.loan.index;
         slot = m->scratch.loan.slot;
      }
      else
      {
         name = m->scratch.member.name;
         idx  = decompress_manifest_find(m, name, &slot);
      }
      capacity = m->map_capacity;
      if (idx >= 0)
      {
         decompress_manifest_line_t *line = &m->lines[idx];
         if (     line->mtime != mtime
               || line->size  != m->pending_size
               || line->crc   != m->pending_crc)
         {
            line->mtime = mtime;
            line->size  = m->pending_size;
            line->crc   = m->pending_crc;
            m->dirty    = true;
         }
         line->seen = true;
      }
      /* Without the map a second line of this name could be added */
      else if (m->map
            && decompress_manifest_map_reserve(m, m->count + 1)
            && (name = decompress_manifest_keep(m, name,
                  m->pending_name_len))
            && decompress_manifest_append(m, name, m->pending_name_len,
               m->pending_size, mtime, m->pending_crc))
      {
         m->lines[m->count - 1].seen = true;
         /* Growth changes the mask and invalidates the empty slot. */
         if (capacity != m->map_capacity)
            slot = decompress_manifest_slot(m, name);
         m->map[slot] = (uint32_t)m->count;
         m->cursor = m->count;
         m->dirty  = true;
      }
   }
}

decompress_manifest_t *decompress_manifest_new(const char *target_dir,
      const char *archive_path)
{
   const char *base;
   size_t base_len;
   size_t dir_len;
   size_t path_size;
   decompress_manifest_t *m;

   if (!target_dir || !*target_dir || !archive_path || !*archive_path)
      return NULL;
   base     = path_basename_nocompression(archive_path);
   base_len = strlen(base);
   if (!base_len)
      return NULL;

   /* "<target_dir>/.<base>.crc", after the manifest in one block */
   dir_len   = strlen(target_dir);
   path_size = dir_len + 2 + base_len + sizeof(".crc");
   if (!(m = (decompress_manifest_t*)calloc(1, sizeof(*m) + path_size)))
      return NULL;
   m->lines = m->local_lines;
   m->cap   = ARRAY_SIZE(m->local_lines);
   m->path = (char*)(m + 1);
   dir_len = fill_pathname_join_special(m->path, target_dir, ".",
         path_size);
   memcpy(m->path + dir_len, base, base_len);
   memcpy(m->path + dir_len + base_len, ".crc", sizeof(".crc"));
   return m;
}

void decompress_manifest_free(decompress_manifest_t *m)
{
   if (!m)
      return;
   if (m->map != m->local_map)
      free(m->map);
   while (m->chunks)
   {
      decompress_manifest_chunk_t *next = m->chunks->next;
      free(m->chunks);
      m->chunks = next;
   }
   if (m->lines != m->local_lines)
      free(m->lines);
   free(m->text);
   free(m);
}

/* FAT keeps mtimes in two-second steps. */
static bool decompress_manifest_mtime_matches(const char *path, int64_t recorded)
{
   int64_t mtime = 0;
   if (!decompress_manifest_get_mtime(path, &mtime) || mtime < 0)
      return false;
   if (mtime > recorded)
      return mtime - recorded <= 1;
   return recorded - mtime <= 1;
}

/* Match an ordered member directly in the read buffer. Any other
 * layout goes through the full parser, including CRLF and torn lines. */
static const char *decompress_manifest_ordered(decompress_manifest_t *m,
      const char *name, size_t len, uint64_t size, uint32_t crc, int64_t *mtime)
{
   const char *p = m->next_line;
   const char *end = m->end;
   uint64_t value, old_crc, old_size;
   if (     p == end || *p++ != '\n'
         || !(p = decompress_manifest_parse_u64(p, end, 16, &old_crc))
         || old_crc > UINT32_MAX || p == end || *p++ != ' '
         || !(p = decompress_manifest_parse_u64(p, end, 10, &old_size))
         || p == end || *p++ != ' '
         || !(p = decompress_manifest_parse_u64(p, end, 10, &value))
         || (value >> 63) || p == end || *p++ != ' '
         || (size_t)(end - p) <= len || p[len] != '\n'
         || memcmp(name, p, len) || strpbrk(name, "\r\n"))
      return NULL;
   /* Valid timestamps are nonnegative. A metadata miss still gives
    * us the record boundaries, without needing a filesystem query. */
   *mtime = old_crc == crc && old_size == size ? (int64_t)value : -1;
   return p + len;
}

bool decompress_manifest_prepare(decompress_manifest_t *m, const char *name,
      size_t borrow_len, const char *path, uint64_t size, uint32_t crc)
{
   ptrdiff_t idx = -1;
   size_t slot = 0;

   if (!m || !name || !path)
      return false;
   decompress_manifest_load(m);
   decompress_manifest_commit(m);

   if (m->next_line)
   {
      int64_t recorded;
      const char *next = borrow_len && borrow_len < PATH_MAX_LENGTH
            ? decompress_manifest_ordered(m, name, borrow_len, size, crc, &recorded)
            : NULL;
      if (next)
      {
         const char *fields = m->next_line + 1;
         m->next_line = next;
         m->cursor++;
         if (recorded >= 0 && !m->no_mtime
               && decompress_manifest_mtime_matches(path, recorded))
            return true;
         m->scratch.loan.fields_at = (size_t)(fields - m->text);
      }
      else
         decompress_manifest_expand(m);
   }
   if (!m->next_line)
   {
      idx = decompress_manifest_find(m, name, &slot);
      if (idx >= 0)
      {
         decompress_manifest_line_t *line = &m->lines[idx];
         line->seen = true;
         if (     !m->no_mtime
               && line->size == size && line->crc == crc
               && decompress_manifest_mtime_matches(path, line->mtime))
            return true;
      }
      if (!borrow_len || borrow_len >= PATH_MAX_LENGTH || strpbrk(name, "\r\n"))
         return false;
   }
   if (m->no_mtime)
      return false;

   m->scratch.loan.index = idx;
   m->scratch.loan.slot  = slot;
   m->scratch.loan.name  = name;
   m->scratch.loan.path  = path;
   m->pending_name_len   = (uint32_t)borrow_len;
   m->pending_size       = size;
   m->pending_crc        = crc;
   m->borrowed           = true;
   m->pending            = true;
   return false;
}

void decompress_manifest_begin(decompress_manifest_t *m, const char *name,
      const char *path, uint64_t size, uint32_t crc)
{
   size_t name_len;

   if (!m || !name || !path)
      return;
   decompress_manifest_load(m);
   decompress_manifest_commit(m);

   decompress_manifest_expand(m);

   /* A name that is not one line of the file gets none */
   name_len = strlen(name);
   if (     m->no_mtime
         || name_len == 0
         || name_len >= PATH_MAX_LENGTH
         || strpbrk(name, "\r\n")
         || strlcpy(m->scratch.member.path, path, sizeof(m->scratch.member.path))
            >= sizeof(m->scratch.member.path))
      return;

   m->borrowed = false;
   memcpy(m->scratch.member.name, name, name_len + 1);
   m->pending_name_len = (uint32_t)name_len;
   m->pending_size     = size;
   m->pending_crc      = crc;
   m->pending          = true;
}

void decompress_manifest_abort(decompress_manifest_t *m)
{
   if (!m)
      return;
   m->pending = false;
   m->failed  = true;
}

static bool decompress_manifest_flush(RFILE *file, const char *text, size_t len)
{
   while (len)
   {
      int64_t n = filestream_write(file, text, (int64_t)len);
      if (n <= 0)
         return false;
      text += (size_t)n;
      len  -= (size_t)n;
   }
   return true;
}

static bool decompress_manifest_write(decompress_manifest_t *m, bool atomic)
{
   char *text = m->scratch.output;
   RFILE *file = NULL;
   size_t i, len;
   bool ok = true;

   /* An ordered walk with only same-width changes already has the
    * complete output in the read buffer. */
   if (m->next_line)
   {
      int64_t bytes = (int64_t)(m->end - m->text);
      return atomic ? filestream_write_file_atomic(m->path, m->text, bytes)
                    : filestream_write_file(m->path, m->text, bytes);
   }

   len = STRLEN_CONST(DECOMPRESS_MANIFEST_HEADER);
   memcpy(text, DECOMPRESS_MANIFEST_HEADER, len);
   text[len++] = '\n';
   for (i = 0; i < m->count; i++)
   {
      const decompress_manifest_line_t *line = &m->lines[i];
      size_t name_len                        = line->name_len;

      /* Names are shorter than PATH_MAX_LENGTH. Even the longest
       * record fits an empty buffer with its 8 + 20 + 20 digits,
       * three spaces and newline. */
      if (sizeof(m->scratch.output) - len < name_len + 52)
      {
         if (!file)
         {
            file = atomic ? filestream_open_atomic(m->path)
                  : filestream_open(m->path, RETRO_VFS_FILE_ACCESS_WRITE,
                        RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
            if (!file)
               return false;
         }
         if (!decompress_manifest_flush(file, text, len))
         {
            ok = false;
            break;
         }
         len = 0;
      }
      len += decompress_manifest_fields(text + len,
            line->crc, line->size, line->mtime);
      memcpy(text + len, line->name, name_len);
      len        += name_len;
      text[len++] = '\n';
   }

   /* Keep the allocation-free stream wrapper for a single batch. */
   if (!file)
      return atomic ? filestream_write_file_atomic(m->path, text, (int64_t)len)
                    : filestream_write_file(m->path, text, (int64_t)len);

   ok = ok && decompress_manifest_flush(file, text, len);
   if (atomic)
   {
      int result = filestream_commit_atomic(file, m->path, ok);
      if (result == 1)
         filestream_finish_atomic(m->path, false);
      return result == 0;
   }
   return filestream_close(file) == 0 && ok;
}

bool decompress_manifest_save(decompress_manifest_t *m, bool clean)
{
   size_t i;
   bool ok;

   if (!m)
      return true;

   if (clean && !m->failed)
   {
      size_t kept = 0;

      decompress_manifest_load(m);
      decompress_manifest_commit(m);

      if (m->next_line && (m->end - m->next_line != 1 || *m->next_line != '\n'))
         decompress_manifest_expand(m);

      /* The archive no longer has the members not seen */
      while (kept < m->count && m->lines[kept].seen)
         kept++;
      for (i = kept; i < m->count; i++)
      {
         if (m->lines[i].seen)
            m->lines[kept++] = m->lines[i];
      }
      if (kept != m->count)
      {
         if (m->map != m->local_map)
            free(m->map);
         m->map = NULL;
         m->map_capacity = 0;
         m->count  = kept;
         m->cursor = 0;
         m->dirty  = true;
      }
   }
   else
      m->pending = false;

   if (!m->dirty)
      return true;

   /* Where it cannot be renamed into place it is written over the old
    * one: a torn manifest only reads as fewer lines.  One not written
    * at all is removed, which costs the next run work and nothing else. */
   ok = decompress_manifest_write(m, true)
      || decompress_manifest_write(m, false);
   if (!ok)
      filestream_delete(m->path);
   if (ok)
      m->dirty = false;
   return ok;
}
