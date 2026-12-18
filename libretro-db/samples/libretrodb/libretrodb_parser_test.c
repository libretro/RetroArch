/* Regression test for the libretrodb reader: malformed-input
 * handling and the sliding-window cursor stream.
 *
 * Every case here corresponds to a defect that was live at some
 * point.  A .rdb is content the frontend downloads, so the reader
 * has to survive anything in that file rather than trusting it.
 *
 *   missing metadata key    rmsgpack_dom_read_into() fed the NULL
 *                           from a failed map lookup straight into
 *                           "switch (value->type)".
 *   metadata key mistyped   the same function switched on the type
 *                           found in the *file* and consumed a
 *                           different number of va_args per case,
 *                           sliding the caller's list out of step.
 *   deep nesting            the readers recursed once per level of
 *                           container nesting with no depth limit,
 *                           so a run of 0x91 exhausted the stack.
 *   no nil sentinel         intfstream_read() reports EOF as a
 *                           short read, not -1, so the reader took
 *                           its zero-initialised type byte for a
 *                           positive fixint and returned a
 *                           fabricated record forever.
 *   truncated record        rmsgpack_dom_read_with() freed an
 *                           output value it had never initialised;
 *                           in the cursor loop that slot still held
 *                           the previous record, so the free walked
 *                           a dangling map.
 *   empty containers        a zero-length map or array is legal
 *                           MsgPack, but calloc(0) may return NULL
 *                           and that was read as failure.
 *   index headers           binsearch() read before its count == 0
 *                           test, recursed without shrinking on a
 *                           one-element range, and loaded the
 *                           record offset with an unaligned cast;
 *                           nothing cross-checked count against the
 *                           payload the header reserved.
 *   window spanning         the cursor walks through a fixed
 *                           sliding buffer; records have to survive
 *                           crossing its boundary.
 *   oversized field         a field wider than the window cannot be
 *                           served from it, and returning failure
 *                           silently dropped the record.
 *   index round trip        libretrodb_create_index() leaked every
 *                           key buffer it handed to the tree, and
 *                           bintree reported a failed grow as a
 *                           successful insert; nothing exercised
 *                           create-then-look-up at all.
 *   field scan              libretrodb_scan_begin() and _step() walk
 *                           a database once reporting a field, a companion
 *                           numeric field, and the offset of the
 *                           record carrying them, and
 *                           libretrodb_read_at() fetches a record
 *                           back from such an offset.  The two have
 *                           to agree with what a query returns,
 *                           including for keys that repeat.
 *   query slices            libretrodb_query_compile() takes a
 *                           (pointer, length) pair, but the parser
 *                           handed identifier slices to strlcpy(),
 *                           which strlen()s its source, and indexed
 *                           buff.data[buff.offset] after chomping
 *                           trailing space without checking the
 *                           offset against the length.
 *
 * Self-contained: builds each .rdb in a temp directory, exercises
 * it, and reports.  Exits non-zero if any case regresses.
 *
 * Run with: make SANITIZER=address,undefined && ./libretrodb_parser_test
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <streams/file_stream.h>
#include <vfs/vfs_implementation.h>
#include "../../libretrodb.h"
#include "../../rmsgpack_dom.h"
#include "../../query.h"

/* A record count no legitimate test file reaches; hitting it means
 * the cursor is not terminating. */
#define RUNAWAY_LIMIT 100000

static int failures = 0;
static int checks   = 0;

/* Printed before the case runs, so a crash still says which one. */
static void begin(const char *what)
{
   printf("  .... %-34s", what);
}

static void check(int ok, const char *what, const char *detail)
{
   checks++;
   printf("\r");
   if (ok)
      printf("  ok    %-34s %s\n", what, detail ? detail : "");
   else
   {
      printf("  FAIL  %-34s %s\n", what, detail ? detail : "");
      failures++;
   }
}

/* ------------------------------------------------------------------
 * Minimal MsgPack writers, so the test does not depend on the
 * library it is testing to produce its inputs.
 * ------------------------------------------------------------------ */

typedef struct
{
   uint8_t *data;
   size_t   len;
   size_t   cap;
} buf_t;

static void bput(buf_t *b, const void *p, size_t n)
{
   if (b->len + n > b->cap)
   {
      size_t want = (b->cap ? b->cap * 2 : 256);
      while (want < b->len + n)
         want *= 2;
      b->data = (uint8_t*)realloc(b->data, want);
      b->cap  = want;
   }
   memcpy(b->data + b->len, p, n);
   b->len += n;
}

static void bbyte(buf_t *b, uint8_t v)          { bput(b, &v, 1); }
static void bfixmap(buf_t *b, unsigned n)       { bbyte(b, (uint8_t)(0x80 | n)); }
static void bfixstr(buf_t *b, const char *s)
{
   size_t n = strlen(s);
   bbyte(b, (uint8_t)(0xa0 | n));
   bput(b, s, n);
}
static void bstr32(buf_t *b, const void *s, uint32_t n)
{
   uint8_t h[5];
   h[0] = 0xdb;
   h[1] = (uint8_t)(n >> 24); h[2] = (uint8_t)(n >> 16);
   h[3] = (uint8_t)(n >> 8);  h[4] = (uint8_t)n;
   bput(b, h, 5);
   bput(b, s, n);
}
static void bbin(buf_t *b, const void *s, uint8_t n)
{
   bbyte(b, 0xc4);
   bbyte(b, n);
   bput(b, s, n);
}
static void buint8(buf_t *b, uint8_t v)         { bbyte(b, 0xcc); bbyte(b, v); }
static void bnil(buf_t *b)                      { bbyte(b, 0xc0); }

/* Header is "RARCHDB\0" plus a big-endian metadata offset. */
static int write_rdb(const char *path, const buf_t *body, const buf_t *meta)
{
   FILE   *f;
   uint8_t hdr[16];
   uint64_t off = 16 + (uint64_t)body->len;
   int      i;

   memcpy(hdr, "RARCHDB", 7);
   hdr[7] = 0;
   for (i = 0; i < 8; i++)
      hdr[8 + i] = (uint8_t)(off >> (56 - 8 * i));

   if (!(f = fopen(path, "wb")))
      return 0;
   fwrite(hdr, 1, sizeof(hdr), f);
   if (body->len)
      fwrite(body->data, 1, body->len, f);
   if (meta && meta->len)
      fwrite(meta->data, 1, meta->len, f);
   fclose(f);
   return 1;
}

static void meta_count(buf_t *m, uint8_t n)
{
   bfixmap(m, 1);
   bfixstr(m, "count");
   buint8(m, n);
}

static void bfree(buf_t *b) { free(b->data); memset(b, 0, sizeof(*b)); }

/* ------------------------------------------------------------------
 * Harness
 * ------------------------------------------------------------------ */

/* Walk a database. Returns record count, -1 if it could not be
 * opened, -2 if the cursor would not open, -3 if it ran away. */
static long walk(const char *path)
{
   libretrodb_t        *db  = libretrodb_new();
   libretrodb_cursor_t *cur = libretrodb_cursor_new();
   struct rmsgpack_dom_value item;
   long n = 0;
   long rv;

   if (!db || !cur)
      return -1;

   if (libretrodb_open(path, db, false) != 0)
   {
      rv = -1;
      goto done_nocursor;
   }
   if (libretrodb_cursor_open(db, cur, NULL) != 0)
   {
      rv = -2;
      goto done_db;
   }

   while (libretrodb_cursor_read_item(cur, &item) == 0)
   {
      rmsgpack_dom_value_free(&item);
      if (++n > RUNAWAY_LIMIT)
      {
         rv = -3;
         libretrodb_cursor_close(cur);
         goto done_db;
      }
   }
   libretrodb_cursor_close(cur);
   rv = n;

done_db:
   libretrodb_close(db);
done_nocursor:
   libretrodb_free(db);
   libretrodb_cursor_free(cur);
   return rv;
}

/* Collect the "name" of every record, joined by '|', so a walk can
 * be compared byte for byte against what was written. */
static char *walk_names(const char *path)
{
   libretrodb_t        *db  = libretrodb_new();
   libretrodb_cursor_t *cur = libretrodb_cursor_new();
   struct rmsgpack_dom_value item;
   buf_t out;
   unsigned i;

   memset(&out, 0, sizeof(out));

   if (!db || !cur || libretrodb_open(path, db, false) != 0)
   {
      libretrodb_free(db);
      libretrodb_cursor_free(cur);
      return NULL;
   }
   if (libretrodb_cursor_open(db, cur, NULL) != 0)
   {
      libretrodb_close(db);
      libretrodb_free(db);
      libretrodb_cursor_free(cur);
      return NULL;
   }

   while (libretrodb_cursor_read_item(cur, &item) == 0)
   {
      if (item.type == RDT_MAP)
      {
         for (i = 0; i < item.val.map.len; i++)
         {
            struct rmsgpack_dom_value *k = &item.val.map.items[i].key;
            struct rmsgpack_dom_value *v = &item.val.map.items[i].value;
            if (   k->type == RDT_STRING && k->val.string.buff
                && !strcmp(k->val.string.buff, "name")
                && v->type == RDT_STRING && v->val.string.buff)
            {
               bput(&out, v->val.string.buff,
                     strlen(v->val.string.buff));
               bbyte(&out, '|');
            }
         }
      }
      rmsgpack_dom_value_free(&item);
   }
   bbyte(&out, 0);

   libretrodb_cursor_close(cur);
   libretrodb_close(db);
   libretrodb_free(db);
   libretrodb_cursor_free(cur);
   return (char*)out.data;
}

/* ------------------------------------------------------------------
 * Cases
 * ------------------------------------------------------------------ */

static void case_metadata(const char *dir)
{
   char  path[512];
   buf_t body, meta;

   /* metadata map keyed "kount" instead of "count" */
   memset(&body, 0, sizeof(body)); memset(&meta, 0, sizeof(meta));
   bnil(&body);
   bfixmap(&meta, 1); bfixstr(&meta, "kount"); buint8(&meta, 1);
   sprintf(path, "%s/meta_missing_key.rdb", dir);
   write_rdb(path, &body, &meta);
   begin("metadata key absent");
   check(walk(path) == -1, "metadata key absent", "rejected, no NULL deref");
   bfree(&body); bfree(&meta);

   /* "count" present but stored as a string */
   memset(&body, 0, sizeof(body)); memset(&meta, 0, sizeof(meta));
   bnil(&body);
   bfixmap(&meta, 1); bfixstr(&meta, "count"); bfixstr(&meta, "AAAAAAAA");
   sprintf(path, "%s/meta_wrong_type.rdb", dir);
   write_rdb(path, &body, &meta);
   begin("metadata key mistyped");
   check(walk(path) == -1, "metadata key mistyped", "rejected, va_list intact");
   bfree(&body); bfree(&meta);

   /* "count" as a positive fixint rather than uint8: a different but
    * legal encoding, and must still be accepted */
   memset(&body, 0, sizeof(body)); memset(&meta, 0, sizeof(meta));
   bfixmap(&body, 1); bfixstr(&body, "name"); bfixstr(&body, "One");
   bnil(&body);
   bfixmap(&meta, 1); bfixstr(&meta, "count"); bbyte(&meta, 1);
   sprintf(path, "%s/meta_fixint.rdb", dir);
   write_rdb(path, &body, &meta);
   begin("metadata count as fixint");
   check(walk(path) == 1, "metadata count as fixint", "accepted");
   bfree(&body); bfree(&meta);
}

static void case_nesting(const char *dir)
{
   char  path[512];
   buf_t body, meta;
   int   i;

   /* shallow nesting stays legal */
   memset(&body, 0, sizeof(body)); memset(&meta, 0, sizeof(meta));
   for (i = 0; i < 8; i++)
      bbyte(&body, 0x91);          /* fixarray of one */
   bbyte(&body, 0x00);
   bnil(&body);
   meta_count(&meta, 1);
   sprintf(path, "%s/nest_shallow.rdb", dir);
   write_rdb(path, &body, &meta);
   begin("nesting within the limit");
   check(walk(path) == 1, "nesting within the limit", "accepted");
   bfree(&body); bfree(&meta);

   /* a long run of container headers must be refused rather than
    * recursed into until the stack runs out */
   memset(&body, 0, sizeof(body)); memset(&meta, 0, sizeof(meta));
   for (i = 0; i < 100000; i++)
      bbyte(&body, 0x91);
   bbyte(&body, 0x00);
   bnil(&body);
   meta_count(&meta, 1);
   sprintf(path, "%s/nest_deep.rdb", dir);
   write_rdb(path, &body, &meta);
   begin("nesting past the limit");
   check(walk(path) == 0, "nesting past the limit", "refused, stack intact");
   bfree(&body); bfree(&meta);
}

static void case_truncation(const char *dir)
{
   char  path[512];
   buf_t body, meta;

   /* no trailing nil: the walk has to end at EOF, not spin */
   memset(&body, 0, sizeof(body)); memset(&meta, 0, sizeof(meta));
   bfixmap(&body, 1); bfixstr(&body, "name"); bfixstr(&body, "One");
   meta_count(&meta, 1);
   sprintf(path, "%s/no_sentinel.rdb", dir);
   write_rdb(path, &body, &meta);
   begin("sentinel missing");
   check(walk(path) >= 0, "sentinel missing", "terminates at EOF");
   bfree(&body); bfree(&meta);

   /* a complete record followed by a bare map header: the second
    * read fails, and the value it fails on is the one the previous
    * iteration left behind */
   memset(&body, 0, sizeof(body)); memset(&meta, 0, sizeof(meta));
   bfixmap(&body, 1); bfixstr(&body, "name"); bfixstr(&body, "AAAAAAAAAAAAAAAA");
   bbyte(&body, 0x81);
   meta_count(&meta, 2);
   sprintf(path, "%s/trunc_after_record.rdb", dir);
   write_rdb(path, &body, &meta);
   begin("record truncated mid-map");
   check(walk(path) >= 0, "record truncated mid-map", "no use-after-free");
   bfree(&body); bfree(&meta);
}

static void case_empty_containers(const char *dir)
{
   char  path[512];
   buf_t body, meta;

   memset(&body, 0, sizeof(body)); memset(&meta, 0, sizeof(meta));
   bbyte(&body, 0x80);                              /* empty map      */
   bfixmap(&body, 1); bfixstr(&body, "tags");
   bbyte(&body, 0x90);                              /* empty array    */
   bfixmap(&body, 1); bfixstr(&body, "name"); bfixstr(&body, "Real");
   bnil(&body);
   meta_count(&meta, 3);
   sprintf(path, "%s/empty_containers.rdb", dir);
   write_rdb(path, &body, &meta);
   begin("empty map and array records");
   check(walk(path) == 3, "empty map and array records", "all three read");
   bfree(&body); bfree(&meta);
}

/* The cursor reads through a fixed sliding buffer.  Build a database
 * comfortably larger than it, and one carrying a field wider than
 * it, and require both to read back exactly. */
static void case_window(const char *dir)
{
   char   path[512];
   buf_t  body, meta, expect;
   char  *got;
   char   name[64];
   int    i;
   const int records = 4000;

   memset(&body, 0, sizeof(body));
   memset(&meta, 0, sizeof(meta));
   memset(&expect, 0, sizeof(expect));

   for (i = 0; i < records; i++)
   {
      sprintf(name, "Record %06d With Padding To Widen The Entry", i);
      bfixmap(&body, 2);
      bfixstr(&body, "name");
      bstr32(&body, name, (uint32_t)strlen(name));
      bfixstr(&body, "crc");
      bbin(&body, "\xde\xad\xbe\xef", 4);
      bput(&expect, name, strlen(name));
      bbyte(&expect, '|');
   }
   bnil(&body);
   bbyte(&expect, 0);
   meta_count(&meta, 1);

   sprintf(path, "%s/window_span.rdb", dir);
   write_rdb(path, &body, &meta);

   begin("database spanning many windows");
   check(walk(path) == records, "database spanning many windows",
         "record count matches");
   begin("records across window edges");
   got = walk_names(path);
   check(got && !strcmp(got, (char*)expect.data),
         "records across window edges", "names byte-identical");
   free(got);
   bfree(&body); bfree(&meta); bfree(&expect);

   /* One field larger than any plausible window.  Reading it needs a
    * single call wider than the buffer; failing that call drops the
    * record without any error reaching the caller. */
   {
      char *big = (char*)malloc(200000);
      memset(big, 'A', 200000);
      memset(&body, 0, sizeof(body));
      memset(&meta, 0, sizeof(meta));
      bfixmap(&body, 2);
      bfixstr(&body, "crc");
      bbin(&body, "\xde\xad\xbe\xef", 4);
      bfixstr(&body, "name");
      bstr32(&body, big, 200000);
      bnil(&body);
      meta_count(&meta, 1);
      sprintf(path, "%s/window_bigfield.rdb", dir);
      write_rdb(path, &body, &meta);
      begin("field wider than the window");
      check(walk(path) == 1, "field wider than the window",
            "record still read");
      free(big);
      bfree(&body); bfree(&meta);
   }
}

/* Index headers are three independent file-supplied numbers with no
 * relationship enforced between them. */
static void case_index(const char *dir)
{
   char  path[512];
   buf_t body, meta, tail;
   struct { const char *name; uint8_t key_size; uint8_t next;
            uint8_t count; int payload; int expect_found;
            const char *what; } cases[] = {
      { "crc", 4, 12, 1,   12, 1, "index well formed"          },
      { "crc", 4, 24, 1,   12, 0, "truncated index extent"     },
      { "crc", 4, 12, 200, 12, 0, "index count exceeds payload" },
      { "crc", 4,  0, 50,   0, 0, "index payload empty"         },
      { "crc", 0, 64,  8,  64, 0, "index key_size zero"         },
      { "zzz", 4,  0,  1,   0, 0, "index chain does not advance" }
   };
   unsigned c;

   for (c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
   {
      libretrodb_t *db;
      struct rmsgpack_dom_value out;
      unsigned char key[4];
      int found;

      key[0] = 0xde; key[1] = 0xad; key[2] = 0xbe; key[3] = 0xef;

      memset(&body, 0, sizeof(body));
      memset(&meta, 0, sizeof(meta));
      memset(&tail, 0, sizeof(tail));

      bfixmap(&body, 2);
      bfixstr(&body, "name"); bfixstr(&body, "Rec");
      bfixstr(&body, "crc");  bbin(&body, "\xde\xad\xbe\xef", 4);
      bnil(&body);
      meta_count(&meta, 1);

      /* index header, then its payload */
      bfixmap(&tail, 4);
      bfixstr(&tail, "name");     bfixstr(&tail, cases[c].name);
      bfixstr(&tail, "key_size"); buint8(&tail, cases[c].key_size);
      bfixstr(&tail, "next");     buint8(&tail, cases[c].next);
      bfixstr(&tail, "count");    buint8(&tail, cases[c].count);
      if (cases[c].payload)
      {
         int j;
         bput(&tail, "\xde\xad\xbe\xef", 4);
         for (j = 0; j < 8; j++)
            bbyte(&tail, j == 0 ? 16 : 0);
         for (j = 12; j < cases[c].payload; j++)
            bbyte(&tail, 0);
      }
      /* metadata and the index chain both live past the records */
      bput(&meta, tail.data, tail.len);

      sprintf(path, "%s/index_%u.rdb", dir, c);
      write_rdb(path, &body, &meta);

      begin(cases[c].what);
      db    = libretrodb_new();
      found = 0;
      if (db && libretrodb_open(path, db, false) == 0)
      {
         if (libretrodb_find_entry(db, "crc", key, &out) == 0)
         {
            found = 1;
            rmsgpack_dom_value_free(&out);
         }
         libretrodb_close(db);
      }
      libretrodb_free(db);

      check(found == cases[c].expect_found, cases[c].what,
            cases[c].expect_found ? "entry located" : "rejected cleanly");

      bfree(&body); bfree(&meta); bfree(&tail);
   }
}

/* min() and max() used zero as their "nothing accumulated yet" marker,
 * so a record whose value really is zero was indistinguishable from an
 * unstarted walk: it overwrote the running extreme and accumulation
 * began again from the next record. What came back was the extreme
 * over the tail of the database rather than over all of it.
 *
 * Reached from the databases shipped today, not only from crafted
 * input. Mobile - J2ME carries one zero-size record 133800 records in,
 * and max(size) returned 25639896 against a true 27853509 - so the
 * scanner, which takes that as the largest thing the database can
 * hold, could not match the two largest entries in it at all.
 *
 * The fixture puts the zero in the middle, with the true extremes on
 * either side of it, so a reset shows up in both directions. */
static void case_minmax_zero(const char *dir)
{
   /* sizes in record order; 0 sits between the true min and max */
   static const uint8_t sizes[] = { 40, 90, 0, 10, 70 };
   char          path[512];
   buf_t         body, meta;
   libretrodb_t *db = libretrodb_new();
   unsigned      i;

   memset(&body, 0, sizeof(body));
   memset(&meta, 0, sizeof(meta));

   for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
   {
      char name[32];
      sprintf(name, "rec%u", i);
      bfixmap(&body, 2);
      bfixstr(&body, "name"); bfixstr(&body, name);
      bfixstr(&body, "size"); buint8(&body, sizes[i]);
   }
   bnil(&body);
   meta_count(&meta, (uint8_t)(sizeof(sizes) / sizeof(sizes[0])));

   sprintf(path, "%s/minmax_zero.rdb", dir);
   if (!write_rdb(path, &body, &meta))
   {
      check(0, "min/max fixture written", "write failed");
      bfree(&body); bfree(&meta);
      libretrodb_free(db);
      return;
   }
   bfree(&body); bfree(&meta);

   if (!db || libretrodb_open(path, db, false) != 0)
   {
      check(0, "min/max host database", "could not be opened");
      libretrodb_free(db);
      return;
   }

   for (i = 0; i < 2; i++)
   {
      const char *text  = i ? "{'size': max(0)}" : "{'size': min(0)}";
      const char *what  = i ? "max() survives a zero value"
                            : "min() survives a zero value";
      unsigned    want  = i ? 90u : 0u;
      const char *err   = NULL;
      void       *q;

      begin(what);
      q = libretrodb_query_compile(db, text, strlen(text), &err);
      if (!q || err)
      {
         check(0, what, err ? err : "did not compile");
         continue;
      }

      {
         libretrodb_cursor_t      *cur = libretrodb_cursor_new();
         struct rmsgpack_dom_value it;
         unsigned                  last = 0;
         int                       any  = 0;
         char                      detail[64];

         if (cur && libretrodb_cursor_open(db, cur,
                  (libretrodb_query_t*)q) == 0)
         {
            /* The extreme is carried by the final row the walk
             * yields, which is how database_info.c reads it. */
            while (libretrodb_cursor_read_item(cur, &it) == 0)
            {
               unsigned k;
               if (it.type == RDT_MAP)
                  for (k = 0; k < it.val.map.len; k++)
                  {
                     struct rmsgpack_dom_value *key =
                        &it.val.map.items[k].key;
                     struct rmsgpack_dom_value *val =
                        &it.val.map.items[k].value;
                     if (   key->type == RDT_STRING
                         && key->val.string.buff
                         && !strcmp(key->val.string.buff, "size")
                         && val->type == RDT_UINT)
                     {
                        last = (unsigned)val->val.uint_;
                        any  = 1;
                     }
                  }
               rmsgpack_dom_value_free(&it);
            }
            libretrodb_cursor_close(cur);
         }
         sprintf(detail, "got %u, want %u", last, want);
         check(any && last == want, what, detail);
         libretrodb_cursor_free(cur);
      }
      libretrodb_query_free((libretrodb_query_t*)q);
   }

   libretrodb_close(db);
   libretrodb_free(db);
}

/* libretrodb_query_compile() is documented by its signature to take
 * a pointer and a length.  Feed it exactly-sized heap buffers with no
 * terminator so that any read past the length is a heap overflow the
 * sanitizer can see, rather than landing on a NUL that happens to be
 * there. */
static void case_query_slices(const char *dir)
{
   static const struct
   {
      const char *text;
      const char *what;
   } queries[] = {
      { "{crc:or(b\"DEADBEEF\",b\"00000000\")}", "query with identifiers"   },
      { "{'serial': b'414243'}",                "query with binary string" },
      { "{'a':",                                "query ending at a value"  },
      { "{'a': ",                               "query ending after space" },
      { "   ",                                  "query that is all space"  },
      { "{crc:99999999999999999999999}",        "query with huge integer"  },
      { "{'a': b\"\"}",                           "query with empty binary"  },
      { "{nosuchfunction(1)}",                  "query naming unknown func" }
   };
   char   path[512];
   buf_t  body, meta;
   unsigned i;
   libretrodb_t *db = libretrodb_new();

   memset(&body, 0, sizeof(body));
   memset(&meta, 0, sizeof(meta));
   bfixmap(&body, 1); bfixstr(&body, "name"); bfixstr(&body, "One");
   bnil(&body);
   meta_count(&meta, 1);
   sprintf(path, "%s/query_host.rdb", dir);
   write_rdb(path, &body, &meta);
   bfree(&body); bfree(&meta);

   if (!db || libretrodb_open(path, db, false) != 0)
   {
      check(0, "query host database", "could not be opened");
      libretrodb_free(db);
      return;
   }

   for (i = 0; i < sizeof(queries) / sizeof(queries[0]); i++)
   {
      size_t      n     = strlen(queries[i].text);
      char       *exact = (char*)malloc(n ? n : 1);
      const char *err   = NULL;
      void       *q;

      memcpy(exact, queries[i].text, n);
      begin(queries[i].what);
      q = libretrodb_query_compile(db, exact, n, &err);
      /* Compiling or rejecting are both fine; reading out of bounds
       * while deciding is not, and that is what the sanitizer sees. */
      check(1, queries[i].what, (q && !err) ? "compiled" : "rejected");
      if (q && !err)
         libretrodb_query_free((libretrodb_query_t*)q);
      free(exact);
   }

   {
      const char *err = NULL;
      void *q = libretrodb_query_compile(db, "{'a':}", 6, &err);
      check(!q && err, "missing query value", "closing brace after colon");
      if (q)
         libretrodb_query_free((libretrodb_query_t*)q);
   }
   libretrodb_close(db);
   libretrodb_free(db);
}

static unsigned index_writes;
static int64_t RETRO_CALLCONV index_piece(struct retro_vfs_file_handle *f,
      const void *data, uint64_t len)
{
   if (++index_writes == 11)
      return 0;
   return retro_vfs_file_write_impl((libretro_vfs_implementation_file*)f,
         data, len > 31 ? 31 : len);
}

static uint8_t index_loan[72000];
static unsigned loan_limit, index_bytes, index_loans;
static bool stall_index;

static int64_t RETRO_CALLCONV lend_index(struct retro_vfs_file_handle *f,
      uint64_t len, const uint8_t **ptr)
{
   if (len != sizeof(index_loan) || !loan_limit)
      return -1;
   index_loans++;
   *ptr = index_loan;
   return retro_vfs_file_read_impl((libretro_vfs_implementation_file*)f,
         index_loan, loan_limit);
}

static int64_t RETRO_CALLCONV read_index_piece(struct retro_vfs_file_handle *f,
      void *dst, uint64_t len)
{
   if (index_loans && len > 256)
   {
      memset(index_loan, 0xff, sizeof(index_loan));
      if (stall_index)
         return 0;
      len = 257;
   }
   index_bytes += (unsigned)len;
   return retro_vfs_file_read_impl((libretro_vfs_implementation_file*)f, dst, len);
}

static void check_index_loans(libretrodb_t *db)
{
   struct retro_vfs_interface v = {0};
   struct retro_vfs_interface_info info = {7, &v};
   struct rmsgpack_dom_value out;
   unsigned char key[4] = {0, 0, 3, 232}; /* entry 1000 */
   struct rmsgpack_dom_value field;
   struct rmsgpack_dom_value *crc;
   unsigned i;
   field.type = RDT_STRING;
   field.val.string.buff = (char*)"crc";
   field.val.string.len = 3;
   v.view = lend_index;
   v.read = read_index_piece;
   filestream_vfs_init(&info);
   for (i = 0; i < 4; i++)
   {
      int rv;
      index_bytes = index_loans = 0;
      loan_limit = i == 0 ? sizeof(index_loan) : i == 1 ? 12012 : 12005;
      stall_index = i == 3;
      rv = libretrodb_find_entry(db, "crc", key, &out);
      crc = rv == 0 ? rmsgpack_dom_value_map_value(&out, &field) : NULL;
      check(index_loans == 1 && (stall_index ? rv < 0 :
               crc && crc->type == RDT_BINARY && crc->val.binary.len == 4 &&
               !memcmp(crc->val.binary.buff, key, 4) &&
               index_bytes < (i < 2 ? 256u : 60200u)),
            "index loan", i == 0 ? "full" : i == 1 ? "resident prefix" :
            stall_index ? "stalled suffix" : "split offset and short reads");
      if (rv == 0)
         rmsgpack_dom_value_free(&out);
   }
   info.iface = NULL;
   filestream_vfs_init(&info);
}

/* Build from descending keys. Fail after a partial payload, retry
 * with short writes and verify both a middle and the first record. */
static void case_index_round_trip(const char *dir)
{
   char   path[512];
   buf_t  body, meta;
   int    i;
   const int records = 6000;
   struct retro_vfs_interface v = {0};
   struct retro_vfs_interface_info info = {FILESTREAM_REQUIRED_VFS_VERSION, &v};
   libretrodb_t *db;

   memset(&body, 0, sizeof(body));
   memset(&meta, 0, sizeof(meta));

   for (i = records - 1; i >= 0; i--)
   {
      char name[32];
      uint8_t crc[4];
      sprintf(name, "G%05d", i);
      crc[0] = (uint8_t)(i >> 24); crc[1] = (uint8_t)(i >> 16);
      crc[2] = (uint8_t)(i >> 8);  crc[3] = (uint8_t)i;
      bfixmap(&body, 3);
      bfixstr(&body, "name"); bfixstr(&body, name);
      bfixstr(&body, "crc");  bbin(&body, crc, 4);
      bfixstr(&body, "dup");  bbin(&body, crc, 1);
   }
   bnil(&body);
   meta_count(&meta, 1);

   sprintf(path, "%s/index_round_trip.rdb", dir);
   write_rdb(path, &body, &meta);
   bfree(&body); bfree(&meta);

   begin("index creation");
   db = libretrodb_new();
   if (!db || libretrodb_open(path, db, true) != 0)
   {
      check(0, "index creation", "database would not open for write");
      libretrodb_free(db);
      return;
    }
   v.write = index_piece;
   filestream_vfs_init(&info);
   check(libretrodb_create_index(db, "dup", "dup") < 0 && !index_writes,
         "duplicate keys", "rejected before appending");
   check(libretrodb_create_index(db, "crc", "crc") < 0 && index_writes == 11,
         "index write failure", "stalled after partial payload");
   check(libretrodb_create_index(db, "crc", "crc") == 0,
         "index creation", "built over unique keys");
   info.iface = NULL;
   filestream_vfs_init(&info);
   libretrodb_close(db);
   libretrodb_free(db);

   /* Look up a key that is neither first nor last, so the search has
    * to actually descend. */
   begin("index lookup");
   db = libretrodb_new();
   if (db && libretrodb_open(path, db, false) == 0)
   {
      struct rmsgpack_dom_value out;
      unsigned char key[4];
      unsigned v = 337;
      char found[64];
      int ok = 0;
      key[0] = (unsigned char)(v >> 24); key[1] = (unsigned char)(v >> 16);
      key[2] = (unsigned char)(v >> 8);  key[3] = (unsigned char)v;
      found[0] = '\0';
      if (libretrodb_find_entry(db, "crc", key, &out) == 0)
      {
         if (out.type == RDT_MAP)
         {
            unsigned j;
            for (j = 0; j < out.val.map.len; j++)
            {
               struct rmsgpack_dom_value *k = &out.val.map.items[j].key;
               struct rmsgpack_dom_value *w = &out.val.map.items[j].value;
               if (   k->type == RDT_STRING && k->val.string.buff
                   && !strcmp(k->val.string.buff, "name")
                   && w->type == RDT_STRING && w->val.string.buff)
                  strncpy(found, w->val.string.buff, sizeof(found) - 1);
            }
         }
         ok = !strcmp(found, "G00337");
         rmsgpack_dom_value_free(&out);
      }
      check(ok, "index lookup", ok ? "resolved to the right record"
                                   : "wrong or missing record");
      key[2] = (uint8_t)((records - 1) >> 8);
      key[3] = (uint8_t)(records - 1);
      ok = libretrodb_find_entry(db, "crc", key, &out) == 0;
      check(ok && out.type == RDT_MAP && out.val.map.len == 3,
            "first indexed record", "cursor starts after database header");
      if (ok)
         rmsgpack_dom_value_free(&out);
      memset(key, 0xff, sizeof(key));
      check(libretrodb_find_entry(db, "crc", key, &out) < 0,
            "missing index key", "above the last entry");
      check_index_loans(db);
      libretrodb_close(db);
   }
   else
      check(0, "index lookup", "database would not reopen");
   libretrodb_free(db);
}

/* Collector for the scan test below. */
typedef struct
{
   uint32_t key;
   uint64_t off;
   uint64_t aux;
   int      have_aux;
} scan_ent_t;
static scan_ent_t scan_ents[64];
static size_t     scan_n;

static int scan_collect(void *ctx, const uint8_t *key, size_t key_len,
      const uint8_t *key2, size_t key2_len, const char *name,
      size_t name_len, uint64_t offset, const uint64_t *aux)
{
   (void)ctx;
   (void)key2;
   (void)key2_len;
   (void)name;
   (void)name_len;
   if (key_len != 4 || scan_n >= sizeof(scan_ents) / sizeof(scan_ents[0]))
      return 0;
   scan_ents[scan_n].have_aux = (aux != NULL);
   scan_ents[scan_n].aux      = aux ? *aux : 0;
   scan_ents[scan_n].key = ((uint32_t)key[0] << 24) | ((uint32_t)key[1] << 16)
                         | ((uint32_t)key[2] << 8)  |  (uint32_t)key[3];
   scan_ents[scan_n].off = offset;
   scan_n++;
   return 0;
}

/* One scan of the whole database, crc keyed with size beside it. */
static int scan_all(libretrodb_t *db)
{
   int                rv   = -1;
   libretrodb_scan_t *scan = libretrodb_scan_begin(db, "crc", NULL, "size", NULL);

   if (scan)
      do
         rv = libretrodb_scan_step(scan, 4096, scan_collect, NULL);
      while (rv == 1);
   libretrodb_scan_end(scan);
   return rv;
}

/* Walk a database with scan_all(), then read each record
 * back by offset.  Includes a repeated key, because the scanner
 * iterates every record sharing a crc and the offsets have to
 * distinguish them. */
static void case_field_scan(const char *dir)
{
   char   path[512];
   buf_t  body, meta;
   size_t i;
   int    ok;
   libretrodb_t *db;
   /* Third and fourth records deliberately share a key. */
   static const uint32_t keys[] = { 0x11111111u, 0x22222222u,
                                    0x33333333u, 0x33333333u,
                                    0x44444444u };
   const size_t nkeys = sizeof(keys) / sizeof(keys[0]);

   memset(&body, 0, sizeof(body));
   memset(&meta, 0, sizeof(meta));

   for (i = 0; i < nkeys; i++)
   {
      char    name[32];
      uint8_t crc[4];
      sprintf(name, "Rec%02u", (unsigned)i);
      crc[0] = (uint8_t)(keys[i] >> 24); crc[1] = (uint8_t)(keys[i] >> 16);
      crc[2] = (uint8_t)(keys[i] >> 8);  crc[3] = (uint8_t)keys[i];
      /* The last record deliberately carries no size, so the
       * companion field has to be reported as absent rather than
       * carrying the previous record's value. */
      if (i + 1 < nkeys)
      {
         bfixmap(&body, 3);
         bfixstr(&body, "name"); bfixstr(&body, name);
         bfixstr(&body, "crc");  bbin(&body, crc, 4);
         bfixstr(&body, "size"); buint8(&body, (uint8_t)(10 * (i + 1)));
      }
      else
      {
         bfixmap(&body, 2);
         bfixstr(&body, "name"); bfixstr(&body, name);
         bfixstr(&body, "crc");  bbin(&body, crc, 4);
      }
   }
   bnil(&body);
   meta_count(&meta, 1);
   sprintf(path, "%s/field_scan.rdb", dir);
   write_rdb(path, &body, &meta);
   bfree(&body); bfree(&meta);

   scan_n = 0;
   db     = libretrodb_new();

   begin("field scan reports every record");
   if (!db || libretrodb_open(path, db, false) != 0)
   {
      check(0, "field scan reports every record", "open failed");
      libretrodb_free(db);
      return;
   }
   ok = (scan_all(db) == 0)
      && (scan_n == nkeys);
   check(ok, "field scan reports every record",
         ok ? "all keys seen, repeats included" : "wrong count");

   begin("scanned keys are in file order");
   ok = 1;
   for (i = 0; i < scan_n && i < nkeys; i++)
      if (scan_ents[i].key != keys[i])
         ok = 0;
   check(ok, "scanned keys are in file order", ok ? "match" : "reordered");

   begin("companion field follows the key");
   ok = 1;
   for (i = 0; i < scan_n && i < nkeys; i++)
   {
      if (i + 1 < nkeys)
      {
         if (!scan_ents[i].have_aux || scan_ents[i].aux != 10 * (i + 1))
            ok = 0;
      }
      else if (scan_ents[i].have_aux)
         ok = 0;                    /* no size on the last record */
   }
   check(ok, "companion field follows the key",
         ok ? "values match, absence reported" : "wrong or leaked value");

   begin("offsets resolve to their own record");
   ok = 1;
   for (i = 0; i < scan_n; i++)
   {
      struct rmsgpack_dom_value v;
      char want[32], got[64];
      unsigned j;
      sprintf(want, "Rec%02u", (unsigned)i);
      got[0] = '\0';
      if (libretrodb_read_at(db, scan_ents[i].off, &v) != 0)
      {
         ok = 0;
         break;
      }
      if (v.type == RDT_MAP)
         for (j = 0; j < v.val.map.len; j++)
         {
            struct rmsgpack_dom_value *k = &v.val.map.items[j].key;
            struct rmsgpack_dom_value *w = &v.val.map.items[j].value;
            if (   k->type == RDT_STRING && k->val.string.buff
                && !strcmp(k->val.string.buff, "name")
                && w->type == RDT_STRING && w->val.string.buff)
               strncpy(got, w->val.string.buff, sizeof(got) - 1);
         }
      rmsgpack_dom_value_free(&v);
      if (strcmp(want, got))
      {
         ok = 0;
         break;
      }
   }
   check(ok, "offsets resolve to their own record",
         ok ? "including the repeated key" : "wrong record");

   libretrodb_close(db);
   libretrodb_free(db);
}

/* A scan begun, stepped two records at a time and ended reports what
 * scan_all() reports, each call carrying on where the
 * last one stopped.  The database is closed once the scan has begun,
 * since the scan reads through a stream of its own.  Reads the
 * database case_field_scan() writes. */
static void case_scan_steps(const char *dir)
{
   char               path[512], detail[64];
   scan_ent_t         whole[8];
   size_t             n_whole = 0, i;
   unsigned           calls   = 0;
   int                rv      = 1, begun, ok;
   libretrodb_t      *db      = libretrodb_new();
   libretrodb_scan_t *scan    = NULL;

   sprintf(path, "%s/field_scan.rdb", dir);
   begin("stepped scan reports every record");
   if (db && libretrodb_open(path, db, false) == 0)
   {
      scan_n = 0;
      if (scan_all(db) == 0)
         n_whole = scan_n;
      memcpy(whole, scan_ents, n_whole * sizeof(*whole));
      scan = libretrodb_scan_begin(db, "crc", NULL, "size", NULL);
      libretrodb_close(db);
   }
   libretrodb_free(db);

   begun  = (scan != NULL);
   scan_n = 0;
   while (scan && rv == 1)
   {
      rv = libretrodb_scan_step(scan, 2, scan_collect, NULL);
      calls++;
   }
   libretrodb_scan_end(scan);

   ok = begun && rv == 0 && calls == 3 && n_whole == 5 && scan_n == n_whole;
   for (i = 0; ok && i < scan_n; i++)
      if (   scan_ents[i].key      != whole[i].key
          || scan_ents[i].off      != whole[i].off
          || scan_ents[i].have_aux != whole[i].have_aux
          || scan_ents[i].aux      != whole[i].aux)
         ok = 0;
   sprintf(detail, "%u calls of up to 2 records", calls);
   check(ok, "stepped scan reports every record", detail);

   /* Ended part way, the scan still releases its stream; the
    * sanitizers see it if not. */
   begin("stepped scan ended part way");
   rv   = -1;
   scan = NULL;
   if ((db = libretrodb_new()) && libretrodb_open(path, db, false) == 0)
   {
      scan = libretrodb_scan_begin(db, "crc", NULL, "size", NULL);
      libretrodb_close(db);
   }
   libretrodb_free(db);
   if (scan)
      rv = libretrodb_scan_step(scan, 1, scan_collect, NULL);
   libretrodb_scan_end(scan);
   check(rv == 1, "stepped scan ended part way", "one record of five");
}

static char   name_got[8][16];
static int    name_have[8];
static size_t name_n;

static int name_collect(void *ctx, const uint8_t *key, size_t key_len,
      const uint8_t *key2, size_t key2_len, const char *name,
      size_t name_len, uint64_t offset, const uint64_t *aux)
{
   (void)ctx;
   (void)key;
   (void)key2;
   (void)key2_len;
   (void)offset;
   (void)aux;
   if (key_len != 4 || name_n >= 8)
      return 0;
   name_have[name_n] = (name != NULL);
   name_got[name_n][0] = '\0';
   if (name && name_len < sizeof(name_got[0]))
      strcpy(name_got[name_n], name);
   name_n++;
   return 0;
}

/* A name field that is no string, or too long for a key, is absent,
 * and the scan carries on to the key after it. */
static void case_name_field(const char *dir)
{
   char               path[512];
   static char        longstr[300];
   buf_t              body, meta;
   uint8_t            crc[4] = { 1, 2, 3, 4 };
   unsigned           i;
   int                rv = -1, ok;
   libretrodb_t      *db = libretrodb_new();
   libretrodb_scan_t *scan = NULL;

   memset(&body, 0, sizeof(body));
   memset(&meta, 0, sizeof(meta));
   memset(longstr, 'x', sizeof(longstr));
   for (i = 0; i < 4; i++)
   {
      bfixmap(&body, 2);
      bfixstr(&body, "rom_name");
      if (i == 0)
         bfixstr(&body, "set.zip");
      else if (i == 1)
         buint8(&body, 7);
      else if (i == 2)
         bstr32(&body, longstr, sizeof(longstr));
      else
         bfixstr(&body, "x");
      bfixstr(&body, "crc");
      bbin(&body, crc, 4);
   }
   bnil(&body);
   meta_count(&meta, 1);
   sprintf(path, "%s/name_field.rdb", dir);
   write_rdb(path, &body, &meta);
   bfree(&body);
   bfree(&meta);

   begin("name field: string, else absent");
   name_n = 0;
   if (db && libretrodb_open(path, db, false) == 0)
   {
      scan = libretrodb_scan_begin(db, "crc", NULL, NULL, "rom_name");
      libretrodb_close(db);
   }
   libretrodb_free(db);
   while (scan && (rv = libretrodb_scan_step(scan, 4, name_collect,
               NULL)) == 1)
      ;
   libretrodb_scan_end(scan);
   ok =    rv == 0 && name_n == 4
        && name_have[0] && !strcmp(name_got[0], "set.zip")
        && !name_have[1] && !name_have[2]
        && name_have[3] && !strcmp(name_got[3], "x");
   check(ok, "name field: string, else absent",
         ok ? "non-string and too long: absent, key kept" : "wrong");
}

/* A seekable output with two-byte writes. Fail each operation that
 * can leave metadata or a header incomplete. */
static uint8_t output[32];
static unsigned pos, fault;
static int empty_db(void *ctx, struct rmsgpack_dom_value *item)
{
   return 1;
}

static int64_t RETRO_CALLCONV output_tell(struct retro_vfs_file_handle *f)
{
   if ((fault == 1 && !pos) || (fault == 3 && pos))
      return -1;
   return pos;
}

static int64_t RETRO_CALLCONV output_seek(struct retro_vfs_file_handle *f,
      int64_t offset, int origin)
{
   if (origin == RETRO_VFS_SEEK_POSITION_CURRENT)
      return fault == 2 ? -1 : (int64_t)(pos += (unsigned)offset);
   return fault == 6 ? -1 : (int64_t)(pos = (unsigned)offset);
}

static int64_t RETRO_CALLCONV output_write(struct retro_vfs_file_handle *f,
      const void *data, uint64_t len)
{
   if ((fault == 4 && pos == 20) || (fault == 5 && pos == 24)
         || (fault == 7 && pos == 8))
      return 0;
   if (len > 2)
      len = 2;
   if (pos + len > sizeof(output))
      return -1;
   memcpy(output + pos, data, (size_t)len);
   pos += (unsigned)len;
   return (int64_t)len;
}

static void case_create(const char *dir)
{
   static const uint8_t expected[] = {
      'R','A','R','C','H','D','B',0, 0,0,0,0,0,0,0,17,
      0xc0,0x81,0xa5,'c','o','u','n','t',0xcc,0
   };
   struct retro_vfs_interface v = {0};
   struct retro_vfs_interface_info info = {FILESTREAM_REQUIRED_VFS_VERSION, &v};
   char path[512];
   int ok = 1;
   sprintf(path, "%s/create_test.rdb", dir);
   v.write = output_write;
   v.tell = output_tell;
   v.seek = output_seek;
   filestream_vfs_init(&info);
   for (fault = 0; fault <= 7; fault++)
   {
      intfstream_t *fd = intfstream_open_file(path, RETRO_VFS_FILE_ACCESS_WRITE, 0);
      int rv;
      if (!fd)
      {
         ok = 0;
         break;
      }
      pos = 0;
      memset(output, 0xff, sizeof(output));
      rv = libretrodb_create(fd, empty_db, NULL);
      if (fault ? rv >= 0 : (rv < 0 || memcmp(output, expected, sizeof(expected))))
         ok = 0;
      intfstream_close(fd);
      free(fd);
   }
   info.iface = NULL;
   filestream_vfs_init(&info);
   remove(path);
   check(ok, "database creation", "short writes and failed tell, seek, write");
}

int main(int argc, char **argv)
{
   const char *dir = (argc > 1) ? argv[1] : "/tmp";

   /* Unbuffered: several of these cases crash outright when the
    * defect they cover is present, and the line already printed is
    * what identifies which one. */
   setvbuf(stdout, NULL, _IONBF, 0);

   printf("libretrodb parser regression test (dir: %s)\n\n", dir);

   case_create(dir);
   case_metadata(dir);
   case_nesting(dir);
   case_truncation(dir);
   case_empty_containers(dir);
   case_window(dir);
   case_index(dir);
   case_query_slices(dir);
   case_minmax_zero(dir);
   case_index_round_trip(dir);
   case_field_scan(dir);
   case_scan_steps(dir);
   case_name_field(dir);

   printf("\n%d checks, %d failures\n", checks, failures);
   return failures ? 1 : 0;
}
