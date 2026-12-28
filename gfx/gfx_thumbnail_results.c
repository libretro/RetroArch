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

#include <boolean.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "../file_path_special.h"
#include "gfx_thumbnail_match.h"
#include "gfx_thumbnail_results.h"

/* Strings live in blocks that never move, so records hold pointers. */
#define GFX_THUMB_RESULTS_BLOCK 16384
/* Tables kept beside the held ones, the last playlists opened */
#define GFX_THUMB_RESULTS_KEPT  4

typedef struct gfx_thumb_results_block
{
   struct gfx_thumb_results_block *next;
   char *data;
   size_t used;
   size_t size;
} gfx_thumb_results_block_t;

typedef struct gfx_thumb_result
{
   const char *key[4];
   const char *names[GFX_THUMBNAIL_RESULT_TYPES];
} gfx_thumb_result_t;

struct gfx_thumbnail_results
{
   gfx_thumb_result_t *recs;
   gfx_thumb_results_block_t *blocks;
   void *scratch; /* Owned merge buffer only. */
   gfx_thumbnail_match_sort_t sort;
   size_t count;
   size_t capacity;
   size_t cursor; /* Next reference to fill, then next cycle to start */
   size_t hole;   /* Record to replace in the current cycle */
   bool inline_notes;
   bool sorted;
   bool sorting; /* Includes the ordered scan before scratch is needed. */
};

typedef struct gfx_thumb_results_slot
{
   char *playlist_path;
   gfx_thumbnail_results_t *table;
   gfx_thumbnail_results_t *notes;
   unsigned stamp;
   unsigned hold;
   bool dirty; /* notes its cache file lacks */
} gfx_thumb_results_slot_t;

static const char *const gfx_thumb_result_dirs[GFX_THUMBNAIL_RESULT_TYPES] =
{
   "Named_Snaps",
   "Named_Titles",
   "Named_Boxarts",
   "Named_Logos"
};

static gfx_thumb_results_slot_t *gfx_thumb_results_slots;
static size_t gfx_thumb_results_slot_count;
static unsigned gfx_thumb_results_clock;
static unsigned gfx_thumb_results_generation;
static bool gfx_thumb_results_other_regions;
/* Since start or the last _deinit */
static bool gfx_thumb_results_rule_set;
static char **gfx_thumb_results_resolved;
static size_t gfx_thumb_results_resolved_count;
/* Pushed out of the store before they were resolved */
static char **gfx_thumb_results_evicted;
static size_t gfx_thumb_results_evicted_count;
/* Pushed-out playlists whose notes wait to be written */
static gfx_thumbnail_results_save_t *gfx_thumb_results_parked;
static size_t gfx_thumb_results_parked_count;

const char *gfx_thumbnail_result_type_dir(unsigned type)
{
   if (type < GFX_THUMBNAIL_RESULT_TYPES)
      return gfx_thumb_result_dirs[type];
   return NULL;
}

unsigned gfx_thumbnail_result_type_of(const char *dir)
{
   unsigned i;
   if (dir)
      for (i = 0; i < GFX_THUMBNAIL_RESULT_TYPES; i++)
         if (string_is_equal(dir, gfx_thumb_result_dirs[i]))
            return i;
   return GFX_THUMBNAIL_RESULT_TYPES;
}

#define GFX_THUMB_INVALID_CHARS "&*/:`\"<>?\\|"

void gfx_thumbnail_scrub_name_in_place(char *s)
{
   char *p;
   for (p = s; (p = strpbrk(p, GFX_THUMB_INVALID_CHARS)); p++)
      *p = '_';
}

size_t gfx_thumbnail_scrub_name(char *s, size_t len, const char *src)
{
   size_t n;
   if (!s || !len)
      return 0;
   n = strlcpy(s, src ? src : "", len);
   gfx_thumbnail_scrub_name_in_place(s);
   return n < len ? n : len - 1;
}

const char *gfx_thumbnail_name_span(const char *src, char *scratch,
      size_t capacity, size_t *length)
{
   size_t clean = strcspn(src, GFX_THUMB_INVALID_CHARS);
   if (clean >= capacity - 1 || !src[clean])
   {
      *length = clean < capacity ? clean : capacity - 1;
      return src;
   }
   *length = gfx_thumbnail_scrub_name(scratch, capacity, src);
   return scratch;
}

size_t gfx_thumbnail_system_name(char *s, size_t len, const char *db_name)
{
   size_t n = 0;
   char *ext;

   if (!s || !len)
      return 0;
   s[0] = '\0';
   if (!db_name || !*db_name)
      return 0;
   /* There is only one MAME thumbnail repo */
   if (strncmp(db_name, "MAME", 4) == 0)
      return strlcpy(s, "MAME", len);
   /* Clip the first database before removing its extension. */
   if (len > NAME_MAX_LENGTH)
      len = NAME_MAX_LENGTH;
   for (; n < len - 1 && db_name[n] && db_name[n] != '|'; n++)
      s[n] = db_name[n];
   s[n] = '\0';
   if ((ext = path_get_extension_mutable(s)))
   {
      *ext = '\0';
      n = (size_t)(ext - s);
   }
   return n;
}

#define GFX_THUMB_EXT(s) { s, sizeof(s) - 1 }
const struct gfx_thumbnail_extension gfx_thumbnail_image_exts[] =
{
   GFX_THUMB_EXT(".png"),
   GFX_THUMB_EXT(".jpg"),
   GFX_THUMB_EXT(".jpeg"),
   GFX_THUMB_EXT(".bmp"),
   GFX_THUMB_EXT(".tga"),
#ifdef HAVE_RWEBP
   GFX_THUMB_EXT(".webp"),
#endif
#ifdef HAVE_RWEBM
   GFX_THUMB_EXT(".webm"),
   GFX_THUMB_EXT(".mkv"),
#endif
#ifdef HAVE_RMP4
   GFX_THUMB_EXT(".mp4"),
#endif
   GFX_THUMB_EXT("")
};
#undef GFX_THUMB_EXT

bool gfx_thumbnail_name_allowed(const char *name, bool allow_non_png)
{
   size_t i;
   const char *ext = path_get_extension(name);

   /* A damaged cache must not name a file outside its folder */
   if (!ext || !*ext || strchr(name, '/') || strchr(name, '\\'))
      return false;
   if (string_is_equal_noncase(ext, gfx_thumbnail_image_exts[0].suffix + 1))
      return true;
   if (!allow_non_png)
      return false;
   for (i = 1; gfx_thumbnail_image_exts[i].len; i++)
      if (string_is_equal_noncase(ext, gfx_thumbnail_image_exts[i].suffix + 1))
         return true;
   return false;
}

/* Only callers without a known length need to scan the string. */
static const char *gfx_thumb_results_intern(gfx_thumbnail_results_t *t,
      const char *s, size_t len)
{
   gfx_thumb_results_block_t *b = t->blocks;
   size_t bytes = (len == (size_t)-1 ? strlen(s) : len) + 1;
   char *out;
   if (!b || b->size - b->used < bytes)
   {
      size_t size = (bytes > GFX_THUMB_RESULTS_BLOCK)
         ? bytes : GFX_THUMB_RESULTS_BLOCK;
      if (size > (size_t)-1 - sizeof(*b)
            || !(b = (gfx_thumb_results_block_t*)malloc(sizeof(*b) + size)))
         return NULL;
      b->data   = (char*)(b + 1);
      b->size   = size;
      b->used   = 0;
      b->next   = t->blocks;
      t->blocks = b;
   }
   out = b->data + b->used;
   memcpy(out, s, bytes - 1);
   out[bytes - 1] = '\0';
   b->used += bytes;
   return out;
}

static const char *gfx_thumb_results_reuse(gfx_thumbnail_results_t *t,
      const char *s, const char *prev, size_t len)
{
   if (prev && string_is_equal(prev, s))
      return prev;
   return gfx_thumb_results_intern(t, s, len);
}

/* Content path, label and system; the crc32 (key[2]) is not compared. */
static int gfx_thumb_results_cmp_key(const char * const *a,
      const char * const *b)
{
   int r;
   if ((r = strcmp(a[0], b[0])))
      return r;
   if ((r = strcmp(a[1], b[1])))
      return r;
   return strcmp(a[3], b[3]);
}

static int gfx_thumb_results_cmp_rec(const void *a, const void *b)
{
   return gfx_thumb_results_cmp_key(
         ((const gfx_thumb_result_t*)a)->key,
         ((const gfx_thumb_result_t*)b)->key);
}

gfx_thumbnail_results_t *gfx_thumbnail_results_new(void)
{
   return (gfx_thumbnail_results_t*)calloc(1, sizeof(gfx_thumbnail_results_t));
}

/* Notes often hold only one override. Keep their first few records and
 * strings in the same allocation, growing into normal blocks as needed. */
typedef struct gfx_thumb_notes
{
   gfx_thumbnail_results_t table;
   gfx_thumb_results_block_t block;
   gfx_thumb_result_t records[8];
   char data[1024];
} gfx_thumb_notes_t;

static gfx_thumbnail_results_t *gfx_thumb_notes_new(void)
{
   gfx_thumb_notes_t *notes = (gfx_thumb_notes_t*)malloc(sizeof(*notes));
   if (!notes)
      return NULL;
   memset(&notes->table, 0, sizeof(notes->table));
   notes->block.next = NULL;
   notes->block.data = notes->data;
   notes->block.used = 0;
   notes->block.size = sizeof(notes->data);
   notes->table.inline_notes = true;
   notes->table.blocks = &notes->block;
   notes->table.recs = notes->records;
   notes->table.capacity = sizeof(notes->records) / sizeof(*notes->records);
   return &notes->table;
}

void gfx_thumbnail_results_free(gfx_thumbnail_results_t *t)
{
   gfx_thumb_results_block_t *b;
   if (!t)
      return;
   while ((b = t->blocks) && (!t->inline_notes || b != &((gfx_thumb_notes_t*)t)->block))
   {
      t->blocks = b->next;
      free(b);
   }
   if (!t->inline_notes || t->recs != ((gfx_thumb_notes_t*)t)->records)
      free(t->recs);
   free(t->scratch);
   free(t);
}

static bool gfx_thumb_results_grow(gfx_thumbnail_results_t *t)
{
   bool promote = t->inline_notes && t->recs == ((gfx_thumb_notes_t*)t)->records;
   size_t cap = t->capacity < 64 ? 64 : t->capacity * 2;
   gfx_thumb_result_t *recs;
   if (cap <= t->capacity || cap > (size_t)-1 / sizeof(*recs))
      return false;
   recs = (gfx_thumb_result_t*)realloc(promote ? NULL : t->recs, cap * sizeof(*recs));
   if (!recs)
      return false;
   if (promote)
      memcpy(recs, t->recs, t->count * sizeof(*recs));
   t->recs     = recs;
   t->capacity = cap;
   return true;
}

size_t gfx_thumbnail_results_add(gfx_thumbnail_results_t *t,
      const char *content_path, const char *label,
      const char *crc32, const char *system)
{
   return gfx_thumbnail_results_add_prefixes(t, content_path, (size_t)-1,
         label, (size_t)-1, crc32, system);
}

size_t gfx_thumbnail_results_add_prefixes(gfx_thumbnail_results_t *t,
      const char *content_path, size_t path_len, const char *label,
      size_t label_len, const char *crc32, const char *system)
{
   unsigned i;
   gfx_thumb_result_t *rec;
   const gfx_thumb_result_t *prev;

   if (     !t || t->sorted || t->sorting
         || !content_path || !label || !system)
      return (size_t)-1;
   if (t->count == t->capacity && !gfx_thumb_results_grow(t))
      return (size_t)-1;
   rec  = &t->recs[t->count];
   prev = t->count ? rec - 1 : NULL;
   if (     !(rec->key[0] = gfx_thumb_results_intern(t, content_path, path_len))
         || !(rec->key[1] = gfx_thumb_results_intern(t, label, label_len))
         || !(rec->key[2] = gfx_thumb_results_reuse(t, crc32 ? crc32 : "",
               prev ? prev->key[2] : NULL, (size_t)-1))
         || !(rec->key[3] = gfx_thumb_results_reuse(t, system,
               prev ? prev->key[3] : NULL, (size_t)-1)))
      return (size_t)-1;
   for (i = 0; i < GFX_THUMBNAIL_RESULT_TYPES; i++)
      rec->names[i] = NULL;
   return t->count++;
}

const char *gfx_thumbnail_results_keep(gfx_thumbnail_results_t *t,
      unsigned key, const char *s)
{
   return gfx_thumbnail_results_keep_len(t, key, s, (size_t)-1);
}

const char *gfx_thumbnail_results_keep_len(gfx_thumbnail_results_t *t,
      unsigned key, const char *s, size_t len)
{
   const gfx_thumb_result_t *prev;
   if (!t || t->sorted || t->sorting || key >= 4 || !s)
      return NULL;
   prev = t->count ? &t->recs[t->count - 1] : NULL;
   /* A crc32 or system is mostly the last record's */
   if (key >= 2)
      return gfx_thumb_results_reuse(t, s, prev ? prev->key[key] : NULL, len);
   return gfx_thumb_results_intern(t, s, len);
}

size_t gfx_thumbnail_results_add_kept(gfx_thumbnail_results_t *t,
      const char * const *key)
{
   unsigned i;
   gfx_thumb_result_t *rec;

   if (     !t || t->sorted || t->sorting
         || !key[0] || !key[1] || !key[2] || !key[3])
      return (size_t)-1;
   if (t->count == t->capacity && !gfx_thumb_results_grow(t))
      return (size_t)-1;
   rec = &t->recs[t->count];
   for (i = 0; i < 4; i++)
      rec->key[i] = key[i];
   for (i = 0; i < GFX_THUMBNAIL_RESULT_TYPES; i++)
      rec->names[i] = NULL;
   return t->count++;
}

bool gfx_thumbnail_results_set(gfx_thumbnail_results_t *t, size_t rec,
      unsigned type, const char *name)
{
   return gfx_thumbnail_results_set_len(t, rec, type, name, (size_t)-1);
}

bool gfx_thumbnail_results_set_len(gfx_thumbnail_results_t *t, size_t rec,
      unsigned type, const char *name, size_t len)
{
   const char **names;
   unsigned i;
   if (     !t || t->sorting || rec >= t->count || !name
         || type >= GFX_THUMBNAIL_RESULT_TYPES)
      return false;
   /* Cache reads and note merges deliver one folder at a time.
    * All names in this record live until the table is freed. */
   names = t->recs[rec].names;
   for (i = 0; i < GFX_THUMBNAIL_RESULT_TYPES; i++)
      if (names[i] && string_is_equal(names[i], name))
      {
         names[type] = names[i];
         return true;
      }
   return (names[type] = gfx_thumb_results_intern(t, name, len)) != NULL;
}

/* Keep the first comparison key beside the record pointer so a merge
 * rarely needs to visit the scattered records. */
typedef struct gfx_thumb_result_ref
{
   const char *path;
   gfx_thumb_result_t *rec;
} gfx_thumb_result_ref_t;

static int gfx_thumb_results_cmp_ref(const void *a, const void *b)
{
   const gfx_thumb_result_ref_t *x = (const gfx_thumb_result_ref_t*)a;
   const gfx_thumb_result_ref_t *y = (const gfx_thumb_result_ref_t*)b;
   int r = strcmp(x->path, y->path);
   if (r)
      return r;
   r = strcmp(x->rec->key[1], y->rec->key[1]);
   return r ? r : strcmp(x->rec->key[3], y->rec->key[3]);
}

/* Equal paths send the indirect comparator back to scattered labels
 * and systems. On large tables check the first 64 paths once, within
 * half a step (at most 2016 comparisons), before committing to refs. */
static bool gfx_thumb_results_repeated_paths(const gfx_thumb_result_t *recs)
{
   unsigned i, j;
   for (i = 1; i < 64; i++)
      for (j = 0; j < i; j++)
         if (!strcmp(recs[i].key[0], recs[j].key[0]))
            return true;
   return false;
}

/* The ordered scan found an inversion. Borrow as many of the two
 * reference arrays as fit after the last record. */
static bool gfx_thumb_results_prepare_refs(gfx_thumbnail_results_t *t)
{
   gfx_thumbnail_match_sort_t *s = &t->sort;
   size_t bytes = t->count * sizeof(gfx_thumb_result_ref_t);
   size_t spare = (t->capacity - t->count) * sizeof(*t->recs);
   size_t need = spare >= 2 * bytes ? 0 : (spare >= bytes ? bytes : 2 * bytes);
   gfx_thumb_result_ref_t *refs;
   size_t i = t->cursor;
   size_t budget = GFX_THUMBNAIL_MATCH_SORT_STEP;
   size_t end;
   if (!i && t->count >= 32768)
      budget /= 2; /* The other half checked for repeated paths. */
   end = t->count - i > budget ? i + budget : t->count;
   if (need && !t->scratch && !(t->scratch = malloc(need)))
      return false;
   refs = spare >= bytes
         ? (gfx_thumb_result_ref_t*)(void*)(t->recs + t->count)
         : (gfx_thumb_result_ref_t*)t->scratch;
   for (; i < end; i++)
   {
      refs[i].path = t->recs[i].key[0];
      refs[i].rec  = t->recs + i;
   }
   t->cursor = i;
   if (i == t->count)
   {
      /* Resume at the same inversion, before any merge has run. */
      t->cursor = 0;
      s->base = s->src = (char*)refs;
      s->dst  = need == bytes ? (char*)t->scratch : (char*)(refs + i);
      s->size = sizeof(*refs);
      s->cmp  = gfx_thumb_results_cmp_ref;
   }
   return true;
}

/* Follow the sorted references in cycles. The idle merge destination
 * holds one displaced record across steps, even for a table-wide cycle. */
static bool gfx_thumb_results_permute(gfx_thumbnail_results_t *t)
{
   gfx_thumb_result_ref_t *refs = (gfx_thumb_result_ref_t*)(void*)t->sort.base;
   gfx_thumb_result_t *saved = (gfx_thumb_result_t*)(void*)t->sort.dst;
   size_t left = GFX_THUMBNAIL_MATCH_SORT_STEP;
   size_t i = t->cursor;
   size_t hole = t->hole;
   while (i < t->count && left)
   {
      gfx_thumb_result_t *src = refs[hole].rec;
      left--;
      if (hole == i)
      {
         if (!src || src == t->recs + i)
         {
            hole = ++i;
            continue;
         }
         *saved = t->recs[i];
      }
      refs[hole].rec = NULL;
      if (src == t->recs + i)
      {
         t->recs[hole] = *saved;
         hole = ++i;
      }
      else
      {
         t->recs[hole] = *src;
         hole = src - t->recs;
      }
      t->sort.moved++;
   }
   t->cursor = i;
   t->hole = hole;
   return i < t->count;
}

bool gfx_thumbnail_results_sort_step(gfx_thumbnail_results_t *t)
{
   if (!t || t->sorted)
      return false;
   if (t->count > 1)
   {
      if (!t->sorting)
      {
         /* Sorting freezes the array. Lend its unused tail directly
          * to the sorter when both ranges fit without overlap. */
         gfx_thumb_result_t *tail = t->count <= t->capacity - t->count
               ? t->recs + t->count : NULL;
         gfx_thumb_results_block_t *b = t->blocks;
         /* The normal block ends on a pointer boundary. String writes
          * resume only after sorting, so leave the used count alone. */
         if (!tail && b && b->size == GFX_THUMB_RESULTS_BLOCK
               && t->count <= (b->size - b->used) / sizeof(*tail))
            tail = (gfx_thumb_result_t*)(void*)(b->data + b->size
                  - t->count * sizeof(*tail));
         gfx_thumbnail_match_sort_begin(&t->sort, t->recs, tail,
               t->count, sizeof(*t->recs), gfx_thumb_results_cmp_rec);
         t->sorting = true;
      }
      if (t->sort.width == 1 && !t->sort.dst)
      {
         if (t->count >= 1024 && (t->cursor || t->count < 32768
                  || !gfx_thumb_results_repeated_paths(t->recs)))
         {
            if (gfx_thumb_results_prepare_refs(t))
               return true;
         }
         else
            t->scratch = malloc(t->count * sizeof(*t->recs));
         if (!t->scratch)
         {
            /* No moves yet. Keep linear lookup available on failure. */
            t->sorting = false;
            return false;
         }
         t->sort.dst = (char*)t->scratch;
         if (t->count >= 32768)
            return true;
      }
      if (gfx_thumbnail_match_sort_step(&t->sort))
         return true;
      if (t->sort.cmp == gfx_thumb_results_cmp_ref
            && gfx_thumb_results_permute(t))
         return true;
      t->sorting = false;
   }
   free(t->scratch);
   t->scratch = NULL;
   t->sorted  = true;
   return false;
}

void gfx_thumbnail_results_sort(gfx_thumbnail_results_t *t)
{
   while (gfx_thumbnail_results_sort_step(t));
}

size_t gfx_thumbnail_results_count(const gfx_thumbnail_results_t *t)
{
   return t ? t->count : 0;
}

void gfx_thumbnail_results_get(const gfx_thumbnail_results_t *t,
      size_t rec, const char **key, const char **names)
{
   unsigned i;
   const gfx_thumb_result_t *r = (t && !t->sorting && rec < t->count)
      ? &t->recs[rec] : NULL;
   for (i = 0; i < 4; i++)
      key[i] = r ? r->key[i] : NULL;
   for (i = 0; i < GFX_THUMBNAIL_RESULT_TYPES; i++)
      names[i] = r ? r->names[i] : NULL;
}

const char *gfx_thumbnail_results_find(const gfx_thumbnail_results_t *t,
      const char *content_path, const char *label, const char *system,
      unsigned type)
{
   const char *key[4];
   size_t i;

   if (     !t || t->sorting || !content_path || !label || !system
         || type >= GFX_THUMBNAIL_RESULT_TYPES)
      return NULL;
   key[0] = content_path;
   key[1] = label;
   key[2] = "";
   key[3] = system;
   if (t->sorted)
   {
      size_t lo = 0;
      size_t hi = t->count;
      while (lo < hi)
      {
         size_t mid = lo + (hi - lo) / 2;
         if (gfx_thumb_results_cmp_key(t->recs[mid].key, key) < 0)
            lo = mid + 1;
         else
            hi = mid;
      }
      for (i = lo; i < t->count
            && !gfx_thumb_results_cmp_key(t->recs[i].key, key); i++)
         if (t->recs[i].names[type])
            return t->recs[i].names[type];
      return NULL;
   }
   for (i = 0; i < t->count; i++)
      if (     t->recs[i].names[type]
            && !gfx_thumb_results_cmp_key(t->recs[i].key, key))
         return t->recs[i].names[type];
   return NULL;
}

static gfx_thumb_results_slot_t *gfx_thumb_results_slot(const char *path)
{
   size_t i;
   if (path)
      for (i = 0; i < gfx_thumb_results_slot_count; i++)
         if (     gfx_thumb_results_slots[i].playlist_path
               && string_is_equal(gfx_thumb_results_slots[i].playlist_path,
                  path))
            return &gfx_thumb_results_slots[i];
   return NULL;
}

static void gfx_thumb_results_slot_clear(gfx_thumb_results_slot_t *slot)
{
   free(slot->playlist_path);
   gfx_thumbnail_results_free(slot->table);
   gfx_thumbnail_results_free(slot->notes);
   slot->playlist_path = NULL;
   slot->table         = NULL;
   slot->notes         = NULL;
   slot->stamp         = 0;
   slot->hold          = 0;
   slot->dirty         = false;
}

static bool gfx_thumb_results_was_resolved(const char *path)
{
   size_t i;
   for (i = 0; i < gfx_thumb_results_resolved_count; i++)
      if (string_is_equal(gfx_thumb_results_resolved[i], path))
         return true;
   return false;
}

static void gfx_thumb_results_mark_resolved(const char *path)
{
   char **list;
   char *copy;
   if (gfx_thumb_results_was_resolved(path) || !(copy = strdup(path)))
      return;
   if (!(list = (char**)realloc(gfx_thumb_results_resolved,
         (gfx_thumb_results_resolved_count + 1) * sizeof(*list))))
   {
      free(copy);
      return;
   }
   list[gfx_thumb_results_resolved_count++] = copy;
   gfx_thumb_results_resolved                = list;
}

/* Takes the slot's path; its resolve may still be running. */
static void gfx_thumb_results_evict(gfx_thumb_results_slot_t *slot)
{
   char **list;
   if (     !slot->playlist_path
         || gfx_thumb_results_was_resolved(slot->playlist_path)
         || !(list = (char**)realloc(gfx_thumb_results_evicted,
               (gfx_thumb_results_evicted_count + 1) * sizeof(*list))))
      return;
   list[gfx_thumb_results_evicted_count++] = slot->playlist_path;
   gfx_thumb_results_evicted                = list;
   slot->playlist_path                      = NULL;
}

static bool gfx_thumb_results_unevict(const char *path)
{
   size_t i;
   for (i = 0; i < gfx_thumb_results_evicted_count; i++)
   {
      if (string_is_equal(gfx_thumb_results_evicted[i], path))
      {
         free(gfx_thumb_results_evicted[i]);
         gfx_thumb_results_evicted[i] =
            gfx_thumb_results_evicted[--gfx_thumb_results_evicted_count];
         return true;
      }
   }
   return false;
}

/* The parked entry for @path, else the count */
static size_t gfx_thumb_results_parked_at(const char *path)
{
   size_t i;
   for (i = 0; i < gfx_thumb_results_parked_count; i++)
      if (string_is_equal(gfx_thumb_results_parked[i].playlist_path, path))
         break;
   return i;
}

static void gfx_thumb_results_unpark_at(size_t i)
{
   gfx_thumb_results_parked[i] =
      gfx_thumb_results_parked[--gfx_thumb_results_parked_count];
}

static void gfx_thumb_results_parked_free(size_t i)
{
   free(gfx_thumb_results_parked[i].playlist_path);
   gfx_thumbnail_results_free(gfx_thumb_results_parked[i].table);
   gfx_thumbnail_results_free(gfx_thumb_results_parked[i].notes);
   gfx_thumb_results_unpark_at(i);
}

/* A pushed-out slot's unwritten notes wait for a save, with its table. */
static void gfx_thumb_results_park(gfx_thumb_results_slot_t *slot)
{
   gfx_thumbnail_results_save_t *list;
   char *path;
   if (!slot->dirty || !(path = strdup(slot->playlist_path)))
      return;
   if (!(list = (gfx_thumbnail_results_save_t*)realloc(
         gfx_thumb_results_parked,
         (gfx_thumb_results_parked_count + 1) * sizeof(*list))))
   {
      free(path);
      return;
   }
   list[gfx_thumb_results_parked_count].playlist_path = path;
   list[gfx_thumb_results_parked_count].table         = slot->table;
   list[gfx_thumb_results_parked_count].notes         = slot->notes;
   gfx_thumb_results_parked_count++;
   gfx_thumb_results_parked = list;
   slot->table              = NULL;
   slot->notes              = NULL;
}

/* Reopened before its notes were written */
static void gfx_thumb_results_unpark(gfx_thumb_results_slot_t *slot)
{
   size_t i = gfx_thumb_results_parked_at(slot->playlist_path);
   if (i == gfx_thumb_results_parked_count)
      return;
   slot->table = gfx_thumb_results_parked[i].table;
   slot->notes = gfx_thumb_results_parked[i].notes;
   slot->dirty = true;
   free(gfx_thumb_results_parked[i].playlist_path);
   gfx_thumb_results_unpark_at(i);
}

static void gfx_thumb_results_push_out(gfx_thumb_results_slot_t *slot)
{
   gfx_thumb_results_park(slot);
   gfx_thumb_results_evict(slot);
   gfx_thumb_results_slot_clear(slot);
}

/* The oldest slot nothing holds, once @kept or more are unheld */
static gfx_thumb_results_slot_t *gfx_thumb_results_oldest(size_t kept)
{
   size_t i;
   size_t unheld                    = 0;
   gfx_thumb_results_slot_t *oldest = NULL;
   for (i = 0; i < gfx_thumb_results_slot_count; i++)
   {
      gfx_thumb_results_slot_t *slot = &gfx_thumb_results_slots[i];
      if (!slot->playlist_path || slot->hold)
         continue;
      unheld++;
      if (!oldest || slot->stamp < oldest->stamp)
         oldest = slot;
   }
   return (unheld >= kept) ? oldest : NULL;
}

/* An empty slot, else NULL */
static gfx_thumb_results_slot_t *gfx_thumb_results_free_slot(void)
{
   size_t i;
   gfx_thumb_results_slot_t *slots;
   for (i = 0; i < gfx_thumb_results_slot_count; i++)
      if (!gfx_thumb_results_slots[i].playlist_path)
         return &gfx_thumb_results_slots[i];
   if (!(slots = (gfx_thumb_results_slot_t*)realloc(gfx_thumb_results_slots,
         (gfx_thumb_results_slot_count + 1) * sizeof(*slots))))
      return NULL;
   gfx_thumb_results_slots = slots;
   memset(&slots[gfx_thumb_results_slot_count], 0, sizeof(*slots));
   return &slots[gfx_thumb_results_slot_count++];
}

/* The record for @key in a notes table, else its count */
static size_t gfx_thumb_results_note_rec(const gfx_thumbnail_results_t *n,
      const char * const *key)
{
   size_t rec;
   for (rec = 0; rec < n->count; rec++)
      if (!gfx_thumb_results_cmp_key(n->recs[rec].key, key))
         break;
   return rec;
}

/* @from's names where @into has none for that entry and type; the
 * newer notes are @into's. Takes @from. */
static gfx_thumbnail_results_t *gfx_thumb_results_merge(
      gfx_thumbnail_results_t *into, gfx_thumbnail_results_t *from)
{
   size_t i, rec;
   unsigned type;
   if (!into || !from)
      return into ? into : from;
   for (i = 0; i < from->count; i++)
   {
      const char *const *key = from->recs[i].key;
      rec = gfx_thumb_results_note_rec(into, key);
      for (type = 0; type < GFX_THUMBNAIL_RESULT_TYPES; type++)
      {
         if (     !from->recs[i].names[type]
               || (rec < into->count && into->recs[rec].names[type]))
            continue;
         if (     rec == into->count
               && (rec = gfx_thumbnail_results_add(into, key[0], key[1],
                  "", key[3])) == (size_t)-1)
            break;
         gfx_thumbnail_results_set(into, rec, type,
               from->recs[i].names[type]);
      }
   }
   gfx_thumbnail_results_free(from);
   return into;
}

unsigned gfx_thumbnail_results_open(const char *playlist_path)
{
   unsigned need = 0;
   gfx_thumb_results_slot_t *slot;

   if (!playlist_path || !*playlist_path)
      return 0;
   if (!(slot = gfx_thumb_results_slot(playlist_path)))
   {
      char *copy = strdup(playlist_path);
      if (!copy)
         return 0;
      if (     !(slot = gfx_thumb_results_oldest(GFX_THUMB_RESULTS_KEPT))
            && !(slot = gfx_thumb_results_free_slot()))
      {
         free(copy);
         return 0;
      }
      gfx_thumb_results_push_out(slot);
      gfx_thumb_results_unevict(playlist_path);
      slot->playlist_path = copy;
      gfx_thumb_results_unpark(slot);
   }
   slot->stamp = ++gfx_thumb_results_clock;
   if (!slot->table)
      need |= GFX_THUMBNAIL_RESULTS_LOAD;
   if (!gfx_thumb_results_was_resolved(playlist_path))
      need |= GFX_THUMBNAIL_RESULTS_RESOLVE;
   return need;
}

bool gfx_thumbnail_results_install(const char *playlist_path,
      gfx_thumbnail_results_t *t, gfx_thumbnail_results_t *notes,
      bool resolved)
{
   size_t i;
   gfx_thumb_results_slot_t *slot;
   if (!(slot = gfx_thumb_results_slot(playlist_path)))
   {
      /* Pushed out while resolving: a reopen only loads */
      if (gfx_thumb_results_unevict(playlist_path) && resolved)
         gfx_thumb_results_mark_resolved(playlist_path);
      if ((i = gfx_thumb_results_parked_at(playlist_path))
            < gfx_thumb_results_parked_count)
      {
         gfx_thumbnail_results_save_t *p = &gfx_thumb_results_parked[i];
         gfx_thumbnail_results_free(p->table);
         p->table = t;
         p->notes = gfx_thumb_results_merge(p->notes, notes);
         return false;
      }
      gfx_thumbnail_results_free(t);
      gfx_thumbnail_results_free(notes);
      return false;
   }
   if (resolved)
      gfx_thumb_results_mark_resolved(playlist_path);
   gfx_thumbnail_results_free(slot->table);
   slot->table = t;
   slot->notes = gfx_thumb_results_merge(slot->notes, notes);
   return true;
}

bool gfx_thumbnail_results_take(gfx_thumbnail_results_save_t *save,
      gfx_thumbnail_results_busy_t busy, void *userdata)
{
   size_t i = 0;
   while (i < gfx_thumb_results_parked_count)
   {
      if (busy && busy(gfx_thumb_results_parked[i].playlist_path, userdata))
         i++;
      else if (gfx_thumb_results_parked[i].table)
      {
         *save = gfx_thumb_results_parked[i];
         gfx_thumb_results_unpark_at(i);
         return true;
      }
      else /* its load failed */
         gfx_thumb_results_parked_free(i);
   }
   return false;
}

bool gfx_thumbnail_results_note_types(const char *playlist_path,
      const char *content_path, const char *label, const char *system,
      unsigned types, const char *name)
{
   const char *key[4];
   const char *stored = NULL;
   unsigned type;
   gfx_thumbnail_results_t *n;
   size_t rec;
   gfx_thumb_results_slot_t *slot = gfx_thumb_results_slot(playlist_path);

   if (     !slot || !content_path || !label || !system || !name
         || !types || types >> GFX_THUMBNAIL_RESULT_TYPES)
      return false;
   if (!slot->notes && !(slot->notes = gfx_thumb_notes_new()))
      return false;
   n      = slot->notes;
   if (n->sorting)
      return false;
   key[0] = content_path;
   key[1] = label;
   key[2] = "";
   key[3] = system;
   if ((rec = gfx_thumb_results_note_rec(n, key)) < n->count)
   {
      for (type = 0; type < GFX_THUMBNAIL_RESULT_TYPES; type++)
         if ((types & (1u << type))
               && string_is_equal(n->recs[rec].names[type], name))
         {
            stored = n->recs[rec].names[type];
            types &= ~(1u << type);
         }
      if (!types)
         return true;
   }
   else if ((rec = gfx_thumbnail_results_add(n, content_path, label,
         "", system)) == (size_t)-1)
      return false;
   if (!stored && !(stored = gfx_thumb_results_intern(n, name, (size_t)-1)))
      return false;
   for (type = 0; type < GFX_THUMBNAIL_RESULT_TYPES; type++)
      if (types & (1u << type))
         n->recs[rec].names[type] = stored;
   slot->dirty = true;
   return true;
}

bool gfx_thumbnail_results_note(const char *playlist_path,
      const char *content_path, const char *label, const char *system,
      unsigned type, const char *name)
{
   return type < GFX_THUMBNAIL_RESULT_TYPES
         && gfx_thumbnail_results_note_types(playlist_path, content_path,
               label, system, 1u << type, name);
}

const char *gfx_thumbnail_results_lookup(const char *content_path,
      const char *label, const char *system, unsigned type,
      bool allow_non_png)
{
   size_t i;
   const char *name;
   const char *own;
   for (i = 0; i < gfx_thumb_results_slot_count; i++)
   {
      if (!(name = gfx_thumbnail_results_find(
            gfx_thumb_results_slots[i].notes,
            content_path, label, system, type)))
         continue;
      own = gfx_thumbnail_results_find(gfx_thumb_results_slots[i].table,
            content_path, label, system, type);
      if (!own || !gfx_thumbnail_name_allowed(own, allow_non_png))
         return name;
   }
   for (i = 0; i < gfx_thumb_results_slot_count; i++)
      if (     (name = gfx_thumbnail_results_find(
               gfx_thumb_results_slots[i].table,
               content_path, label, system, type))
            && gfx_thumbnail_name_allowed(name, allow_non_png))
         return name;
   return NULL;
}

/* Its table, notes and marks; a late resolve of it is dropped. */
static void gfx_thumb_results_drop(const char *playlist_path)
{
   size_t i;
   gfx_thumb_results_slot_t *slot;

   if ((slot = gfx_thumb_results_slot(playlist_path)))
      gfx_thumb_results_slot_clear(slot);
   if ((i = gfx_thumb_results_parked_at(playlist_path))
         < gfx_thumb_results_parked_count)
      gfx_thumb_results_parked_free(i);
   gfx_thumb_results_unevict(playlist_path);
   for (i = 0; i < gfx_thumb_results_resolved_count; i++)
   {
      if (string_is_equal(gfx_thumb_results_resolved[i], playlist_path))
      {
         free(gfx_thumb_results_resolved[i]);
         gfx_thumb_results_resolved[i] =
            gfx_thumb_results_resolved[--gfx_thumb_results_resolved_count];
         break;
      }
   }
}

void gfx_thumbnail_results_forget(const char *playlist_path)
{
   char path[PATH_MAX_LENGTH];

   if (!playlist_path || !*playlist_path)
      return;
   gfx_thumb_results_drop(playlist_path);
   strlcpy(path, playlist_path, sizeof(path));
   if (strlcat(path, FILE_PATH_THUMBS_EXTENSION, sizeof(path)) < sizeof(path))
      filestream_delete(path);
}

void gfx_thumbnail_results_rename(const char *old_path,
      const char *new_path)
{
   char from[PATH_MAX_LENGTH];
   char *to;
   size_t i;

   if (!old_path || !*old_path || !new_path || !*new_path)
      return;
   gfx_thumb_results_drop(new_path);
   if ((i = gfx_thumb_results_parked_at(old_path))
         < gfx_thumb_results_parked_count)
   {
      if ((to = strdup(new_path)))
      {
         free(gfx_thumb_results_parked[i].playlist_path);
         gfx_thumb_results_parked[i].playlist_path = to;
      }
      else
         gfx_thumb_results_parked_free(i);
   }
   gfx_thumb_results_drop(old_path);
   if (     strlcpy(from, old_path, sizeof(from)) >= sizeof(from)
         || strlcat(from, FILE_PATH_THUMBS_EXTENSION, sizeof(from))
            >= sizeof(from)
         || !(to = (char*)malloc(PATH_MAX_LENGTH)))
      return;
   /* A missing cache fails the rename, which is fine */
   if (     strlcpy(to, new_path, PATH_MAX_LENGTH) < PATH_MAX_LENGTH
         && strlcat(to, FILE_PATH_THUMBS_EXTENSION, PATH_MAX_LENGTH)
            < PATH_MAX_LENGTH)
      filestream_rename(from, to);
   free(to);
}

bool gfx_thumbnail_results_hold(const char *playlist_path, unsigned hold)
{
   gfx_thumb_results_slot_t *slot = gfx_thumb_results_slot(playlist_path);
   if (!slot)
      return false;
   slot->hold |= hold;
   return true;
}

void gfx_thumbnail_results_release(unsigned hold)
{
   size_t i;
   gfx_thumb_results_slot_t *slot;
   for (i = 0; i < gfx_thumb_results_slot_count; i++)
   {
      slot = &gfx_thumb_results_slots[i];
      /* Shown until now: the newest of the others */
      if (slot->hold && !(slot->hold &= ~hold))
         slot->stamp = ++gfx_thumb_results_clock;
   }
   while ((slot = gfx_thumb_results_oldest(GFX_THUMB_RESULTS_KEPT + 1)))
      gfx_thumb_results_push_out(slot);
}

unsigned gfx_thumbnail_results_generation(void)
{
   return gfx_thumb_results_generation;
}

void gfx_thumbnail_results_set_other_regions(bool other_regions)
{
   if (     gfx_thumb_results_rule_set
         && gfx_thumb_results_other_regions != other_regions)
      gfx_thumbnail_results_deinit();
   gfx_thumb_results_other_regions = other_regions;
   gfx_thumb_results_rule_set      = true;
}

bool gfx_thumbnail_results_other_regions(void)
{
   return gfx_thumb_results_other_regions;
}

void gfx_thumbnail_results_deinit(void)
{
   size_t i;
   for (i = 0; i < gfx_thumb_results_slot_count; i++)
      gfx_thumb_results_slot_clear(&gfx_thumb_results_slots[i]);
   free(gfx_thumb_results_slots);
   for (i = 0; i < gfx_thumb_results_resolved_count; i++)
      free(gfx_thumb_results_resolved[i]);
   free(gfx_thumb_results_resolved);
   for (i = 0; i < gfx_thumb_results_evicted_count; i++)
      free(gfx_thumb_results_evicted[i]);
   free(gfx_thumb_results_evicted);
   while (gfx_thumb_results_parked_count)
      gfx_thumb_results_parked_free(0);
   free(gfx_thumb_results_parked);
   gfx_thumb_results_slots          = NULL;
   gfx_thumb_results_slot_count     = 0;
   gfx_thumb_results_parked         = NULL;
   gfx_thumb_results_resolved       = NULL;
   gfx_thumb_results_resolved_count = 0;
   gfx_thumb_results_evicted        = NULL;
   gfx_thumb_results_evicted_count  = 0;
   gfx_thumb_results_clock          = 0;
   gfx_thumb_results_rule_set       = false;
   gfx_thumb_results_generation++;
}
