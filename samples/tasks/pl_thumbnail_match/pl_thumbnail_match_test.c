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

/* The thumbnail result table, its main-thread store and the task that
 * fills it from <playlist>.lpl.thumbs and the art folders.
 * Fixtures live in ./fixture, inside this directory. The table, engine
 * and task sources are included so lanes can see their state. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <retro_miscellaneous.h>
#include <retro_timers.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include <encodings/crc32.h>
#include <features/features_cpu.h>
#include <formats/rjson.h>
#include <memmap.h>
#include <queues/task_queue.h>
#include <vfs/vfs_implementation.h>

#include "../../../core_info.h"
#include "../../../file_path_special.h"
#include "../../../playlist.h"
#include "../../../libretro-db/libretrodb.h"
#include "../../../tasks/tasks_internal.h"

/* Engine and task allocations of oom_size bytes fail, to fake running out. */
static size_t oom_size;
static unsigned oom_hits;
static size_t counted_size;
static unsigned counted_allocations;
static void *oom_malloc(size_t size)
{
   if (counted_size && size == counted_size)
      counted_allocations++;
   if (oom_size && size == oom_size)
   {
      oom_hits++;
      return NULL;
   }
   return malloc(size);
}
#define malloc oom_malloc
#include "../../../gfx/gfx_thumbnail_results.c"
#include "../../../gfx/gfx_thumbnail_match.c"
#undef malloc

/* Bytes the task sums in the current work item */
static size_t crc_item;
static uint32_t counted_crc32(uint32_t crc, const uint8_t *data, size_t len)
{
   crc_item += len;
   return encoding_crc32(crc, data, len);
}
/* rdb records the task reads in the current work item */
static size_t read_item;
typedef struct
{
   libretrodb_scan2_cb cb;
   void *ctx;
} counted_scan_t;
static int counted_record(void *ctx, const uint8_t *key, size_t key_len,
      const uint8_t *key2, size_t key2_len, const char *name,
      size_t name_len, uint64_t offset, const uint64_t *aux)
{
   counted_scan_t *c = (counted_scan_t*)ctx;
   read_item++;
   return c->cb(c->ctx, key, key_len, key2, key2_len, name, name_len,
         offset, aux);
}
static int counted_scan_step(libretrodb_scan_t *scan, unsigned max_records,
      libretrodb_scan2_cb cb, void *ctx)
{
   counted_scan_t c;
   c.cb  = cb;
   c.ctx = ctx;
   return libretrodb_scan_step(scan, max_records, counted_record, &c);
}

/* The task's table adds and sets fail while these are set */
static bool fail_adds;
static bool fail_sets;
static size_t failing_results_add(gfx_thumbnail_results_t *t,
      const char *content_path, size_t path_len, const char *label,
      size_t label_len, const char *crc32, const char *system)
{
   if (fail_adds)
      return (size_t)-1;
   return gfx_thumbnail_results_add_prefixes(t, content_path, path_len,
         label, label_len, crc32, system);
}
static bool failing_results_set(gfx_thumbnail_results_t *t, size_t rec,
      unsigned type, const char *name)
{
   if (fail_sets)
      return false;
   return gfx_thumbnail_results_set(t, rec, type, name);
}
/* Make any later read of a retired cache page fail immediately. */
static size_t retired_bytes;
static bool refuse_reserve;
static void *cache_reserve(size_t size)
{
   return refuse_reserve ? NULL : memreserve(size);
}
static void cache_decommit(void *base, size_t size, bool strict)
{
   (void)strict;
   retired_bytes += size;
   memdecommit(base, size, true);
}
#define memreserve cache_reserve
#define memdecommit cache_decommit
#define encoding_crc32 counted_crc32
#define libretrodb_scan_step counted_scan_step
#define gfx_thumbnail_results_add_prefixes failing_results_add
#define gfx_thumbnail_results_set failing_results_set
#define malloc oom_malloc
#include "../../../tasks/task_pl_thumbnail_match.c"
#undef malloc
#undef gfx_thumbnail_results_set
#undef gfx_thumbnail_results_add_prefixes
#undef libretrodb_scan_step
#undef encoding_crc32
#undef memreserve
#undef memdecommit

#define FIX "fixture"

static unsigned failures;

#define CHECK(cond, ...) \
   do \
   { \
      if (!(cond)) \
      { \
         fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
         fprintf(stderr, __VA_ARGS__); \
         fprintf(stderr, "\n"); \
         failures++; \
      } \
   } while (0)

static bool write_text(const char *path, const char *text)
{
   return filestream_write_file(path, text, (int64_t)strlen(text));
}

static const char *find_box(const char *path, const char *label,
      const char *system)
{
   return gfx_thumbnail_results_lookup(path, label, system,
         GFX_THUMBNAIL_RESULT_BOXARTS, false);
}

static void lane_names(void)
{
   char s[PATH_MAX_LENGTH];
   unsigned had = failures;
   unsigned i;

   /* The direct matcher must agree with the menu for every byte,
    * including NUL and non-ASCII bytes in UTF-8 filenames. */
   for (i = 0; i < 256; i++)
   {
      s[0] = (char)i;
      s[1] = '\0';
      gfx_thumbnail_scrub_name_in_place(s);
      CHECK(gtm_scrub_char((char)i) == s[0], "matcher scrub byte %u", i);
      if (i)
      {
         static struct gtm_query_slot slot;
         char query[] = "AxB?";
         query[1] = (char)i;
         gtm_parse_query(&slot, query, 4);
         CHECK(slot.parsed.query_stem == slot.stem && slot.stem[1] == s[0]
               && slot.stem[3] == '_', "query scrub byte %u", i);
      }
   }

   gfx_thumbnail_scrub_name(s, sizeof(s), "A&B*C/D:E`F\"G<H>I?J\\K|L");
   CHECK(string_is_equal(s, "A_B_C_D_E_F_G_H_I_J_K_L"), "scrub: %s", s);
   gfx_thumbnail_system_name(s, sizeof(s), "MAME 2003-Plus.lpl");
   CHECK(string_is_equal(s, "MAME"), "MAME: %s", s);
   gfx_thumbnail_system_name(s, sizeof(s),
         "Sega - Mega Drive - Genesis.lpl|Sega - 32X.lpl");
   CHECK(string_is_equal(s, "Sega - Mega Drive - Genesis"), "first of |: %s", s);
   gfx_thumbnail_system_name(s, sizeof(s), "Nintendo - Game Boy");
   CHECK(string_is_equal(s, "Nintendo - Game Boy"), "no extension: %s", s);
   CHECK(gfx_thumbnail_result_type_of("Named_Boxarts")
         == GFX_THUMBNAIL_RESULT_BOXARTS, "Boxarts");
   CHECK(gfx_thumbnail_result_type_of("Named_Logos")
         == GFX_THUMBNAIL_RESULT_LOGOS, "Logos");
   CHECK(gfx_thumbnail_result_type_of("Off")
         == GFX_THUMBNAIL_RESULT_TYPES, "unknown folder");
   CHECK(string_is_equal(gfx_thumbnail_result_type_dir(
         GFX_THUMBNAIL_RESULT_SNAPS), "Named_Snaps"), "Snaps folder");
   CHECK(gfx_thumbnail_name_allowed("a.png", false), "png");
   CHECK(gfx_thumbnail_name_allowed("a.PNG", false), "PNG");
   CHECK(!gfx_thumbnail_name_allowed("a.jpg", false), "jpg off");
   CHECK(gfx_thumbnail_name_allowed("a.jpg", true), "jpg on");
   CHECK(!gfx_thumbnail_name_allowed("a.txt", true), "txt");
   CHECK(!gfx_thumbnail_name_allowed("png", true), "no extension");
   CHECK(!gfx_thumbnail_name_allowed("../x.png", false), "parent folder");
   CHECK(!gfx_thumbnail_name_allowed("a/x.png", false), "subfolder");
   CHECK(!gfx_thumbnail_name_allowed("a\\x.png", false), "backslash");
   CHECK(gfx_thumbnail_name_allowed("Presumed ...!_.png", false), "dots");
   if (failures == had)
      fprintf(stderr, "[pass] names\n");
}

static void lane_table(void)
{
   const char *key[4];
   const char *names[GFX_THUMBNAIL_RESULT_TYPES];
   unsigned had               = failures;
   gfx_thumbnail_results_t *t = gfx_thumbnail_results_new();
   size_t b                   = gfx_thumbnail_results_add(t,
         "/r/b.nes", "B", "00000000|crc", "Sys");
   size_t a                   = gfx_thumbnail_results_add(t,
         "/r/a.nes", "A", "1234ABCD|crc", "Sys");

   CHECK(t && a == 1 && b == 0, "records in add order");
   CHECK(gfx_thumbnail_results_set(t, a, GFX_THUMBNAIL_RESULT_BOXARTS,
         "A (USA).png"), "set A");
   CHECK(gfx_thumbnail_results_set(t, b, GFX_THUMBNAIL_RESULT_SNAPS,
         "B (Europe).png"), "set B");
   CHECK(string_is_equal(gfx_thumbnail_results_find(t, "/r/a.nes", "A",
         "Sys", GFX_THUMBNAIL_RESULT_BOXARTS), "A (USA).png"),
         "find before sort");
   gfx_thumbnail_results_sort(t);
   CHECK(gfx_thumbnail_results_count(t) == 2, "count");
   gfx_thumbnail_results_get(t, 0, key, names);
   CHECK(string_is_equal(key[0], "/r/a.nes")
         && string_is_equal(key[2], "1234ABCD|crc"), "sorted: %s", key[0]);
   CHECK(!names[GFX_THUMBNAIL_RESULT_SNAPS], "no snap for A");
   CHECK(string_is_equal(gfx_thumbnail_results_find(t, "/r/b.nes", "B",
         "Sys", GFX_THUMBNAIL_RESULT_SNAPS), "B (Europe).png"),
         "find after sort");
   CHECK(!gfx_thumbnail_results_find(t, "/r/b.nes", "B2", "Sys",
         GFX_THUMBNAIL_RESULT_SNAPS), "the label is part of the key");
   CHECK(!gfx_thumbnail_results_find(t, "/r/b.nes", "B", "Other",
         GFX_THUMBNAIL_RESULT_SNAPS), "the system is part of the key");
   CHECK(!gfx_thumbnail_results_find(t, "/r/b.nes", "B", "Sys",
         GFX_THUMBNAIL_RESULT_BOXARTS), "no boxart for B");
   gfx_thumbnail_results_free(t);
   gfx_thumbnail_results_free(NULL);

   /* Keys kept as a cache file is read, then taken by the record */
   t      = gfx_thumbnail_results_new();
   key[0] = gfx_thumbnail_results_keep(t, 0, "/r/c.nes");
   key[1] = gfx_thumbnail_results_keep(t, 1, "C");
   key[2] = gfx_thumbnail_results_keep(t, 2, "");
   key[3] = gfx_thumbnail_results_keep(t, 3, "Sys");
   CHECK(gfx_thumbnail_results_add_kept(t, key) == 0, "kept record");
   gfx_thumbnail_results_get(t, 0, key, names);
   {
      const char *sys = key[3];
      const char *crc = key[2];
      CHECK(gfx_thumbnail_results_keep(t, 3, "Sys") == sys
            && gfx_thumbnail_results_keep(t, 2, "") == crc,
            "the last record's crc32 and system are shared");
      CHECK(gfx_thumbnail_results_keep(t, 3, "Other") != sys
            && gfx_thumbnail_results_keep(t, 0, "/r/c.nes") != key[0],
            "a path and another system are copied");
   }
   CHECK(!gfx_thumbnail_results_keep(t, 4, "x"), "four keys");
   CHECK(string_is_equal(key[0], "/r/c.nes") && string_is_equal(key[1], "C"),
         "kept keys read back");
   gfx_thumbnail_results_sort(t);
   CHECK(!gfx_thumbnail_results_keep(t, 0, "/r/d.nes"),
         "nothing kept once sorted");
   gfx_thumbnail_results_free(t);
   if (failures == had)
      fprintf(stderr, "[pass] table\n");
}

static void lane_table_edges(void)
{
   const char *key[4];
   const char *key2[4];
   const char *names[GFX_THUMBNAIL_RESULT_TYPES];
   static char big[20000];
   unsigned had               = failures;
   gfx_thumbnail_results_t *t = gfx_thumbnail_results_new();
   size_t a                   = gfx_thumbnail_results_add(t,
         "/r/a.nes", "A", "", "Sys");
   size_t k1                  = gfx_thumbnail_results_add(t,
         "/r/k.nes", "K", "", "Sys");
   size_t k2                  = gfx_thumbnail_results_add(t,
         "/r/k.nes", "K", "", "Sys");

   gfx_thumbnail_results_set(t, k1, GFX_THUMBNAIL_RESULT_BOXARTS,
         "K box.png");
   gfx_thumbnail_results_set(t, k2, GFX_THUMBNAIL_RESULT_SNAPS,
         "K snap.png");
   gfx_thumbnail_results_get(t, a, key, names);
   gfx_thumbnail_results_get(t, k1, key2, names);
   CHECK(key[2] == key2[2] && key[3] == key2[3],
         "one copy of a shared crc32 and system");
   gfx_thumbnail_results_sort(t);
   CHECK(string_is_equal(gfx_thumbnail_results_find(t, "/r/k.nes", "K",
         "Sys", GFX_THUMBNAIL_RESULT_BOXARTS), "K box.png")
      && string_is_equal(gfx_thumbnail_results_find(t, "/r/k.nes", "K",
         "Sys", GFX_THUMBNAIL_RESULT_SNAPS), "K snap.png"),
         "sorted: every record of a duplicate key is searched");
   CHECK(gfx_thumbnail_results_add(t, "/r/z.nes", "Z", "", "Sys")
         == (size_t)-1 && gfx_thumbnail_results_count(t) == 3,
         "no add after sort");
   gfx_thumbnail_results_free(t);

   memset(big, 'b', sizeof(big) - 1);
   big[sizeof(big) - 1] = '\0';
   t = gfx_thumbnail_results_new();
   a = gfx_thumbnail_results_add(t, "/r/big.nes", "Big", "", "Sys");
   CHECK(gfx_thumbnail_results_set(t, a, GFX_THUMBNAIL_RESULT_BOXARTS, big)
         && gfx_thumbnail_results_set(t, a, GFX_THUMBNAIL_RESULT_SNAPS,
            "after.png"), "set past one block");
   CHECK(string_is_equal(gfx_thumbnail_results_find(t, "/r/big.nes", "Big",
         "Sys", GFX_THUMBNAIL_RESULT_BOXARTS), big)
      && string_is_equal(gfx_thumbnail_results_find(t, "/r/big.nes", "Big",
         "Sys", GFX_THUMBNAIL_RESULT_SNAPS), "after.png"),
         "a name larger than a block");
   gfx_thumbnail_results_free(t);
   if (failures == had)
      fprintf(stderr, "[pass] table edges\n");
}

#define STEPPED_RECS (3 * GFX_THUMBNAIL_MATCH_SORT_STEP + 17)

struct stepped_ref
{
   gfx_thumb_result_t rec;
   size_t seq;
};

static int stepped_ref_cmp(const void *a, const void *b)
{
   const struct stepped_ref *x = (const struct stepped_ref*)a;
   const struct stepped_ref *y = (const struct stepped_ref*)b;
   int r = gfx_thumb_results_cmp_rec(&x->rec, &y->rec);
   return r ? r : (x->seq > y->seq) - (x->seq < y->seq);
}

/* Few keys for many records, so keys repeat; every third has no name. */
static gfx_thumbnail_results_t *stepped_table(size_t n)
{
   gfx_thumbnail_results_t *t = gfx_thumbnail_results_new();
   size_t i;
   for (i = 0; t && i < n; i++)
   {
      char path[32];
      char label[16];
      char name[32];
      unsigned v = (unsigned)((i * 7919) % 16384);
      size_t rec;
      snprintf(path, sizeof(path), "/r/%u.nes", v % 1500);
      snprintf(label, sizeof(label), "L%u", v % 7);
      rec = gfx_thumbnail_results_add(t, path, label,
            (v & 1) ? "" : "00000000|crc", (v & 2) ? "Sys" : "Other");
      if (rec == (size_t)-1)
      {
         gfx_thumbnail_results_free(t);
         return NULL;
      }
      snprintf(name, sizeof(name), "%u-%u.png", v, (unsigned)i);
      if (v % 3)
         gfx_thumbnail_results_set(t, rec,
               v % GFX_THUMBNAIL_RESULT_TYPES, name);
   }
   return t;
}

static void lane_inline_notes(void)
{
   gfx_thumbnail_results_t *t = gfx_thumb_notes_new();
   char large[2048];
   const char *path;
   unsigned i;
   CHECK(t != NULL, "allocate compact notes");
   if (!t)
      return;
   for (i = 0; i < 8; i++)
      CHECK(gfx_thumbnail_results_add(t, "Game.zip", "Game", "", "Sys") == i,
            "fill inline notes");
   path = t->recs[0].key[0];
   memset(large, 'x', sizeof(large) - 1);
   large[sizeof(large) - 1] = '\0';
   oom_hits = 0;
   oom_size = sizeof(*t->blocks) + GFX_THUMB_RESULTS_BLOCK;
   CHECK(!gfx_thumbnail_results_set(t, 0, 0, large) && oom_hits == 1,
         "failed string growth leaves inline notes in place");
   oom_size = 0;
   CHECK(gfx_thumbnail_results_set(t, 0, 0, large), "retry string growth");
   for (; i < 65; i++)
      CHECK(gfx_thumbnail_results_add(t, "Other.zip", "Other", "", "Sys") == i,
            "grow past inline and heap records");
   CHECK(t->recs[0].key[0] == path && string_is_equal(path, "Game.zip")
         && string_is_equal(t->recs[0].names[0], large),
         "inline and spilled strings survive record growth");
   gfx_thumbnail_results_free(t);
}

static void lane_lazy_results_sort(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      gfx_thumbnail_results_t *t = gfx_thumbnail_results_new();
      const char *key[4], *names[GFX_THUMBNAIL_RESULT_TYPES];
      unsigned i;
      if (!t)
      {
         CHECK(false, "allocate lazy results table");
         return;
      }
      /* One record past the point where the merge fits in the tail. */
      for (i = 0; i < 33; i++)
         CHECK(gfx_thumbnail_results_add(t, pass && i == 31 ? "a" : "b",
                  "Game", "", "Sys") == i, "add lazy result %u", i);
      CHECK(gfx_thumbnail_results_set(t, 0, 0, "first.png"), "set first result");
      oom_hits = 0;
      /* Leave the string block one byte short of a full merge. */
      t->blocks->used = t->blocks->size - 33 * sizeof(*t->recs) + 1;
      oom_size = 33 * sizeof(*t->recs);
      CHECK(gfx_thumbnail_results_sort_step(t) && !t->scratch && !oom_hits,
            "scan without merge allocation");
      gfx_thumbnail_results_get(t, 0, key, names);
      CHECK(!key[0] && !names[0]
            && !gfx_thumbnail_results_find(t, "b", "Game", "Sys", 0)
            && !gfx_thumbnail_results_set(t, 0, 0, "other.png")
            && gfx_thumbnail_results_add(t, "c", "Game", "", "Sys") == (size_t)-1,
            "hide records and reject changes during scan");
      gfx_thumbnail_results_sort(t);
      CHECK(oom_hits == pass && !t->sorting && !t->scratch && !t->sort.moved
            && t->sorted == !pass && string_is_equal("first.png",
               gfx_thumbnail_results_find(t, "b", "Game", "Sys", 0)),
            "ordered completion or linear fallback after allocation failure");
      oom_size = 0;
      gfx_thumbnail_results_sort(t);
      CHECK(t->sorted && (!pass || t->sort.moved), "retry deferred sort");
      gfx_thumbnail_results_free(t);
   }
   {
      gfx_thumbnail_results_t *t = stepped_table(33);
      size_t bytes = 33 * sizeof(gfx_thumb_result_t);
      if (!t)
      {
         CHECK(false, "allocate string tail table");
         return;
      }
      t->blocks->used = t->blocks->size - bytes;
      t->blocks->data[t->blocks->used - 1] = 'x';
      oom_hits = 0;
      oom_size = bytes;
      CHECK(gfx_thumbnail_results_sort_step(t) && !t->scratch
            && t->sort.dst == t->blocks->data + t->blocks->used,
            "merge into the exact-fit string tail");
      gfx_thumbnail_results_sort(t);
      CHECK(t->sorted && !oom_hits && !t->scratch
            && t->blocks->data[t->blocks->used - 1] == 'x'
            && gfx_thumbnail_results_set(t, 0, 0, "after.png")
            && string_is_equal(t->recs[0].names[0], "after.png"),
            "reuse the borrowed space for strings after sorting");
      gfx_thumbnail_results_free(t);
      t = stepped_table(33);
      CHECK(t && gfx_thumbnail_results_sort_step(t) && !t->scratch
            && t->sort.moved && !oom_hits, "cancel string tail merge");
      gfx_thumbnail_results_free(t);
      oom_size = 0;
   }
   {
      gfx_thumbnail_results_t *t = stepped_table(32);
      oom_hits = 0;
      oom_size = 32 * sizeof(gfx_thumb_result_t);
      CHECK(t && gfx_thumbnail_results_sort_step(t) && !t->scratch
            && t->sort.dst == (char*)(t->recs + 32) && t->sort.moved,
            "merge into the exact-fit record tail");
      gfx_thumbnail_results_sort(t);
      CHECK(t && t->sorted && !oom_hits && !t->scratch,
            "finish borrowed merge without allocating");
      gfx_thumbnail_results_free(t);
      t = stepped_table(32);
      CHECK(t && gfx_thumbnail_results_sort_step(t) && !t->scratch,
            "cancel borrowed merge");
      gfx_thumbnail_results_free(t);
      oom_size = 0;
   }
}

/* With capacity 8192 the unused records hold two, one or no arrays
 * of path/record pairs. Force the owned allocation to fail before any
 * record moves, then retry and check stable order across a long cycle.
 * The last table exercises direct merging for repeated paths. */
static void lane_indirect_results(void)
{
   static const size_t counts[] = { 5000, 6400, 8192, 32768 };
   unsigned pass;
   for (pass = 0; pass < 4; pass++)
   {
      size_t i;
      size_t n = counts[pass];
      gfx_thumbnail_results_t *t = gfx_thumbnail_results_new();
      if (!t)
      {
         CHECK(false, "allocate indirect results table");
         return;
      }
      for (i = 0; i < n; i++)
         if (gfx_thumbnail_results_add(t, i ? "a" : "b", "Game", "", "Sys") != i)
            break;
      CHECK(i == n, "fill indirect results");
      if (i != n)
      {
         gfx_thumbnail_results_free(t);
         continue;
      }
      gfx_thumbnail_results_set(t, 1, 0, "first.png");
      gfx_thumbnail_results_set(t, n - 1, 0, "last.png");
      oom_hits = 0;
      oom_size = n * ((pass == 1 || pass == 2)
            ? pass * 2 * sizeof(void*) : sizeof(*t->recs));
      gfx_thumbnail_results_sort(t);
      CHECK(oom_hits == (pass != 0) && t->sorted == !pass && !t->sorting
            && (!pass || !strcmp(t->recs[0].key[0], "b")),
            "borrow available arrays and preserve records on failure %u", pass);
      oom_size = 0;
      gfx_thumbnail_results_sort(t);
      CHECK(t->sorted && !t->scratch && !strcmp(t->recs[n - 1].key[0], "b")
            && string_is_equal(t->recs[0].names[0], "first.png")
            && string_is_equal(t->recs[n - 2].names[0], "last.png"),
            "stable rotation across steps %u", pass);
      gfx_thumbnail_results_free(t);
   }
}

static bool same_str(const char *a, const char *b)
{
   return (!a || !b) ? a == b : string_is_equal(a, b);
}

/* Stepped equals qsort made stable, and finds the first match in add
 * order, as an unsorted table's linear find does. */
static void lane_table_steps(void)
{
   static const size_t lens[] = { 0, 1, 2, 31, 32, 33, STEPPED_RECS };
   unsigned had = failures;
   size_t n;
   for (n = 0; n < ARRAY_SIZE(lens); n++)
   {
      size_t len                 = lens[n];
      gfx_thumbnail_results_t *a = stepped_table(len);
      gfx_thumbnail_results_t *b = stepped_table(len);
      struct stepped_ref *ref    = (struct stepped_ref*)
         malloc((len + 1) * sizeof(*ref));
      size_t i;
      unsigned type;
      if (!a || !b || !ref)
      {
         CHECK(false, "OOM at %u records", (unsigned)len);
         gfx_thumbnail_results_free(a);
         gfx_thumbnail_results_free(b);
         free(ref);
         continue;
      }
      for (i = 0; i < len; i++)
      {
         ref[i].rec = a->recs[i];
         ref[i].seq = i;
      }
      qsort(ref, len, sizeof(*ref), stepped_ref_cmp);
      while (gfx_thumbnail_results_sort_step(a));
      CHECK(a->sorted && !b->sorted && !a->scratch
            && gfx_thumbnail_results_count(a) == len,
            "sorted at %u records", (unsigned)len);
      for (i = 0; i < len; i++)
      {
         const gfx_thumb_result_t *x = &a->recs[i];
         bool same                   = true;
         if (memcmp(x, &ref[i].rec, sizeof(*x)))
         {
            CHECK(false, "record %u of %u is not qsort's stable order",
                  (unsigned)i, (unsigned)len);
            break;
         }
         for (type = 0; type < GFX_THUMBNAIL_RESULT_TYPES; type++)
            same = same && same_str(gfx_thumbnail_results_find(a,
                     x->key[0], x->key[1], x->key[3], type),
                  gfx_thumbnail_results_find(b, x->key[0], x->key[1],
                     x->key[3], type));
         if (!same)
         {
            CHECK(false, "record %u of %u: not the first match in add order",
                  (unsigned)i, (unsigned)len);
            break;
         }
      }
      gfx_thumbnail_results_free(a);
      gfx_thumbnail_results_free(b);
      free(ref);
   }
   if (failures == had)
      fprintf(stderr, "[pass] table steps\n");
}

/* No step moves more than the step size; the table is shut meanwhile. */
static void lane_table_steps_bounded(void)
{
   const char *key[4];
   const char *names[GFX_THUMBNAIL_RESULT_TYPES];
   const gfx_thumb_result_t *probe = NULL;
   unsigned had                    = failures;
   size_t steps                    = 0;
   size_t most                     = 0;
   size_t i;
   gfx_thumbnail_results_t *t      = stepped_table(STEPPED_RECS);

   key[0] = key[1] = key[2] = NULL;
   for (i = 0; t && i < t->count && !probe; i++)
      if (t->recs[i].names[GFX_THUMBNAIL_RESULT_BOXARTS])
         probe = &t->recs[i];
   CHECK(probe, "a record with a boxart");
   if (probe)
   {
      key[0] = probe->key[0];
      key[1] = probe->key[1];
      key[2] = probe->key[3];
   }
   for (;;)
   {
      const char *base = t ? t->sort.base : NULL;
      size_t moved     = t ? t->sort.moved : 0;
      bool more        = gfx_thumbnail_results_sort_step(t);
      size_t m;
      if (!t)
         break;
      m = (t->sort.base == base) ? t->sort.moved - moved : t->sort.moved;
      if (m > most)
         most = m;
      if (!more)
         break;
      if (!steps++)
      {
         const char *got[4];
         bool cleared = true;
         for (i = 0; i < 4; i++)
            got[i] = "stale";
         for (i = 0; i < GFX_THUMBNAIL_RESULT_TYPES; i++)
            names[i] = "stale";
         gfx_thumbnail_results_get(t, 0, got, names);
         for (i = 0; i < 4; i++)
            cleared = cleared && !got[i];
         for (i = 0; i < GFX_THUMBNAIL_RESULT_TYPES; i++)
            cleared = cleared && !names[i];
         CHECK(!gfx_thumbnail_results_find(t, key[0], key[1], key[2],
               GFX_THUMBNAIL_RESULT_BOXARTS)
            && gfx_thumbnail_results_add(t, "/r/z.nes", "Z", "", "Sys")
               == (size_t)-1
            && !gfx_thumbnail_results_set(t, 0,
               GFX_THUMBNAIL_RESULT_BOXARTS, "z.png")
            && gfx_thumbnail_results_count(t) == STEPPED_RECS,
            "the table is shut while it sorts");
         CHECK(cleared, "a refused get clears its outputs");
      }
   }
   CHECK(most && most <= GFX_THUMBNAIL_MATCH_SORT_STEP,
         "at most %u moves a step, not %u",
         (unsigned)GFX_THUMBNAIL_MATCH_SORT_STEP, (unsigned)most);
   CHECK(steps > STEPPED_RECS / GFX_THUMBNAIL_MATCH_SORT_STEP,
         "%u steps", (unsigned)steps);
   CHECK(t && t->sorted && probe && gfx_thumbnail_results_find(t, key[0],
         key[1], key[2], GFX_THUMBNAIL_RESULT_BOXARTS),
         "found once sorted");
   gfx_thumbnail_results_free(t);
   if (failures == had)
      fprintf(stderr, "[pass] table steps bounded (%u steps, at most %u "
            "moves)\n", (unsigned)steps + 1, (unsigned)most);
}

static void lane_store(void)
{
   char cache[PATH_MAX_LENGTH];
   unsigned had = failures;
   gfx_thumbnail_results_t *t;
   size_t rec;

   CHECK(gfx_thumbnail_results_open("/p/one.lpl")
         == (GFX_THUMBNAIL_RESULTS_LOAD | GFX_THUMBNAIL_RESULTS_RESOLVE),
         "first open needs a load and a resolve");
   t   = gfx_thumbnail_results_new();
   rec = gfx_thumbnail_results_add(t, "/r/a.nes", "A", "", "Sys");
   gfx_thumbnail_results_set(t, rec, GFX_THUMBNAIL_RESULT_BOXARTS,
         "A (USA).png");
   gfx_thumbnail_results_sort(t);
   CHECK(gfx_thumbnail_results_install("/p/one.lpl", t, NULL, false),
         "install while kept");
   CHECK(gfx_thumbnail_results_open("/p/one.lpl")
         == GFX_THUMBNAIL_RESULTS_RESOLVE, "loaded, not resolved");
   CHECK(string_is_equal(find_box("/r/a.nes", "A", "Sys"), "A (USA).png"),
         "lookup");
   CHECK(gfx_thumbnail_results_note("/p/one.lpl", "/r/a.nes", "A", "Sys",
         GFX_THUMBNAIL_RESULT_BOXARTS, "A.png"), "note");
   CHECK(string_is_equal(find_box("/r/a.nes", "A", "Sys"), "A (USA).png"),
         "its own table's pick outranks a note");
   CHECK(!gfx_thumbnail_results_note("/p/never.lpl", "/r/a.nes", "A", "Sys",
         GFX_THUMBNAIL_RESULT_BOXARTS, "x.png"), "no note for a playlist not kept");

   t = gfx_thumbnail_results_new();
   gfx_thumbnail_results_sort(t);
   CHECK(gfx_thumbnail_results_install("/p/one.lpl", t, NULL, true),
         "install resolved");
   CHECK(gfx_thumbnail_results_open("/p/one.lpl") == 0, "nothing more needed");
   CHECK(string_is_equal(find_box("/r/a.nes", "A", "Sys"), "A.png"),
         "notes outlive a new table");

   gfx_thumbnail_results_open("/p/2.lpl");
   gfx_thumbnail_results_open("/p/3.lpl");
   gfx_thumbnail_results_open("/p/4.lpl");
   gfx_thumbnail_results_open("/p/5.lpl");
   CHECK(!find_box("/r/a.nes", "A", "Sys"), "four newer playlists push it out");
   CHECK(!gfx_thumbnail_results_install("/p/one.lpl",
         gfx_thumbnail_results_new(), NULL, true),
         "no install once pushed out");
   CHECK(!gfx_thumbnail_results_open("/p/one.lpl")
         && string_is_equal(find_box("/r/a.nes", "A", "Sys"), "A.png"),
         "reopened before its note was written: table and note come back");

   path_mkdir(FIX);
   fill_pathname_join_special(cache, FIX, "gone.lpl.thumbs", sizeof(cache));
   CHECK(write_text(cache, "{}"), "write %s", cache);
   fill_pathname_join_special(cache, FIX, "gone.lpl", sizeof(cache));
   gfx_thumbnail_results_open(cache);
   gfx_thumbnail_results_forget(cache);
   strlcat(cache, ".thumbs", sizeof(cache));
   CHECK(!path_is_valid(cache), "forget deletes %s", cache);

   gfx_thumbnail_results_deinit();
   CHECK(gfx_thumbnail_results_open("/p/one.lpl")
         == (GFX_THUMBNAIL_RESULTS_LOAD | GFX_THUMBNAIL_RESULTS_RESOLVE),
         "deinit ends the session");
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] store\n");
}

static void lane_store_order(void)
{
   unsigned had = failures;
   gfx_thumbnail_results_t *t;
   size_t rec;

   gfx_thumbnail_results_open("/p/history.lpl");
   t   = gfx_thumbnail_results_new();
   rec = gfx_thumbnail_results_add(t, "/r/a.nes", "A", "", "Sys");
   gfx_thumbnail_results_set(t, rec, GFX_THUMBNAIL_RESULT_BOXARTS,
         "A (Japan).png");
   gfx_thumbnail_results_sort(t);
   gfx_thumbnail_results_install("/p/history.lpl", t, NULL, false);
   gfx_thumbnail_results_open("/p/b.lpl");
   CHECK(gfx_thumbnail_results_note("/p/b.lpl", "/r/a.nes", "A", "Sys",
         GFX_THUMBNAIL_RESULT_BOXARTS, "A.png"), "note");
   CHECK(string_is_equal(find_box("/r/a.nes", "A", "Sys"), "A.png"),
         "a note beats an earlier playlist's table");
   gfx_thumbnail_results_note("/p/b.lpl", "/r/c.nes", "C", "Sys",
         GFX_THUMBNAIL_RESULT_BOXARTS, "C.png");
   CHECK(gfx_thumbnail_results_note("/p/b.lpl", "/r/c.nes", "C", "Sys",
         GFX_THUMBNAIL_RESULT_BOXARTS, "C (USA).png"), "second note");
   CHECK(string_is_equal(find_box("/r/c.nes", "C", "Sys"), "C (USA).png"),
         "the newest note wins");
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] store order\n");
}

static void lane_shared_artwork(void)
{
   gfx_thumbnail_results_t *older = gfx_thumbnail_results_new();
   gfx_thumbnail_results_t *newer = gfx_thumbnail_results_new();
   char filename[] = "Game.png";
   size_t a = gfx_thumbnail_results_add(older, "/game", "Game", "", "Sys");
   size_t b = gfx_thumbnail_results_add(newer, "/game", "Game", "", "Sys");
   const char *stored;
   CHECK(gfx_thumbnail_results_set(older, a, GFX_THUMBNAIL_RESULT_BOXARTS, filename)
         && gfx_thumbnail_results_set(older, a, GFX_THUMBNAIL_RESULT_TITLES, "Other.png")
         && gfx_thumbnail_results_set(older, a, GFX_THUMBNAIL_RESULT_SNAPS, "Game.png")
         && gfx_thumbnail_results_set(newer, b, GFX_THUMBNAIL_RESULT_TITLES, "New.png"),
         "populate artwork in reverse order");
   filename[0] = 'X';
   stored = gfx_thumbnail_results_find(older, "/game", "Game", "Sys",
         GFX_THUMBNAIL_RESULT_SNAPS);
   CHECK(stored && !strcmp(stored, "Game.png")
         && stored == gfx_thumbnail_results_find(older, "/game", "Game", "Sys",
               GFX_THUMBNAIL_RESULT_BOXARTS), "equal artwork shares owned storage");
   newer = gfx_thumb_results_merge(newer, older);
   stored = gfx_thumbnail_results_find(newer, "/game", "Game", "Sys",
         GFX_THUMBNAIL_RESULT_SNAPS);
   CHECK(stored && !strcmp(stored, "Game.png")
         && stored == gfx_thumbnail_results_find(newer, "/game", "Game", "Sys",
               GFX_THUMBNAIL_RESULT_BOXARTS)
         && string_is_equal(gfx_thumbnail_results_find(newer, "/game", "Game",
               "Sys", GFX_THUMBNAIL_RESULT_TITLES), "New.png"),
         "merged names share storage after source release and newer titles win");
   gfx_thumbnail_results_free(newer);
}

static void lane_forget(void)
{
   static char playlist[PATH_MAX_LENGTH];
   static char cache[PATH_MAX_LENGTH];
   unsigned had = failures;
   gfx_thumbnail_results_t *t;
   size_t rec;
   size_t n;

   path_mkdir(FIX);
   gfx_thumbnail_results_open(FIX "/r1.lpl");
   gfx_thumbnail_results_open(FIX "/r2.lpl");
   gfx_thumbnail_results_open(FIX "/r3.lpl");
   gfx_thumbnail_results_install(FIX "/r1.lpl",
         gfx_thumbnail_results_new(), NULL, true);
   gfx_thumbnail_results_install(FIX "/r2.lpl",
         gfx_thumbnail_results_new(), NULL, true);
   gfx_thumbnail_results_install(FIX "/r3.lpl",
         gfx_thumbnail_results_new(), NULL, true);
   gfx_thumbnail_results_forget(FIX "/r1.lpl");
   CHECK(gfx_thumbnail_results_open(FIX "/r1.lpl")
         & GFX_THUMBNAIL_RESULTS_RESOLVE, "forgotten: resolve again");
   CHECK(!(gfx_thumbnail_results_open(FIX "/r2.lpl")
         & GFX_THUMBNAIL_RESULTS_RESOLVE)
      && !(gfx_thumbnail_results_open(FIX "/r3.lpl")
         & GFX_THUMBNAIL_RESULTS_RESOLVE), "the others stay resolved");

   gfx_thumbnail_results_open(FIX "/held.lpl");
   t   = gfx_thumbnail_results_new();
   rec = gfx_thumbnail_results_add(t, "/r/h.nes", "H", "", "Sys");
   gfx_thumbnail_results_set(t, rec, GFX_THUMBNAIL_RESULT_BOXARTS, "H.png");
   gfx_thumbnail_results_sort(t);
   gfx_thumbnail_results_install(FIX "/held.lpl", t, NULL, false);
   gfx_thumbnail_results_note(FIX "/held.lpl", "/r/n.nes", "N", "Sys",
         GFX_THUMBNAIL_RESULT_BOXARTS, "N.png");
   CHECK(string_is_equal(find_box("/r/h.nes", "H", "Sys"), "H.png")
      && string_is_equal(find_box("/r/n.nes", "N", "Sys"), "N.png"),
         "held");
   gfx_thumbnail_results_forget(FIX "/held.lpl");
   CHECK(!find_box("/r/h.nes", "H", "Sys")
      && !find_box("/r/n.nes", "N", "Sys"), "forget drops table and notes");

   /* A task that ends after its playlist is gone */
   gfx_thumbnail_results_open(FIX "/late.lpl");
   gfx_thumbnail_results_forget(FIX "/late.lpl");
   t   = gfx_thumbnail_results_new();
   rec = gfx_thumbnail_results_add(t, "/r/l.nes", "L", "", "Sys");
   gfx_thumbnail_results_set(t, rec, GFX_THUMBNAIL_RESULT_BOXARTS, "L.png");
   gfx_thumbnail_results_sort(t);
   CHECK(!gfx_thumbnail_results_install(FIX "/late.lpl", t, NULL, true)
      && !find_box("/r/l.nes", "L", "Sys"), "no table after forget");
   CHECK(gfx_thumbnail_results_open(FIX "/late.lpl")
         & GFX_THUMBNAIL_RESULTS_RESOLVE, "not marked resolved after forget");

   /* <playlist>.thumbs cut short to <playlist>.th */
   n = strlcpy(playlist, FIX "/", sizeof(playlist));
   while (n + STRLEN_CONST("./t.lpl") <= sizeof(playlist) - 4)
      n = strlcat(playlist, "./", sizeof(playlist));
   while (n + STRLEN_CONST("t.lpl") < sizeof(playlist) - 4)
      n = strlcat(playlist, "x", sizeof(playlist));
   strlcat(playlist, "t.lpl", sizeof(playlist));
   strlcpy(cache, playlist, sizeof(cache));
   strlcat(cache, ".th", sizeof(cache));
   if (write_text(cache, "x"))
   {
      gfx_thumbnail_results_forget(playlist);
      CHECK(path_is_valid(cache), "a cut-short cache path is not deleted");
      filestream_delete(cache);
   }
   else
      fprintf(stderr, "[skip] a %u-byte path is not writable here\n",
            (unsigned)strlen(cache));
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] forget\n");
}

static void lane_rename(void)
{
   static char playlist[PATH_MAX_LENGTH];
   static char cache[PATH_MAX_LENGTH];
   unsigned had = failures;
   gfx_thumbnail_results_t *t;
   size_t rec;
   size_t n;

   path_mkdir(FIX);
   CHECK(write_text(FIX "/old.lpl.thumbs", "{}"), "write old cache");
   gfx_thumbnail_results_open(FIX "/new.lpl");
   gfx_thumbnail_results_install(FIX "/new.lpl",
         gfx_thumbnail_results_new(), NULL, true);
   gfx_thumbnail_results_open(FIX "/old.lpl");
   t   = gfx_thumbnail_results_new();
   rec = gfx_thumbnail_results_add(t, "/r/o.nes", "O", "", "Sys");
   gfx_thumbnail_results_set(t, rec, GFX_THUMBNAIL_RESULT_BOXARTS, "O.png");
   gfx_thumbnail_results_sort(t);
   gfx_thumbnail_results_install(FIX "/old.lpl", t, NULL, true);
   gfx_thumbnail_results_rename(FIX "/old.lpl", FIX "/new.lpl");
   CHECK(path_is_valid(FIX "/new.lpl.thumbs")
      && !path_is_valid(FIX "/old.lpl.thumbs"), "the cache moves");
   CHECK(!find_box("/r/o.nes", "O", "Sys"), "the old table is dropped");
   CHECK(gfx_thumbnail_results_open(FIX "/new.lpl")
         == (GFX_THUMBNAIL_RESULTS_LOAD | GFX_THUMBNAIL_RESULTS_RESOLVE),
         "the new path loads the moved cache and resolves");
   CHECK(gfx_thumbnail_results_open(FIX "/old.lpl")
         & GFX_THUMBNAIL_RESULTS_RESOLVE, "the old path resolves again");
   filestream_delete(FIX "/new.lpl.thumbs");

   /* Pushed out while resolving, then renamed */
   gfx_thumbnail_results_open(FIX "/out.lpl");
   gfx_thumbnail_results_open("/p/2.lpl");
   gfx_thumbnail_results_open("/p/3.lpl");
   gfx_thumbnail_results_open("/p/4.lpl");
   gfx_thumbnail_results_open("/p/5.lpl");
   gfx_thumbnail_results_rename(FIX "/out.lpl", FIX "/in.lpl");
   CHECK(!gfx_thumbnail_results_install(FIX "/out.lpl",
         gfx_thumbnail_results_new(), NULL, true), "a late resolve is dropped");
   CHECK(gfx_thumbnail_results_open(FIX "/out.lpl")
         & GFX_THUMBNAIL_RESULTS_RESOLVE, "and not marked resolved");
   CHECK(!path_is_valid(FIX "/in.lpl.thumbs"), "no cache: nothing moves");

   /* <playlist>.thumbs cut short, as old and as new name */
   n = strlcpy(playlist, FIX "/", sizeof(playlist));
   while (n + STRLEN_CONST("./t.lpl") <= sizeof(playlist) - 4)
      n = strlcat(playlist, "./", sizeof(playlist));
   while (n + STRLEN_CONST("t.lpl") < sizeof(playlist) - 4)
      n = strlcat(playlist, "x", sizeof(playlist));
   strlcat(playlist, "t.lpl", sizeof(playlist));
   strlcpy(cache, playlist, sizeof(cache));
   strlcat(cache, ".th", sizeof(cache));
   if (write_text(cache, "x"))
   {
      gfx_thumbnail_results_rename(playlist, FIX "/short.lpl");
      CHECK(path_is_valid(cache) && !path_is_valid(FIX "/short.lpl.thumbs"),
            "a cut-short old cache path is not moved");
      filestream_delete(cache);
      CHECK(write_text(FIX "/short.lpl.thumbs", "{}"), "write short cache");
      gfx_thumbnail_results_rename(FIX "/short.lpl", playlist);
      CHECK(path_is_valid(FIX "/short.lpl.thumbs") && !path_is_valid(cache),
            "nor to a cut-short new one");
      filestream_delete(FIX "/short.lpl.thumbs");
   }
   else
      fprintf(stderr, "[skip] a %u-byte path is not writable here\n",
            (unsigned)strlen(cache));
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] rename\n");
}

/* Virtual clock: NBIO_XFER_TICK_USEC is 4000, so 1500 per reading
 * ends the window after a couple of work items. */
static retro_time_t clock_now;
static retro_time_t clock_step;
static unsigned notified;
static char pl_path[PATH_MAX_LENGTH];

/* The threaded lane runs with a step of 0, so the worker only reads. */
retro_time_t cpu_features_get_time_usec(void)
{
   if (clock_step)
      clock_now += clock_step;
   return clock_now;
}
uint64_t cpu_features_get(void) { return 0; }
/* History entries' core: its info lists the NES database first. */
#define HIST_CORE "/cores/nes_libretro.so"
static core_info_t hist_core;
bool core_info_find(const char *core_path, core_info_t **core_info)
{
   bool found = hist_core.databases && string_is_equal(core_path, HIST_CORE);
   if (core_info)
      *core_info = found ? &hist_core : NULL;
   return found;
}
bool core_info_core_file_id_is_equal(const char *a, const char *b) { return false; }
void frontend_driver_attach_console(void) { }
void frontend_driver_detach_console(void) { }
void ui_companion_driver_notify_thumbnails(const char *playlist_path)
{
   if (string_is_equal(playlist_path, pl_path))
      notified++;
}

/* The menu shows the cached playlist; a refresh reloads its art. */
static unsigned refreshed;
static void count_refresh(void *data, size_t i,
      enum menu_thumbnail_refresh_reason reason) { refreshed++; }
static menu_ctx_driver_t refresh_driver;
static struct menu_state menu_stub;
struct menu_state *menu_state_get_ptr(void) { return &menu_stub; }

/* One work item per check: past the window at the second reading */
#define ONE_ITEM 5000

#define SYS     "Nintendo - Nintendo Entertainment System"
#define DB_NAME SYS ".lpl"

typedef struct
{
   const char *path;
   const char *label;
   const char *crc32;
} fx_entry_t;

static const fx_entry_t fx_entries[] =
{
   { "/roms/zelda.nes",           "Legend of Zelda, The (U) [!]", "00000000|crc" },
   { "/roms/smb.nes",             "super mario bros",             "00000000|crc" },
   { "/roms/poke.nes",            "Pokemon Yellow (U)",           "00000000|crc" },
   { "/roms/tetris-tengen.nes",   "Tetris (USA) (Tengen) (Unl)",  "00000000|crc" },
   { "/roms/metroid.nes",         "Metroid (USA)",                "00000000|crc" },
   { "/roms/Kid Icarus (USA).nes", "",                            "00000000|crc" }
};
#define FX_COUNT (sizeof(fx_entries) / sizeof(fx_entries[0]))

static char cache_path[PATH_MAX_LENGTH];
static char cache_tmp[PATH_MAX_LENGTH];
static char thumbs_dir[PATH_MAX_LENGTH];
static char db_dir[PATH_MAX_LENGTH];

static unsigned cache_reads;
static unsigned cache_writes;
static bool forget_at_rename;

static struct retro_vfs_file_handle *shim_open(const char *path,
      unsigned mode, unsigned hints)
{
   if (     mode == RETRO_VFS_FILE_ACCESS_READ
         && string_is_equal(path, cache_path))
      cache_reads++;
   if (     (mode & RETRO_VFS_FILE_ACCESS_WRITE)
         && string_is_equal(path, cache_tmp))
      cache_writes++;
   return retro_vfs_file_open_impl(path, mode, hints);
}

/* The main thread's forget, landing after the commit checked the
 * playlist and before its rename */
static int shim_rename(const char *old_path, const char *new_path)
{
   if (forget_at_rename && string_is_equal(new_path, cache_path))
   {
      forget_at_rename = false;
      filestream_delete(pl_path);
      gfx_thumbnail_results_forget(pl_path);
   }
   return retro_vfs_file_rename_impl(old_path, new_path);
}

static void shim_vfs(void)
{
   static struct retro_vfs_interface iface;
   struct retro_vfs_interface_info info;

   iface.get_path = retro_vfs_file_get_path_impl;
   iface.open     = shim_open;
   iface.close    = retro_vfs_file_close_impl;
   iface.size     = retro_vfs_file_size_impl;
   iface.tell     = retro_vfs_file_tell_impl;
   iface.seek     = retro_vfs_file_seek_impl;
   iface.read     = retro_vfs_file_read_impl;
   iface.write    = retro_vfs_file_write_impl;
   iface.flush    = retro_vfs_file_flush_impl;
   iface.remove   = retro_vfs_file_remove_impl;
   iface.rename   = shim_rename;
   info.required_interface_version = FILESTREAM_REQUIRED_VFS_VERSION;
   info.iface                      = &iface;
   filestream_vfs_init(&info);
}

static void raw(rjsonwriter_t *w, const char *s)
{
   rjsonwriter_raw(w, s, (int)strlen(s));
}

static bool write_playlist(const fx_entry_t *e, size_t n)
{
   size_t i;
   int _len;
   bool ok;
   rjsonwriter_t *w = rjsonwriter_open_memory();
   raw(w, "{\"version\": \"1.5\", \"items\": [");
   for (i = 0; i < n; i++)
   {
      raw(w, i ? ", {\"path\": " : "{\"path\": ");
      rjsonwriter_add_string(w, e[i].path);
      raw(w, ", \"label\": ");
      rjsonwriter_add_string(w, e[i].label);
      raw(w, ", \"core_path\": \"DETECT\", \"core_name\": \"DETECT\", \"crc32\": ");
      rjsonwriter_add_string(w, e[i].crc32);
      raw(w, ", \"db_name\": ");
      rjsonwriter_add_string(w, DB_NAME);
      raw(w, "}");
   }
   raw(w, "]}\n");
   ok = write_text(pl_path, rjsonwriter_get_memory_buffer(w, &_len));
   rjsonwriter_free(w);
   return ok;
}

static void art(const char *type_dir, const char *name, bool present)
{
   char path[PATH_MAX_LENGTH];
   fill_pathname_join_special(path, thumbs_dir, SYS, sizeof(path));
   fill_pathname_join_special(path, path, type_dir, sizeof(path));
   path_mkdir(path);
   fill_pathname_join_special(path, path, name, sizeof(path));
   /* Wine names files in the Unix locale's charset, so an accented
    * name needs a UTF-8 locale there. */
   if (present)
      CHECK(write_text(path, "png"), "write %s", path);
   else
      filestream_delete(path);
}

static void fixture_init(void)
{
   /* A fresh frame window: a frozen clock never ends a spent one */
   clock_now  += 20000;
   clock_step  = 0;
   notified    = 0;
   refreshed   = 0;
   cache_reads = 0;
   refresh_driver.refresh_thumbnail_image = count_refresh;
   menu_stub.driver_ctx                   = &refresh_driver;
   path_mkdir(FIX);
   fill_pathname_join_special(pl_path, FIX, "Test.lpl", sizeof(pl_path));
   strlcpy(cache_path, pl_path, sizeof(cache_path));
   strlcat(cache_path, ".thumbs", sizeof(cache_path));
   filestream_atomic_temp_name(cache_tmp, sizeof(cache_tmp), cache_path);
   cache_writes = 0;
   fill_pathname_join_special(thumbs_dir, FIX, "thumbnails", sizeof(thumbs_dir));
   fill_pathname_join_special(db_dir, FIX, "db", sizeof(db_dir));
   filestream_delete(cache_path);
   art("Named_Boxarts", "Legend of Zelda, The (USA).png", true);
   art("Named_Snaps",   "Legend of Zelda, The (Europe).png", true);
   art("Named_Boxarts", "Super Mario Bros. (World).png", true);
   art("Named_Boxarts", "Pok\xc3\xa9mon Yellow (USA).png", true);
   art("Named_Boxarts", "Tetris.png", true);
   art("Named_Boxarts", "Tetris (USA).png", true);
   art("Named_Boxarts", "Metroid (USA).png", true);
   art("Named_Boxarts", "Kid Icarus (USA).png", true);
   write_playlist(fx_entries, FX_COUNT);
}

static bool any_finder(retro_task_t *task, void *userdata)
{
   return true;
}

static bool queue_busy(void)
{
   task_finder_data_t find_data;
   find_data.func     = any_finder;
   find_data.userdata = NULL;
   return task_queue_find(&find_data);
}

/* @userdata, when given, takes the resolve's state */
static bool resolve_finder(retro_task_t *task, void *userdata)
{
   pl_thumb_match_t *m = (pl_thumb_match_t*)task->state;
   if (     task->handler != task_pl_thumbnail_match_handler || !m
         || !(m->flags & PL_THUMB_MATCH_FLAG_RESOLVE))
      return false;
   if (userdata)
      *(pl_thumb_match_t**)userdata = m;
   return true;
}

/* Unthreaded only: a worker writes the flags. */
static bool resolve_queued(void)
{
   task_finder_data_t find_data;
   find_data.func     = resolve_finder;
   find_data.userdata = NULL;
   return task_queue_find(&find_data);
}

static pl_thumb_match_t *resolve_state(void)
{
   task_finder_data_t find_data;
   pl_thumb_match_t *m = NULL;
   find_data.func      = resolve_finder;
   find_data.userdata  = &m;
   task_queue_find(&find_data);
   return m;
}

static bool resolve_seen;

/* Tasks that finished leaving work for the main thread's cleanup */
static unsigned leftovers;
static void count_leftovers(retro_task_t *task, retro_time_t took)
{
   pl_thumb_match_t *m = (pl_thumb_match_t*)task->state;
   if (     task->handler == task_pl_thumbnail_match_handler && m
         && m->status == PL_THUMB_MATCH_DONE
         && (     m->dir || m->index || m->want || m->hits
               || m->query || m->writer || m->out
               || (m->lend && !(m->flags & PL_THUMB_MATCH_FLAG_THEN_RESOLVE))
               || m->rdbs || m->system_art || m->scratch || m->scan))
      leftovers++;
}

static bool push_other_regions = true;

static bool push(const char *dir_database)
{
   bool ret;
   /* 3 KB of paths, kept off the stack */
   playlist_config_t *config = (playlist_config_t*)calloc(1,
         sizeof(*config));

   if (!config)
      return false;
   config->capacity = 8192;
   playlist_config_set_path(config, pl_path);
   ret = task_push_pl_thumbnail_match(config, NULL, thumbs_dir,
         dir_database, false, push_other_regions);
   free(config);
   return ret;
}

/* Pumps the queue dry; returns the checks it took. A finished task's
 * callback runs on a later check and may push the next task, so stop
 * only after three checks that found nothing queued. */
static unsigned run(retro_time_t step)
{
   unsigned ticks = 0;
   unsigned idle  = 0;
   if (clock_step != step)
      clock_step = step;
   while (idle < 3 && ticks < 1000000)
   {
      task_queue_check();
      ticks++;
      idle = queue_busy() ? 0 : idle + 1;
      if (task_queue_is_threaded())
      {
         /* A tight poll can exhaust the check budget before a worker
          * finishes even a small folder on a mounted filesystem. */
         if (!idle && !(ticks % 64))
            retro_sleep(1);
      }
      else if (resolve_queued())
         resolve_seen = true;
   }
   return ticks;
}

static const char *box(size_t i)
{
   return find_box(fx_entries[i].path, fx_entries[i].label, SYS);
}

static char *read_cache(void)
{
   void *buf   = NULL;
   int64_t len = 0;
   if (!filestream_read_file(cache_path, &buf, &len))
      return NULL;
   return (char*)buf;
}

static void check_first_session(const char *what)
{
   char *cache;
   CHECK(string_is_equal(box(0), "Legend of Zelda, The (USA).png"),
         "%s: articles and GoodTools tags: %s", what, box(0));
   CHECK(string_is_equal(gfx_thumbnail_results_lookup(fx_entries[0].path,
         fx_entries[0].label, SYS, GFX_THUMBNAIL_RESULT_SNAPS, false),
         "Legend of Zelda, The (Europe).png"), "%s: types resolve apart", what);
   CHECK(string_is_equal(box(1), "Super Mario Bros. (World).png"),
         "%s: case and punctuation: %s", what, box(1));
   CHECK(string_is_equal(box(2), "Pok\xc3\xa9mon Yellow (USA).png"),
         "%s: accents: %s", what, box(2));
   CHECK(!box(3), "%s: the Tengen entry gets nothing: %s", what, box(3));
   CHECK(!box(4), "%s: a label match is left to the menu", what);
   CHECK(!find_box(fx_entries[5].path, "Kid Icarus (USA)", SYS),
         "%s: a file-name match is left to the menu", what);
   cache = read_cache();
   CHECK(cache && strstr(cache, "\"version\": \"1\"")
         && strstr(cache, "Super Mario Bros. (World).png")
         && !strstr(cache, "Metroid") && !strstr(cache, "Tengen"),
         "%s: cache contents", what);
   free(cache);
}

static void lane_resolve(bool threaded)
{
   char *before;
   char *after;
   unsigned had = failures;

   fixture_init();
   task_queue_init(threaded, NULL);
   notified = 0;
   CHECK(push(""), "push");
   /* Threaded, the load may already be done and gone from the queue */
   if (!threaded)
      CHECK(!push(""), "a second push while one runs is refused");
   run(0);
   CHECK(threaded || cache_reads == 1,
         "the resolve takes the load's crc: %u reads", cache_reads);
   check_first_session(threaded ? "threaded" : "first session");
   CHECK(notified == 1, "a new table tells the companion: %u", notified);

   /* A new session over an unchanged folder does not rewrite. */
   before = read_cache();
   gfx_thumbnail_results_deinit();
   notified    = 0;
   cache_reads = 0;
   CHECK(push(""), "push again");
   run(0);
   CHECK(threaded || cache_reads == 1,
         "one read of the cache a session: %u", cache_reads);
   after = read_cache();
   check_first_session("second session");
   CHECK(notified == 1, "the loaded table: one notice, not %u", notified);
   CHECK(before && after && string_is_equal(before, after), "cache unchanged");
   free(before);
   free(after);
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] resolve (%s)\n", threaded ? "threaded" : "unthreaded");
}

static void lane_changes(void)
{
   fx_entry_t renamed[FX_COUNT];
   char *cache;
   unsigned had = failures;

   fixture_init();
   task_queue_init(false, NULL);
   push("");
   run(0);

   /* A label rename and a deleted file re-resolve next session. */
   memcpy(renamed, fx_entries, sizeof(renamed));
   renamed[0].label = "Legend of Zelda, The (E)";
   write_playlist(renamed, FX_COUNT);
   art("Named_Boxarts", "Pok\xc3\xa9mon Yellow (USA).png", false);
   gfx_thumbnail_results_deinit();
   push("");
   run(0);
   CHECK(string_is_equal(find_box(renamed[0].path, renamed[0].label, SYS),
         "Legend of Zelda, The (USA).png"), "renamed label resolves");
   CHECK(!box(0), "the old label no longer matches");
   CHECK(!box(2), "a deleted file is dropped");
   cache = read_cache();
   CHECK(cache && !strstr(cache, "Pok"), "cache drops the deleted file");
   free(cache);

   /* A corrupt cache is ignored and rewritten. */
   write_playlist(fx_entries, FX_COUNT);
   art("Named_Boxarts", "Pok\xc3\xa9mon Yellow (USA).png", true);
   write_text(cache_path, "{ not json");
   gfx_thumbnail_results_deinit();
   push("");
   run(0);
   check_first_session("after a corrupt cache");

   /* Another version is not read, even before the resolve ends. */
   write_text(cache_path, "{\"version\": \"2\", \"items\": [{\"path\": "
         "\"/roms/zelda.nes\", \"label\": \"Legend of Zelda, The (U) [!]\", "
         "\"crc32\": \"\", \"system\": \"" SYS "\", "
         "\"Named_Boxarts\": \"Bogus.png\"}]}");
   gfx_thumbnail_results_deinit();
   push("");
   clock_step = 0;
   while (queue_busy())
   {
      task_queue_check();
      CHECK(!box(0) || !string_is_equal(box(0), "Bogus.png"),
            "version 2 was read");
   }
   check_first_session("after a version 2 cache");
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] changes\n");
}

/* A playlist deleted while its cache is written gets none. */
static void lane_deleted(void)
{
   char tmp[PATH_MAX_LENGTH];
   bool seen    = false;
   unsigned had = failures;

   fixture_init();
   filestream_atomic_temp_name(tmp, sizeof(tmp), cache_path);
   task_queue_init(false, NULL);
   push("");
   /* One item a check: the temporary file is seen between two */
   clock_step = ONE_ITEM;
   while (!seen && queue_busy())
   {
      task_queue_check();
      seen = path_is_valid(tmp);
   }
   CHECK(seen, "the cache is written over several checks");
   filestream_delete(pl_path);
   gfx_thumbnail_results_forget(pl_path);
   run(1500);
   CHECK(!path_is_valid(cache_path) && !path_is_valid(tmp),
         "no cache for a deleted playlist");
   CHECK(gfx_thumbnail_results_open(pl_path) & GFX_THUMBNAIL_RESULTS_RESOLVE,
         "a deleted playlist is not marked resolved");
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] deleted\n");
}

static void lane_load_first(void)
{
   unsigned had   = failures;
   bool shown     = false;
   bool pending   = false;

   fixture_init();
   task_queue_init(false, NULL);
   push("");
   run(0);

   /* Unthreaded: the load's callback pushes the resolve, which can
    * only run on a later check, so the cached table shows first. */
   gfx_thumbnail_results_deinit();
   push("");
   clock_step = 0;
   while (queue_busy() && !shown)
   {
      task_queue_check();
      if ((shown = (box(1) != NULL)))
         pending = queue_busy();
   }
   CHECK(shown && pending, "cached matches show before the resolve ends");
   run(0);

   /* Pushed out and reopened in the same session: load only. */
   write_text(cache_path, "{\"version\": \"1\", \"regions\": \"any\", "
         "\"items\": [{\"path\": "
         "\"/roms/smb.nes\", \"label\": \"super mario bros\", "
         "\"crc32\": \"00000000|crc\", \"system\": \"" SYS "\", "
         "\"Named_Boxarts\": \"Hand Edited.png\"}]}");
   gfx_thumbnail_results_open("/p/a.lpl");
   gfx_thumbnail_results_open("/p/b.lpl");
   gfx_thumbnail_results_open("/p/c.lpl");
   gfx_thumbnail_results_open("/p/d.lpl");
   CHECK(!box(1), "pushed out");
   push("");
   run(0);
   CHECK(string_is_equal(box(1), "Hand Edited.png"),
         "resolved once per session: reopening only loads");

   /* A table whose playlist was pushed out meanwhile is dropped, and
    * no resolve follows it. */
   gfx_thumbnail_results_deinit();
   push("");
   gfx_thumbnail_results_open("/p/a.lpl");
   gfx_thumbnail_results_open("/p/b.lpl");
   gfx_thumbnail_results_open("/p/c.lpl");
   gfx_thumbnail_results_open("/p/d.lpl");
   resolve_seen = false;
   run(0);
   CHECK(!box(1), "no table for a playlist no longer kept");
   CHECK(!resolve_seen, "no resolve for a playlist no longer kept");

   /* Pushed out while its resolve runs: still marked resolved, so the
    * next open only loads. */
   gfx_thumbnail_results_deinit();
   push("");
   clock_step = ONE_ITEM;
   while (queue_busy() && !resolve_queued())
      task_queue_check();
   CHECK(resolve_queued(), "the resolve runs");
   gfx_thumbnail_results_open("/p/a.lpl");
   gfx_thumbnail_results_open("/p/b.lpl");
   gfx_thumbnail_results_open("/p/c.lpl");
   gfx_thumbnail_results_open("/p/d.lpl");
   run(ONE_ITEM);
   CHECK(!box(1), "no table once pushed out");
   CHECK(gfx_thumbnail_results_open(pl_path)
         == GFX_THUMBNAIL_RESULTS_LOAD,
         "pushed out while resolving: its next open only loads");
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] load first\n");
}

/* History entries without a db_name take the folder their core's info
 * names; core info is read when the task is pushed. */
static void lane_history(void)
{
   char hist[128];
   char hist_cache[128];
   playlist_t *playlist;
   void *buf    = NULL;
   int64_t len  = 0;
   char *cache  = NULL;
   unsigned had = failures;
   /* 3 KB of paths, kept off the stack */
   playlist_config_t *config = (playlist_config_t*)calloc(1,
         sizeof(*config));

   if (!config)
   {
      CHECK(false, "OOM for the history lane config");
      return;
   }
   fixture_init();
   fill_pathname_join_special(hist, FIX, FILE_PATH_CONTENT_HISTORY,
         sizeof(hist));
   strlcpy(hist_cache, hist, sizeof(hist_cache));
   strlcat(hist_cache, ".thumbs", sizeof(hist_cache));
   filestream_delete(hist_cache);
   write_text(hist, "{\"version\": \"1.5\", \"items\": ["
         "{\"path\": \"/roms/smb.nes\", \"label\": \"super mario bros\", "
         "\"core_path\": \"" HIST_CORE "\", \"core_name\": \"NES\", "
         "\"crc32\": \"\", \"db_name\": \"\"}, "
         "{\"path\": \"/roms/metroid.nes\", \"label\": \"Metroid (U)\", "
         "\"core_path\": \"/cores/other_libretro.so\", "
         "\"core_name\": \"Other\", \"crc32\": \"\", \"db_name\": \"\"}, "
         "{\"path\": \"/roms/" SYS "/kid.nes\", \"label\": \"Kid Icarus (U)\", "
         "\"core_path\": \"/cores/other_libretro.so\", "
         "\"core_name\": \"Other\", \"crc32\": \"\", \"db_name\": \"\"}]}\n");
   config->capacity = 8192;
   playlist_config_set_path(config, hist);
   hist_core.databases = (char*)SYS "|Nintendo - Family Computer Disk System";

   task_queue_init(false, NULL);
   playlist = playlist_init(config);
   CHECK(playlist && playlist_size(playlist) == 3, "history loads");
   if (playlist)
   {
      pl_thumb_match_core_t *cores = NULL;
      size_t count = pl_thumb_match_cores(playlist, &cores);
      CHECK(count == 2 && string_is_equal(cores[0].core_path, HIST_CORE)
            && cores[0].db_name == cores[0].core_path + sizeof(HIST_CORE)
            && string_is_equal(cores[0].db_name, hist_core.databases)
            && !cores[1].db_name, "history stores each core and database together");
      pl_thumb_match_cores_free(cores, count);
   }
   CHECK(task_push_pl_thumbnail_match(config, playlist, thumbs_dir, "",
         false, true), "push history");
   /* The task keeps nothing of the caller's playlist */
   playlist_free(playlist);
   run(0);
   CHECK(string_is_equal(find_box("/roms/smb.nes", "super mario bros", SYS),
         "Super Mario Bros. (World).png"),
         "no db_name: the folder of the entry's core");
   CHECK(string_is_equal(find_box("/roms/" SYS "/kid.nes", "Kid Icarus (U)",
         SYS), "Kid Icarus (USA).png"),
         "a core naming no database: the content's folder");
   CHECK(!find_box("/roms/metroid.nes", "Metroid (U)", SYS),
         "another core's database is not borrowed");
   if (filestream_read_file(hist_cache, &buf, &len))
      cache = (char*)buf;
   CHECK(cache && strstr(cache, "/roms/smb.nes") && strstr(cache, SYS),
         "the history cache holds the match");
   free(cache);

   /* After a reset, a push without the playlist only loads, so the
    * next push with it resolves with its cores */
   gfx_thumbnail_results_deinit();
   CHECK(task_push_pl_thumbnail_match(config, NULL, thumbs_dir, "",
         false, true), "re-push history without its playlist");
   run(0);
   CHECK(string_is_equal(find_box("/roms/smb.nes", "super mario bros", SYS),
         "Super Mario Bros. (World).png"),
         "no playlist given: the cache's match stays");
   buf   = NULL;
   cache = NULL;
   if (filestream_read_file(hist_cache, &buf, &len))
      cache = (char*)buf;
   CHECK(cache && strstr(cache, "/roms/smb.nes"),
         "no playlist given: the cache keeps the match");
   free(cache);
   playlist = playlist_init(config);
   CHECK(playlist && task_push_pl_thumbnail_match(config, playlist,
         thumbs_dir, "", false, true),
         "the next push with the playlist resolves");
   playlist_free(playlist);
   run(0);
   CHECK(string_is_equal(find_box("/roms/smb.nes", "super mario bros", SYS),
         "Super Mario Bros. (World).png"),
         "resolved with its cores: the match stays");

   /* With no cache, a push without the playlist leaves it to resolve */
   gfx_thumbnail_results_deinit();
   filestream_delete(hist_cache);
   CHECK(task_push_pl_thumbnail_match(config, NULL, thumbs_dir, "",
         false, true), "push history without its playlist");
   run(0);
   CHECK(!find_box("/roms/smb.nes", "super mario bros", SYS),
         "no playlist given: no folder");
   CHECK(gfx_thumbnail_results_open(config->path)
         & GFX_THUMBNAIL_RESULTS_RESOLVE,
         "no playlist given: still to resolve");
   playlist = playlist_init(config);
   CHECK(playlist != NULL, "reload history for core growth");
   if (playlist)
   {
      pl_thumb_match_core_t *cores = NULL;
      size_t count;
      unsigned k;
      /* Push prepends. After cores 16..0, revisit 8 twice and 7
       * twice to exercise wraparound, repeated hits and forward hits. */
      for (k = 0; k < 21; k++)
      {
         struct playlist_entry item = {0};
         char path[64], core[64];
         unsigned core_id = k < 4 ? 7 + k / 2 : k - 4;
         snprintf(path, sizeof(path), "/roms/test%u.nes", k);
         snprintf(core, sizeof(core), "/cores/test%u_libretro.so", core_id);
         item.path = path;
         item.core_path = core;
         item.core_name = (char*)"Test";
         CHECK(playlist_push(playlist, &item), "add distinct history core");
      }
      count = pl_thumb_match_cores(playlist, &cores);
      CHECK(count == 19
            && string_is_equal(path_basename(cores[8].core_path), "test8_libretro.so")
            && string_is_equal(path_basename(cores[9].core_path), "test7_libretro.so")
            && string_is_equal(cores[17].core_path, HIST_CORE)
            && string_is_equal(cores[17].db_name, hist_core.databases)
            && !cores[18].db_name, "core growth preserves order and deduplicates");
      pl_thumb_match_cores_free(cores, count);
      playlist_free(playlist);
   }
   hist_core.databases = NULL;
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   free(config);
   if (failures == had)
      fprintf(stderr, "[pass] history\n");
}

static void lane_pacing(void)
{
   unsigned had = failures;
   unsigned unpaced, paced;

   fixture_init();
   task_queue_init(false, NULL);
   push("");
   unpaced = run(0);
   gfx_thumbnail_results_deinit();
   filestream_delete(cache_path);
   push("");
   paced = run(1500);
   CHECK(paced > unpaced, "work is spread: %u paced vs %u unpaced",
         paced, unpaced);
   check_first_session("paced");
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] pacing (%u paced vs %u unpaced)\n",
            paced, unpaced);
}

/* A MsgPack writer of its own, so the fixture is not built by the
 * library under test (as samples/tasks/database does). */
typedef struct { uint8_t *data; size_t len, cap; } mp_buf_t;

static void mp_put(mp_buf_t *b, const void *p, size_t n)
{
   if (b->len + n > b->cap)
   {
      size_t want = b->cap ? b->cap * 2 : 256;
      while (want < b->len + n)
         want *= 2;
      b->data = (uint8_t*)realloc(b->data, want);
      b->cap  = want;
   }
   memcpy(b->data + b->len, p, n);
   b->len += n;
}
static void mp_byte(mp_buf_t *b, uint8_t v) { mp_put(b, &v, 1); }
static void mp_str(mp_buf_t *b, const char *s)
{
   size_t n = strlen(s);
   if (n > 255)
   {
      mp_byte(b, 0xda); /* str 16 */
      mp_byte(b, (uint8_t)(n >> 8));
   }
   else
      mp_byte(b, 0xd9); /* str 8 */
   mp_byte(b, (uint8_t)n);
   mp_put(b, s, n);
}
static void mp_bin(mp_buf_t *b, const void *p, uint8_t n)
{
   mp_byte(b, 0xc4);
   mp_byte(b, n);
   mp_put(b, p, n);
}
static void mp_crc_item(mp_buf_t *b, const char *name, uint32_t c)
{
   uint8_t crc[4];
   crc[0] = (uint8_t)(c >> 24); crc[1] = (uint8_t)(c >> 16);
   crc[2] = (uint8_t)(c >> 8);  crc[3] = (uint8_t)c;
   mp_byte(b, 0x82);
   mp_str(b, "name");
   mp_str(b, name);
   mp_str(b, "crc");
   mp_bin(b, crc, 4);
}
static void mp_serial_item(mp_buf_t *b, const char *name, const char *serial)
{
   mp_byte(b, 0x82);
   mp_str(b, "name");
   mp_str(b, name);
   mp_str(b, "serial");
   mp_bin(b, serial, (uint8_t)strlen(serial));
}

/* Header, records, nil, then the {count} map the header points at. */
static bool write_rdb(const char *path, mp_buf_t *body, uint32_t count)
{
   mp_buf_t file;
   uint64_t off = 16 + (uint64_t)body->len + 1;
   int i;
   bool ok;

   memset(&file, 0, sizeof(file));
   mp_put(&file, "RARCHDB", 7);
   mp_byte(&file, 0);
   for (i = 0; i < 8; i++)
      mp_byte(&file, (uint8_t)(off >> (56 - 8 * i)));
   mp_put(&file, body->data, body->len);
   mp_byte(&file, 0xc0);
   mp_byte(&file, 0x81);
   mp_str(&file, "count");
   mp_byte(&file, 0xce); /* uint 32 */
   for (i = 0; i < 4; i++)
      mp_byte(&file, (uint8_t)(count >> (24 - 8 * i)));
   ok = filestream_write_file(path, file.data, (int64_t)file.len);
   free(file.data);
   free(body->data);
   return ok;
}

static const fx_entry_t t1_entries[] =
{
   { "/roms/ng.nes",   "nes_ninja",            "1A2B3C4D|crc" },
   { "/roms/ab.nes",   "zzz",                  "0BADF00D|crc" },
   { "/roms/zero.nes", "qqq",                  "00000000|crc" },
   { "/roms/ser.nes",  "disc_one",             "SLUS-00001|serial" },
   { "/roms/ngj.nes",  "Ninja Gaiden (Japan)", "1A2B3C4D|crc" },
   { "/roms/sg.nes",   "Serial Game (U)",      "" },
   { "/roms/gl.nes",   "gl",                   "C0FFEE00|crc" },
   { "/roms/gu.nes",   "gu",                   "C0FFEE01|crc" },
   /* Each reads as 001A2B3C to strtoul */
   { "/roms/l1.nes",   "l1",                   "1A2B3C|crc" },
   { "/roms/l2.nes",   "l2",                   "0x1A2B3C|crc" },
   { "/roms/l3.nes",   "l3",                   " 01A2B3C|crc" },
   { "/roms/l4.nes",   "l4",                   "+01A2B3C|crc" },
   { "/roms/l5.nes",   "l5",                   "1001A2B3C|crc" }
};
#define T1_COUNT (sizeof(t1_entries) / sizeof(t1_entries[0]))
#define T1_LOOSE 8
#define BARE_SYS "Synth - Bare"

static const char *t1_box(size_t i)
{
   return find_box(t1_entries[i].path, t1_entries[i].label, SYS);
}

static const char *const t1_art[] =
{
   "Ninja Gaiden (USA).png",
   "Ninja Gaiden (Japan).png",
   "Alpha (USA).png",
   "Beta (USA).png",
   "Nil Game (USA).png",
   "Serial Game (USA).png",
   "Gamma (USA).png",
   "Loose Crc (USA).png"
};

enum t1_rdb { T1_FULL, T1_BAD, T1_NIL, T1_LOW, T1_LEGACY };

/* Beta, Alpha's other name, comes a scan step after it. T1_BAD: Beta's
 * map header unreadable. T1_NIL: a nil in place of Beta, short of the
 * metadata's count. T1_LOW: whole, but counted one record low.
 * T1_LEGACY: whole, but a legacy header (offset 0), so no count. */
static bool write_t1_rdb(const char *path, enum t1_rdb form)
{
   char long_name[300];
   mp_buf_t body;
   mp_buf_t file;
   size_t beta;
   int i;
   bool ok;

   memset(long_name, 'G', sizeof(long_name) - 1);
   long_name[sizeof(long_name) - 1] = '\0';
   memset(&body, 0, sizeof(body));
   mp_crc_item(&body, "Ninja Gaiden (USA)", 0x1A2B3C4D);
   mp_crc_item(&body, "Gamma (USA)", 0xC0FFEE00);
   mp_crc_item(&body, long_name, 0xC0FFEE00);
   mp_crc_item(&body, long_name, 0xC0FFEE01);
   mp_crc_item(&body, "Alpha (USA)", 0x0BADF00D);
   for (i = 0; i < PL_THUMB_MATCH_RECORDS; i++)
      mp_crc_item(&body, "Filler (USA)", 0xF0000000 + (uint32_t)i);
   beta = body.len;
   mp_crc_item(&body, "Beta (USA)", 0x0BADF00D);
   mp_crc_item(&body, "Nil Game (USA)", 0);
   mp_serial_item(&body, "Serial Game (USA)", "SLUS-00001");
   mp_crc_item(&body, "Loose Crc (USA)", 0x001A2B3C);
   if (form == T1_NIL)
      body.data[beta] = 0xc0;
   else if (form == T1_BAD)
      body.data[beta] = 0xc1; /* never used */
   if (form != T1_LEGACY)
      return write_rdb(path, &body,
            9 + PL_THUMB_MATCH_RECORDS - (form == T1_LOW));
   memset(&file, 0, sizeof(file));
   mp_put(&file, "RARCHDB", 7);
   for (i = 0; i < 9; i++)
      mp_byte(&file, 0);
   mp_put(&file, body.data, body.len);
   mp_byte(&file, 0xc0);
   ok = filestream_write_file(path, file.data, (int64_t)file.len);
   free(file.data);
   free(body.data);
   return ok;
}

static void t1_database_list(void)
{
   char hist[128];
   char hist_cache[128];
   playlist_t *playlist;
   /* 3 KB of paths, kept off the stack */
   playlist_config_t *config = (playlist_config_t*)calloc(1,
         sizeof(*config));

   if (!config)
   {
      CHECK(false, "OOM for the history config");
      return;
   }
   fill_pathname_join_special(hist, FIX, FILE_PATH_CONTENT_HISTORY,
         sizeof(hist));
   strlcpy(hist_cache, hist, sizeof(hist_cache));
   strlcat(hist_cache, ".thumbs", sizeof(hist_cache));
   filestream_delete(hist_cache);
   write_text(hist, "{\"version\": \"1.5\", \"items\": ["
         "{\"path\": \"/roms/ng.nes\", \"label\": \"nes_ninja\", "
         "\"core_path\": \"" HIST_CORE "\", \"core_name\": \"NES\", "
         "\"crc32\": \"1A2B3C4D|crc\", \"db_name\": \"\"}]}\n");
   config->capacity = 8192;
   playlist_config_set_path(config, hist);
   hist_core.databases = (char*)SYS "|Nintendo - Family Computer Disk System";
   playlist = playlist_init(config);
   CHECK(task_push_pl_thumbnail_match(config, playlist, thumbs_dir, db_dir,
         false, true), "push history");
   playlist_free(playlist);
   run(0);
   CHECK(!find_box("/roms/ng.nes", "nes_ninja", SYS),
         "a list of databases: no T1: %s",
         find_box("/roms/ng.nes", "nes_ninja", SYS));
   hist_core.databases = NULL;
   filestream_delete(hist_cache);
   free(config);
}

static void lane_t1(void)
{
   char rdb[256];
   char bare[256];
   mp_buf_t body;
   size_t i;
   int form;
   pl_thumb_match_t *m = NULL;
   unsigned had = failures;

   fixture_init();
   for (i = 0; i < sizeof(t1_art) / sizeof(t1_art[0]); i++)
      art("Named_Boxarts", t1_art[i], true);
   write_playlist(t1_entries, T1_COUNT);
   path_mkdir(db_dir);
   fill_pathname_join_special(rdb, db_dir, SYS ".rdb", sizeof(rdb));
   CHECK(write_t1_rdb(rdb, T1_FULL), "write %s", rdb);

   task_queue_init(false, NULL);
   push("");
   run(0);
   CHECK(!t1_box(0) && !t1_box(3), "no database: no T1");

   gfx_thumbnail_results_deinit();
   filestream_delete(cache_path);
   leftovers = 0;
   task_queue_set_slow_handler_cb(count_leftovers, 1);
   push(db_dir);
   run(ONE_ITEM);
   CHECK(string_is_equal(t1_box(0), "Ninja Gaiden (USA).png"),
         "a CRC names the game: %s", t1_box(0));
   CHECK(!t1_box(1), "two names for one CRC, neither the label: no T1: %s",
         t1_box(1));
   CHECK(!t1_box(2), "a CRC of 00000000 is no anchor");
   CHECK(string_is_equal(t1_box(3), "Serial Game (USA).png"),
         "a serial names the game: %s", t1_box(3));
   CHECK(string_is_equal(t1_box(4), "Ninja Gaiden (USA).png"),
         "the database name beats the label's own image: %s", t1_box(4));
   CHECK(!t1_box(6), "a CRC's other name too long to read: no T1: %s",
         t1_box(6));
   CHECK(!t1_box(7), "a CRC's one name too long to read: no T1: %s",
         t1_box(7));
   for (i = T1_LOOSE; i < T1_COUNT; i++)
      CHECK(!t1_box(i), "\"%s\" is no anchor: %s", t1_entries[i].crc32,
            t1_box(i));
   CHECK(!leftovers, "the resolve left T1 state to cleanup");

   /* A cancel mid-rdb: the handler frees what the pass holds */
   gfx_thumbnail_results_deinit();
   filestream_delete(cache_path);
   push(db_dir);
   clock_step = ONE_ITEM;
   while (     queue_busy()
         && !((m = resolve_state()) && m->scan && m->hit_count))
      task_queue_check();
   CHECK(m && m->scan && m->hit_count, "the rdb pass holds names");
   task_queue_reset();
   run(ONE_ITEM);
   CHECK(!leftovers, "a cancel mid-rdb left its state to cleanup");

   /* A read error, an end other than the metadata's count or no count
    * drops what the rdb named in earlier steps */
   for (form = T1_BAD; form <= T1_LEGACY; form++)
   {
      const char *what = form == T1_BAD ? "a damaged rdb"
            : form == T1_NIL ? "a short rdb"
            : form == T1_LOW ? "an rdb counted low" : "a legacy rdb";
      gfx_thumbnail_results_deinit();
      filestream_delete(cache_path);
      CHECK(write_t1_rdb(rdb, (enum t1_rdb)form), "write %s", rdb);
      leftovers = 0;
      push(db_dir);
      run(ONE_ITEM);
      CHECK(!t1_box(0) && !t1_box(1) && !t1_box(3),
            "%s names nothing: %s, %s, %s", what, t1_box(0), t1_box(1),
            t1_box(3));
      CHECK(string_is_equal(t1_box(5), "Serial Game (USA).png"),
            "%s: the rest resolves: %s", what, t1_box(5));
      CHECK(!leftovers, "%s left its state to cleanup", what);
   }

   gfx_thumbnail_results_deinit();
   filestream_delete(cache_path);
   filestream_delete(rdb);
   leftovers = 0;
   push(db_dir);
   run(ONE_ITEM);
   CHECK(!t1_box(0) && !t1_box(3)
         && string_is_equal(t1_box(5), "Serial Game (USA).png"),
         "a missing rdb names nothing, the rest resolves");
   CHECK(!leftovers, "a missing rdb left its state to cleanup");
   task_queue_set_slow_handler_cb(NULL, 0);

   /* A core that lists several databases names no one rdb */
   gfx_thumbnail_results_deinit();
   CHECK(write_t1_rdb(rdb, T1_FULL), "write %s", rdb);
   t1_database_list();

   /* No art folder for the system: its rdb is not read */
   gfx_thumbnail_results_deinit();
   filestream_delete(cache_path);
   fill_pathname_join_special(bare, db_dir, BARE_SYS ".rdb", sizeof(bare));
   memset(&body, 0, sizeof(body));
   mp_crc_item(&body, "Bare Game (USA)", 0x1A2B3C4D);
   CHECK(write_rdb(bare, &body, 1), "write %s", bare);
   write_text(pl_path, "{\"version\": \"1.5\", \"items\": ["
         "{\"path\": \"/roms/bare.nes\", \"label\": \"bare\", "
         "\"core_path\": \"DETECT\", \"core_name\": \"DETECT\", "
         "\"crc32\": \"1A2B3C4D|crc\", \"db_name\": \"" BARE_SYS ".lpl\"}]}\n");
   read_item = 0;
   push(db_dir);
   run(0);
   CHECK(!read_item, "no art folder: %u rdb records read",
         (unsigned)read_item);
   filestream_delete(bare);

   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   for (i = 0; i < sizeof(t1_art) / sizeof(t1_art[0]); i++)
      art("Named_Boxarts", t1_art[i], false);
   write_playlist(fx_entries, FX_COUNT);
   if (failures == had)
      fprintf(stderr, "[pass] T1\n");
}

/* A short-name download shows only for the entry it matches. */
static void lane_download_note(void)
{
   gfx_thumbnail_results_t *t;
   size_t rec;
   unsigned had = failures;

   gfx_thumbnail_results_set_other_regions(true);
   gfx_thumbnail_results_open("/p/dl.lpl");
   oom_hits = 0;
   oom_size = sizeof(struct gtm_pool) + GTM_POOL_FIRST;
   counted_size = sizeof(struct gtm_parse)
         + 2 * (sizeof(struct gtm_query_slot) + sizeof(size_t)
               + sizeof(uint16_t) + 2);
   counted_allocations = 0;
   CHECK(task_pl_thumbnail_match_note_downloads("/p/dl.lpl", "/roms/t.nes",
         "Tetris (USA)", SYS, (1u << GFX_THUMBNAIL_RESULT_BOXARTS)
         | (1u << GFX_THUMBNAIL_RESULT_SNAPS)
         | (1u << GFX_THUMBNAIL_RESULT_TITLES), "Tetris.png",
         false, true), "Tetris.png fits Tetris (USA)");
   counted_size = 0;
   CHECK(counted_allocations == 1, "three folders share one fuzzy allocation");
   CHECK(string_is_equal(gfx_thumbnail_results_lookup("/roms/t.nes",
         "Tetris (USA)", SYS, GFX_THUMBNAIL_RESULT_SNAPS, false), "Tetris.png")
         && string_is_equal(gfx_thumbnail_results_lookup("/roms/t.nes",
         "Tetris (USA)", SYS, GFX_THUMBNAIL_RESULT_TITLES, false), "Tetris.png"),
         "short name also noted for snaps and titles");
   oom_size = 0;
   CHECK(!oom_hits, "single download skips the directory string pool");
   CHECK(string_is_equal(find_box("/roms/t.nes", "Tetris (USA)", SYS),
         "Tetris.png"), "shown at once");
   {
      const char *box = find_box("/roms/t.nes", "Tetris (USA)", SYS);
      CHECK(box && box == gfx_thumbnail_results_lookup("/roms/t.nes",
            "Tetris (USA)", SYS, GFX_THUMBNAIL_RESULT_SNAPS, false)
            && box == gfx_thumbnail_results_lookup("/roms/t.nes",
            "Tetris (USA)", SYS, GFX_THUMBNAIL_RESULT_TITLES, false),
            "three folders share one stored filename");
      CHECK(gfx_thumbnail_results_note_types("/p/dl.lpl", "/roms/t.nes",
            "Tetris (USA)", SYS, (1u << GFX_THUMBNAIL_RESULT_BOXARTS)
            | (1u << GFX_THUMBNAIL_RESULT_LOGOS), "Tetris.png")
            && box == gfx_thumbnail_results_lookup("/roms/t.nes",
            "Tetris (USA)", SYS, GFX_THUMBNAIL_RESULT_LOGOS, false),
            "adding a folder reuses the stored filename");
   }
   CHECK(!task_pl_thumbnail_match_note_downloads("/p/dl.lpl",
         "/roms/tetris-tengen.nes", "Tetris (USA) (Tengen) (Unl)", SYS,
         1u << GFX_THUMBNAIL_RESULT_BOXARTS, "Tetris.png", false, true),
         "Tetris.png never fits the Tengen entry");
   CHECK(!find_box("/roms/tetris-tengen.nes", "Tetris (USA) (Tengen) (Unl)",
         SYS), "not shown for it");
   /* A missing label must not reserve a second parse for the same stem. */
   oom_hits = 0;
   oom_size = sizeof(struct gtm_parse)
         + 2 * (sizeof(struct gtm_query_slot) + sizeof(size_t)
               + sizeof(uint16_t) + 2);
   CHECK(task_pl_thumbnail_match_note_downloads("/p/dl.lpl",
         "/roms/Tetris (Japan).nes", "", SYS, 1u << GFX_THUMBNAIL_RESULT_BOXARTS,
         "Tetris.png", false, true), "no label: the file name fits");
   oom_size = 0;
   CHECK(!oom_hits, "unlabelled download uses a single query slot");
   CHECK(task_pl_thumbnail_match_note_downloads("/p/dl.lpl",
         "/roms/Tetris (Canada).nes", "Unrelated", SYS,
         1u << GFX_THUMBNAIL_RESULT_BOXARTS, "Tetris.png", false, true),
         "distinct filename remains a fallback after the label");
   CHECK(string_is_equal(find_box("/roms/Tetris (Japan).nes",
         "Tetris (Japan)", SYS), "Tetris.png"),
         "shown under the menu's label, the file name");
   CHECK(!task_pl_thumbnail_match_note_downloads("/p/dl.lpl", "/roms/e.nes",
         "Tetris (Europe)", SYS, 1u << GFX_THUMBNAIL_RESULT_BOXARTS, "Tetris.jpg",
         false, true), "no JPEG while non-PNG is off");
   CHECK(!find_box("/roms/e.nes", "Tetris (Europe)", SYS),
         "the JPEG is not shown");
   CHECK(task_pl_thumbnail_match_note_downloads("/p/dl.lpl", "/roms/e.nes",
         "Tetris (Europe)", SYS, 1u << GFX_THUMBNAIL_RESULT_BOXARTS, "Tetris.jpg",
         true, true), "a JPEG while non-PNG is on");
   CHECK(!task_pl_thumbnail_match_note_downloads("/p/none.lpl", "/roms/u.nes",
         "Tetris (USA)", SYS, 1u << GFX_THUMBNAIL_RESULT_BOXARTS, "Tetris.png",
         false, true), "a playlist not open notes nothing");

   t   = gfx_thumbnail_results_new();
   rec = gfx_thumbnail_results_add(t, "/roms/j.nes", "Tetris (Japan)", "",
         SYS);
   gfx_thumbnail_results_set(t, rec, GFX_THUMBNAIL_RESULT_BOXARTS,
         "Tetris (Japan) (Rev 1).png");
   rec = gfx_thumbnail_results_add(t, "/roms/usa.nes", "Tetris (USA)", "",
         SYS);
   gfx_thumbnail_results_set(t, rec, GFX_THUMBNAIL_RESULT_BOXARTS,
         "Tetris (USA).jpg");
   gfx_thumbnail_results_sort(t);
   CHECK(gfx_thumbnail_results_install("/p/dl.lpl", t, NULL, true),
         "install the folder match");
   CHECK(!task_pl_thumbnail_match_note_downloads("/p/dl.lpl", "/roms/usa.nes",
         "Tetris (USA)", SYS, 1u << GFX_THUMBNAIL_RESULT_BOXARTS, "Tetris.png",
         true, true), "no note over a JPEG match while non-PNG is on");
   CHECK(task_pl_thumbnail_match_note_downloads("/p/dl.lpl", "/roms/usa.nes",
         "Tetris (USA)", SYS, 1u << GFX_THUMBNAIL_RESULT_BOXARTS, "Tetris.png",
         false, true), "a JPEG match the menu hides does not block a PNG");
   CHECK(string_is_equal(find_box("/roms/usa.nes", "Tetris (USA)", SYS),
         "Tetris.png"), "the PNG is shown");
   CHECK(!task_pl_thumbnail_match_note_downloads("/p/dl.lpl", "/roms/j.nes",
         "Tetris (Japan)", SYS, 1u << GFX_THUMBNAIL_RESULT_BOXARTS, "Tetris.png",
         false, true), "no note over the folder match");
   CHECK(string_is_equal(find_box("/roms/j.nes", "Tetris (Japan)", SYS),
         "Tetris (Japan) (Rev 1).png"), "the folder match still shows");
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] download note\n");
}

/* A note shows unless its own playlist's current table names a file
 * the menu shows for that entry. */
static void lane_note_cover(void)
{
   gfx_thumbnail_results_t *t;
   size_t rec;
   unsigned had = failures;

   fixture_init();
   art("Named_Boxarts", "Super Mario Bros. (World).png", false);
   write_text(cache_path, "{\"version\": \"1\", \"regions\": \"any\", "
         "\"items\": [{\"path\": "
         "\"/roms/smb.nes\", \"label\": \"super mario bros\", "
         "\"crc32\": \"00000000|crc\", \"system\": \"" SYS "\", "
         "\"Named_Boxarts\": \"Hand Edited.png\"}]}");
   task_queue_init(false, NULL);
   push("");
   CHECK(gfx_thumbnail_results_note(pl_path, fx_entries[1].path,
         fx_entries[1].label, SYS, GFX_THUMBNAIL_RESULT_BOXARTS,
         "Mario.png"), "a note before the load lands");
   while (queue_busy() && string_is_equal(box(1), "Mario.png"))
      task_queue_check();
   CHECK(string_is_equal(box(1), "Hand Edited.png") && queue_busy(),
         "the loaded table's pick outranks the note: %s", box(1));
   run(0);
   CHECK(string_is_equal(box(1), "Mario.png"),
         "the resolve names nothing for it: the note shows again: %s",
         box(1));
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   art("Named_Boxarts", "Super Mario Bros. (World).png", true);

   gfx_thumbnail_results_open("/p/own.lpl");
   t   = gfx_thumbnail_results_new();
   rec = gfx_thumbnail_results_add(t, "/r/e.nes", "E", "", "Sys");
   gfx_thumbnail_results_set(t, rec, GFX_THUMBNAIL_RESULT_BOXARTS,
         "E (USA).jpg");
   gfx_thumbnail_results_sort(t);
   gfx_thumbnail_results_install("/p/own.lpl", t, NULL, false);
   CHECK(gfx_thumbnail_results_note("/p/own.lpl", "/r/e.nes", "E", "Sys",
         GFX_THUMBNAIL_RESULT_BOXARTS, "E.png"), "note");
   CHECK(string_is_equal(find_box("/r/e.nes", "E", "Sys"), "E.png"),
         "a JPEG the menu hides leaves the note shown");
   CHECK(string_is_equal(gfx_thumbnail_results_lookup("/r/e.nes", "E", "Sys",
         GFX_THUMBNAIL_RESULT_BOXARTS, true), "E (USA).jpg"),
         "a JPEG the menu shows outranks it");
   gfx_thumbnail_results_open("/p/other.lpl");
   t   = gfx_thumbnail_results_new();
   rec = gfx_thumbnail_results_add(t, "/r/e.nes", "E", "", "Sys");
   gfx_thumbnail_results_set(t, rec, GFX_THUMBNAIL_RESULT_BOXARTS,
         "E (Other).png");
   gfx_thumbnail_results_sort(t);
   gfx_thumbnail_results_install("/p/other.lpl", t, NULL, false);
   CHECK(string_is_equal(find_box("/r/e.nes", "E", "Sys"), "E.png"),
         "another playlist's table leaves it shown");
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] note cover\n");
}

/* A kept table's name the menu hides answers no lookup. */
static void lane_hidden_table(void)
{
   gfx_thumbnail_results_t *t;
   size_t rec;
   unsigned had = failures;

   gfx_thumbnail_results_open("/p/history.lpl");
   t   = gfx_thumbnail_results_new();
   rec = gfx_thumbnail_results_add(t, "/r/e.nes", "E", "", "Sys");
   gfx_thumbnail_results_set(t, rec, GFX_THUMBNAIL_RESULT_BOXARTS,
         "E (Europe).jpg");
   gfx_thumbnail_results_sort(t);
   gfx_thumbnail_results_install("/p/history.lpl", t, NULL, true);
   gfx_thumbnail_results_open("/p/coll.lpl");
   t   = gfx_thumbnail_results_new();
   rec = gfx_thumbnail_results_add(t, "/r/e.nes", "E", "", "Sys");
   gfx_thumbnail_results_set(t, rec, GFX_THUMBNAIL_RESULT_BOXARTS,
         "E (USA).png");
   gfx_thumbnail_results_sort(t);
   gfx_thumbnail_results_install("/p/coll.lpl", t, NULL, true);
   CHECK(gfx_thumbnail_results_note("/p/coll.lpl", "/r/e.nes", "E", "Sys",
         GFX_THUMBNAIL_RESULT_BOXARTS, "E.png"), "a note its table covers");
   CHECK(string_is_equal(find_box("/r/e.nes", "E", "Sys"), "E (USA).png"),
         "history's hidden JPEG does not answer: %s",
         find_box("/r/e.nes", "E", "Sys"));
   CHECK(string_is_equal(gfx_thumbnail_results_lookup("/r/e.nes", "E", "Sys",
         GFX_THUMBNAIL_RESULT_BOXARTS, true), "E (Europe).jpg"),
         "it answers while non-PNG is on");
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] hidden table name\n");
}

/* Start from the writer's exact output, then change one byte in the
 * first or second chunk. The matching prefix must reach disk too. */
static void lane_cache_prefix(void)
{
   char *original = NULL;
   unsigned pass;
   fixture_init();
   for (pass = 0; pass < 4; pass++)
   {
      pl_thumb_match_t *m = (pl_thumb_match_t*)calloc(1, sizeof(*m));
      size_t peak = 0;
      unsigned i;
      char *after;
      CHECK(m, "allocate prefix fixture");
      if (!m)
         break;
      playlist_config_set_path(&m->playlist_config, pl_path);
      m->cache_path = cache_path;
      m->flags = PL_THUMB_MATCH_FLAG_RESOLVE;
      if (pass)
      {
         if (pass < 3)
         {
            size_t pos = (pass - 1) * PL_THUMB_MATCH_CHUNK + 100;
            original[pos] ^= 1;
            CHECK(write_text(cache_path, original), "change cache chunk %u", pass);
            original[pos] ^= 1;
         }
         pl_thumb_match_cache_open(m);
         while (m->status == PL_THUMB_MATCH_CACHE_READ)
            pl_thumb_match_cache_read(m);
      }
      m->results = gfx_thumbnail_results_new();
      for (i = 0; i < 4096; i++)
         if (gfx_thumbnail_results_add(m->results, "Game.zip", "Game", "", SYS) != i)
            break;
      CHECK(i == 4096, "fill prefix fixture");
      m->status = PL_THUMB_MATCH_SERIALIZE;
      while (m->status != PL_THUMB_MATCH_DONE)
      {
         size_t bytes;
         pl_thumb_match_step(m, NULL);
         bytes = m->writer ? rjsonwriter_count_memory_buffer(m->writer) : 0;
         if (bytes > peak)
            peak = bytes;
      }
      CHECK(!!(m->flags & PL_THUMB_MATCH_FLAG_CHANGED) == (pass != 3),
            "unchanged cache detection %u", pass);
      if (pass == 1 || pass == 2)
         CHECK(peak < pass * PL_THUMB_MATCH_CHUNK + 1024,
               "stream after mismatch %u: %u bytes buffered", pass, (unsigned)peak);
      pl_thumb_match_deinit(m);
      free(m);
      after = read_cache();
      if (!pass)
      {
         original = after;
         CHECK(original && strlen(original) > 3 * PL_THUMB_MATCH_CHUNK,
               "multi-chunk cache");
         if (!original || strlen(original) <= 3 * PL_THUMB_MATCH_CHUNK)
            break;
      }
      else
      {
         CHECK(after && !strcmp(original, after), "identical output %u", pass);
         free(after);
      }
   }
   free(original);
}

/* Cancel an explicit save between batches, with the old cache still
 * in place and the writer ready to reuse its buffer. */
static void lane_cancel_batch(void)
{
   pl_thumb_match_t *m = (pl_thumb_match_t*)calloc(1, sizeof(*m));
   char *label = (char*)malloc(PL_THUMB_MATCH_CHUNK + 1);
   char *old;
   unsigned steps = 0;
   CHECK(m && label, "allocate batch fixture");
   if (!m || !label)
   {
      free(label);
      free(m);
      return;
   }
   fixture_init();
   CHECK(write_text(cache_path, "original"), "seed cache before save");
   playlist_config_set_path(&m->playlist_config, pl_path);
   m->cache_path = cache_path;
   filestream_atomic_temp_name(m->path, sizeof(m->path), cache_path);
   m->flags = PL_THUMB_MATCH_FLAG_SAVE;
   m->status = PL_THUMB_MATCH_SERIALIZE;
   m->notes = gfx_thumbnail_results_new();
   memset(label, 'x', PL_THUMB_MATCH_CHUNK);
   label[PL_THUMB_MATCH_CHUNK] = 0;
   CHECK(gfx_thumbnail_results_add(m->notes, "a", label, "", SYS) == 0
         && gfx_thumbnail_results_set(m->notes, 0, 0, "art.png"),
         "one note spans two writes");
   free(label);
   while (steps++ < 16 && m->status != PL_THUMB_MATCH_DONE
         && !(m->file && m->status == PL_THUMB_MATCH_SERIALIZE))
      pl_thumb_match_step(m, NULL);
   CHECK(m->file && m->writer && !m->out && path_is_valid(m->path)
         && !rjsonwriter_count_memory_buffer(m->writer),
         "reuse the drained buffer before writing the footer");
   pl_thumb_match_fail(m);
   old = read_cache();
   CHECK(old && !strcmp(old, "original") && !path_is_valid(m->path),
         "cancel between batches removes only the temporary file");
   free(old);
   pl_thumb_match_deinit(m);
   free(m);
}

/* Quitting cancels every task; a write cut short leaves no file. */
static void lane_cancel_write(void)
{
   char tmp[PATH_MAX_LENGTH];
   bool seen    = false;
   unsigned had = failures;

   fixture_init();
   filestream_atomic_temp_name(tmp, sizeof(tmp), cache_path);
   task_queue_init(false, NULL);
   push("");
   clock_step = ONE_ITEM;
   while (!seen && queue_busy())
   {
      task_queue_check();
      seen = path_is_valid(tmp);
   }
   CHECK(seen, "the write is under way");
   task_queue_reset();
   run(ONE_ITEM);
   CHECK(!path_is_valid(tmp), "no temporary file after a cancel");
   CHECK(!path_is_valid(cache_path), "no cache from a cancelled write");
   CHECK(gfx_thumbnail_results_open(pl_path) & GFX_THUMBNAIL_RESULTS_RESOLVE,
         "a cancelled resolve is not marked resolved");
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] cancel mid-write\n");
}

/* A forget between the commit's check and its rename */
static void lane_forget_race(void)
{
   unsigned had = failures;

   fixture_init();
   task_queue_init(false, NULL);
   forget_at_rename = true;
   push("");
   run(0);
   CHECK(!forget_at_rename, "the forget landed at the rename");
   CHECK(!path_is_valid(cache_path),
         "no cache for a playlist forgotten at its rename");
   forget_at_rename = false;
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] forget at the rename\n");
}

/* Portable paths: the task never writes the playlist, whose temporary
 * file the main thread's writes use too. */
static void lane_portable(void)
{
   char tmp[128];
   void *before       = NULL;
   void *after        = NULL;
   int64_t before_len = 0;
   int64_t after_len  = 0;
   unsigned had       = failures;
   /* 3 KB of paths, kept off the stack */
   playlist_config_t *config = (playlist_config_t*)calloc(1,
         sizeof(*config));

   if (!config)
   {
      CHECK(false, "OOM for the portable config");
      return;
   }
   fixture_init();
   strlcpy(tmp, pl_path, sizeof(tmp));
   strlcat(tmp, ".tmp", sizeof(tmp));
   filestream_read_file(pl_path, &before, &before_len);
   config->capacity = 8192;
   playlist_config_set_path(config, pl_path);
   playlist_config_set_base_content_directory(config, FIX "/moved");
   task_queue_init(false, NULL);
   CHECK(task_push_pl_thumbnail_match(config, NULL, thumbs_dir, "", false,
         true), "push");
   run(0);
   filestream_read_file(pl_path, &after, &after_len);
   CHECK(before && after && before_len == after_len
      && !memcmp(before, after, (size_t)before_len),
         "the playlist is not rewritten");
   CHECK(!path_is_valid(tmp), "no temporary playlist file");
   CHECK(!gfx_thumbnail_results_open(pl_path), "resolved");
   free(before);
   free(after);
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   free(config);
   if (failures == had)
      fprintf(stderr, "[pass] portable paths\n");
}

/* @userdata takes the first match task's state */
static bool match_finder(retro_task_t *task, void *userdata)
{
   if (task->handler != task_pl_thumbnail_match_handler || !task->state)
      return false;
   *(pl_thumb_match_t**)userdata = (pl_thumb_match_t*)task->state;
   return true;
}

/* Waits for the resolve, then opens enough playlists to evict Test.lpl */
static void evict_while_resolving(void)
{
   while (!resolve_queued() && queue_busy())
      task_queue_check();
   CHECK(resolve_queued(), "the resolve is queued");
   gfx_thumbnail_results_open(FIX "/e1.lpl");
   gfx_thumbnail_results_open(FIX "/e2.lpl");
   gfx_thumbnail_results_open(FIX "/e3.lpl");
   gfx_thumbnail_results_open(FIX "/e4.lpl");
}

/* Explore lists span more playlists than the store keeps. */
static void lane_evict_resolve(void)
{
   task_finder_data_t find_data;
   pl_thumb_match_t *m = NULL;
   unsigned had        = failures;

   fixture_init();
   task_queue_init(false, NULL);
   CHECK(push(""), "push");
   evict_while_resolving();
   run(0);
   CHECK(path_is_valid(cache_path), "the evicted resolve wrote its cache");
   CHECK(push(""), "reopen");
   find_data.func     = match_finder;
   find_data.userdata = &m;
   CHECK(task_queue_find(&find_data) && m
      && !(m->flags & (PL_THUMB_MATCH_FLAG_RESOLVE
                     | PL_THUMB_MATCH_FLAG_THEN_RESOLVE)),
         "an evicted resolve is kept: the reopen only loads");
   run(0);
   check_first_session("reopened after eviction");

   /* Forgotten while evicted: resolve again */
   gfx_thumbnail_results_deinit();
   CHECK(push(""), "push again");
   evict_while_resolving();
   gfx_thumbnail_results_forget(pl_path);
   run(0);
   CHECK(gfx_thumbnail_results_open(pl_path) & GFX_THUMBNAIL_RESULTS_RESOLVE,
         "a resolve forgotten while evicted is not marked");
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] evicted while resolving\n");
}

/* The menu reloads its art only when the table can differ. */
static void lane_refresh(void)
{
   unsigned had = failures;
   /* 3 KB of paths, kept off the stack */
   playlist_config_t *config = (playlist_config_t*)calloc(1,
         sizeof(*config));

   if (!config)
   {
      CHECK(false, "OOM for the refresh config");
      return;
   }
   fixture_init();
   config->capacity = 8192;
   playlist_config_set_path(config, pl_path);
   CHECK(playlist_init_cached(config), "the menu shows the playlist");
   task_queue_init(false, NULL);
   push("");
   run(0);
   CHECK(refreshed == 1, "first session: once, for the new matches, not %u",
         refreshed);
   gfx_thumbnail_results_deinit();
   refreshed = 0;
   push("");
   run(0);
   CHECK(refreshed == 1, "unchanged: once, for the loaded matches, not %u",
         refreshed);
   playlist_free_cached();
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   free(config);
   if (failures == had)
      fprintf(stderr, "[pass] refresh\n");
}

/* Download notes the resolve did not list */
#define NOTE_E "Tetris (Tengen).png"
#define NOTE_F "Metroid (Proto).png"
#define NOTE_E2 "Tetris (Rev 1).png"

static bool push_other(unsigned i)
{
   char path[128];
   bool ret;
   /* 3 KB of paths, kept off the stack */
   playlist_config_t *config = (playlist_config_t*)calloc(1,
         sizeof(*config));

   if (!config)
      return false;
   config->capacity = 8192;
   snprintf(path, sizeof(path), FIX "/out%u.lpl", i);
   playlist_config_set_path(config, path);
   ret = task_push_pl_thumbnail_match(config, NULL, thumbs_dir, "", false,
         push_other_regions);
   free(config);
   return ret;
}

/* Four other playlists' pushes push Test.lpl out of the store */
static void push_out(void)
{
   unsigned i;
   for (i = 1; i <= 4; i++)
      push_other(i);
}

/* Four other playlists opened without a push, so nothing is saved */
static void open_others(void)
{
   gfx_thumbnail_results_open(FIX "/e1.lpl");
   gfx_thumbnail_results_open(FIX "/e2.lpl");
   gfx_thumbnail_results_open(FIX "/e3.lpl");
   gfx_thumbnail_results_open(FIX "/e4.lpl");
}

static bool note(size_t i, const char *name)
{
   return gfx_thumbnail_results_note(pl_path, fx_entries[i].path,
         fx_entries[i].label, SYS, GFX_THUMBNAIL_RESULT_BOXARTS, name);
}

static bool own_finder(retro_task_t *task, void *userdata)
{
   pl_thumb_match_t *m = (pl_thumb_match_t*)task->state;
   if (     task->handler != task_pl_thumbnail_match_handler || !m
         || !string_is_equal(m->playlist_config.path, pl_path))
      return false;
   *(int*)userdata = m->flags;
   return true;
}

/* Unthreaded only: the flags of Test.lpl's task, else -1 */
static int own_task(void)
{
   task_finder_data_t find_data;
   int flags          = -1;
   find_data.func     = own_finder;
   find_data.userdata = &flags;
   task_queue_find(&find_data);
   return flags;
}

static bool own_save(void)
{
   int flags = own_task();
   return flags >= 0 && (flags & PL_THUMB_MATCH_FLAG_SAVE);
}

/* Steps Test.lpl's save until it opens its temporary file */
static bool save_writing(void)
{
   clock_step = ONE_ITEM;
   while (!path_is_valid(cache_tmp) && queue_busy())
      task_queue_check();
   return path_is_valid(cache_tmp) && own_save();
}

static bool cache_has(const char *a, const char *b)
{
   char *cache = read_cache();
   bool has    = cache && strstr(cache, a) && (!b || strstr(cache, b));
   free(cache);
   return has;
}

/* A note outlives its playlist's push-out: the cache holds it. */
static void save_steps(void)
{
   int flags;

   fixture_init();
   task_queue_init(false, NULL);
   push("");
   run(0);
   CHECK(!box(3), "the resolve names nothing for the Tengen entry");
   CHECK(note(1, "Mario.png"), "a note its table covers");
   CHECK(note(3, NOTE_E), "note");
   push_out();
   run(0);
   CHECK(cache_has(NOTE_E, "Super Mario Bros. (World).png"),
         "pushed out: the cache holds the note and the table");
   {
      char *cache = read_cache();
      const char *smb = cache ? strstr(cache, "/roms/smb.nes") : NULL;
      CHECK(smb && !strstr(smb + 1, "/roms/smb.nes"),
            "no record for the covered note");
      free(cache);
   }
   cache_reads = 0;
   CHECK(push(""), "reopen");
   flags = own_task();
   CHECK(flags >= 0 && !(flags & (PL_THUMB_MATCH_FLAG_RESOLVE
                               | PL_THUMB_MATCH_FLAG_THEN_RESOLVE
                               | PL_THUMB_MATCH_FLAG_SAVE)),
         "the reopen only loads");
   run(0);
   CHECK(cache_reads == 1 && string_is_equal(box(3), NOTE_E)
      && string_is_equal(box(1), "Super Mario Bros. (World).png"),
         "loaded: the note shows: %s", box(3));
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
}

static void lane_save(void)
{
   unsigned had = failures;
   save_steps();
   if (failures == had)
      fprintf(stderr, "[pass] save\n");
}

static const char *snap(size_t i)
{
   return gfx_thumbnail_results_lookup(fx_entries[i].path,
         fx_entries[i].label, SYS, GFX_THUMBNAIL_RESULT_SNAPS, false);
}

/* The store's tables follow one region rule. */
static void lane_regions_store(void)
{
   unsigned gen;
   size_t rec;
   gfx_thumbnail_results_t *t;
   unsigned had = failures;

   gfx_thumbnail_results_set_other_regions(true);
   gfx_thumbnail_results_deinit();
   gen = gfx_thumbnail_results_generation();
   gfx_thumbnail_results_set_other_regions(false);
   CHECK(gfx_thumbnail_results_generation() == gen,
         "the first rule after deinit is only recorded");
   gfx_thumbnail_results_open("/p/one.lpl");
   t   = gfx_thumbnail_results_new();
   rec = gfx_thumbnail_results_add(t, "/r/a.nes", "A", "", "Sys");
   gfx_thumbnail_results_set(t, rec, GFX_THUMBNAIL_RESULT_BOXARTS,
         "A (USA).png");
   gfx_thumbnail_results_sort(t);
   CHECK(gfx_thumbnail_results_install("/p/one.lpl", t, NULL, true),
         "install");
   gfx_thumbnail_results_set_other_regions(false);
   CHECK(gfx_thumbnail_results_generation() == gen
         && string_is_equal(find_box("/r/a.nes", "A", "Sys"), "A (USA).png"),
         "the same rule keeps the tables");
   gfx_thumbnail_results_set_other_regions(true);
   CHECK(gfx_thumbnail_results_generation() != gen,
         "another rule drops every playlist");
   CHECK(!find_box("/r/a.nes", "A", "Sys"), "its table is gone");
   CHECK(gfx_thumbnail_results_open("/p/one.lpl")
         == (GFX_THUMBNAIL_RESULTS_LOAD | GFX_THUMBNAIL_RESULTS_RESOLVE),
         "the playlist is matched again");
   CHECK(gfx_thumbnail_results_other_regions(), "the new rule is kept");
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] regions store\n");
}

/* Runs the queue dry, as run() does; true if entry 0's snap was ever
 * @name meanwhile, or the queue never ran dry */
static bool snap_seen(const char *name)
{
   unsigned ticks = 0;
   unsigned idle  = 0;
   bool seen      = false;
   clock_step     = 0;
   while (idle < 3)
   {
      if (++ticks > 1000000)
         return true;
      task_queue_check();
      idle = queue_busy() ? 0 : idle + 1;
      if (string_is_equal(snap(0), name))
         seen = true;
   }
   return seen;
}

/* Entry 0 has a USA boxart and only a Europe snap. */
static void lane_regions(void)
{
   bool shown   = false;
   bool pending = false;
   unsigned had = failures;

   fixture_init();
   task_queue_init(false, NULL);
   push_other_regions = false;
   CHECK(push(""), "push strict");
   run(0);
   CHECK(string_is_equal(box(0), "Legend of Zelda, The (USA).png"),
         "strict: its own region's boxart: %s", box(0));
   CHECK(!snap(0), "strict: no Europe snap for a USA entry: %s", snap(0));
   CHECK(cache_has("\"regions\": \"strict\"", NULL), "strict: the cache");

   /* Changed by an override, not the menu */
   push_other_regions = true;
   CHECK(push(""), "a push under the other rule re-matches");
   run(0);
   CHECK(string_is_equal(snap(0), "Legend of Zelda, The (Europe).png"),
         "any region: the Europe snap: %s", snap(0));
   CHECK(cache_has("\"regions\": \"any\"", NULL), "any region: the cache");

   gfx_thumbnail_results_deinit();
   write_text(cache_path, "{\"version\": \"1\", \"regions\": \"strict\", "
         "\"items\": [{\"path\": \"/roms/zelda.nes\", "
         "\"label\": \"Legend of Zelda, The (U) [!]\", "
         "\"crc32\": \"00000000|crc\", \"system\": \"" SYS "\", "
         "\"Named_Snaps\": \"Bogus.png\"}]}");
   CHECK(push(""), "push over a strict cache");
   CHECK(!snap_seen("Bogus.png"), "a strict cache is not read for any");
   gfx_thumbnail_results_deinit();
   write_text(cache_path, "{\"version\": \"1\", "
         "\"items\": [{\"path\": \"/roms/zelda.nes\", "
         "\"label\": \"Legend of Zelda, The (U) [!]\", "
         "\"crc32\": \"00000000|crc\", \"system\": \"" SYS "\", "
         "\"Named_Snaps\": \"Bogus.png\"}]}");
   CHECK(push(""), "push over an unstamped cache");
   CHECK(!snap_seen("Bogus.png"), "a cache without its rule is not read");

   /* A strict load's chained resolve stays strict */
   gfx_thumbnail_results_deinit();
   write_text(cache_path, "{\"version\": \"1\", \"regions\": \"strict\", "
         "\"items\": [{\"path\": \"/roms/zelda.nes\", "
         "\"label\": \"Legend of Zelda, The (U) [!]\", "
         "\"crc32\": \"00000000|crc\", \"system\": \"" SYS "\", "
         "\"Named_Boxarts\": \"Legend of Zelda, The (USA).png\"}]}");
   push_other_regions = false;
   CHECK(push(""), "push strict over a strict cache");
   clock_step = 0;
   while (queue_busy() && !shown)
   {
      task_queue_check();
      if ((shown = (box(0) != NULL)))
         pending = queue_busy();
   }
   CHECK(shown && pending, "the strict cache loads first");
   run(0);
   CHECK(!snap(0), "the chained resolve stays strict: %s", snap(0));
   push_other_regions = true;
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] regions\n");
}

/* A strict save writes a strict cache, which a strict reopen reads. */
static void lane_regions_save(void)
{
   unsigned had = failures;
   push_other_regions = false;
   save_steps();
   push_other_regions = true;
   CHECK(cache_has(NOTE_E, "\"regions\": \"strict\""),
         "the saved cache keeps the rule");
   if (failures == had)
      fprintf(stderr, "[pass] regions save\n");
}

/* A strict push stepped until its resolve has listed the folder */
static bool regions_stale_start(void)
{
   pl_thumb_match_t *m;
   unsigned ticks = 0;

   fixture_init();
   task_queue_init(false, NULL);
   push_other_regions = false;
   push("");
   clock_step = ONE_ITEM;
   while (     queue_busy() && ticks++ < 1000000
         && (!(m = resolve_state()) || m->status <= PL_THUMB_MATCH_LIST))
      task_queue_check();
   return resolve_state() != NULL;
}

/* Checks the queue until the strict resolve's callback has run */
static bool regions_stale_finish(void)
{
   unsigned ticks = 0;
   clock_step     = 0;
   while (resolve_queued() && ticks++ < 1000000)
      task_queue_check();
   return !resolve_queued();
}

static void regions_stale_end(void)
{
   push_other_regions = true;
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
}

/* The rule changes while a strict resolve runs. */
static void lane_regions_stale(void)
{
   unsigned had = failures;

   CHECK(regions_stale_start(), "reopened: the strict resolve runs");
   gfx_thumbnail_results_set_other_regions(true);
   push_other_regions = true;
   CHECK(!push(""), "reopened: the strict resolve is still busy");
   run(0);
   CHECK(string_is_equal(snap(0), "Legend of Zelda, The (Europe).png"),
         "reopened: matched again under any region: %s", snap(0));
   CHECK(cache_has("\"regions\": \"any\"", NULL), "reopened: the cache");
   regions_stale_end();

   CHECK(regions_stale_start(), "not reopened: the strict resolve runs");
   gfx_thumbnail_results_set_other_regions(true);
   CHECK(regions_stale_finish(), "not reopened: the strict resolve ends");
   CHECK(!queue_busy(), "not reopened: nothing is pushed");
   run(0);
   CHECK(!snap(0), "not reopened: nothing is installed: %s", snap(0));
   CHECK(!gfx_thumbnail_results_hold(pl_path, 0), "not reopened: not open");
   regions_stale_end();

   CHECK(regions_stale_start(), "back to strict: the strict resolve runs");
   gfx_thumbnail_results_set_other_regions(true);
   gfx_thumbnail_results_set_other_regions(false);
   CHECK(!push(""), "back to strict: the strict resolve is still busy");
   CHECK(regions_stale_finish(), "back to strict: the strict resolve ends");
   CHECK(!queue_busy(), "back to strict: nothing is pushed again");
   CHECK(!gfx_thumbnail_results_open(pl_path),
         "back to strict: its table installs as resolved");
   run(0);
   CHECK(!snap(0), "back to strict: no Europe snap: %s", snap(0));
   regions_stale_end();
   if (failures == had)
      fprintf(stderr, "[pass] regions stale\n");
}

/* A download notes under the rule it ran with, while the store has it */
static void lane_regions_note(void)
{
   const char *label = "Legend of Zelda, The (U) [!]";
   const char *file  = "Legend of Zelda, The (Europe).png";
   unsigned had      = failures;

   gfx_thumbnail_results_set_other_regions(false);
   gfx_thumbnail_results_open("/p/rn.lpl");
   CHECK(!task_pl_thumbnail_match_note_downloads("/p/rn.lpl",
         "/roms/zelda.nes", label, SYS, 1u << GFX_THUMBNAIL_RESULT_SNAPS, file,
         false, false), "strict: no Europe snap for a USA entry");
   CHECK(!task_pl_thumbnail_match_note_downloads("/p/rn.lpl",
         "/roms/zelda.nes", label, SYS, 1u << GFX_THUMBNAIL_RESULT_SNAPS, file,
         false, true), "an any download notes nothing in a strict store");
   gfx_thumbnail_results_set_other_regions(true);
   gfx_thumbnail_results_open("/p/rn.lpl");
   CHECK(!task_pl_thumbnail_match_note_downloads("/p/rn.lpl",
         "/roms/zelda.nes", label, SYS, 1u << GFX_THUMBNAIL_RESULT_SNAPS, file,
         false, false), "a strict download notes nothing once any is set");
   CHECK(task_pl_thumbnail_match_note_downloads("/p/rn.lpl",
         "/roms/zelda.nes", label, SYS, 1u << GFX_THUMBNAIL_RESULT_SNAPS, file,
         false, true), "any region: the Europe snap");
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] regions note\n");
}

/* A note made after the resolve listed the folder outlives its write. */
static void lane_save_stale(void)
{
   pl_thumb_match_t *m;
   unsigned had = failures;

   fixture_init();
   task_queue_init(false, NULL);
   push("");
   clock_step = ONE_ITEM;
   while (     queue_busy()
         && (!(m = resolve_state()) || m->status <= PL_THUMB_MATCH_LIST))
      task_queue_check();
   CHECK(resolve_state() && note(3, NOTE_E),
         "a note once the resolve listed the folder");
   run(0);
   CHECK(string_is_equal(box(3), NOTE_E),
         "the resolve names nothing for it: the note shows");
   CHECK(!cache_has(NOTE_E, NULL), "the resolve's write lacks it");
   push_out();
   run(0);
   push("");
   run(0);
   CHECK(string_is_equal(box(3), NOTE_E), "pushed out, reopened: %s",
         box(3));
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] save after a stale listing\n");
}

/* Reopened while its save writes: the save hands its table back. */
static void lane_save_reopen(void)
{
   unsigned had = failures;
   /* 3 KB of paths, kept off the stack */
   playlist_config_t *config = (playlist_config_t*)calloc(1,
         sizeof(*config));

   if (!config)
   {
      CHECK(false, "OOM for the reopen config");
      return;
   }
   fixture_init();
   config->capacity = 8192;
   playlist_config_set_path(config, pl_path);
   CHECK(playlist_init_cached(config), "the menu shows the playlist");
   task_queue_init(false, NULL);
   push("");
   run(0);
   note(3, NOTE_E);
   push_out();
   CHECK(save_writing(), "the save is writing");
   refreshed   = 0;
   notified    = 0;
   cache_reads = 0;
   CHECK(!push(""), "a reopen during its save queues nothing");
   run(ONE_ITEM);
   CHECK(string_is_equal(box(3), NOTE_E)
      && string_is_equal(box(1), "Super Mario Bros. (World).png"),
         "table and note come back: %s", box(3));
   CHECK(!cache_reads, "the cache is not read back");
   CHECK(refreshed == 1 && notified == 1,
         "the menu and companion reload its art: %u, %u", refreshed,
         notified);
   playlist_free_cached();
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   free(config);
   if (failures == had)
      fprintf(stderr, "[pass] reopen during its save\n");
}

/* Reopened while its notes wait for its resolve */
static void lane_save_parked(void)
{
   unsigned had = failures;

   fixture_init();
   task_queue_init(false, NULL);
   push("");
   while (!resolve_queued() && queue_busy())
      task_queue_check();
   CHECK(note(3, NOTE_E), "a note while it resolves");
   push_out();
   CHECK(own_task() >= 0 && !own_save(), "no save while its resolve runs");
   CHECK(!push(""), "a reopen queues nothing");
   CHECK(string_is_equal(box(3), NOTE_E), "the note shows at once: %s",
         box(3));
   run(0);
   CHECK(string_is_equal(box(1), "Super Mario Bros. (World).png")
      && string_is_equal(box(3), NOTE_E),
         "the resolve installs; the note still shows: %s", box(3));
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] reopen while parked\n");
}

/* Pushed out again during its save, with new notes; one replaces E's */
static void lane_save_twice(void)
{
   unsigned had = failures;

   fixture_init();
   task_queue_init(false, NULL);
   push("");
   run(0);
   note(3, NOTE_E);
   push_out();
   CHECK(save_writing(), "the first save is writing");
   push("");
   CHECK(note(4, NOTE_F), "a new note during the save");
   CHECK(note(3, NOTE_E2), "E noted again during the save");
   push_out();
   run(ONE_ITEM);
   CHECK(cache_has(NOTE_E2, NOTE_F), "the cache ends with both notes");
   CHECK(!cache_has(NOTE_E, NULL), "the newer note for E wins");
   push("");
   run(0);
   CHECK(string_is_equal(box(3), NOTE_E2) && string_is_equal(box(4), NOTE_F),
         "both shown after a reopen: %s, %s", box(3), box(4));
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] pushed out twice\n");
}

static void lane_save_forget(void)
{
   unsigned had = failures;

   fixture_init();
   task_queue_init(false, NULL);
   push("");
   run(0);
   note(3, NOTE_E);
   push_out();
   CHECK(save_writing(), "the save is writing");
   filestream_delete(pl_path);
   gfx_thumbnail_results_forget(pl_path);
   run(ONE_ITEM);
   CHECK(!path_is_valid(cache_path) && !path_is_valid(cache_tmp),
         "forgotten during its save: no cache, no temporary file");
   gfx_thumbnail_results_deinit();

   fixture_init();
   gfx_thumbnail_results_open(pl_path);
   gfx_thumbnail_results_install(pl_path, gfx_thumbnail_results_new(), NULL,
         true);
   note(3, NOTE_E);
   open_others();
   gfx_thumbnail_results_forget(pl_path);
   push_out();
   run(0);
   CHECK(!cache_writes && !path_is_valid(cache_path),
         "forgotten while parked: nothing written");
   CHECK(gfx_thumbnail_results_open(pl_path)
         == (GFX_THUMBNAIL_RESULTS_LOAD | GFX_THUMBNAIL_RESULTS_RESOLVE)
      && !box(3), "nor brought back by a reopen");
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] forget a save\n");
}

/* A parked note follows a rename; a save in flight writes nothing. */
static void lane_save_rename(void)
{
   char moved[256];
   char moved_cache[256];
   void *buf    = NULL;
   int64_t len  = 0;
   unsigned had = failures;

   fill_pathname_join_special(moved, FIX, "Moved.lpl", sizeof(moved));
   strlcpy(moved_cache, moved, sizeof(moved_cache));
   strlcat(moved_cache, ".thumbs", sizeof(moved_cache));
   fixture_init();
   filestream_delete(moved);
   filestream_delete(moved_cache);
   task_queue_init(false, NULL);
   push("");
   run(0);
   note(3, NOTE_E);
   open_others();
   filestream_rename(pl_path, moved);
   gfx_thumbnail_results_rename(pl_path, moved);
   push_out();
   run(0);
   CHECK(     filestream_read_file(moved_cache, &buf, &len)
         && strstr((const char*)buf, NOTE_E),
         "a parked note follows the rename");
   free(buf);
   CHECK(!path_is_valid(cache_path), "nothing at the old name");
   gfx_thumbnail_results_deinit();

   fixture_init();
   filestream_delete(moved);
   filestream_delete(moved_cache);
   push("");
   run(0);
   note(3, NOTE_E);
   push_out();
   CHECK(save_writing(), "the save is writing");
   filestream_rename(pl_path, moved);
   gfx_thumbnail_results_rename(pl_path, moved);
   run(ONE_ITEM);
   CHECK(!path_is_valid(cache_path) && !path_is_valid(cache_tmp),
         "the save in flight writes nothing at the old name");
   CHECK(path_is_valid(moved_cache), "the cache moved");
   filestream_delete(moved);
   filestream_delete(moved_cache);
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] rename a save\n");
}

static void lane_save_none(void)
{
   void *before       = NULL;
   void *after        = NULL;
   int64_t before_len = 0;
   int64_t after_len  = 0;
   unsigned had       = failures;

   fixture_init();
   task_queue_init(false, NULL);
   push("");
   run(0);
   filestream_read_file(cache_path, &before, &before_len);
   cache_writes = 0;
   push_out();
   CHECK(own_task() < 0, "no notes: no save");
   run(0);
   push("");
   run(0);
   CHECK(note(1, "Mario.png"), "a note its table covers");
   push_out();
   CHECK(own_save(), "a save for it");
   run(0);
   CHECK(!cache_writes, "every note covered: nothing written");
   filestream_read_file(cache_path, &after, &after_len);
   CHECK(before && after && before_len == after_len
      && !memcmp(before, after, (size_t)before_len), "the cache is unchanged");
   free(before);
   free(after);
   gfx_thumbnail_results_deinit();

   /* Its load failed: no table to write the note beside */
   fixture_init();
   gfx_thumbnail_results_open(pl_path);
   note(3, NOTE_E);
   open_others();
   push_out();
   run(0);
   CHECK(!cache_writes && !path_is_valid(cache_path),
         "a note without a table: nothing written");
   CHECK(gfx_thumbnail_results_open(pl_path) && !box(3), "and dropped");
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] nothing to save\n");
}

/* The note goes first, so after a load it still outranks a JPEG the
 * menu hides. */
static void lane_save_hidden(void)
{
   size_t rec;
   gfx_thumbnail_results_t *t = gfx_thumbnail_results_new();
   unsigned had               = failures;

   rec = gfx_thumbnail_results_add(t, fx_entries[3].path,
         fx_entries[3].label, "", SYS);
   gfx_thumbnail_results_set(t, rec, GFX_THUMBNAIL_RESULT_BOXARTS,
         "Tengen.jpg");
   gfx_thumbnail_results_sort(t);
   fixture_init();
   task_queue_init(false, NULL);
   gfx_thumbnail_results_open(pl_path);
   gfx_thumbnail_results_install(pl_path, t, NULL, true);
   CHECK(note(3, "Tengen.png") && string_is_equal(box(3), "Tengen.png"),
         "the note shows over the hidden JPEG");
   push_out();
   run(0);
   CHECK(push(""), "reopen");
   run(0);
   CHECK(string_is_equal(box(3), "Tengen.png"), "loaded: still the note: %s",
         box(3));
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] save over a hidden name\n");
}

/* A push the queue already has still saves the playlist it pushed out */
static void lane_save_dedup(void)
{
   unsigned had = failures;

   fixture_init();
   task_queue_init(false, NULL);
   push("");
   run(0);
   note(3, NOTE_E);
   CHECK(push_other(1), "out1 queued");
   gfx_thumbnail_results_open(FIX "/e1.lpl");
   gfx_thumbnail_results_open(FIX "/e2.lpl");
   gfx_thumbnail_results_open(pl_path);
   gfx_thumbnail_results_open(FIX "/e3.lpl"); /* pushes out1 out */
   gfx_thumbnail_results_open(FIX "/e1.lpl");
   gfx_thumbnail_results_open(FIX "/e2.lpl");
   CHECK(!push_other(1) && own_save(),
         "out1's push pushed Test.lpl out, queued nothing, saved it");
   run(0);
   CHECK(cache_has(NOTE_E, NULL), "written");
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] save on a deduplicated push\n");
}

/* A load's own callback saves the notes parked while it ran: the
 * threaded queue still finds the task during its callback. */
static void lane_save_own_callback(void)
{
   unsigned had = failures;

   fixture_init();
   task_queue_init(true, NULL);
   push("");
   CHECK(note(3, NOTE_E), "a note before the load lands");
   open_others();
   run(0);
   CHECK(cache_has(NOTE_E, NULL), "the load's callback saved it");
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] save from the load's own callback\n");
}

static void lane_save_deinit(void)
{
   unsigned had = failures;

   fixture_init();
   task_queue_init(false, NULL);
   gfx_thumbnail_results_open(pl_path);
   gfx_thumbnail_results_install(pl_path, gfx_thumbnail_results_new(), NULL,
         true);
   note(3, NOTE_E);
   open_others();
   CHECK(gfx_thumbnail_results_note(FIX "/e4.lpl", "/r/a.nes", "A", "Sys",
         GFX_THUMBNAIL_RESULT_BOXARTS, "A.png"), "a dirty slot");
   gfx_thumbnail_results_deinit();
   CHECK(!queue_busy(), "deinit queues nothing");
   CHECK(gfx_thumbnail_results_open(pl_path)
         == (GFX_THUMBNAIL_RESULTS_LOAD | GFX_THUMBNAIL_RESULTS_RESOLVE)
      && !box(3), "its notes are gone");
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] deinit drops notes\n");
}

static bool dummy_done;

static void dummy_handler(retro_task_t *task)
{
   if (dummy_done)
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

/* Queued ahead of Test.lpl's task: a retire budget of one retires it
 * and leaves Test.lpl's finished task waiting for its callback */
static void push_dummy(void)
{
   retro_task_t *task = task_init();
   dummy_done         = false;
   task->handler      = dummy_handler;
   task_queue_push(task);
}

static bool done_finder(retro_task_t *task, void *userdata)
{
   pl_thumb_match_t *m = (pl_thumb_match_t*)task->state;
   return      task->handler == task_pl_thumbnail_match_handler && m
            && m->status == PL_THUMB_MATCH_DONE
            && string_is_equal(m->playlist_config.path, pl_path);
}

/* Unthreaded only: Test.lpl's task finished, its callback still to run */
static bool own_done(void)
{
   task_finder_data_t find_data;
   find_data.func     = done_finder;
   find_data.userdata = NULL;
   return task_queue_find(&find_data);
}

/* Unthreaded: a finished task whose callback has not run keeps its
 * playlist busy, so no save goes ahead of that callback. */
static void lane_save_finished(void)
{
   pl_thumb_match_t *m;
   unsigned had = failures;

   /* Parked with the load's table while the resolve finishes */
   fixture_init();
   task_queue_init(false, NULL);
   push_dummy();
   push("");
   clock_step = ONE_ITEM;
   while (!resolve_queued() && queue_busy())
      task_queue_check();
   CHECK(note(3, NOTE_E), "a note while it resolves");
   open_others();
   while (     (m = resolve_state())
         && !(m->status == PL_THUMB_MATCH_WRITE && m->file
            && m->buf_pos >= m->buf_len))
      task_queue_check();
   task_queue_set_budget(0, 1, 0);
   dummy_done = true;
   task_queue_check();
   CHECK(own_done(), "the resolve finished, its callback still to run");
   push_other(5);
   task_queue_set_budget(0, 0, 0);
   run(0);
   CHECK(cache_has("Super Mario Bros. (World).png", NULL),
         "the resolve's table stays in the cache");
   CHECK(cache_has(NOTE_E, NULL), "the note is in the cache");
   push("");
   run(0);
   CHECK(string_is_equal(box(1), "Super Mario Bros. (World).png"),
         "reopened, the resolve's pick shows: %s", box(1));
   task_queue_deinit();
   gfx_thumbnail_results_deinit();

   /* Parked before its load landed, the load finished */
   fixture_init();
   task_queue_init(false, NULL);
   push_dummy();
   push("");
   CHECK(note(3, NOTE_E), "a note while it loads");
   open_others();
   clock_step = ONE_ITEM;
   task_queue_set_budget(0, 1, 0);
   dummy_done = true;
   task_queue_check();
   CHECK(own_done(), "the load finished, its callback still to run");
   push_other(5);
   task_queue_set_budget(0, 0, 0);
   run(0);
   CHECK(cache_has(NOTE_E, NULL), "the note reaches the cache");
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] a finished task holds the save\n");
}

/* The quit's cancel: the callback queues no save. */
static void lane_save_quit(void)
{
   unsigned had = failures;

   fixture_init();
   task_queue_init(false, NULL);
   push("");
   while (!resolve_queued() && queue_busy())
      task_queue_check();
   CHECK(note(3, NOTE_E), "a note while it resolves");
   open_others();
   CHECK(own_task() >= 0 && !own_save(), "parked while its resolve runs");
   task_queue_reset();
   run(0);
   CHECK(!path_is_valid(cache_path) && !path_is_valid(cache_tmp),
         "the cancelled resolve queued no save");
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] no save at quit\n");
}

#define HOLD_MENU      GFX_THUMBNAIL_RESULTS_HOLD_MENU
#define HOLD_EXPLORE   GFX_THUMBNAIL_RESULTS_HOLD_EXPLORE
#define HOLD_COMPANION GFX_THUMBNAIL_RESULTS_HOLD_COMPANION

static void held_path(char *s, size_t len, unsigned i)
{
   snprintf(s, len, "/p/h%u.lpl", i);
}

static unsigned held_open(unsigned i)
{
   char path[32];
   held_path(path, sizeof(path), i);
   return gfx_thumbnail_results_open(path);
}

static void held_hold(unsigned i, unsigned hold)
{
   char path[32];
   held_path(path, sizeof(path), i);
   CHECK(gfx_thumbnail_results_hold(path, hold), "%s: the hold takes",
         path);
}

/* Opens /p/h<i>.lpl, held by @hold, with a resolved table naming
 * its one entry. */
static void held_table(unsigned i, unsigned hold)
{
   char path[32];
   char rom[32];
   char name[32];
   size_t rec;
   gfx_thumbnail_results_t *t = gfx_thumbnail_results_new();
   held_path(path, sizeof(path), i);
   snprintf(rom, sizeof(rom), "/r/h%u.nes", i);
   snprintf(name, sizeof(name), "H%u (USA).png", i);
   rec = gfx_thumbnail_results_add(t, rom, "H", "", "Sys");
   gfx_thumbnail_results_set(t, rec, GFX_THUMBNAIL_RESULT_BOXARTS, name);
   gfx_thumbnail_results_sort(t);
   gfx_thumbnail_results_open(path);
   gfx_thumbnail_results_hold(path, hold);
   gfx_thumbnail_results_install(path, t, NULL, true);
}

static bool held_shows(unsigned i)
{
   char rom[32];
   char name[32];
   const char *got;
   snprintf(rom, sizeof(rom), "/r/h%u.nes", i);
   snprintf(name, sizeof(name), "H%u (USA).png", i);
   got = find_box(rom, "H", "Sys");
   return got && string_is_equal(got, name);
}

static unsigned held_count(unsigned from, unsigned to)
{
   unsigned n = 0;
   for (; from < to; from++)
      n += held_shows(from);
   return n;
}

/* What shows a playlist keeps its table however many others open. */
static void lane_hold(void)
{
   unsigned i;
   unsigned had = failures;
   unsigned gen = gfx_thumbnail_results_generation();

   CHECK(!gfx_thumbnail_results_hold("/p/none.lpl", HOLD_MENU),
         "no hold on a playlist not open");
   held_table(0, HOLD_COMPANION);
   held_hold(0, HOLD_MENU);
   for (i = 1; i <= 6; i++)
      held_table(i, 0);
   CHECK(held_shows(0) && held_open(0) == 0,
         "held: kept past six other opens");
   CHECK(held_count(1, 7) == 4, "four others kept: %u", held_count(1, 7));
   gfx_thumbnail_results_release(HOLD_MENU);
   for (i = 7; i <= 10; i++)
      held_table(i, 0);
   CHECK(held_shows(0), "another hold's release keeps it");
   gfx_thumbnail_results_release(HOLD_COMPANION);
   CHECK(held_shows(0) && held_count(0, 11) == 4,
         "its own release: four kept, %u", held_count(0, 11));
   CHECK(gfx_thumbnail_results_generation() == gen,
         "only deinit moves the generation");
   gfx_thumbnail_results_deinit();

   for (i = 0; i < 12; i++)
      held_table(i, HOLD_EXPLORE);
   gen = 0;
   for (i = 0; i < 12; i++)
      gen |= held_open(i);
   CHECK(!gen && held_count(0, 12) == 12,
         "twelve held: none needs a task (%u), all shown (%u)", gen,
         held_count(0, 12));
   gfx_thumbnail_results_release(HOLD_EXPLORE);
   CHECK(held_count(0, 12) == 4, "released: four kept, %u",
         held_count(0, 12));
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] hold\n");
}

/* The menu holds the list it shows; the one before is the newest of
 * the others. */
static void lane_hold_menu(void)
{
   unsigned i;
   unsigned had = failures;

   held_table(0, HOLD_MENU);
   for (i = 1; i <= 4; i++)
      held_table(i, 0);
   gfx_thumbnail_results_release(HOLD_MENU);
   CHECK(held_shows(0) && !held_shows(1),
         "shown until its release: the oldest other goes");
   gfx_thumbnail_results_deinit();

   held_table(0, HOLD_MENU);
   gfx_thumbnail_results_release(HOLD_MENU);
   held_table(1, HOLD_MENU);
   for (i = 2; i <= 5; i++)
      held_table(i, 0);
   CHECK(!held_shows(0) && held_shows(1),
         "the menu's list kept, the one before pushed out");
   gfx_thumbnail_results_deinit();

   held_table(0, HOLD_COMPANION);
   gfx_thumbnail_results_forget("/p/h0.lpl");
   held_table(0, 0);
   held_table(1, HOLD_COMPANION);
   gfx_thumbnail_results_rename("/p/h1.lpl", "/p/h9.lpl");
   held_table(1, 0);
   for (i = 2; i <= 5; i++)
      held_table(i, 0);
   CHECK(!held_shows(0) && !held_shows(1),
         "a forget or rename drops the hold with the table");
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] hold menu\n");
}

/* Menu, Explore and a companion past four playlists: once loaded,
 * nothing opens again. */
static void lane_hold_loop(void)
{
   unsigned round, i;
   unsigned need  = 0;
   unsigned shown = 0;
   unsigned had   = failures;

   held_table(0, HOLD_MENU);
   held_table(1, HOLD_COMPANION);
   for (i = 2; i < 8; i++)
      held_table(i, HOLD_EXPLORE);
   for (round = 0; round < 3; round++)
   {
      for (i = 2; i < 8; i++)
      {
         gfx_thumbnail_results_release(HOLD_MENU);
         need |= held_open(0);
         held_hold(0, HOLD_MENU);
         need |= held_open(i);
         held_hold(i, HOLD_EXPLORE);
         shown += held_shows(0) + held_shows(1) + held_shows(i);
      }
   }
   CHECK(!need && shown == 3 * 6 * 3,
         "no load after the first: need %u, shown %u", need, shown);
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] hold loop\n");
}

/* A held playlist's notes wait for its release, then its push-out. */
static void lane_hold_save(void)
{
   unsigned i;
   unsigned had = failures;

   fixture_init();
   task_queue_init(false, NULL);
   push("");
   gfx_thumbnail_results_hold(pl_path, HOLD_MENU);
   run(0);
   CHECK(note(3, NOTE_E), "note");
   for (i = 1; i <= 6; i++)
      push_other(i);
   run(0);
   CHECK(!push("") && own_task() < 0, "held: a reopen queues nothing");
   CHECK(string_is_equal(box(0), "Legend of Zelda, The (USA).png")
         && string_is_equal(box(3), NOTE_E),
         "held: its table and note show");
   CHECK(!cache_has(NOTE_E, NULL), "held: its note waits");
   gfx_thumbnail_results_release(HOLD_MENU);
   for (i = 7; i <= 10; i++)
      push_other(i);
   run(0);
   CHECK(cache_has(NOTE_E, "Super Mario Bros. (World).png"),
         "released, pushed out: the cache holds the note and the table");
   CHECK(!box(3), "and the store does not");
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] hold save\n");
}

/* Deinit drops held tables, notes and holds, and says so. */
static void lane_hold_deinit(void)
{
   unsigned i;
   unsigned gen;
   unsigned had = failures;

   fixture_init();
   task_queue_init(false, NULL);
   gfx_thumbnail_results_open(pl_path);
   gfx_thumbnail_results_hold(pl_path, HOLD_COMPANION);
   gfx_thumbnail_results_install(pl_path, gfx_thumbnail_results_new(), NULL,
         true);
   note(3, NOTE_E);
   held_table(1, HOLD_EXPLORE);
   CHECK(gfx_thumbnail_results_note("/p/h1.lpl", "/r/h1.nes", "H", "Sys",
         GFX_THUMBNAIL_RESULT_BOXARTS, "H1.png"), "a held dirty slot");
   for (i = 2; i <= 7; i++)
      held_table(i, 0);
   gen = gfx_thumbnail_results_generation();
   gfx_thumbnail_results_deinit();
   CHECK(gfx_thumbnail_results_generation() != gen,
         "deinit moves the generation");
   CHECK(!queue_busy(), "deinit queues nothing");
   CHECK(!box(3) && !held_shows(1), "held tables dropped");
   gfx_thumbnail_results_release(HOLD_EXPLORE | HOLD_COMPANION);
   CHECK(gfx_thumbnail_results_open(pl_path)
         == (GFX_THUMBNAIL_RESULTS_LOAD | GFX_THUMBNAIL_RESULTS_RESOLVE),
         "a new session");
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] hold deinit\n");
}

/* An engine out of memory keeps the cache and the loaded matches. */
static void lane_engine_oom(void)
{
   char *before;
   char *after;
   unsigned had = failures;

   fixture_init();
   task_queue_init(false, NULL);
   push("");
   run(0);
   before = read_cache();
   gfx_thumbnail_results_deinit();
   notified  = 0;
   oom_hits  = 0;
   leftovers = 0;
   /* The small fixture no longer allocates during sorting. */
   oom_size  = sizeof(struct gtm_parse);
   task_queue_set_slow_handler_cb(count_leftovers, 1);
   push("");
   run(ONE_ITEM);
   oom_size = 0;
   after    = read_cache();
   CHECK(oom_hits == 1, "one engine allocation failed: %u", oom_hits);
   CHECK(!leftovers, "the failed resolve left its index to cleanup");
   CHECK(before && after && string_is_equal(before, after),
         "the cache is kept");
   CHECK(string_is_equal(box(1), "Super Mario Bros. (World).png"),
         "the loaded matches stay: %s", box(1));
   CHECK(notified == 1, "the load's notice only: %u", notified);
   CHECK(gfx_thumbnail_results_open(pl_path) == GFX_THUMBNAIL_RESULTS_RESOLVE,
         "resolves again on its next open");
   free(after);

   /* That resolve has no load to take the crc from */
   cache_reads = 0;
   notified    = 0;
   CHECK(push(""), "push the resolve");
   run(ONE_ITEM);
   CHECK(cache_reads == 1, "a resolve alone reads the cache: %u",
         cache_reads);
   after = read_cache();
   CHECK(!notified && before && after && string_is_equal(before, after),
         "and finds it unchanged");
   CHECK(gfx_thumbnail_results_open(pl_path) == 0, "resolved");
   free(after);

   /* Out of memory while listing, with the folder open */
   gfx_thumbnail_results_deinit();
   oom_hits  = 0;
   leftovers = 0;
   oom_size  = sizeof(struct gtm_pool) + GTM_POOL_FIRST;
   push("");
   run(ONE_ITEM);
   oom_size = 0;
   after    = read_cache();
   CHECK(oom_hits == 1, "the listing's first name failed: %u", oom_hits);
   CHECK(before && after && string_is_equal(before, after),
         "a failed listing keeps the cache");
   CHECK(!leftovers, "the failed listing left its folder to cleanup");
   free(before);
   free(after);
   task_queue_set_slow_handler_cb(NULL, 0);
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] engine out of memory\n");
}

/* A table add or set out of memory keeps the cache, as the engine's
 * does. */
static void lane_add_oom(void)
{
   int i;
   unsigned had = failures;

   fixture_init();
   task_queue_init(false, NULL);
   push("");
   run(0);
   task_queue_set_slow_handler_cb(count_leftovers, 1);
   for (i = 0; i < 2; i++)
   {
      bool *fail       = i ? &fail_sets : &fail_adds;
      const char *what = i ? "set" : "add";
      char *before     = read_cache();
      char *after;

      gfx_thumbnail_results_deinit();
      notified  = 0;
      leftovers = 0;
      push("");
      clock_step = ONE_ITEM;
      while (!resolve_queued() && queue_busy())
         task_queue_check();
      *fail = true;
      run(ONE_ITEM);
      *fail = false;
      after = read_cache();
      CHECK(before && after && string_is_equal(before, after),
            "%s: the cache is kept", what);
      CHECK(string_is_equal(box(1), "Super Mario Bros. (World).png"),
            "%s: the loaded matches stay: %s", what, box(1));
      CHECK(notified == 1, "%s: the load's notice only: %u", what,
            notified);
      CHECK(gfx_thumbnail_results_open(pl_path)
            == GFX_THUMBNAIL_RESULTS_RESOLVE,
            "%s: resolves again on its next open", what);
      CHECK(!leftovers, "%s: the failed resolve left its index to cleanup",
            what);
      free(before);
      free(after);
   }
   task_queue_set_slow_handler_cb(NULL, 0);
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   if (failures == had)
      fprintf(stderr, "[pass] table add and set out of memory\n");
}

#define BIG_SYS     "Synth - Big"
/* Names and entries: more than two sort steps each */
#define BIG_NAMES   9000
#define BIG_ENTRIES (2 * GFX_THUMBNAIL_MATCH_SORT_STEP + 808)
/* Entries with a crc in the rdb: several sort steps */
#define BIG_ANCHORS (BIG_ENTRIES / 8)

static size_t most_moves;
static size_t most_sum;
static size_t most_reads;
static size_t all_moves;
static size_t all_sum;
static size_t all_reads;
static unsigned index_items;
static unsigned t1_items;
static unsigned kept_playlist;
static unsigned kept_rdbs;
static unsigned kept_hits;
static const void *last_index;
static const void *last_results;
static const void *last_t1;
static size_t last_index_moved;
static size_t last_results_moved;
static size_t last_t1_moved;
static unsigned save_items;
static unsigned save_sorting;
static size_t most_save_recs;
static size_t most_stream_bytes;
static size_t stream_crc_bytes;
static const void *last_save;
static size_t last_save_pos;

/* Moves since the last item, for a sort that may be new or restarted */
static size_t sort_delta(const void *owner, const gfx_thumbnail_match_sort_t *s,
      const void **last, size_t *last_moved)
{
   size_t d = 0;
   if (owner)
      d = (owner == *last && s->moved >= *last_moved)
         ? s->moved - *last_moved : s->moved;
   *last       = owner;
   *last_moved = owner ? s->moved : 0;
   return d;
}

static void measure_item(retro_task_t *task, retro_time_t took)
{
   size_t moves, index_moves, t1_moves;
   pl_thumb_match_t *m = (pl_thumb_match_t*)task->state;
   if (task->handler != task_pl_thumbnail_match_handler || !m)
      return;
   count_leftovers(task, took);
   if (m->writer && !(m->flags & PL_THUMB_MATCH_FLAG_CACHE_FOUND))
   {
      size_t bytes = rjsonwriter_count_memory_buffer(m->writer);
      if (bytes > most_stream_bytes)
         most_stream_bytes = bytes;
      stream_crc_bytes += crc_item;
   }
   index_moves = sort_delta(m->index && m->index->sorting ? m->index : NULL,
         m->index ? &m->index->work.sort : NULL,
         &last_index, &last_index_moved);
   /* The want and hit sorts share m->sort */
   t1_moves    = sort_delta(m->sort.base, &m->sort, &last_t1,
         &last_t1_moved);
   moves       = index_moves + t1_moves;
   /* A save's table was sorted before it was handed over */
   if (!(m->flags & PL_THUMB_MATCH_FLAG_SAVE))
      moves   += sort_delta(m->results,
            m->results ? &m->results->sort : NULL,
            &last_results, &last_results_moved);
   /* An ordered directory can finish both index sorts in the
    * comparison-only pass. Count its steps without charging moves. */
   if (index_moves || (m->index && m->index->sorting
            && !m->index->work.sort.width && m->index->work.sort.i))
      index_items++;
   if (t1_moves)
      t1_items++;
   if (moves > most_moves)
      most_moves = moves;
   if (crc_item > most_sum)
      most_sum = crc_item;
   if (read_item > most_reads)
      most_reads = read_item;
   all_moves += moves;
   all_sum   += crc_item;
   all_reads += read_item;
   crc_item   = 0;
   read_item  = 0;
   if (m->flags & PL_THUMB_MATCH_FLAG_SAVE)
   {
      if (m != last_save)
         last_save_pos = 0;
      if (m->pos - last_save_pos > most_save_recs)
         most_save_recs = m->pos - last_save_pos;
      last_save     = m;
      last_save_pos = m->pos;
      save_items++;
      if (m->results && (m->results->scratch || !m->results->sorted))
         save_sorting++;
   }
   if (!(m->flags & PL_THUMB_MATCH_FLAG_RESOLVE))
      return;
   if (m->status > PL_THUMB_MATCH_RESOLVE && (m->lend || m->query))
      kept_playlist++;
   if (     m->status > PL_THUMB_MATCH_RDB
         && (m->want || m->rdbs || m->system_art || m->scan))
      kept_rdbs++;
   if (m->status > PL_THUMB_MATCH_RESOLVE && m->hits)
      kept_hits++;
}

static void write_big(const char *big_pl)
{
   char path[256];
   char name[64];
   mp_buf_t body;
   rjsonwriter_t *w;
   size_t i;
   int _len;

   fill_pathname_join_special(path, thumbs_dir, BIG_SYS, sizeof(path));
   fill_pathname_join_special(path, path, "Named_Boxarts", sizeof(path));
   path_mkdir(path);
   for (i = 0; i < BIG_NAMES; i++)
   {
      char file[256];
      snprintf(name, sizeof(name), "Synth %05u (USA).png", (unsigned)i);
      fill_pathname_join_special(file, path, name, sizeof(file));
      write_text(file, "png");
   }
   w = rjsonwriter_open_memory();
   raw(w, "{\"version\": \"1.5\", \"items\": [");
   for (i = 0; i < BIG_ENTRIES; i++)
   {
      snprintf(name, sizeof(name), "/roms/s%05u.nes", (unsigned)i);
      raw(w, i ? ", {\"path\": " : "{\"path\": ");
      rjsonwriter_add_string(w, name);
      snprintf(name, sizeof(name), "Synth %05u (U)", (unsigned)i);
      raw(w, ", \"label\": ");
      rjsonwriter_add_string(w, name);
      /* Keep both CRC sorts unsorted so the move budget is exercised. */
      if (i < BIG_ANCHORS)
         snprintf(name, sizeof(name), "%08X|crc", (unsigned)(BIG_ANCHORS - i));
      else
         name[0] = '\0';
      raw(w, ", \"core_path\": \"DETECT\", \"core_name\": \"DETECT\", "
            "\"crc32\": ");
      rjsonwriter_add_string(w, name);
      raw(w, ", \"db_name\": \"" BIG_SYS ".lpl\"}");
   }
   raw(w, "]}\n");
   write_text(big_pl, rjsonwriter_get_memory_buffer(w, &_len));
   rjsonwriter_free(w);
   path_mkdir(db_dir);
   fill_pathname_join_special(path, db_dir, BIG_SYS ".rdb", sizeof(path));
   memset(&body, 0, sizeof(body));
   for (i = 0; i < BIG_ANCHORS; i++)
   {
      snprintf(name, sizeof(name), "Synth %05u (USA)", (unsigned)i);
      mp_crc_item(&body, name, (uint32_t)(BIG_ANCHORS - i));
   }
   CHECK(write_rdb(path, &body, BIG_ANCHORS), "write %s", path);
}

/* A big folder, playlist and rdb: no work item does a whole sort or
 * sum, or reads a whole rdb. */
static void lane_bounded(void)
{
   char big_pl[128];
   char big_cache[128];
   unsigned had = failures;
   /* 3 KB of paths, kept off the stack */
   playlist_config_t *config = (playlist_config_t*)calloc(1,
         sizeof(*config));

   if (!config)
   {
      CHECK(false, "OOM for the big playlist config");
      return;
   }
   fixture_init();
   fill_pathname_join_special(big_pl, FIX, "Big.lpl", sizeof(big_pl));
   strlcpy(big_cache, big_pl, sizeof(big_cache));
   strlcat(big_cache, ".thumbs", sizeof(big_cache));
   filestream_delete(big_cache);
   write_big(big_pl);

   config->capacity = BIG_ENTRIES;
   playlist_config_set_path(config, big_pl);
   most_moves  = most_sum = most_reads = 0;
   most_stream_bytes = stream_crc_bytes = 0;
   all_moves   = all_sum  = all_reads  = 0;
   index_items = t1_items = 0;
   kept_playlist = kept_rdbs = kept_hits = leftovers = 0;
   last_index    = last_results = last_t1 = NULL;
   crc_item      = read_item = 0;
   task_queue_init(false, NULL);
   task_queue_set_slow_handler_cb(measure_item, 1);
   CHECK(task_push_pl_thumbnail_match(config, NULL, thumbs_dir, db_dir,
         false, true), "push the big playlist");
   run(ONE_ITEM);
   /* The next session loads the big cache, then resolves it again */
   gfx_thumbnail_results_deinit();
   CHECK(task_push_pl_thumbnail_match(config, NULL, thumbs_dir, db_dir,
         false, true), "push it again");
   run(ONE_ITEM);
   CHECK(string_is_equal(find_box("/roms/s04242.nes", "Synth 04242 (U)",
         BIG_SYS), "Synth 04242 (USA).png"), "the big playlist resolves");
   /* A note on it, written when it is pushed out */
   save_items     = 0;
   save_sorting   = 0;
   most_save_recs = 0;
   last_save      = NULL;
   CHECK(gfx_thumbnail_results_note(big_pl, "/roms/s00001.nes",
         "Synth 00001 (U)", BIG_SYS, GFX_THUMBNAIL_RESULT_SNAPS,
         "Big Note.png"), "a note on the big playlist");
   push_out();
   run(ONE_ITEM);
   {
      void *buf   = NULL;
      int64_t len = 0;
      CHECK(     filestream_read_file(big_cache, &buf, &len)
            && strstr((const char*)buf, "Big Note.png")
            && strstr((const char*)buf, "Synth 04242 (USA).png"),
            "the big cache holds the note and the table");
      free(buf);
   }
   CHECK(save_items > BIG_ENTRIES && most_save_recs <= 1 && !save_sorting,
         "the save serialized a record an item, sorting nothing: %u items, "
         "at most %u, %u sorting", save_items, (unsigned)most_save_recs,
         save_sorting);
   CHECK(most_moves <= GFX_THUMBNAIL_MATCH_SORT_STEP,
         "one item moved %u records", (unsigned)most_moves);
   /* The fixture's records are under 1 KiB. Only the record crossing
    * the chunk boundary may extend the writer beyond one chunk. */
   CHECK(most_stream_bytes >= PL_THUMB_MATCH_CHUNK
         && most_stream_bytes < PL_THUMB_MATCH_CHUNK + 1024 && !stream_crc_bytes,
         "stream new caches and saves: %u buffered, %u summed",
         (unsigned)most_stream_bytes, (unsigned)stream_crc_bytes);
   CHECK(most_sum <= PL_THUMB_MATCH_CHUNK, "one item summed %u bytes",
         (unsigned)most_sum);
   CHECK(most_reads <= PL_THUMB_MATCH_RECORDS, "one item read %u rdb records",
         (unsigned)most_reads);
   CHECK(   all_moves > 8 * GFX_THUMBNAIL_MATCH_SORT_STEP
         && all_sum > 8 * PL_THUMB_MATCH_CHUNK
         && all_reads >= 2 * BIG_ANCHORS
         && BIG_ANCHORS > 4 * PL_THUMB_MATCH_RECORDS,
         "big enough: %u moves, %u bytes summed, %u records read",
         (unsigned)all_moves, (unsigned)all_sum, (unsigned)all_reads);
   /* More items than sorts: 2 finalizes, 2 want and 2 hit sorts */
   CHECK(index_items > 2 && t1_items > 4,
         "sorted in steps: %u index items, %u T1 items",
         index_items, t1_items);
   CHECK(!kept_playlist, "the playlist or query outlived the resolve for %u items",
         kept_playlist);
   CHECK(!kept_rdbs, "the want list outlived the rdb pass for %u items",
         kept_rdbs);
   CHECK(!kept_hits, "the rdb names outlived the resolve for %u items",
         kept_hits);
   CHECK(!leftovers, "the resolve left its state to cleanup");
   task_queue_set_slow_handler_cb(NULL, 0);
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   free(config);
   if (failures == had)
      fprintf(stderr, "[pass] bounded (at most %u moves, %u bytes and %u "
            "records an item, of %u, %u and %u; %u index and %u T1 sort "
            "items)\n", (unsigned)most_moves, (unsigned)most_sum,
            (unsigned)most_reads, (unsigned)all_moves, (unsigned)all_sum,
            (unsigned)all_reads, index_items, t1_items);
}

/* A push with the playlist lends its strings: the resolve neither reads
 * nor parses the file, and a string set after the load (copied, as the
 * playlist may free it) outlives the playlist. */
static void lane_lend(void)
{
   char hist[128];
   char hist_cache[128];
   struct playlist_entry update;
   playlist_t *playlist;
   unsigned had = failures;
   /* 3 KB of paths, kept off the stack */
   playlist_config_t *config = (playlist_config_t*)calloc(1,
         sizeof(*config));

   if (!config)
   {
      CHECK(false, "OOM for the lend lane config");
      return;
   }
   fixture_init();
   fill_pathname_join_special(hist, FIX, FILE_PATH_CONTENT_HISTORY,
         sizeof(hist));
   strlcpy(hist_cache, hist, sizeof(hist_cache));
   strlcat(hist_cache, ".thumbs", sizeof(hist_cache));
   filestream_delete(hist_cache);
   write_text(hist, "{\"version\": \"1.5\", \"items\": ["
         "{\"path\": \"/roms/smb.nes\", \"label\": \"not yet\", "
         "\"core_path\": \"" HIST_CORE "\", \"core_name\": \"NES\", "
         "\"crc32\": \"\", \"db_name\": \"\"}, "
         "{\"path\": \"/roms/" SYS "/kid.nes\", \"label\": \"Kid Icarus (U)\", "
         "\"core_path\": \"/cores/other_libretro.so\", "
         "\"core_name\": \"Other\", \"crc32\": \"\", \"db_name\": \"\"}]}\n");
   config->capacity = 8192;
   playlist_config_set_path(config, hist);
   hist_core.databases = (char*)SYS "|Nintendo - Family Computer Disk System";

   task_queue_init(false, NULL);
   playlist = playlist_init(config);
   CHECK(playlist && playlist_size(playlist) == 2, "lend: history loads");
   memset(&update, 0, sizeof(update));
   update.label = (char*)"super mario bros";
   playlist_update(playlist, 0, &update);
   /* What the file says no longer counts */
   write_text(hist, "not a playlist\n");
   CHECK(task_push_pl_thumbnail_match(config, playlist, thumbs_dir, "",
         false, true), "lend: push history");
   playlist_free(playlist);
   run(0);
   CHECK(string_is_equal(find_box("/roms/smb.nes", "super mario bros", SYS),
         "Super Mario Bros. (World).png"),
         "lend: the label set after the load, from the lend");
   CHECK(string_is_equal(find_box("/roms/" SYS "/kid.nes", "Kid Icarus (U)",
         SYS), "Kid Icarus (USA).png"),
         "lend: a string read from the file, borrowed");

   /* Without the playlist the task reads the file, which is not one */
   gfx_thumbnail_results_deinit();
   filestream_delete(hist_cache);
   CHECK(task_push_pl_thumbnail_match(config, NULL, thumbs_dir, "",
         false, true), "lend: push without the playlist");
   run(0);
   CHECK(!find_box("/roms/" SYS "/kid.nes", "Kid Icarus (U)", SYS),
         "lend: no playlist given, the file is read");
   hist_core.databases = NULL;
   task_queue_deinit();
   gfx_thumbnail_results_deinit();
   filestream_delete(hist_cache);
   free(config);
   if (failures == had)
      fprintf(stderr, "[pass] lend\n");
}

static void lane_cache_pages(void)
{
   static const char header[] = "{\"version\":\"1\",\"regions\":\"strict\",\"items\":[";
   static const char row[] = "{\"path\":\"a.nes\",\"label\":\"A\\u0020B\","
      "\"crc32\":\"1234\",\"system\":\"NES\",\"Named_Snaps\":\"art.png\"},";
   size_t n = 16384;
   size_t len = sizeof(header) - 1 + n * (sizeof(row) - 1) + 1;
   char *data = (char*)malloc(len + 1);
   size_t i;
   unsigned pass;
   CHECK(data, "allocate large cache fixture");
   if (!data)
      return;
   memcpy(data, header, sizeof(header) - 1);
   for (i = 0; i < n; i++)
      memcpy(data + sizeof(header) - 1 + i * (sizeof(row) - 1), row, sizeof(row) - 1);
   memcpy(data + len - 2, "]}", 3);
   path_mkdir(FIX);
   CHECK(write_text(FIX "/pages.thumbs", data), "write large cache");
   for (pass = 0; pass < 2; pass++)
   {
      pl_thumb_match_t *m = (pl_thumb_match_t*)calloc(1, sizeof(*m));
      CHECK(m, "allocate cache reader");
      if (!m)
         break;
      retired_bytes = 0;
      refuse_reserve = pass != 0;
      m->cache_path = FIX "/pages.thumbs";
      m->results = gfx_thumbnail_results_new();
      pl_thumb_match_cache_open(m);
      while (m->status == PL_THUMB_MATCH_CACHE_READ)
         pl_thumb_match_cache_read(m);
      while (m->status == PL_THUMB_MATCH_CACHE_PARSE)
         pl_thumb_match_cache_parse(m);
      CHECK(m->cache_crc == encoding_crc32(0, (const uint8_t*)data, len)
            && !m->buf && !m->json && gfx_thumbnail_results_count(m->results) == n
            && string_is_equal(gfx_thumbnail_results_find(m->results,
                  "a.nes", "A B", "NES", 0), "art.png"), "large cache contents");
      if (pass)
         CHECK(!retired_bytes, "heap fallback owns all cache pages");
      else if (mempagesize() && mempagesize() <= PL_THUMB_MATCH_CHUNK)
         CHECK(retired_bytes >= len / 2 && retired_bytes < len,
               "release consumed input during parse");
      refuse_reserve = false;
      pl_thumb_match_deinit(m);
      free(m);
   }
   filestream_delete(FIX "/pages.thumbs");
   free(data);
}

static void lane_cache_lend(void)
{
   static const char data[] =
      "{\"version\":\"1\",\"regions\":\"strict\",\"items\":[{"
      "\"path\":\"a.nes\",\"label\":\"A\\u0020B\",\"crc32\":\"1234\","
      "\"system\":\"NES\"}]}";
   pl_thumb_match_t *m = (pl_thumb_match_t*)calloc(1, sizeof(*m));
   const char *key[4], *names[GFX_THUMBNAIL_RESULT_TYPES];
   CHECK(m, "cache task allocation");
   if (!m)
      return;
   path_mkdir(FIX);
   m->cache_path = FIX "/lent.lpl.thumbs";
   CHECK(write_text(m->cache_path, data), "write lent cache");
   m->results = gfx_thumbnail_results_new();
   pl_thumb_match_cache_open(m);
   if (m->status == PL_THUMB_MATCH_CACHE_READ)
      pl_thumb_match_cache_read(m);
   CHECK(m->cache_crc == encoding_crc32(0, (const uint8_t*)data, sizeof(data) - 1),
         "CRC covers the original cache bytes");
   while (m->status == PL_THUMB_MATCH_CACHE_PARSE)
      pl_thumb_match_cache_parse(m);
   CHECK(m->status == PL_THUMB_MATCH_CACHE_SORT && !m->buf && !m->json,
         "cache released before sorting");
   CHECK(gfx_thumbnail_results_count(m->results) == 1, "cache record retained");
   if (gfx_thumbnail_results_count(m->results) == 1)
   {
      gfx_thumbnail_results_get(m->results, 0, key, names);
      CHECK(!strcmp(key[0], "a.nes") && !strcmp(key[1], "A B"),
            "plain and escaped strings survive cache release");
   }
   filestream_delete(m->cache_path);
   pl_thumb_match_deinit(m);
   free(m);
}

#ifdef HAVE_LIBRETRODB
static void lane_hit_ranges(void)
{
   pl_thumb_match_t m = {0};
   pl_thumb_match_entry_t e = {0};
   playlist_lend_row_t row = {0};
   pl_thumb_match_anchor_t keys[3] = {0};
   pl_thumb_match_hit_t hits[6];
   size_t i;
   e.row = &row;
   keys[0].crc = 2;
   keys[1].crc = 4;
   keys[2].crc = 6;
   hits[0].anchor = &keys[0];
   hits[0].name = "Only";
   for (i = 1; i < 5; i++)
      hits[i].anchor = &keys[1];
   hits[1].name = "A";
   hits[2].name = hits[3].name = "B";
   hits[4].name = "C";
   hits[5].anchor = &keys[2];
   hits[5].name = "D";
   m.hits = hits;
   m.hit_count = ARRAY_SIZE(hits);
   for (i = 1; i <= 7; i += 2)
   {
      e.anchor.crc = (uint32_t)i;
      CHECK(!pl_thumb_match_t1(&m, &e), "miss between or outside hit ranges");
   }
   e.anchor = keys[0];
   CHECK(pl_thumb_match_t1(&m, &e) == hits[0].name, "unique first hit");
   e.anchor = keys[2];
   CHECK(pl_thumb_match_t1(&m, &e) == hits[5].name, "unique last hit");
   e.anchor = keys[1];
   for (i = 1; i < 5; i++)
   {
      row.label = hits[i].name;
      CHECK(string_is_equal(pl_thumb_match_t1(&m, &e), row.label),
            "match label inside duplicate range");
   }
   row.label = "D";
   CHECK(!pl_thumb_match_t1(&m, &e), "exclude next anchor's title");
   m.hit_count = 3;
   hits[1].name = "B";
   CHECK(string_is_equal(pl_thumb_match_t1(&m, &e), "B"), "two identical final hits");
}

static void lane_playlist_crc(void)
{
   static const char *invalid[] = {
      "", "1234567", "123456789", "00000000", "0x123456", "-1234567",
      " 1234567", "1234567G", "abcde:01", "1234567\xff"
   };
   size_t i;
   CHECK(pl_thumb_match_crc("aBcD0123|crc", 8) == 0xabcd0123u
         && pl_thumb_match_crc("FFFFFFFF", 8) == 0xffffffffu
         && pl_thumb_match_crc("00000001", 8) == 1, "decode playlist CRC span");
   for (i = 0; i < ARRAY_SIZE(invalid); i++)
      CHECK(!pl_thumb_match_crc(invalid[i], strlen(invalid[i])),
            "ignore invalid or placeholder CRC %u", (unsigned)i);
}

static void lane_repeated_database(void)
{
   pl_thumb_match_t *m = (pl_thumb_match_t*)calloc(1, sizeof(*m));
   playlist_lend_t lend = {0};
   pl_thumb_match_entry_t entries[9] = {0};
   playlist_lend_row_t rows[9] = {0};
   static char long_name[PATH_MAX_LENGTH], expected[PATH_MAX_LENGTH];
   char repeated[] = "MAME 2003.lpl";
   const char *keys[] = { "00000001|crc", "ABC|serial", "00000001|crc",
      "ABCD|serial", "00000003|crc" };
   const char *names[] = { "MAME 2003.lpl", repeated,
      "MAME 2010.lpl", repeated, repeated, "MAME|Other",
      "MAME 2003", "Other.v1.lpl", long_name };
   uint8_t art = PL_THUMB_ART_PRESENT;
   size_t i;
   CHECK(m != NULL, "database matcher allocation");
   if (!m)
      return;
   m->lend = &lend;
   lend.count = sizeof(names) / sizeof(names[0]);
   m->system_art = &art;
   memset(long_name, 'x', sizeof(long_name) - 1);
   pl_thumb_match_database_dir(m, "db.v1");
   for (i = 0; i < lend.count; i++)
   {
      entries[i].row = &rows[i];
      rows[i].crc32 = i < ARRAY_SIZE(keys) ? keys[i] : "12345678|crc";
      m->path[0] = '\0';
      if (i == 4)
      {
         pl_thumb_match_entry_t duplicate = {0};
         playlist_lend_row_t extra = {0};
         oom_hits = 0;
         oom_size = lend.count * sizeof(*m->want);
         duplicate.row = &extra;
         extra.crc32 = "ABC|serial";
         CHECK(pl_thumb_match_anchor(m, &duplicate, repeated)
               && duplicate.anchor.serial_len == 3 && !oom_hits
               && m->want_count == 4 && m->want == m->pending.anchors,
               "repeated serial keeps its row without promoting the lookup list");
         memset(&duplicate, 0, sizeof(duplicate));
         duplicate.row = &extra;
         extra.crc32 = keys[0];
         CHECK(pl_thumb_match_anchor(m, &duplicate, repeated)
               && duplicate.anchor.crc == 1 && !oom_hits && m->want_count == 4,
               "repeated CRC shares lookup only within the same database");
         CHECK(!pl_thumb_match_anchor(m, &entries[i], names[i])
               && oom_hits == 1 && m->want == m->pending.anchors
               && m->want_count == 4, "failed growth preserves inline anchors");
         oom_size = 0;
      }
      CHECK(pl_thumb_match_anchor(m, &entries[i], names[i]), "anchor");
      if (i < 4)
         CHECK(m->want == m->pending.anchors, "first four anchors use cache slots");
      if (i == 4)
         CHECK(m->want != m->pending.anchors && m->want[0] == &entries[0].anchor
               && m->want[3] == &entries[3].anchor && m->want[4] == &entries[4].anchor,
               "retry promotes all anchor pointers");
      if (i < 2)
         CHECK(m->rdbs == &m->first_rdb && m->first_rdb == m->stem,
               "single database uses task storage");
      if (i == 1 || i == 4)
         CHECK(!*m->path, "repeated database skips path construction");
      if (i != 5)
      {
         fill_pathname_join_special(expected, m->dir_database, names[i],
               sizeof(expected));
         path_remove_extension(expected);
         strlcat(expected, ".rdb", sizeof(expected));
         CHECK(entries[i].anchor.rdb < m->rdb_count &&
               string_is_equal(m->rdbs[entries[i].anchor.rdb], expected),
               "stored database path matches extension replacement");
      }
   }
   CHECK(m->rdb_count == 4 && m->want_count == 8
         && m->rdbs != &m->first_rdb && m->rdbs[0] == m->stem
         && m->rdbs[1] == m->stem + strlen(m->stem) + 1
         && entries[6].anchor.rdb == 0
         && entries[4].anchor.rdb == 0 && !entries[5].anchor.crc
         && entries[0].anchor.rdb == 0 && entries[1].anchor.rdb == 0
         && entries[2].anchor.rdb == 1 && entries[3].anchor.rdb == 0,
         "distinct databases sharing one artwork system");
   m->pos = lend.count;
   pl_thumb_match_key(m);
   while (m->status == PL_THUMB_MATCH_WANT_SORT)
      pl_thumb_match_want_sort(m);
   for (i = 0; i < 4; i++)
   {
      m->cur_rdb = (unsigned)i;
      pl_thumb_match_select_rdb(m);
      CHECK(m->want_begin == (i ? i + 4 : 0) && m->want_end == i + 5,
            "database %u has its own sorted range", (unsigned)i);
      CHECK(m->want_crc == (i ? m->want_begin : 2),
            "mixed and CRC-only ranges split at first CRC");
      if (!i)
         CHECK(pl_thumb_match_find_serial(m, (const uint8_t*)"ABCD", 3) == &entries[1].anchor
               && pl_thumb_match_find_serial(m, (const uint8_t*)"ABCD", 4) == &entries[3].anchor
               && !pl_thumb_match_find_serial(m, (const uint8_t*)"ABCD", 2)
               && pl_thumb_match_find_crc(m, entries[6].anchor.crc) == &entries[6].anchor,
               "prefix serials and last CRC remain searchable");
      CHECK(pl_thumb_match_find_crc(m, 1)
            == (!i ? &entries[0].anchor : i == 1 ? &entries[2].anchor : NULL),
            "same CRC resolves to the current database's anchor");
   }
   /* Reuse the two serial keys with an empty database between them. */
   m->want[0] = &entries[1].anchor;
   m->want[1] = &entries[3].anchor;
   entries[3].anchor.rdb = 2;
   m->want_count = 2;
   m->rdb_count = 3;
   m->cur_rdb = 0;
   pl_thumb_match_select_rdb(m);
   m->cur_rdb = 1;
   pl_thumb_match_rdb(m);
   CHECK(m->cur_rdb == 2 && !m->scan && m->want_begin == 1
         && m->want_crc == 1 && m->want_end == 1,
         "skip an empty database range");
   pl_thumb_match_select_rdb(m);
   CHECK(m->want_begin == 1 && m->want_crc == 2 && m->want_end == 2
         && pl_thumb_match_find_serial(m, (const uint8_t*)"ABCD", 4) == &entries[3].anchor,
         "serial-only range after an empty database");
   m->rdb_count = 4;
   m->system_art = NULL;
   pl_thumb_match_drop_rdbs(m);
   m->system_art = &art;
   CHECK(pl_thumb_match_anchor(m, &entries[8], long_name)
         && m->rdbs == &m->first_rdb && m->first_rdb != m->stem
         && string_is_equal(m->first_rdb, expected),
         "long first database keeps full path in owned storage");
   /* Collect distinct keys before creating a tie to test sort stability. */
   memset(entries, 0, 3 * sizeof(*entries));
   for (i = 0; i < 3; i++)
      entries[i].row = &rows[i];
   rows[0].crc32 = "00000001|crc";
   rows[1].crc32 = "00000002|crc";
   rows[2].crc32 = "00000003|crc";
   for (i = 0; i < 3; i++)
      CHECK(pl_thumb_match_anchor(m, &entries[i], long_name), "inline anchor");
   entries[8].anchor.crc = 3;
   entries[0].anchor.crc = 2;
   entries[1].anchor.crc = 2;
   entries[2].anchor.crc = 1;
   m->pos = lend.count;
   for (i = 1; i <= 4; i++)
   {
      m->want_count = i;
      oom_hits = 0;
      oom_size = i * sizeof(*m->want);
      pl_thumb_match_key(m);
      CHECK(m->status == PL_THUMB_MATCH_RDB && !m->scratch && !oom_hits
            && m->want[i - 1] == &entries[8].anchor,
            "inline anchors sort in one step without allocation");
      oom_size = 0;
   }
   CHECK(m->want[0] == &entries[2].anchor && m->want[1] == &entries[0].anchor
         && m->want[2] == &entries[1].anchor,
         "inline sort preserves equal CRC order");
   m->system_art = NULL;
   pl_thumb_match_drop_rdbs(m);
   free(m);
}
#endif

static gfx_thumbnail_match_index_t *near_full_index(unsigned spare)
{
   gfx_thumbnail_match_index_t *idx = gfx_thumbnail_match_index_new();
   unsigned i;
   for (i = 0; idx && (i < 33 || i + spare < idx->cap); i++)
   {
      char name[32];
      snprintf(name, sizeof(name), i == 1 ? "The Full0%u.png" : "Full%u.png", i);
      CHECK(gfx_thumbnail_match_index_add(idx, name), "fill record %u", i);
   }
   return idx;
}

static void lane_lazy_index(void)
{
   gfx_thumbnail_match_index_t *idx;
   void *parser;
   void *name_table;
   unsigned i;
   const unsigned limit = sizeof(struct gtm_parse) / sizeof(struct gtm_rec);
   oom_hits = 0;
   oom_size = sizeof(struct gtm_parse);
   idx = gfx_thumbnail_match_index_new();
   CHECK(idx && gfx_thumbnail_match_index_add(idx, "notes.txt")
         && !idx->parse && !oom_hits, "ignored names need no parser");
   CHECK(idx && !gfx_thumbnail_match_index_finalize_step(idx)
         && idx->finalized && !gfx_thumbnail_match_index_add(idx, "One.png")
         && !oom_hits, "empty index closes without allocating");
   gfx_thumbnail_match_index_free(idx);
   idx = gfx_thumbnail_match_index_new();
   CHECK(idx && !gfx_thumbnail_match_index_add(idx, "One.png")
         && oom_hits == 1 && !idx->count, "first parser allocation fails");
   oom_size = 0;
   CHECK(idx && gfx_thumbnail_match_index_add(idx, "One.png")
         && gfx_thumbnail_match_index_add(idx, "Two.png"),
         "retry parser allocation");
   parser = idx ? idx->parse : NULL;
   oom_hits = 0;
   oom_size = 2 * sizeof(struct gtm_rec);
   CHECK(idx && gfx_thumbnail_match_index_finalize_step(idx)
         && !oom_hits && !idx->parse && idx->scratch == parser
         && !idx->owns_loose && !idx->by_loose
         && !gfx_thumbnail_match_index_add(idx, "Three.png"),
         "reuse parser storage and reject additions during sorting");
   oom_size = 0;
   gfx_thumbnail_match_index_free(idx);

   idx = gfx_thumbnail_match_index_new();
   for (i = 0; idx && i <= limit; i++)
   {
      char name[32];
      snprintf(name, sizeof(name), "Item%u.png", i);
      CHECK(gfx_thumbnail_match_index_add(idx, name), "add record %u", i);
   }
   oom_hits = 0;
   oom_size = (limit + 1) * sizeof(struct gtm_rec);
   if (idx && idx->pool)
      idx->pool_used = idx->pool_capacity;
   CHECK(idx && gfx_thumbnail_match_index_finalize_step(idx)
         && idx->sorting && !idx->scratch && !oom_hits
         && !gfx_thumbnail_match_index_add(idx, "Late.png")
         && !gfx_thumbnail_match_index_finalize_step(idx)
         && oom_hits == 1 && idx->finalized && !idx->count
         && !idx->parse && !idx->scratch,
         "failed sort allocation just beyond parser capacity");
   oom_size = 0;
   gfx_thumbnail_match_index_free(idx);

   /* Leading articles sort last by title but first in loose order.
    * Eight fit the insertion path, nine require a merge. */
   {
      unsigned pass;
      for (pass = 0; pass < 4; pass++)
      {
         unsigned count = pass >= 2 ? 400 : 300 + pass;
         unsigned articles = !pass ? 0 : pass == 3 ? 8 : 9;
         idx = gfx_thumbnail_match_index_new();
         for (i = 0; idx && i < count - articles; i++)
         {
            char name[32];
            snprintf(name, sizeof(name), "Game%04u.png", i);
            CHECK(gfx_thumbnail_match_index_add(idx, name), "ordered name %u", i);
         }
         for (i = 0; i < articles; i++)
         {
            char name[32];
            snprintf(name, sizeof(name), "The Alpha%u.png", i);
            CHECK(gfx_thumbnail_match_index_add(idx, name), "article %u", i);
         }
         if (idx && idx->pool)
            idx->pool_used = idx->pool_capacity;
         oom_hits = counted_allocations = 0;
         oom_size = count * sizeof(struct gtm_rec);
         counted_size = count * sizeof(const struct gtm_rec*);
         gfx_thumbnail_match_index_finalize(idx);
         CHECK(idx && idx->finalized && idx->count == count
               && !oom_hits && counted_allocations == (pass == 2)
               && (!pass || (idx->by_loose
                     && !strcmp(idx->by_loose[0]->name, "The Alpha0.png")
                     && !strcmp(idx->by_loose[articles]->name, "Game0000.png"))),
               "loose sort storage for %u names with %u articles", count, articles);
         oom_size = counted_size = 0;
         gfx_thumbnail_match_index_free(idx);
      }
   }

   idx = near_full_index(1);
   i = idx ? (unsigned)idx->count : 0;
   oom_hits = 0;
   oom_size = i * sizeof(struct gtm_rec);
   if (idx && idx->pool)
      idx->pool_used = idx->pool_capacity - oom_size - i * sizeof(*idx->by_loose);
   CHECK(idx && gfx_thumbnail_match_index_finalize_step(idx)
         && !oom_hits && idx->borrowed_scratch && !idx->owns_loose
         && idx->scratch == (char*)(idx->pool + 1) + idx->pool_used
         && (char*)idx->scratch + oom_size == (char*)idx->by_loose,
         "both sort buffers fit exactly in the pool tail");
   gfx_thumbnail_match_index_finalize(idx);
   CHECK(idx && idx->finalized && idx->count == i && !idx->scratch
         && !strcmp(idx->by_loose[0]->name, "Full0.png"),
         "pool-backed merge preserves loose order");
   oom_size = 0;
   gfx_thumbnail_match_index_free(idx);

   idx = near_full_index(1);
   CHECK(idx && gfx_thumbnail_match_index_finalize_step(idx)
         && idx->borrowed_scratch, "cancel a pool-backed sort");
   gfx_thumbnail_match_index_free(idx);

   idx = near_full_index(1);
   oom_hits = 0;
   oom_size = i * sizeof(const struct gtm_rec*);
   if (idx && idx->pool && idx->pool_used <= idx->pool_capacity - oom_size)
      idx->pool_used = idx->pool_capacity - oom_size;
   gfx_thumbnail_match_index_finalize(idx);
   CHECK(idx && !oom_hits && idx->finalized && idx->count == i
         && idx->pool && !idx->owns_loose
         && (void*)idx->by_loose == (char*)(idx->pool + 1) + idx->pool_used
         && !strcmp(idx->by_loose[0]->name, "Full0.png"),
         "loose order fits exactly in the string pool tail");
   oom_size = 0;
   gfx_thumbnail_match_index_free(idx);

   idx = near_full_index(1);
   oom_hits = 0;
   oom_size = i * sizeof(const struct gtm_rec*);
   if (idx && idx->pool)
      idx->pool_used = idx->pool_capacity - oom_size + 1;
   CHECK(idx && !gfx_thumbnail_match_index_finalize_step(idx)
         && oom_hits == 1 && idx->finalized && !idx->count && !idx->scratch,
         "loose order allocation fails when pool is one byte short");
   oom_size = 0;
   gfx_thumbnail_match_index_free(idx);

   idx = near_full_index(0);
   i = idx ? (unsigned)idx->count : 0;
   oom_hits = 0;
   oom_size = i * sizeof(const struct gtm_rec*);
   name_table = idx ? idx->names : NULL;
   if (idx && idx->pool)
      idx->pool_used = idx->pool_capacity;
   if (sizeof(const struct gtm_rec*) == 2 * sizeof(uint32_t))
   {
      gfx_thumbnail_match_index_finalize(idx);
      CHECK(idx && !oom_hits && idx->finalized && idx->count == i
            && !idx->names && idx->owns_loose && name_table
            && (void*)idx->by_loose == name_table
            && !strcmp(idx->by_loose[0]->name, "Full0.png"),
            "full record storage reuses the filename table for loose order");
   }
   else
      CHECK(idx && !gfx_thumbnail_match_index_finalize_step(idx)
            && oom_hits == 1 && idx->finalized && !idx->count && !idx->scratch,
            "failed loose order allocation for full record storage");
   oom_size = 0;
   gfx_thumbnail_match_index_free(idx);
}

static void lane_query_growth(void)
{
   const char *names[] = { "One", "Two", "Two" };
   char label[] = "Game";
   char oversized[GTM_NAME_MAX + 1];
   gfx_thumbnail_match_query_t *q = gfx_thumbnail_match_query_new();
   size_t bytes = sizeof(struct gtm_query_slot) + sizeof(size_t)
         + sizeof(uint16_t) + 2;
   CHECK(q != NULL, "allocate query for growth");
   if (!q)
      return;
   oom_hits = 0;
   oom_size = sizeof(struct gtm_parse) + bytes;
   CHECK(gfx_thumbnail_match_single("One.png", names, 1, false)
         && !oom_hits, "exact filename skips parse allocation");
   names[0] = "A&";
   CHECK(gfx_thumbnail_match_single("A_.png", names, 1, false)
         && !oom_hits, "even stem with scrubbed final byte");
   names[0] = "?";
   CHECK(gfx_thumbnail_match_single("_.png", names, 1, false)
         && !oom_hits, "single scrubbed byte");
   names[0] = "A&B";
   oom_size = sizeof(struct gtm_parse) + 2 * bytes;
   CHECK(gfx_thumbnail_match_single("A_B.png", names, 2, true)
         && !oom_hits, "exact scrubbed label skips parse allocation");
   names[0] = "Other (Japan)";
   names[1] = "A&B (USA)";
   CHECK(gfx_thumbnail_match_single("A_B (USA).png", names, 2, false)
         && !oom_hits, "exact fallback skips allocation across regions");
   names[0] = NULL;
   CHECK(gfx_thumbnail_match_single("A_B (USA).png", names, 2, true)
         && !oom_hits, "absent label permits exact fallback");
   names[1] = "Game";
   CHECK(gfx_thumbnail_match_single("Game (USA).png", names, 2, true)
         && !oom_hits, "absent label reserves only the fallback parse");
   names[0] = label;
   CHECK(gfx_thumbnail_match_single("Game (USA).png", names, 2, true)
         && !oom_hits, "equal names reserve one fuzzy parse");
   names[1] = "";
   CHECK(gfx_thumbnail_match_single("Game (USA).png", names, 2, true)
         && !oom_hits, "empty fallback reserves only the label parse");
   memset(oversized, 'x', GTM_NAME_MAX);
   oversized[GTM_NAME_MAX] = '\0';
   names[1] = oversized;
   CHECK(gfx_thumbnail_match_single("Game (USA).png", names, 2, true)
         && !oom_hits, "oversized fallback reserves only the label parse");
   names[0] = oversized;
   names[1] = label;
   CHECK(gfx_thumbnail_match_single("Game (USA).png", names, 2, true)
         && !oom_hits, "oversized label keeps the valid fallback");
   oom_size = sizeof(struct gtm_parse) + bytes;
   CHECK(!gfx_thumbnail_match_single("Game.png", names, 1, true)
         && !oom_hits, "oversized query skips allocation");
   names[0] = "One";
   names[1] = "Two";
   oom_size = sizeof(struct gtm_parse) + 3 * bytes;
   CHECK(!gfx_thumbnail_match_single("Two.png", names, 3, true)
         && oom_hits == 1, "candidate and queries share one allocation");
   oom_size = 0;
   CHECK(!gfx_thumbnail_match_single("Two.png", names, (size_t)-1, true),
         "reject overflowing single-candidate storage");
   CHECK(gfx_thumbnail_match_single("Two.png", names, 3, true),
         "single candidate retry after failed allocation");
   CHECK(gfx_thumbnail_match_query_set(q, names, 1, false),
         "initial query storage");
   oom_hits = 0;
   oom_size = 3 * bytes;
   CHECK(!gfx_thumbnail_match_query_set(q, names, 3, false)
         && oom_hits == 1 && !q->count && q->cap == 1,
         "failed growth retains previous capacity");
   oom_size = 0;
   CHECK(gfx_thumbnail_match_query_set(q, names, 1, false)
         && gfx_thumbnail_match_query_is_exact(q, 0, "One.png"),
         "reuse query storage after failed growth");
   CHECK(!gfx_thumbnail_match_query_set(q, names, (size_t)-1, false),
         "reject overflowing query count");
   CHECK(gfx_thumbnail_match_query_set(q, names, 3, false)
         && gfx_thumbnail_match_query_is_exact(q, 2, "Two.png"),
         "retry growth and reuse duplicate stem");
   names[2] = "Six";
   CHECK(gfx_thumbnail_match_query_set_unique(q, names, 3, false)
         && q->same[2] == 2
         && gfx_thumbnail_match_query_is_exact(q, 2, "Six.png"),
         "distinct same-length stem clears previous duplicate slot");
   gfx_thumbnail_match_query_free(q);
}

static void lane_query_cut(void)
{
   const char label[] = "Game";
   char buf[5] = "xxxx";
   const char path[] = "roms/Game";
   const char member[] = "pack.zip#A.B/Game";
   char archive[32];
   CHECK(!strcmp(pl_thumb_match_stem(member, archive, sizeof(archive)), "A.B/Game")
         && !strcmp(pl_thumb_match_stem("pack.zip#A.B/Game.rom", archive,
               sizeof(archive)), "A.B/Game"),
         "ignore dots in archive member directories");
   CHECK(pl_thumb_match_stem(path, buf, sizeof(buf)) == path + 5
         && !strcmp(buf, "xxxx"), "borrow extensionless basename");
   CHECK(!strcmp(pl_thumb_match_stem("Game.zip", buf, sizeof(buf)), "Game")
         && !strcmp(pl_thumb_match_stem("A.B.C", buf, sizeof(buf)), "A.B")
         && !strcmp(pl_thumb_match_stem("A.BC.D", buf, sizeof(buf)), "A")
         && !strcmp(pl_thumb_match_stem(".bin", buf, sizeof(buf)), ""),
         "strip the last dot visible after truncation");
   memcpy(buf, "xxxx", sizeof(buf));
   CHECK(pl_thumb_match_cut(label, buf, sizeof(buf)) == label
         && !strcmp(buf, "xxxx"), "exact fit borrows without copying");
   CHECK(pl_thumb_match_cut(label, buf, 4) == buf
         && !strcmp(buf, "Gam"), "cut terminates the retained prefix");
   CHECK(pl_thumb_match_cut(label, buf, 1) == buf && !buf[0],
         "one byte holds only the terminator");
}

static void lane_borrowed_stem(void)
{
   pl_thumb_match_t *m = (pl_thumb_match_t*)calloc(1, sizeof(*m));
   playlist_lend_row_t row = {0};
   pl_thumb_match_entry_t entry = {0};
   char *systems[] = { (char*)"Sys" };
   const char *found;
   CHECK(m != NULL, "allocate stem matcher");
   if (!m)
      return;
   row.path = "roms/Game.zip";
   entry.row = &row;
   m->entries = &entry;
   m->entry_count = 1;
   m->systems = systems;
   m->index = gfx_thumbnail_match_index_new();
   m->results = gfx_thumbnail_results_new();
   CHECK(m->index && m->results
         && gfx_thumbnail_match_index_add_types(m->index, "Game (USA).png", 1),
         "borrowed stem fixture");
   gfx_thumbnail_match_index_finalize(m->index);
   pl_thumb_match_resolve(m);
   found = gfx_thumbnail_results_find(m->results, row.path, "Game", "Sys", 0);
   CHECK(found && !strcmp(found, "Game (USA).png")
         && m->query && m->query->parses[0].parsed.query_stem == row.path + 5
         && !m->stem[0], "borrow filename and store only its stem");
   {
      char long_path[NAME_MAX_LENGTH + 16];
      memset(long_path, 'x', sizeof(long_path));
      long_path[sizeof(long_path) - 1] = 0;
      row.path = long_path;
      row.label = "Game";
      m->pos = 0;
      pl_thumb_match_resolve(m);
      found = gfx_thumbnail_results_find(m->results, row.path, "Game", "Sys", 0);
      CHECK(found && !strcmp(found, "Game (USA).png") && !m->stem[0],
            "borrow a truncated query stem but keep the full result path");
   }
   gfx_thumbnail_match_query_free(m->query);
   gfx_thumbnail_match_index_free(m->index);
   gfx_thumbnail_results_free(m->results);
   free(m);
}

static void lane_query_slots(void)
{
   pl_thumb_match_t *m = (pl_thumb_match_t*)calloc(1, sizeof(*m));
   pl_thumb_match_entry_t entries[4] = {0};
   playlist_lend_row_t rows[4] = {0};
#ifdef HAVE_LIBRETRODB
   pl_thumb_match_hit_t hit = {0};
#endif
   size_t i;
   CHECK(m != NULL, "query slot matcher allocation");
   if (!m)
      return;
   m->entries = entries;
   m->entry_count = 4;
   for (i = 0; i < m->entry_count; i++)
   {
      entries[i].row = &rows[i];
      rows[i].path = "roms/Game.zip";
   }
   rows[1].label = rows[2].label = "Title";
   pl_thumb_match_resolve(m);
   CHECK(m->query && m->query->count == 1 && m->query->cap == 1
         && m->query->lens[0] == 4, "filename alone reserves one parse");
   m->pos = 0;
   rows[0].label = "Game";
#ifdef HAVE_LIBRETRODB
   hit.name = "Game";
   entries[0].anchor.crc = 1;
   hit.anchor = &entries[0].anchor;
   m->hits = &hit;
   m->hit_count = 1;
#endif
   pl_thumb_match_resolve(m);
   CHECK(m->query && m->query->count == 1 && m->query->cap == 1
         && m->query->lens[0] == 4,
         "equal title, label and stem share one slot");
   pl_thumb_match_resolve(m);
   CHECK(m->query && m->query->count == 2 && m->query->cap == 2
         && m->query->lens[0] == 5 && m->query->lens[1] == 4,
         "label precedes the filename without a database title");
#ifdef HAVE_LIBRETRODB
   hit.name = "Title";
   entries[2].anchor.crc = 1;
   hit.anchor = &entries[2].anchor;
   pl_thumb_match_resolve(m);
   CHECK(m->query && m->query->count == 2 && m->query->cap == 2
         && m->query->lens[0] == 5 && m->query->lens[1] == 4,
         "duplicate database title preserves label and stem order");
   m->pos = 2;
   hit.name = "Game";
   m->index = gfx_thumbnail_match_index_new();
   m->results = gfx_thumbnail_results_new();
   CHECK(m->index && m->results
         && gfx_thumbnail_match_index_add_types(m->index, "Game.png", 1)
         && gfx_thumbnail_results_add(m->results, rows[2].path, "Title", "", "Sys") == 0,
         "exact database title fixture");
   gfx_thumbnail_match_index_finalize(m->index);
   pl_thumb_match_resolve(m);
   CHECK(m->query && m->query->count == 2 && m->query->cap == 2
         && m->query->lens[0] == 4 && m->query->lens[1] == 5
         && !gfx_thumbnail_results_find(m->results, rows[2].path, "Title", "Sys", 0),
         "database title doubles as exact filename ahead of distinct label");
   gfx_thumbnail_match_index_free(m->index);
   gfx_thumbnail_results_free(m->results);
   m->index = NULL;
   m->results = NULL;
   m->pos = 2;
   hit.name = "Database";
#endif
   pl_thumb_match_resolve(m);
#ifdef HAVE_LIBRETRODB
   CHECK(m->query && m->query->count == 3 && m->query->lens[0] == 8
         && m->query->lens[1] == 5 && m->query->lens[2] == 4,
         "database title remains first");
#endif
   pl_thumb_match_resolve(m);
   CHECK(m->query && m->query->count == 1 && m->query->lens[0] == 4,
         "filename alone after a larger query");
   gfx_thumbnail_match_query_free(m->query);
   free(m);
}

static void lane_exact_queries(void)
{
   const char *names[] = { "First", "A&B.v1", "A&B.v1", NULL };
   const char *found = NULL;
   gfx_thumbnail_match_query_t *q = gfx_thumbnail_match_query_new();
   gfx_thumbnail_match_index_t *idx = gfx_thumbnail_match_index_new();
   if (!idx || !q || !gfx_thumbnail_match_query_set(q, names, 4, true)
         || !gfx_thumbnail_match_index_add_types(idx, "First.png", 1)
         || !gfx_thumbnail_match_index_add_types(idx, "First (USA).png", 8)
         || !gfx_thumbnail_match_index_add_types(idx, "A_B.v1.png", 2))
   {
      CHECK(false, "exact query fixture");
      goto done;
   }
   gfx_thumbnail_match_index_finalize(idx);
   oom_hits = 0;
   oom_size = sizeof(struct gtm_parse);
   CHECK(gfx_thumbnail_match_find(idx, names[0], &found)
         == GFX_THUMBNAIL_MATCH_NONE && !found && oom_hits == 1,
         "one-shot clean query reserves no stem");
   oom_size += sizeof("A&B.v1");
   CHECK(gfx_thumbnail_match_find(idx, names[1], &found)
         == GFX_THUMBNAIL_MATCH_NONE && !found && oom_hits == 2,
         "one-shot scrubbed query reserves only its terminated stem");
   oom_size = 0;
   CHECK(gfx_thumbnail_match_find(idx, names[1], &found)
         == GFX_THUMBNAIL_MATCH_FOUND && !strcmp(found, "A_B.v1.png"),
         "one-shot scrubbed query succeeds after allocation failure");
   found = names[0];
   CHECK(gfx_thumbnail_match_query_find(idx, q, 4, &found)
         == GFX_THUMBNAIL_MATCH_NONE && !found
         && q->state[0] == GTM_Q_UNPARSED && q->state[1] == GTM_Q_UNPARSED,
         "missing artwork type leaves queries unparsed");
   CHECK(gfx_thumbnail_match_query_find(idx, q, 1, &found)
         == GFX_THUMBNAIL_MATCH_FOUND
         && gfx_thumbnail_match_query_is_exact(q, 0, found),
         "reuse the first parsed stem");
   CHECK(q->parses[0].parsed.query_stem == names[0], "borrow unchanged query");
   q->parses[1].stem[0] = '!';
   CHECK(gfx_thumbnail_match_query_is_exact(q, 2, "A_B.v1.png")
         && !gfx_thumbnail_match_query_is_exact(q, 1, "A")
         && !gfx_thumbnail_match_query_is_exact(q, 1, "A_")
         && !gfx_thumbnail_match_query_is_exact(q, 1, "A_B.v1.extra.png")
         && !gfx_thumbnail_match_query_is_exact(q, 3, "First.png")
         && q->state[1] == GTM_Q_UNPARSED && q->parses[1].stem[0] == '!',
         "compare a deferred duplicate without writing its stem");
   CHECK(gfx_thumbnail_match_query_find(idx, q, 2, &found)
         == GFX_THUMBNAIL_MATCH_FOUND
         && gfx_thumbnail_match_query_is_exact(q, 1, found),
         "parse the deferred stem for another artwork type");
   CHECK(q->parses[1].parsed.query_stem == q->parses[1].stem
         && !strcmp(q->parses[1].stem, "A_B.v1"), "own scrubbed query");
   {
      unsigned type;
      const char *matches[GFX_THUMBNAIL_MATCH_TYPES];
      gfx_thumbnail_match_query_find_types(idx, q, matches);
      CHECK(matches[0] && matches[1] && !matches[2] && matches[3],
            "batch includes exact, fallback, missing and tagged artwork");
      for (type = 0; type < GFX_THUMBNAIL_MATCH_TYPES; type++)
      {
         gfx_thumbnail_match_query_find(idx, q, 1u << type, &found);
         CHECK(found == matches[type], "batch agrees with independent lookup");
      }
      gfx_thumbnail_match_query_find_types(NULL, q, matches);
      CHECK(!matches[0] && !matches[1] && !matches[2] && !matches[3],
            "empty index clears previous matches");
   }
   CHECK(gfx_thumbnail_match_query_set(q, names, 1, true)
         && !gfx_thumbnail_match_query_is_exact(q, 1, "A_B.v1.png"),
         "reset discards old query slots");
done:
   gfx_thumbnail_match_index_free(idx);
   gfx_thumbnail_match_query_free(q);
}

static void lane_folder_paths(void)
{
   pl_thumb_match_t *m = (pl_thumb_match_t*)calloc(1, sizeof(*m));
   static char expected[PATH_MAX_LENGTH], long_name[PATH_MAX_LENGTH];
   const char *names[] = { "", "NES", "MAME/", long_name, "Other" };
   size_t i;
   CHECK(m != NULL, "folder path matcher allocation");
   if (!m)
      return;
   memset(long_name, 'x', sizeof(long_name) - 1);
   for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
   {
      unsigned t;
      m->dir_thumbnails = i ? "thumbs/" : "";
      for (t = 0; t < GFX_THUMBNAIL_RESULT_TYPES; t++)
      {
         fill_pathname_join_special(expected, m->dir_thumbnails, names[i],
               sizeof(expected));
         fill_pathname_join_special(expected, expected,
               gfx_thumbnail_result_type_dir(t), sizeof(expected));
         pl_thumb_match_folder_path(m, names[i], t);
         CHECK(string_is_equal(m->path, expected), "artwork folder prefix reuse");
      }
   }
   free(m);
}

/* Fill the name buffer, then the last eight bytes after the playlist
 * path. A third name must stay valid outside both buffers. */
static void lane_system_storage(void)
{
   char path[PATH_MAX_LENGTH];
   char first[NAME_MAX_LENGTH];
   playlist_lend_row_t rows[3] = {0};
   playlist_lend_t lend = {0};
   pl_thumb_match_entry_t entries[3] = {0};
   retro_task_t *task;
   pl_thumb_match_t *m;
   size_t i;
   memset(path, 'p', sizeof(path));
   path[sizeof(path) - 9] = 0;
   memset(first, 'A', sizeof(first) - 1);
   first[sizeof(first) - 1] = 0;
   task = pl_thumb_match_task_new(path, "thumbs");
   CHECK(task, "create a task with eight spare path bytes");
   if (!task)
      return;
   m = (pl_thumb_match_t*)task->state;
   playlist_config_set_path(&m->playlist_config, path);
   lend.rows = rows;
   lend.count = ARRAY_SIZE(rows);
   m->lend = &lend;
   m->entries = entries;
   rows[0].db_name = first;
   rows[1].db_name = "Console.rdb";
   rows[2].db_name = "Extra.rdb";
   for (i = 0; i < lend.count; i++)
   {
      rows[i].path = "game.zip";
      pl_thumb_match_key(m);
   }
   CHECK(m->system_count == 3 && m->inline_systems == 2
         && m->systems[0] == m->name
         && m->systems[1] == m->playlist_config.path + sizeof(path) - 8
         && !strcmp(m->systems[1], "Console")
         && !strcmp(m->systems[2], "Extra")
         && !strcmp(m->playlist_config.path, path),
         "system names preserve the playlist path at the exact fit");
   m->entries = NULL;
   m->lend = NULL;
   pl_thumb_match_deinit(m);
   free(task);
}

static void lane_history_system(void)
{
   pl_thumb_match_t *m = (pl_thumb_match_t*)calloc(1, sizeof(*m));
   pl_thumb_match_core_t cores[] = {{"named", "NES.rdb"}, {"folder", NULL}};
   playlist_lend_row_t rows[5] = {0};
   playlist_lend_t lend = {0};
   pl_thumb_match_entry_t entries[5] = {0};
   size_t i;
   CHECK(m != NULL, "history matcher allocation");
   if (!m)
      return;
   m->cores = cores;
   m->core_count = 2;
   m->entries = entries;
   m->lend = &lend;
   lend.rows = rows;
   lend.count = 5;
   for (i = 0; i < lend.count; i++)
   {
      rows[i].path = i < 2 ? "First/game.zip" :
            (i == 2 ? "bare.zip" : "Second/game.zip");
      rows[i].core_path = (i == 1 || i == 4) ? "named" : "folder";
      m->path[0] = '\0';
      pl_thumb_match_key(m);
   }
   CHECK(m->folder_core == &cores[1] && m->resolved_core == &cores[0]
         && !*m->path && m->entry_count == 4 && m->system_count == 3
         && entries[0].system == 0 && entries[1].system == 1
         && entries[2].system == 2 && entries[3].system == 1
         && string_is_equal(m->systems[0], "First")
         && string_is_equal(m->systems[1], "NES")
         && string_is_equal(m->systems[2], "Second"),
         "reuse named core system while resolving folders per row");
#ifdef HAVE_LIBRETRODB
   CHECK(!m->system_art, "no database directory needs no artwork flags");
#endif
   for (i = m->inline_systems; i < m->system_count; i++)
      free(m->systems[i]);
   free(m->systems);
#ifdef HAVE_LIBRETRODB
   free(m->system_art);
#endif
   free(m);
}

static void lane_collection_system(void)
{
   pl_thumb_match_t *m = (pl_thumb_match_t*)calloc(1, sizeof(*m));
   char repeated[] = "Third.rdb";
   playlist_lend_row_t rows[7] = {0};
   playlist_lend_t lend = {0};
   pl_thumb_match_entry_t entries[7] = {0};
   size_t i;
   CHECK(m != NULL, "collection matcher allocation");
   if (!m)
      return;
   playlist_config_set_path(&m->playlist_config, "lists/MAME 2003.lpl");
   m->flags   = PL_THUMB_MATCH_FLAG_COLLECTION;
   m->entries = entries;
   m->lend    = &lend;
   lend.rows  = rows;
   lend.count = 7;
   rows[0].db_name = "Other.rdb";
   rows[2].db_name = "Third.rdb";
   rows[3].db_name = "";
   rows[4].db_name = repeated;
   rows[5].db_name = "Third.rdb";
   rows[6].db_name = "Other.rdb";
#ifdef HAVE_LIBRETRODB
   pl_thumb_match_database_dir(m, "db");
   m->dir_thumbnails = FIX "/missing-art";
   rows[2].crc32 = "00000000|crc";
   rows[5].crc32 = "12345678|crc";
#endif
   for (i = 0; i < lend.count; i++)
   {
      rows[i].path = "game.zip";
      m->path[0] = '\0';
      pl_thumb_match_key(m);
      if (!i)
      {
         CHECK(m->systems == &m->first_system
               && m->first_system == m->name
               && string_is_equal(m->first_system, "Other"),
               "first system uses task storage");
#ifdef HAVE_LIBRETRODB
         CHECK(m->system_art == &m->first_art, "first artwork flag uses task storage");
#endif
      }
      if (i == 4)
         CHECK(!*m->path, "repeat skips system name extraction");
   }
   CHECK(m->system_count == 3 && m->entry_count == 7
         && entries[0].system == 0 && entries[1].system == 1
         && entries[2].system == 2 && entries[3].system == 1
         && entries[4].system == 2 && entries[5].system == 2 && entries[6].system == 0
         && m->systems[1] == m->name + sizeof("Other")
         && string_is_equal(m->systems[1], "MAME")
         && string_is_equal(m->collection_db, "MAME 2003.lpl"),
         "collection fallback survives explicit systems");
#ifdef HAVE_LIBRETRODB
   CHECK(m->system_art && m->system_count == 3
         && m->system_art[0] == PL_THUMB_ART_UNKNOWN
         && m->system_art[1] == PL_THUMB_ART_UNKNOWN
         && m->system_art[2] == PL_THUMB_ART_MISSING
         && !entries[5].anchor.crc && !m->want_count,
         "probe only systems with usable anchors and discard missing artwork anchors");
#endif
   for (i = m->inline_systems; i < m->system_count; i++)
      free(m->systems[i]);
   free(m->systems);
#ifdef HAVE_LIBRETRODB
   free(m->system_art);
#endif
   free(m);
}

#ifdef HAVE_LIBRETRODB
static void lane_lazy_crc_sort(void)
{
   pl_thumb_match_t m;
   pl_thumb_match_anchor_t anchors[32];
   const pl_thumb_match_anchor_t *want[64];
   unsigned i;
   memset(&m, 0, sizeof(m));
   memset(anchors, 0, sizeof(anchors));
   for (i = 0; i < 32; i++)
   {
      anchors[i].crc = i + 1;
      want[i] = &anchors[i];
   }
   oom_hits = 0;
   oom_size = 32 * sizeof(*want);
   pl_thumb_match_sort_begin(&m, want, 32, 32, sizeof(*want),
         pl_thumb_match_want_cmp, PL_THUMB_MATCH_WANT_SORT);
   pl_thumb_match_want_sort(&m);
   pl_thumb_match_want_sort(&m);
   CHECK(m.status == PL_THUMB_MATCH_RDB && !oom_hits && !m.scratch
         && !m.sort.moved, "ordered CRCs need no merge storage");
   want[30] = want[0];
   pl_thumb_match_sort_begin(&m, want, 32, 63, sizeof(*want),
         pl_thumb_match_want_cmp, PL_THUMB_MATCH_WANT_SORT);
   pl_thumb_match_want_sort(&m);
   CHECK(m.status == PL_THUMB_MATCH_WANT_SORT && !oom_hits && !m.scratch,
         "unsorted suffix yields before allocation");
   pl_thumb_match_want_sort(&m);
   CHECK(m.status == PL_THUMB_MATCH_DONE && oom_hits == 1 && !m.scratch,
         "deferred allocation failure stops resolve");
   pl_thumb_match_sort_begin(&m, want, 32, 64, sizeof(*want),
         pl_thumb_match_want_cmp, PL_THUMB_MATCH_WANT_SORT);
   pl_thumb_match_want_sort(&m);
   CHECK(m.sort.moved && !m.scratch && oom_hits == 1 && want[1] == want[0],
         "anchor sort borrows exact-fit tail");
   pl_thumb_match_want_sort(&m);
   oom_size = 0;
}

static void lane_spare_entries(void)
{
   pl_thumb_match_t m = {0};
   const pl_thumb_match_anchor_t *want[8];
   const char *title = "Title";
   size_t i, cap;
   m.lend = (playlist_lend_t*)calloc(1, sizeof(*m.lend));
   m.entries = (pl_thumb_match_entry_t*)calloc(12, sizeof(*m.entries));
   if (!m.lend || !m.entries)
   {
      CHECK(false, "allocate spare entry fixture");
      pl_thumb_match_drop_playlist(&m);
      return;
   }
   m.lend->count = 12;
   m.entry_count = 8;
   for (i = 0; i < 8; i++)
   {
      m.entries[i].anchor.crc = (uint32_t)(8 - i);
      want[i] = &m.entries[i].anchor;
   }
   pl_thumb_match_sort_begin(&m, want, 8, 8, sizeof(*want),
         pl_thumb_match_want_cmp, PL_THUMB_MATCH_WANT_SORT);
   CHECK(m.sort.dst == (char*)(m.entries + 8), "key sort uses spare entries");
   while (m.status == PL_THUMB_MATCH_WANT_SORT)
      pl_thumb_match_want_sort(&m);
   CHECK(want[0]->crc == 1 && want[7]->crc == 8, "sorted anchors remain intact");

   cap = 4 * sizeof(*m.entries) / sizeof(*m.hits);
   for (i = 0; i <= cap; i++)
      CHECK(pl_thumb_match_add_hit(&m, title, 5, &title, want[7 - i % 8]),
            "collect hits for spare entry sort");
   pl_thumb_match_sort_begin(&m, m.hits, cap + 1, cap + 1, sizeof(*m.hits),
         pl_thumb_match_hit_cmp, PL_THUMB_MATCH_HIT_SORT);
   CHECK(!m.sort.dst, "one hit too many requires separate scratch");
   pl_thumb_match_sort_begin(&m, m.hits, cap, cap, sizeof(*m.hits),
         pl_thumb_match_hit_cmp, PL_THUMB_MATCH_HIT_SORT);
   CHECK(m.sort.dst == (char*)(m.entries + 8), "hit sort reuses exact-fit entry tail");
   while (m.status == PL_THUMB_MATCH_HIT_SORT)
      pl_thumb_match_hit_sort(&m);
   CHECK(m.hits[0].anchor == want[0] && m.hits[cap - 1].anchor == want[7]
         && want[0]->crc == 1 && want[7]->crc == 8,
         "borrowed hit sort preserves anchors");
   pl_thumb_match_drop_playlist(&m);
}

static void lane_borrow_hit_anchor(void)
{
   pl_thumb_match_t m;
   pl_thumb_match_rdb_ctx_t ctx;
   uint8_t crc[] = {0, 0, 0, 1};
   uint8_t serial[] = "ABC";
   char name[] = "Title";
   memset(&m, 0, sizeof(m));
   m.entries = (pl_thumb_match_entry_t*)calloc(2, sizeof(*m.entries));
   m.want = (const pl_thumb_match_anchor_t**)malloc(2 * sizeof(*m.want));
   if (!m.entries || !m.want)
   {
      CHECK(false, "allocate serial fixture");
      pl_thumb_match_drop_playlist(&m);
      return;
   }
   m.entries[0].anchor.serial = "ABC|serial";
   m.entries[0].anchor.serial_len = 3;
   m.want[0] = &m.entries[0].anchor;
   m.entries[1].anchor.crc = 1;
   m.want[1] = &m.entries[1].anchor;
   m.want_count = 2;
   pl_thumb_match_select_rdb(&m);
   ctx.m = &m;
   ctx.oom = false;
   pl_thumb_match_database_dir(&m, "db");
   oom_hits = 0;
   oom_size = sizeof(pl_thumb_title_block_t);
   CHECK(!pl_thumb_match_rdb_record(&ctx, crc, 4, serial, 3, name, 5, 0, NULL)
         && m.hit_count == 2 && m.hits[0].name == m.hits[1].name
         && !m.titles && !oom_hits && m.title_offset == 9
         && !strcmp(m.dir_database, "db"), "share a title past the database path");
   oom_size = 0;
   m.title_offset = sizeof(m.dir_database) - 6;
   CHECK(!pl_thumb_match_rdb_record(&ctx, crc, 4, NULL, 0, name, 5, 0, NULL)
         && !m.titles && m.title_offset == sizeof(m.dir_database),
         "exact fit after database path");
   CHECK(!pl_thumb_match_rdb_record(&ctx, crc, 4, NULL, 0, name, 5, 0, NULL)
         && m.titles && m.titles->used == 6, "spill to title block");
   if (m.titles)
   {
      m.rdb_titles = m.titles;
      m.rdb_used = m.titles->used;
      m.titles->used = sizeof(m.titles->data) - 1;
      CHECK(!pl_thumb_match_rdb_record(&ctx, crc, 4, NULL, 0, name, 5, 0, NULL)
            && m.titles != m.rdb_titles, "grow title storage");
      m.hit_count = 4;
      pl_thumb_match_drop_titles(&m, m.rdb_titles, m.rdb_used);
      CHECK(m.titles == m.rdb_titles && m.titles->used == 6, "roll back titles");
   }
   m.hit_count = 2;
   pl_thumb_match_drop_titles(&m, NULL, 9);
   CHECK(!m.titles && m.title_offset == 9 && !strcmp(m.dir_database, "db"),
         "rollback across first title block preserves directory");
   serial[0] = name[0] = 'X';
   pl_thumb_match_drop_rdbs(&m);
   CHECK(m.hit_count == 2 && m.hits[1].anchor == &m.entries[0].anchor
         && !strcmp(m.hits[0].name, "Title"),
         "hit borrows playlist anchor and owns transient database title");
   pl_thumb_match_drop_playlist(&m);
}

/* Once the scan ends, two lookup pointers can hold one hit. */
static void lane_hit_workspace(void)
{
   size_t n;
   for (n = 31; n <= 33; n++)
   {
      pl_thumb_match_t m = {0};
      size_t i;
      m.lend = (playlist_lend_t*)calloc(1, sizeof(*m.lend));
      m.entries = (pl_thumb_match_entry_t*)calloc(64, sizeof(*m.entries));
      m.want = (const pl_thumb_match_anchor_t**)malloc(64 * sizeof(*m.want));
      m.hits = (pl_thumb_match_hit_t*)calloc(n, sizeof(*m.hits));
      if (!m.lend || !m.entries || !m.want || !m.hits)
      {
         CHECK(false, "allocate hit workspace fixture");
         pl_thumb_match_drop_playlist(&m);
         return;
      }
      m.lend->count = m.entry_count = m.want_count = 64;
      m.hit_cap = m.hit_count = n;
      for (i = 0; i < n; i++)
      {
         m.entries[i].anchor.crc = (uint32_t)(n - i);
         m.hits[i].anchor = &m.entries[i].anchor;
         m.hits[i].name = "hit";
      }
      pl_thumb_match_rdb(&m);
      CHECK(!m.want && (n <= 32 ? m.scratch && m.sort.dst == m.scratch
                                : !m.scratch && !m.sort.dst),
            "reuse the lookup array only when all hits fit");
      if (n == 31)
      {
         pl_thumb_match_hit_sort(&m);
         pl_thumb_match_drop_playlist(&m);
         continue;
      }
      while (m.status == PL_THUMB_MATCH_HIT_SORT)
         pl_thumb_match_hit_sort(&m);
      CHECK(m.status == PL_THUMB_MATCH_LIST && !m.scratch
            && m.hits[0].anchor->crc == 1 && m.hits[n - 1].anchor->crc == n,
            "release the workspace after sorting hits");
      pl_thumb_match_drop_playlist(&m);
   }
}

static void lane_cancel_hit_merge(void)
{
   pl_thumb_match_t m;
   /* One inversion check, a full pass and three writes back to base. */
   const size_t count = GFX_THUMBNAIL_MATCH_SORT_STEP - 4;
   size_t i;
   memset(&m, 0, sizeof(m));
   m.hit_cap = count * 2;
   m.hits = (pl_thumb_match_hit_t*)calloc(m.hit_cap, sizeof(*m.hits));
   m.entries = (pl_thumb_match_entry_t*)calloc(count, sizeof(*m.entries));
   m.want = (const pl_thumb_match_anchor_t**)malloc(sizeof(*m.want));
   if (!m.hits || !m.entries || !m.want)
   {
      CHECK(false, "allocate hits");
      pl_thumb_match_drop_playlist(&m);
      return;
   }
   for (i = 0; i < count; i++)
   {
      const char *title = NULL;
      m.entries[i].anchor.crc = (uint32_t)(count - i);
      m.want[0] = &m.entries[i].anchor;
      m.want_count = 1;
      pl_thumb_match_select_rdb(&m);
      CHECK(pl_thumb_match_add_hit(&m, "hit", 3, &title, m.want[0]), "add hit");
   }
   pl_thumb_match_rdb(&m);
   pl_thumb_match_hit_sort(&m);
   CHECK(m.titles && m.titles->prev && m.sort.src == (char*)(m.hits + count) && !m.scratch
         && m.hits[0].name == m.hits[3].name,
         "interrupt borrowed hit sort during partial write back");
   pl_thumb_match_drop_playlist(&m);
}
#endif

int main(void)
{
   shim_vfs();
#ifdef HAVE_LIBRETRODB
   lane_repeated_database();
   lane_playlist_crc();
   lane_hit_ranges();
   lane_lazy_crc_sort();
   lane_spare_entries();
   lane_borrow_hit_anchor();
   lane_hit_workspace();
   lane_cancel_hit_merge();
#endif
   lane_collection_system();
   lane_folder_paths();
   lane_exact_queries();
   lane_query_cut();
   lane_borrowed_stem();
   lane_query_slots();
   lane_lazy_index();
   lane_inline_notes();
   lane_lazy_results_sort();
   lane_indirect_results();
   lane_query_growth();
   lane_system_storage();
   lane_history_system();
   lane_cache_lend();
   lane_cache_pages();
   lane_names();
   lane_table();
   lane_table_edges();
   lane_table_steps();
   lane_table_steps_bounded();
   lane_store();
   lane_store_order();
   lane_shared_artwork();
   lane_forget();
   lane_rename();
   lane_resolve(false);
   lane_resolve(true);
   lane_changes();
   lane_deleted();
   lane_cache_prefix();
   lane_cancel_batch();
   lane_cancel_write();
   lane_forget_race();
   lane_portable();
   lane_evict_resolve();
   lane_load_first();
   lane_history();
   lane_lend();
   lane_pacing();
   lane_t1();
   lane_download_note();
   lane_note_cover();
   lane_hidden_table();
   lane_refresh();
   lane_save();
   lane_regions_store();
   lane_regions();
   lane_regions_save();
   lane_regions_stale();
   lane_regions_note();
   lane_save_stale();
   lane_save_reopen();
   lane_save_parked();
   lane_save_twice();
   lane_save_forget();
   lane_save_rename();
   lane_save_none();
   lane_save_hidden();
   lane_save_dedup();
   lane_save_own_callback();
   lane_save_deinit();
   lane_save_finished();
   lane_save_quit();
   lane_hold();
   lane_hold_menu();
   lane_hold_loop();
   lane_hold_save();
   lane_hold_deinit();
   lane_engine_oom();
   lane_add_oom();
   lane_bounded();
   fprintf(stderr, "%s (%u failures)\n", failures ? "FAILED" : "PASS",
         failures);
   return failures ? 1 : 0;
}
