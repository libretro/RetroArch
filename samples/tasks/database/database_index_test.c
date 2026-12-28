/* Regression test for the crc and serial index caches.
 *
 * The scanner keeps one index per database, keyed by the database's
 * position in its list, and promotes a database to the front of that
 * list whenever it matches.  Anything else keyed by the same position
 * has to be promoted with it.
 *
 * When the index caches were first added they were not, so after the
 * first match the index at a given slot described a different
 * database than the entry at that slot.  A lookup then answered with
 * records belonging to another system, and the scanner filed the
 * content under whichever database happened to be in the slot - a
 * a title recorded under a wholly unrelated system, with nothing
 * reporting an error.
 *
 * Two things are checked here:
 *
 *   - a lookup against the index built for that database returns the
 *     record the database actually holds;
 *   - a lookup against an index built for a *different* database is
 *     refused rather than answered, so that if the pairing is ever
 *     broken again the result is the slow path rather than a wrong
 *     one.
 *
 * Builds its own databases so it depends on nothing but the library.
 *
 * Run with: make database_index_test SANITIZER=address,undefined
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <boolean.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <queues/task_queue.h>
#include "../../../core_info.h"
#include "../../../tasks/tasks_internal.h"
#include <time.h>
#include <retro_timers.h>
#include "../../../manual_content_scan.h"
#include "../../../configuration.h"
#include "../../../verbosity.h"
#include "../../../database_info.h"
#include "../../../libretro-db/libretrodb.h"
#include "../../../libretro-db/rmsgpack_dom.h"

static size_t sort_block_bytes;
static bool count_sort_blocks;
static bool fail_sort_block;
static unsigned sort_block_allocations;
static const char *index_path_watch;
static unsigned index_path_allocations;
static unsigned index_finish_fail_at;
static bool count_crc_payloads;
static unsigned crc_payload_allocations;
static bool track_field_strings;
static unsigned field_string_copies;
static bool count_result_headers;
static unsigned result_header_allocations;
static bool deny_result_items;
static bool count_result_items;
static unsigned result_item_allocations;
void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);

void *__wrap_malloc(size_t size)
{
   if (index_finish_fail_at && !--index_finish_fail_at)
      return NULL;
   if (count_sort_blocks && size == sort_block_bytes)
   {
      sort_block_allocations++;
      if (fail_sort_block)
      {
         fail_sort_block = false;
         return NULL;
      }
   }
   if (count_crc_payloads && size == 5)
      crc_payload_allocations++;
   if (count_result_headers && size == sizeof(database_info_list_t))
      result_header_allocations++;
   return __real_malloc(size);
}

void *__wrap_calloc(size_t count, size_t size)
{
   if (deny_result_items && size == sizeof(database_info_t))
      return NULL;
   if (count_result_items && size == sizeof(database_info_t))
      result_item_allocations++;
   if (count_result_headers && count * size == sizeof(database_info_list_t))
      result_header_allocations++;
   return __real_calloc(count, size);
}

char *__real_strdup(const char *text);

char *__wrap_strdup(const char *text)
{
   if (index_path_watch && !strcmp(text, index_path_watch))
      index_path_allocations++;
   if (track_field_strings && (!strncmp(text, "Transfer", 8)
         || !strcmp(text, "Every Field")
         || !strcmp(text, "SER-0") || !strcmp(text, "Europe")
         || !strcmp(text, "every.bin") || !strcmp(text, "Action")
         || !strcmp(text, "Last Name") || !strcmp(text, "LAST-SERIAL")))
      field_string_copies++;
   return __real_strdup(text);
}

/* The scanner objects this links against expect these; lifted from
 * main.c in this directory, which provides the same set. */



/* Stubs for symbols referenced by the retroarch-tree sources we pull
 * in.  The real definitions live in intl/msg_hash_us.c and
 * configuration.c, but those files transitively require RARCH_INTERNAL
 * which drags in the entire frontend subsystem.  This sample only
 * exercises task_push_dbscan; none of these symbols are actually
 * invoked on the path through task_push_dbscan / task_queue_check.
 *
 * These take enum msg_hash_enums now that configuration.h - included
 * for settings_t - brings msg_hash.h with it.  They used to be
 * declared with int, which matched at the link level but conflicts
 * once the real prototypes are visible. */
int msg_hash_get_help_us_enum(enum msg_hash_enums msg, char *s, size_t len)
{
   (void)msg;
   if (s && len)
      s[0] = '\0';
   return 0;
}

const char *msg_hash_to_str_us(enum msg_hash_enums msg)
{
   (void)msg;
   return "";
}

/* The string-table index builder (added by the msg_hash strtab refactor).
 * With msg_hash_to_str_us() stubbed above, the index is never consulted, so
 * this can be an empty stub rather than linking intl/msg_hash_us.c. */
void msg_hash_us_index_init(void)
{
}

settings_t *config_get_ptr(void)
{
   /* A real settings_t, not a zeroed blob.
    *
    * The scan reads settings->paths.directory_playlist before it does
    * anything else and refuses to start if it is empty - so a stub that
    * returned zeros meant no task was ever created, the completion
    * callback never fired, and this sample sat in its loop until the CI
    * runner killed it.  The playlist directory argument it accepts on
    * the command line went nowhere.
    *
    * Static so it is zero-initialised; main() fills in the one field
    * the scan actually consults. */
   static settings_t settings;
   return &settings;
}

/* Additional stubs for retroarch-core symbols referenced transitively.
 * None of these are exercised on the dbscan path; they're link-time
 * stubs to avoid pulling in retroarch.c, runloop.c, frontend drivers,
 * and the UI/video subsystems. */
void runloop_msg_queue_push(const char *msg, size_t len,
      unsigned prio, unsigned duration,
      bool flush, char *title, unsigned icon, unsigned category)
{
   (void)msg; (void)len; (void)prio; (void)duration;
   (void)flush; (void)title; (void)icon; (void)category;
}

bool retroarch_override_setting_is_set(unsigned enum_idx, void *data)
{
   (void)enum_idx; (void)data;
   return false;
}

void ui_companion_driver_notify_refresh(void)
{
}

void video_display_server_set_window_progress(int progress, bool finished)
{
   (void)progress; (void)finished;
}

/* task_database.c's progress_cb is now the shared task_window_progress_cb,
 * whose definition lives in tasks/task_file_transfer.c.  Pulling that
 * file in would drag in nbio, the audio mixer, and the image-task
 * machinery, none of which the dbscan path exercises.  Stub it here
 * to satisfy the linker; the function is never called on this code
 * path because no progress_cb is invoked unless a worker thread
 * publishes progress, and this sample never reaches that state. */
void task_window_progress_cb(retro_task_t *task)
{
   (void)task;
}


static int failures = 0;
static int checks   = 0;

/* Yields between every other record */
static bool budget_flip;
static bool flip_budget(void *ud)
{
   (void)ud;
   budget_flip = !budget_flip;
   return budget_flip;
}

static void check(int ok, const char *what, const char *detail)
{
   checks++;
   printf("  %-5s %-40s %s\n", ok ? "ok" : "FAIL", what,
         detail ? detail : "");
   if (!ok)
      failures++;
}

/* ------------------------------------------------------------------
 * Minimal MsgPack writer, so the test does not build its inputs with
 * the library it is testing.
 * ------------------------------------------------------------------ */

typedef struct { uint8_t *data; size_t len, cap; } buf_t;

static void bput(buf_t *b, const void *p, size_t n)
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
static void bbyte(buf_t *b, uint8_t v)    { bput(b, &v, 1); }
static void bfixmap(buf_t *b, unsigned n) { bbyte(b, (uint8_t)(0x80 | n)); }
static void bfixstr(buf_t *b, const char *s)
{
   size_t n = strlen(s);
   bbyte(b, (uint8_t)(0xa0 | n));
   bput(b, s, n);
}
static void bbin(buf_t *b, const void *s, uint8_t n)
{
   bbyte(b, 0xc4);
   bbyte(b, n);
   bput(b, s, n);
}
static void buint8(buf_t *b, uint8_t v) { bbyte(b, 0xcc); bbyte(b, v); }
static void buint16(buf_t *b, uint16_t v)
{ bbyte(b, 0xcd); bbyte(b, (uint8_t)(v >> 8)); bbyte(b, (uint8_t)v); }

/* Writes @body's records to @path as libretrodb lays a database out:
 * the header, the records, a nil, then the {count} map the header
 * points at.  Frees @body. */
static int write_rdb(const char *path, buf_t *body)
{
   buf_t    meta;
   FILE    *f;
   uint8_t  hdr[16];
   uint64_t off;
   int      i, ok = 0;

   memset(&meta, 0, sizeof(meta));
   bbyte(body, 0xc0);
   bfixmap(&meta, 1);
   bfixstr(&meta, "count");
   buint8(&meta, 1);

   off = 16 + (uint64_t)body->len;
   memcpy(hdr, "RARCHDB", 7);
   hdr[7] = 0;
   for (i = 0; i < 8; i++)
      hdr[8 + i] = (uint8_t)(off >> (56 - 8 * i));

   if ((f = fopen(path, "wb")))
   {
      fwrite(hdr, 1, sizeof(hdr), f);
      fwrite(body->data, 1, body->len, f);
      fwrite(meta.data, 1, meta.len, f);
      fclose(f);
      ok = 1;
   }

   free(body->data);
   free(meta.data);
   return ok;
}

/* One database: @count records named "<tag> NNN", carrying crcs from
 * @crc_base upwards and a serial built from @tag. */
static int write_db(const char *path, const char *tag, uint32_t crc_base,
      int count)
{
   buf_t body;
   int   i;

   memset(&body, 0, sizeof(body));

   for (i = 0; i < count; i++)
   {
      char     name[64], serial[64];
      uint8_t  crc[4];
      uint32_t c = crc_base + (uint32_t)i;

      sprintf(name,   "%s %03d", tag, i);
      sprintf(serial, "%s-%03d", tag, i);
      crc[0] = (uint8_t)(c >> 24); crc[1] = (uint8_t)(c >> 16);
      crc[2] = (uint8_t)(c >> 8);  crc[3] = (uint8_t)c;

      bfixmap(&body, 4);
      bfixstr(&body, "name");   bfixstr(&body, name);
      bfixstr(&body, "crc");    bbin(&body, crc, 4);
      bfixstr(&body, "serial"); bbin(&body, serial, (uint8_t)strlen(serial));
      bfixstr(&body, "size");   buint8(&body, (uint8_t)(16 + i));
   }
   return write_rdb(path, &body);
}


/* A database shaped like the ones that broke the size range:
 * @zero_at gets a size of 0 (the value min()/max() used to read as
 * "nothing accumulated yet"), and @crcless_at carries a size but no
 * crc, so the index walk only sees it if the scan reports records
 * that lack the key it was asked for. Sizes are 100 + 10 * i
 * otherwise, so the true range is known. */
static int write_db_sizes(const char *path, int count, int zero_at,
      int crcless_at)
{
   buf_t body;
   int   i;

   memset(&body, 0, sizeof(body));

   for (i = 0; i < count; i++)
   {
      char     name[64];
      uint8_t  crc[4];
      uint32_t c    = 0x9000u + (uint32_t)i;
      int      size = (i == zero_at) ? 0 : 100 + 10 * i;

      sprintf(name, "Sized %03d", i);
      crc[0] = (uint8_t)(c >> 24); crc[1] = (uint8_t)(c >> 16);
      crc[2] = (uint8_t)(c >> 8);  crc[3] = (uint8_t)c;

      if (i == crcless_at)
      {
         bfixmap(&body, 2);
         bfixstr(&body, "name"); bfixstr(&body, name);
         bfixstr(&body, "size"); buint16(&body, (uint16_t)size);
      }
      else
      {
         bfixmap(&body, 3);
         bfixstr(&body, "name"); bfixstr(&body, name);
         bfixstr(&body, "crc");  bbin(&body, crc, 4);
         bfixstr(&body, "size"); buint16(&body, (uint16_t)size);
      }
   }
   return write_rdb(path, &body);
}

/* Records named for archives: set.zip of 300 bytes, set.7z of 400 and
 * a ROM's name of 500; with @unsized, an arc.zip with no size too. */
static int write_db_archives(const char *path, bool unsized)
{
   static const char *const roms[3] = { "set.zip", "set.7z", "game.bin" };
   buf_t body;
   int   i;

   memset(&body, 0, sizeof(body));
   for (i = 0; i < (int)(sizeof(roms) / sizeof(roms[0])); i++)
   {
      char    name[32];
      uint8_t crc[4];

      crc[0] = 0xA0; crc[1] = 0; crc[2] = 0; crc[3] = (uint8_t)i;
      sprintf(name, "Archive %d", i);
      bfixmap(&body, 4);
      bfixstr(&body, "name");     bfixstr(&body, name);
      bfixstr(&body, "rom_name"); bfixstr(&body, roms[i]);
      bfixstr(&body, "crc");      bbin(&body, crc, 4);
      bfixstr(&body, "size");     buint16(&body, (uint16_t)(300 + 100 * i));
   }
   if (unsized)
   {
      uint8_t crc[4];

      crc[0] = 0xA0; crc[1] = 0; crc[2] = 0; crc[3] = 9;
      bfixmap(&body, 3);
      bfixstr(&body, "name");     bfixstr(&body, "Unsized");
      bfixstr(&body, "rom_name"); bfixstr(&body, "arc.zip");
      bfixstr(&body, "crc");      bbin(&body, crc, 4);
   }
   return write_rdb(path, &body);
}

/* @count records, each named for a zip of its own, sizes from 1000 up. */
static int write_db_zips(const char *path, int count)
{
   buf_t body;
   int   i;

   memset(&body, 0, sizeof(body));
   for (i = 0; i < count; i++)
   {
      char    name[16], rom[16];
      uint8_t crc[4];

      crc[0] = 0xB0; crc[1] = 0;
      crc[2] = (uint8_t)(i >> 8); crc[3] = (uint8_t)i;
      sprintf(name, "Zip %04d", i);
      sprintf(rom,  "z%04d.zip", i);
      bfixmap(&body, 4);
      bfixstr(&body, "name");     bfixstr(&body, name);
      bfixstr(&body, "rom_name"); bfixstr(&body, rom);
      bfixstr(&body, "crc");      bbin(&body, crc, 4);
      bfixstr(&body, "size");     buint16(&body, (uint16_t)(1000 + i));
   }
   return write_rdb(path, &body);
}

/* The crc of record @i of write_db_many(): scattered, so that the
 * index has to sort them, and every hundredth repeats the one before
 * it. */
static uint32_t many_crc(int i)
{
   if (i % 100 == 99)
      i--;
   return (uint32_t)i * 2654435761u;
}

/* @count records named "Many NNNN", with many_crc()'s crcs, sizes from
 * 1000 up, and a serial "Many-NNNN" on the even ones. */
static int write_db_many(const char *path, int count)
{
   buf_t body;
   int   i;

   memset(&body, 0, sizeof(body));

   for (i = 0; i < count; i++)
   {
      char     name[16], serial[16];
      uint8_t  crc[4];
      uint32_t c = many_crc(i);

      sprintf(name,   "Many %04d", i);
      sprintf(serial, "Many-%04d", i);
      crc[0] = (uint8_t)(c >> 24); crc[1] = (uint8_t)(c >> 16);
      crc[2] = (uint8_t)(c >> 8);  crc[3] = (uint8_t)c;

      bfixmap(&body, (i % 2) ? 3 : 4);
      bfixstr(&body, "name"); bfixstr(&body, name);
      bfixstr(&body, "crc");  bbin(&body, crc, 4);
      if (!(i % 2))
      {
         bfixstr(&body, "serial");
         bbin(&body, serial, (uint8_t)strlen(serial));
      }
      bfixstr(&body, "size"); buint16(&body, (uint16_t)(1000 + i));
   }
   return write_rdb(path, &body);
}

/* Name of the first record a lookup returns, or "" for none. */
static void crc_lookup(database_info_crc_index_t *idx,
      const char *path, uint32_t crc, char *out, size_t len)
{
   database_info_list_t *l = database_info_list_new_crc(idx, path, crc, 0,
         DB_EXTRACT_SCAN_FIELDS);
   out[0] = '\0';
   if (l)
   {
      if (l->count && l->list[0].name)
         strncpy(out, l->list[0].name, len - 1);
      database_info_list_free(l);
      free(l);
   }
   else
      strncpy(out, "(refused)", len - 1);
   out[len - 1] = '\0';
}

static void serial_lookup(database_info_serial_index_t *idx,
      const char *path, const char *serial, char *out, size_t len)
{
   database_info_list_t *l = database_info_list_new_serial(idx, path,
         serial, DB_EXTRACT_SCAN_FIELDS);
   out[0] = '\0';
   if (l)
   {
      if (l->count && l->list[0].name)
         strncpy(out, l->list[0].name, len - 1);
      database_info_list_free(l);
      free(l);
   }
   else
      strncpy(out, "(refused)", len - 1);
   out[len - 1] = '\0';
}

/* A job stepped until it is done: the one-shot build the stepped jobs
 * below are held to. */
static void index_new(const char *path, size_t max_bytes,
      database_info_crc_index_t **crc,
      database_info_serial_index_t **serial, bool *has_serial)
{
   database_info_index_job_t *job;
   unsigned                   want = 0;

   if (crc)
      want |= DATABASE_INFO_INDEX_CRC;
   if (serial)
      want |= DATABASE_INFO_INDEX_SERIAL;
   if (has_serial)
      want |= DATABASE_INFO_INDEX_HAS_SERIAL;
   job = database_info_index_job_new(path, max_bytes, want);
   while (job && !database_info_index_job_step(job, 4096, 65536))
      ;
   database_info_index_job_finish(job, crc, serial, has_serial);
}

static database_info_crc_index_t *crc_index_new(const char *path,
      size_t max_bytes)
{
   database_info_crc_index_t *idx;
   index_new(path, max_bytes, &idx, NULL, NULL);
   return idx;
}

static database_info_serial_index_t *serial_index_new(const char *path,
      size_t max_bytes)
{
   database_info_serial_index_t *idx;
   index_new(path, max_bytes, NULL, &idx, NULL);
   return idx;
}

static database_info_crc_index_t *crc_index_want(const char *path,
      size_t max_bytes, unsigned want)
{
   database_info_crc_index_t *idx = NULL;
   database_info_index_job_t *job = database_info_index_job_new(path,
         max_bytes, DATABASE_INFO_INDEX_CRC | want);

   while (job && !database_info_index_job_step(job, 4096, 65536))
      ;
   database_info_index_job_finish(job, &idx, NULL, NULL);
   return idx;
}

/* Builds @path's indexes in one walk under @max and as two builds, the
 * crc index first and the serial index on what it leaves.  False when
 * the two disagree on which come back; *@crc_only says the one walk
 * held the crc index alone. */
static int split_agrees(const char *path, size_t max, int *crc_only)
{
   database_info_crc_index_t    *ci = NULL, *ci1;
   database_info_serial_index_t *si = NULL, *si1;
   size_t left = max;
   int    agree;

   ci1 = crc_index_new(path, max);
   if (ci1)
      left = (database_info_crc_index_bytes(ci1) < max)
         ? max - database_info_crc_index_bytes(ci1) : 0;
   si1 = left ? serial_index_new(path, left) : NULL;
   index_new(path, max, &ci, &si, NULL);
   agree     = (!ci == !ci1) && (!si == !si1);
   *crc_only = ci && !si;
   database_info_crc_index_free(ci);
   database_info_serial_index_free(si);
   database_info_crc_index_free(ci1);
   database_info_serial_index_free(si1);
   return agree;
}

/* index_new() builds in one walk what the two builders
 * build in two, so its indexes have to answer as theirs do, and a
 * budget has to be spent as when the crc index was built first and
 * the serial index got the rest. */
static void check_one_walk(const char *dir, const char *path_a)
{
   database_info_crc_index_t    *ci = NULL, *ci1;
   database_info_serial_index_t *si = NULL, *si1;
   bool   has_serial = false;
   int    i, same    = 1;
   char   a[256], b[256];
   char  *path       = (char*)malloc(1024);

   if (!path)
   {
      check(0, "one walk", "out of memory");
      return;
   }

   index_new(path_a, 0, &ci, &si, &has_serial);
   ci1 = crc_index_new(path_a, 0);
   si1 = serial_index_new(path_a, 0);
   check(   ci && si && ci1 && si1 && has_serial
         && database_info_crc_index_count(ci)
            == database_info_crc_index_count(ci1)
         && database_info_serial_index_count(si)
            == database_info_serial_index_count(si1),
         "one walk builds both indexes", "crc and serial, 40 each");

   for (i = 0; ci && si && ci1 && si1 && i < 40; i++)
   {
      char serial[32];

      crc_lookup(ci,  path_a, 0x1000 + (uint32_t)i, a, sizeof(a));
      crc_lookup(ci1, path_a, 0x1000 + (uint32_t)i, b, sizeof(b));
      if (!a[0] || strcmp(a, b))
         same = 0;
      sprintf(serial, "Alpha-%03d", i);
      serial_lookup(si,  path_a, serial, a, sizeof(a));
      serial_lookup(si1, path_a, serial, b, sizeof(b));
      if (!a[0] || strcmp(a, b))
         same = 0;
   }
   {
      int64_t lo = 0, hi = 0, lo1 = 1, hi1 = 1;

      if (   !database_info_crc_index_size_range(ci,  &lo,  &hi)
          || !database_info_crc_index_size_range(ci1, &lo1, &hi1)
          || lo != lo1 || hi != hi1)
         same = 0;
   }
   check(same, "one walk answers as the two builds",
         "every crc, every serial, the size range");
   database_info_crc_index_free(ci);
   database_info_serial_index_free(si);
   database_info_crc_index_free(ci1);
   database_info_serial_index_free(si1);

   {
      size_t   max, edge;
      unsigned tight = 0;
      int      agree = 1, crc_only;
      char     detail[64];

      for (max = 1024; max <= 32768; max += 256)
      {
         if (!split_agrees(path_a, max, &crc_only))
            agree = 0;
         if (crc_only)
            tight++;
      }

      /* The serial build's first table, 1024 entries of 8 bytes, fits
       * what the crc index leaves of @edge and not a byte less. */
      ci1  = crc_index_new(path_a, 0);
      edge = database_info_crc_index_bytes(ci1) + 8192;
      database_info_crc_index_free(ci1);
      if (   !split_agrees(path_a, edge - 1, &crc_only) || !crc_only
          || !split_agrees(path_a, edge, &crc_only)     ||  crc_only)
         agree = 0;
      sprintf(detail, "%u budgets hold the crc index only", tight);
      check(agree && tight, "budget split as the two builds split it",
            detail);
   }

   /* The crc lookup asks only whether serials are there. */
   sprintf(path, "%s/sizes.rdb", dir);
   index_new(path_a, 0, &ci, NULL, &has_serial);
   i = ci && has_serial;
   database_info_crc_index_free(ci);
   index_new(path, 0, &ci, NULL, &has_serial);
   check(i && ci && !has_serial, "serials seen without a serial index",
         "Alpha has them, sizes.rdb not");
   database_info_crc_index_free(ci);

   index_new(path, 0, &ci, &si, &has_serial);
   check(   ci && si && !has_serial
         && database_info_serial_index_count(si) == 0,
         "no serials: an empty serial index", "sizes.rdb");
   database_info_crc_index_free(ci);
   database_info_serial_index_free(si);
   free(path);
}

/* Records in the index job's database: hundreds of steps at the
 * sizes below, and a dozen merge passes. */
#define JOB_RECORDS 3000

/* database_info_index_job_*() spreads a build over calls of a few
 * records or entries each.  Its indexes have to answer every crc and
 * serial of a database whose crcs come in no order, as index_new()'s
 * do, and a job freed part way must not leak. */
static void check_index_job(const char *dir)
{
   static const unsigned stop_at[] = { 100, 3000, 9000 };
   database_info_crc_index_t    *ci  = NULL, *ci1 = NULL;
   database_info_serial_index_t *si  = NULL, *si1 = NULL;
   database_info_index_job_t    *job;
   bool     has_serial = false;
   unsigned steps      = 0;
   int      i, ok      = 1;
   char     want[32], got[64], detail[64];
   char    *path       = (char*)malloc(1024);

   if (!path)
   {
      check(0, "index job", "out of memory");
      return;
   }
   sprintf(path, "%s/index_job.rdb", dir);
   if (!write_db_many(path, JOB_RECORDS))
   {
      check(0, "index job", "could not write database");
      free(path);
      return;
   }

   job = database_info_index_job_new(path, 0,
         DATABASE_INFO_INDEX_CRC | DATABASE_INFO_INDEX_SERIAL);
   while (job && !database_info_index_job_step(job, 7, 5))
      steps++;
   index_path_allocations = 0;
   index_path_watch = path;
   database_info_index_job_finish(job, &ci, &si, &has_serial);
   index_path_watch = NULL;
   sprintf(detail, "%u separate path allocations for two completed indexes",
         index_path_allocations);
   check(ci && si && index_path_allocations == 0,
         "index paths share their result allocations", detail);
   index_new(path, 0, &ci1, &si1, NULL);
   printf("  info  index job steps for %d records: %u\n", JOB_RECORDS,
         steps);
   sprintf(detail, "%u steps of 7 records or 5 entries", steps);
   check(   ci && si && has_serial
         && steps > JOB_RECORDS / 7
         && database_info_crc_index_count(ci) == JOB_RECORDS
         && database_info_serial_index_count(si) == JOB_RECORDS / 2,
         "index job built in steps", detail);

   for (i = 0; ci && si && ci1 && si1 && i < JOB_RECORDS; i++)
   {
      char serial[16];

      sprintf(want, "Many %04d", (i % 100 == 99) ? i - 1 : i);
      crc_lookup(ci,  path, many_crc(i), got, sizeof(got));
      if (strcmp(got, want))
         ok = 0;
      crc_lookup(ci1, path, many_crc(i), got, sizeof(got));
      if (strcmp(got, want))
         ok = 0;
      if (i % 2)
         continue;
      sprintf(want,   "Many %04d", i);
      sprintf(serial, "Many-%04d", i);
      serial_lookup(si,  path, serial, got, sizeof(got));
      if (strcmp(got, want))
         ok = 0;
      serial_lookup(si1, path, serial, got, sizeof(got));
      if (strcmp(got, want))
         ok = 0;
   }
   {
      int64_t lo = 0, hi = 0, lo1 = 1, hi1 = 1;

      if (   !ci || !ci1
          || !database_info_crc_index_size_range(ci,  &lo,  &hi)
          || !database_info_crc_index_size_range(ci1, &lo1, &hi1)
          || lo != 1000 || hi != 1000 + JOB_RECORDS - 1
          || lo != lo1  || hi != hi1)
         ok = 0;
   }
   check(ok && si1, "index job answers every crc and serial",
         "stepped and one-shot, and the size range");
   database_info_crc_index_free(ci);
   database_info_serial_index_free(si);
   database_info_crc_index_free(ci1);
   database_info_serial_index_free(si1);

   /* Freed in the walk, the crc sort and the serial sort; a leak
    * shows under ASan. */
   for (i = 0; i < 3; i++)
   {
      job = database_info_index_job_new(path, 0,
            DATABASE_INFO_INDEX_CRC | DATABASE_INFO_INDEX_SERIAL);
      for (steps = 0; job && steps < stop_at[i]; steps++)
         if (database_info_index_job_step(job, 7, 5))
            break;
      ok = (job != NULL) && steps == stop_at[i];
      database_info_index_job_free(job);
      if (!ok)
         break;
   }
   check(ok, "index job freed part way", "in the walk and in both sorts");
   job = database_info_index_job_new(path, 0,
         DATABASE_INFO_INDEX_CRC | DATABASE_INFO_INDEX_SERIAL);
   if (job)
   {
      database_info_index_job_step(job, 4000, 0);
      database_info_index_job_step(job, 7, (size_t)-1);
   }
   /* The serial table has half as many rows and a smaller capacity. */
   sort_block_bytes = 2048 * 8;
   count_sort_blocks = true;
   fail_sort_block = true;
   while (job && !database_info_index_job_step(job, 7, 5))
      ;
   count_sort_blocks = false;
   fail_sort_block = false;
   database_info_index_job_finish(job, &ci, &si, NULL);
   check(ci && !si && database_info_crc_index_count(ci) == JOB_RECORDS,
         "sort resize failure preserves completed indexes",
         "CRC succeeds, smaller serial scratch allocation fails");
   database_info_crc_index_free(ci);
   database_info_serial_index_free(si);
   for (i = 1; i <= 2; i++)
   {
      bool failed;
      job = database_info_index_job_new(path, 0,
            DATABASE_INFO_INDEX_CRC | DATABASE_INFO_INDEX_SERIAL);
      while (job && !database_info_index_job_step(job, 4096, 65536))
         ;
      index_finish_fail_at = (unsigned)i;
      database_info_index_job_finish(job, &ci, &si, NULL);
      failed = index_finish_fail_at == 0;
      index_finish_fail_at = 0;
      got[0] = '\0';
      if (ci)
         crc_lookup(ci, path, many_crc(2), got, sizeof(got));
      else if (si)
         serial_lookup(si, path, "Many-0002", got, sizeof(got));
      sprintf(detail, "%s allocation fails, peer remains usable after job free",
            i == 1 ? "CRC" : "serial");
      check(failed && (i == 1 ? !ci && si : ci && !si)
            && !strcmp(got, "Many 0002"),
            "combined index allocation failure stays independent", detail);
      database_info_crc_index_free(ci);
      database_info_serial_index_free(si);
   }
   free(path);
}

/* A run of records that ends on the last one still finishes the walk,
 * and a record that cannot be read fails the job. */
static void check_index_job_edges(const char *dir)
{
   database_info_crc_index_t    *ci = NULL;
   database_info_serial_index_t *si = NULL;
   database_info_index_job_t    *job;
   bool     has_serial = false;
   unsigned steps      = 0;
   long     len, i;
   int      ok         = 0;
   int      made;
   char     detail[64];
   char    *path       = (char*)malloc(1024);
   uint8_t *data       = NULL;
   FILE    *f;

   if (!path)
   {
      check(0, "index job edges", "out of memory");
      return;
   }
   sprintf(path, "%s/index_edges.rdb", dir);
   if (!write_db_many(path, JOB_RECORDS))
   {
      check(0, "index job edges", "could not write database");
      free(path);
      return;
   }

   job = database_info_index_job_new(path, 0,
         DATABASE_INFO_INDEX_CRC | DATABASE_INFO_INDEX_SERIAL);
   while (job && !database_info_index_job_step(job, 5, 4096))
      steps++;
   database_info_index_job_finish(job, &ci, &si, &has_serial);
   sprintf(detail, "%u steps of 5 records", steps);
   check(   ci && si && has_serial
         && database_info_crc_index_count(ci) == JOB_RECORDS
         && database_info_serial_index_count(si) == JOB_RECORDS / 2,
         "index job whose last run ends on the last record", detail);
   database_info_crc_index_free(ci);
   database_info_serial_index_free(si);
   ci = NULL;
   si = NULL;

   /* An unused msgpack type where record 1500's map begins. */
   if (   (f = fopen(path, "r+b"))
       && !fseek(f, 0, SEEK_END)
       && (len = ftell(f)) > 0
       && (data = (uint8_t*)malloc((size_t)len))
       && !fseek(f, 0, SEEK_SET)
       && fread(data, 1, (size_t)len, f) == (size_t)len)
   {
      for (i = 7; i + 9 <= len; i++)
         if (!memcmp(data + i, "Many 1500", 9))
            break;
      if (   i + 9 <= len
          && !fseek(f, i - 7, SEEK_SET)
          && fputc(0xc1, f) != EOF)
         ok = 1;
   }
   if (f)
      fclose(f);
   free(data);
   if (!ok)
   {
      check(0, "index job edges", "could not damage the database");
      free(path);
      return;
   }
   job = database_info_index_job_new(path, 0,
         DATABASE_INFO_INDEX_CRC | DATABASE_INFO_INDEX_SERIAL);
   made = (job != NULL);
   for (steps = 0; job && steps < JOB_RECORDS; steps++)
      if (database_info_index_job_step(job, 7, 5))
         break;
   database_info_index_job_finish(job, &ci, &si, &has_serial);
   check(   made && steps < JOB_RECORDS && !ci && !si,
         "index job fails at a record it cannot read", "no index");
   database_info_crc_index_free(ci);
   database_info_serial_index_free(si);
   free(path);
}

/* The sizes of the records named for an archive, beside the crc index:
 * an archive of a type and size no such record has is not held. */
static void check_archive_sizes(const char *dir)
{
   char path[512], path_u[512], detail[64];
   database_info_crc_index_t *idx;
   int  i;

   sprintf(path,   "%s/index_archives.rdb",         dir);
   sprintf(path_u, "%s/index_archives_unsized.rdb", dir);
   if (!write_db_archives(path, false) || !write_db_archives(path_u, true))
   {
      check(0, "archive size databases", "could not be written");
      return;
   }

   if (!(idx = crc_index_want(path, 0, DATABASE_INFO_INDEX_ARCHIVE_SIZES)))
      check(0, "archive size index built", "no index");
   else
   {
      check(database_info_crc_index_may_hold_archive(idx, "zip", 300),
            "archive sizes: a zip record's size is held", "set.zip 300");
      check(database_info_crc_index_may_hold_archive(idx, "ZIP", 300),
            "archive sizes: the type in any case", "ZIP 300");
      check(!database_info_crc_index_may_hold_archive(idx, "zip", 301),
            "archive sizes: another size is not", "zip 301");
      check(!database_info_crc_index_may_hold_archive(idx, "zip", 400),
            "archive sizes: another type's size is not", "zip 400");
      check(database_info_crc_index_may_hold_archive(idx, "7z", 400),
            "archive sizes: 7z kept apart", "set.7z 400");
      check(!database_info_crc_index_may_hold_archive(idx, "zip", 500),
            "archive sizes: a ROM's name is no archive", "game.bin 500");
      check(database_info_crc_index_may_hold_archive(idx, "chd", 12345),
            "archive sizes: a type not kept may be held", "chd");
      check(database_info_crc_index_may_hold_archive(idx, "zip", 0),
            "archive sizes: an unknown size may be held", "zip 0");
      database_info_crc_index_free(idx);
   }

   if (!(idx = crc_index_want(path, 0, 0)))
      check(0, "index without archive sizes built", "no index");
   else
   {
      check(database_info_crc_index_may_hold_archive(idx, "zip", 301),
            "archive sizes: an index without them may hold any",
            "zip 301");
      database_info_crc_index_free(idx);
   }

   if (!(idx = crc_index_want(path_u, 0, DATABASE_INFO_INDEX_ARCHIVE_SIZES)))
      check(0, "unsized archive index built", "no index");
   else
   {
      check(database_info_crc_index_may_hold_archive(idx, "zip", 999),
            "archive sizes: an unsized zip record may hold any zip",
            "arc.zip");
      check(!database_info_crc_index_may_hold_archive(idx, "7z", 999),
            "archive sizes: only for its own type", "7z 999");
      database_info_crc_index_free(idx);
   }

   check(database_info_crc_index_may_hold_archive(NULL, "zip", 1),
         "archive sizes: no index may hold any", "NULL");

   /* 1024 records fill the crc table, so a budget of the index without
    * sizes holds the table and the sizes' build, but not both kept. */
   sprintf(path_u, "%s/index_archives_many.rdb", dir);
   if (!write_db_zips(path_u, 1024))
   {
      check(0, "archive size budget database", "could not be written");
      return;
   }
   for (i = 0; i < 2; i++)
   {
      database_info_crc_index_t *full = crc_index_want(path_u, 0,
            i ? DATABASE_INFO_INDEX_ARCHIVE_SIZES : 0);
      size_t max = database_info_crc_index_bytes(full);

      database_info_crc_index_free(full);
      idx = crc_index_want(path_u, max, DATABASE_INFO_INDEX_ARCHIVE_SIZES);
      sprintf(detail, "zip 999 under %u bytes", (unsigned)max);
      if (i)
         check(idx && !database_info_crc_index_may_hold_archive(idx, "zip",
                  999), "archive sizes: kept within the budget", detail);
      else
         check(idx && database_info_crc_index_may_hold_archive(idx, "zip",
                  999), "archive sizes: dropped over the budget", detail);
      database_info_crc_index_free(idx);
   }
}

/* Four records: both fingerprints, set_fp1 alone, neither, and both
 * the same, as a set with no clones carries. */
static int write_db_setfp(const char *path)
{
   static const uint32_t fp1[4] = { 0x5E7F0001u, 0x5E7F0003u, 0,
      0x5E7F0004u };
   buf_t body;
   int   i;

   memset(&body, 0, sizeof(body));
   for (i = 0; i < 4; i++)
   {
      char    name[32];
      uint8_t crc[4], key[4];

      crc[0] = 0xA2; crc[1] = 0; crc[2] = 0; crc[3] = (uint8_t)i;
      sprintf(name, "FP %d", i);
      bfixmap(&body, 3 + (fp1[i] ? 1 : 0) + (i == 0 || i == 3 ? 1 : 0));
      bfixstr(&body, "name"); bfixstr(&body, name);
      bfixstr(&body, "crc");  bbin(&body, crc, 4);
      bfixstr(&body, "size"); buint16(&body, (uint16_t)(100 + i));
      if (fp1[i])
      {
         key[0] = (uint8_t)(fp1[i] >> 24);
         key[1] = (uint8_t)(fp1[i] >> 16);
         key[2] = (uint8_t)(fp1[i] >>  8);
         key[3] = (uint8_t)(fp1[i]);
         bfixstr(&body, "set_fp1"); bbin(&body, key, 4);
      }
      if (i == 0)
      {
         key[0] = 0x5E; key[1] = 0x7F; key[2] = 0x00; key[3] = 0x02;
         bfixstr(&body, "set_fpm1"); bbin(&body, key, 4);
      }
      if (i == 3)
      {
         bfixstr(&body, "set_fpm1"); bbin(&body, key, 4);
      }
   }
   return write_rdb(path, &body);
}

static void check_setfp_index(const char *dir)
{
   char path[512], path_n[512], name[64];
   database_info_crc_index_t *idx;

   sprintf(path,   "%s/index_setfp.rdb",      dir);
   sprintf(path_n, "%s/index_setfp_none.rdb", dir);
   if (!write_db_setfp(path) || !write_db_archives(path_n, false))
   {
      check(0, "set fingerprint databases", "could not be written");
      return;
   }

   if (!(idx = crc_index_want(path, 0, DATABASE_INFO_INDEX_SETFP)))
      check(0, "set fingerprint index built", "no index");
   else
   {
      database_info_list_t *l;

      check(database_info_crc_index_count(idx) == 4,
            "set fingerprints: both keys indexed, a shared one once",
            "4 entries");
      crc_lookup(idx, path, 0x5E7F0001u, name, sizeof(name));
      check(!strcmp(name, "FP 0"),
            "set fingerprints: set_fp1 finds its record", name);
      crc_lookup(idx, path, 0x5E7F0002u, name, sizeof(name));
      check(!strcmp(name, "FP 0"),
            "set fingerprints: set_fpm1 finds its record", name);
      crc_lookup(idx, path, 0x5E7F0003u, name, sizeof(name));
      check(!strcmp(name, "FP 1"),
            "set fingerprints: a second record", name);
      l = database_info_list_new_crc(idx, path, 0x5E7F0004u, 0,
            DB_EXTRACT_SCAN_FIELDS);
      check(l && l->count == 1,
            "set fingerprints: equal keys give their record once",
            "0x5E7F0004");
      if (l)
      {
         database_info_list_free(l);
         free(l);
      }
      crc_lookup(idx, path, 0xA2000000u, name, sizeof(name));
      check(!*name, "set fingerprints: not keyed on crc", name);
      database_info_crc_index_free(idx);
   }

   idx = crc_index_want(path_n, 0, DATABASE_INFO_INDEX_SETFP);
   check(idx && !database_info_crc_index_count(idx),
         "set fingerprints: none in the database, an empty index", path_n);
   database_info_crc_index_free(idx);
   idx = crc_index_want(path, 1, DATABASE_INFO_INDEX_SETFP);
   check(!idx, "set fingerprints: refused over the budget", "1 byte");
   database_info_crc_index_free(idx);
}

/* Odd records for the string-field read: the field missing, empty,
 * not a string, repeated, under keys that are not strings or are too
 * long, beside nested values, long, with a NUL in it, and a record that
 * is not a map at all. */
static int write_db_names(const char *path)
{
   buf_t body;
   char  longname[301];
   memset(&body, 0, sizeof(body));
   memset(longname, 'L', 300);
   longname[300] = '\0';

   bfixmap(&body, 1); bfixstr(&body, "name"); bfixstr(&body, "Plain");
   bfixmap(&body, 3); bfixstr(&body, "crc"); bbin(&body, "\1\2\3\4", 4);
      bfixstr(&body, "name"); bfixstr(&body, "After crc");
      bfixstr(&body, "size"); buint16(&body, 300);
   bfixmap(&body, 0);
   bfixmap(&body, 2); bfixstr(&body, "name"); bfixstr(&body, "");
      bfixstr(&body, "name"); bfixstr(&body, "Second");
   bfixmap(&body, 1); bfixstr(&body, "name"); buint8(&body, 5);
   bfixmap(&body, 2); bfixstr(&body, "name"); buint8(&body, 5);
      bfixstr(&body, "name"); bfixstr(&body, "Typed later");
   bfixmap(&body, 2); buint16(&body, 0x1234); bfixstr(&body, "v");
      bfixstr(&body, "name"); bfixstr(&body, "After int key");
   bfixmap(&body, 1); bbin(&body, "name", 4); bfixstr(&body, "Bin key");
   bfixmap(&body, 2); bfixstr(&body, "tags");
      bfixmap(&body, 1); bfixstr(&body, "a");
      bbyte(&body, 0x92); bbyte(&body, 1); buint16(&body, 2);
      bfixstr(&body, "name"); bfixstr(&body, "Nested");
   bfixmap(&body, 1); bfixstr(&body, "name");
      bbyte(&body, 0xda); bbyte(&body, 300 >> 8); bbyte(&body, 300 & 0xff);
      bput(&body, longname, 300);
   bfixmap(&body, 1); bfixstr(&body, "name"); bbyte(&body, 0xa5);
      bput(&body, "Ab\0cd", 5);
   bfixmap(&body, 1); bfixstr(&body, "name"); bbyte(&body, 0xd9);
      bbyte(&body, 40); bput(&body, "0123456789012345678901234567890123456789", 40);
   bbyte(&body, 0x92); bbyte(&body, 1); bbyte(&body, 2);
   bfixmap(&body, 2); bfixstr(&body, "names"); bfixstr(&body, "x");
      bfixstr(&body, "nam"); bfixstr(&body, "y");
   bfixmap(&body, 2);
      bbyte(&body, 0xd9); bbyte(&body, 70); bput(&body, longname, 70);
      bfixstr(&body, "v");
      bfixstr(&body, "name"); bfixstr(&body, "After long key");
   bfixmap(&body, 1); bfixstr(&body, "name"); bfixstr(&body, "Last");
   return write_rdb(path, &body);
}

/* Every record's "name" from @path, one per line ("-" for none), with
 * how the read ended: through the string-field read, or the record
 * read whole and its first non-empty string name strdup()ed */
static char *read_names(const char *path, bool by_field)
{
   buf_t out;
   libretrodb_t *db = libretrodb_new();
   libretrodb_cursor_t *cur = libretrodb_cursor_new();
   char end[32];
   int rv = -1;
   memset(&out, 0, sizeof(out));
   if (db && cur && !libretrodb_open(path, db, false)
         && !libretrodb_cursor_open(db, cur, NULL))
   {
      for (;;)
      {
         char *name = NULL;
         if (by_field)
            rv = libretrodb_cursor_read_string_field(cur, "name", &name);
         else
         {
            struct rmsgpack_dom_value item;
            if ((rv = libretrodb_cursor_read_item(cur, &item)) == 0)
            {
               unsigned i;
               if (item.type == RDT_MAP)
                  for (i = 0; i < item.val.map.len; i++)
                  {
                     struct rmsgpack_dom_value *k = &item.val.map.items[i].key;
                     struct rmsgpack_dom_value *v = &item.val.map.items[i].value;
                     if (     k->type == RDT_STRING
                           && k->val.string.len == 4
                           && !memcmp(k->val.string.buff, "name", 4)
                           && v->type == RDT_STRING
                           && v->val.string.buff
                           && *v->val.string.buff)
                     {
                        name = strdup(v->val.string.buff);
                        break;
                     }
                  }
               rmsgpack_dom_value_free(&item);
            }
         }
         if (rv != 0)
            break;
         bput(&out, name ? name : "-", strlen(name ? name : "-"));
         bbyte(&out, '\n');
         free(name);
      }
      libretrodb_cursor_close(cur);
      libretrodb_close(db);
   }
   snprintf(end, sizeof(end), "end %s", rv == EOF ? "eof" : rv < 0 ? "error" : "?");
   bput(&out, end, strlen(end) + 1);
   if (cur) libretrodb_cursor_free(cur);
   if (db) libretrodb_free(db);
   return (char*)out.data;
}

static bool reorder_never(void *ud) { (void)ud; return false; }

static bool compact_names_match(const char *path)
{
   database_info_list_t *full = database_info_list_new(path, NULL);
   database_info_list_read_t *read = database_info_names_read_begin(path);
   database_info_names_t *names;
   size_t i;
   int ret;
   bool ok;
   do
      ret = database_info_list_read_step(read, flip_budget, NULL);
   while (!ret);
   names = database_info_names_read_end(read);
   ok = ret == 1 && full && names && full->count == names->count;
   for (i = 0; ok && i < names->count; i++)
      ok = names->list[i].index == i &&
            !strcmp(names->list[i].name, full->list[i].name);
   database_info_names_free(names);
   database_info_list_free(full);
   free(full);

   read = database_info_names_read_begin(path);
   for (i = 0; i < 300; i++)
      if (database_info_list_read_step(read, reorder_never, NULL))
         break;
   database_info_list_read_abort(read);
   return ok;
}


/* @n records named R00000.., and the order that reverses them in long
 * cycles: a random permutation from @seed */
static database_info_list_t *reorder_fixture(size_t n, size_t *order,
      unsigned seed)
{
   size_t i;
   database_info_list_t *list = (database_info_list_t*)calloc(1, sizeof(*list));
   list->list  = (database_info_t*)calloc(n, sizeof(*list->list));
   list->count = n;
   for (i = 0; i < n; i++)
   {
      char name[16];
      snprintf(name, sizeof(name), "R%05u", (unsigned)i);
      list->list[i].name = strdup(name);
      order[i]           = i;
   }
   for (i = n - 1; i > 0; i--)
   {
      size_t j, t;
      seed = seed * 1103515245u + 12345u;
      j        = (seed >> 8) % (i + 1);
      t        = order[i];
      order[i] = order[j];
      order[j] = t;
   }
   return list;
}

static int reorder_name_index(const database_info_t *rec)
{
   return rec->name ? atoi(rec->name + 1) : -1;
}

/* @count records of twelve fields, as real databases have them; the
 * developer is "Dev NN" for NN = i % 50, the year 1990 + i % 20 */
static int write_db_rich(const char *path, int count)
{
   buf_t body;
   int   i;
   memset(&body, 0, sizeof(body));
   for (i = 0; i < count; i++)
   {
      char name[64], dev[16];
      uint8_t crc[4];
      sprintf(name, "Game Title %05d (USA)", i);
      sprintf(dev, "Dev %02d", i % 50);
      crc[0] = (uint8_t)(i >> 24); crc[1] = (uint8_t)(i >> 16);
      crc[2] = (uint8_t)(i >> 8);  crc[3] = (uint8_t)i;
      bfixmap(&body, 12);
      bfixstr(&body, "name");        bfixstr(&body, name);
      bfixstr(&body, "description"); bfixstr(&body, name);
      bfixstr(&body, "genre");       bfixstr(&body, "Action");
      bfixstr(&body, "rom_name");    bfixstr(&body, "Game Title (USA).sfc");
      bfixstr(&body, "size");        buint16(&body, (uint16_t)(1000 + i));
      bfixstr(&body, "crc");         bbin(&body, crc, 4);
      bfixstr(&body, "serial");      bbin(&body, "SNS-ABCE", 8);
      bfixstr(&body, "developer");   bfixstr(&body, dev);
      bfixstr(&body, "publisher");   bfixstr(&body, "Some Publisher Inc.");
      bfixstr(&body, "releaseyear"); buint16(&body, (uint16_t)(1990 + i % 20));
      bfixstr(&body, "releasemonth"); bbyte(&body, (uint8_t)(1 + i % 12));
      bfixstr(&body, "users");       bbyte(&body, 2);
   }
   return write_rdb(path, &body);
}

/* The records @query picks from @path, as a line each of their names,
 * and how the walk ended: through a cursor with the query (the field
 * walk), or every record read whole and filtered with
 * libretrodb_query_filter() (the reference) */
static char *read_query_names(const char *path, const char *query,
      bool fast)
{
   buf_t out;
   libretrodb_t *db = libretrodb_new();
   libretrodb_cursor_t *cur = libretrodb_cursor_new();
   libretrodb_query_t *q = NULL;
   const char *err = NULL;
   char end[32];
   int rv = -1;
   memset(&out, 0, sizeof(out));
   if (db && cur && !libretrodb_open(path, db, false)
         && (q = (libretrodb_query_t*)libretrodb_query_compile(db, query,
               strlen(query), &err)) && !err
         && !libretrodb_cursor_open(db, cur, fast ? q : NULL))
   {
      for (;;)
      {
         struct rmsgpack_dom_value item;
         struct rmsgpack_dom_value *name;
         if ((rv = libretrodb_cursor_read_item(cur, &item)) != 0)
            break;
         if (fast || libretrodb_query_filter(q, &item))
         {
            {
               unsigned i;
               name = NULL;
               if (item.type == RDT_MAP)
                  for (i = 0; i < item.val.map.len && !name; i++)
                     if (     item.val.map.items[i].key.type == RDT_STRING
                           && !strcmp(item.val.map.items[i].key.val.string.buff,
                              "name")
                           && item.val.map.items[i].value.type == RDT_STRING)
                        name = &item.val.map.items[i].value;
            }
            bput(&out, name ? name->val.string.buff : "-",
                  strlen(name ? name->val.string.buff : "-"));
            bbyte(&out, '\n');
         }
         rmsgpack_dom_value_free(&item);
      }
      libretrodb_cursor_close(cur);
      libretrodb_close(db);
   }
   if (q)
      libretrodb_query_free(q);
   snprintf(end, sizeof(end), "end %s", rv == EOF ? "eof" : rv < 0 ? "error" : "?");
   bput(&out, end, strlen(end) + 1);
   if (cur) libretrodb_cursor_free(cur);
   if (db) libretrodb_free(db);
   return (char*)out.data;
}

/* What the index walk reports, a line per record */
static int scan_line(void *ctx, const uint8_t *key, size_t key_len,
      const uint8_t *key2, size_t key2_len, const char *name,
      size_t name_len, uint64_t offset, const uint64_t *aux)
{
   buf_t *out = (buf_t*)ctx;
   char   line[600];
   size_t i, n = 0;
   n += (size_t)snprintf(line + n, sizeof(line) - n, "@%u k", (unsigned)offset);
   for (i = 0; key && i < key_len && n < 300; i++)
      n += (size_t)snprintf(line + n, sizeof(line) - n, "%02x", key[i]);
   n += (size_t)snprintf(line + n, sizeof(line) - n, " s");
   for (i = 0; key2 && i < key2_len && n < 400; i++)
      n += (size_t)snprintf(line + n, sizeof(line) - n, "%02x", key2[i]);
   n += (size_t)snprintf(line + n, sizeof(line) - n, " n%u:%.*s a%s%u\n",
         (unsigned)name_len, name ? (int)(name_len > 40 ? 40 : name_len) : 1,
         name ? name : "-", aux ? "" : "-", aux ? (unsigned)*aux : 0);
   bput(out, line, n);
   return 0;
}

static char *scan_lines(const char *path)
{
   buf_t out;
   libretrodb_t *db = libretrodb_new();
   libretrodb_scan_t *scan = NULL;
   int rv = -1;
   char end[32];
   memset(&out, 0, sizeof(out));
   if (db && !libretrodb_open(path, db, false)
         && (scan = libretrodb_scan_begin(db, "crc", "serial", "size", "name")))
   {
      while ((rv = libretrodb_scan_step(scan, 7, scan_line, &out)) == 1)
         ;
      snprintf(end, sizeof(end), "end %d %d", rv,
            rv == 0 ? (int)libretrodb_scan_complete(scan) : -1);
      libretrodb_scan_end(scan);
      libretrodb_close(db);
   }
   else
      snprintf(end, sizeof(end), "end open");
   bput(&out, end, strlen(end) + 1);
   if (db) libretrodb_free(db);
   return (char*)out.data;
}


/* Records with every field a crc lookup can fill, in odd shapes: each
 * keyed on crc 0xF1E1D000 + i */
static int write_db_fields(const char *path)
{
   buf_t body;
   int   i;
   memset(&body, 0, sizeof(body));
   for (i = 0; i < 8; i++)
   {
      uint8_t crc[4];
      uint32_t c = 0xF1E1D000u + (uint32_t)i;
      crc[0] = (uint8_t)(c >> 24); crc[1] = (uint8_t)(c >> 16);
      crc[2] = (uint8_t)(c >> 8);  crc[3] = (uint8_t)c;
      switch (i)
      {
         case 0: /* every field, the usual way */
            bfixmap(&body, 9);
            bfixstr(&body, "name");     bfixstr(&body, "Every Field");
            bfixstr(&body, "crc");      bbin(&body, crc, 4);
            bfixstr(&body, "serial");   bbin(&body, "SER-0", 5);
            bfixstr(&body, "size");     buint16(&body, 4321);
            bfixstr(&body, "md5");      bbin(&body, "0123456789abcdef", 16);
            bfixstr(&body, "sha1");     bbin(&body, "0123456789abcdefghij", 20);
            bfixstr(&body, "rom_name"); bfixstr(&body, "every.bin");
            bfixstr(&body, "region");   bfixstr(&body, "Europe");
            bfixstr(&body, "genre");    bfixstr(&body, "Action");
            break;
         case 1: /* serial and region as strings, size a fixint,
                    nested values between */
            bfixmap(&body, 6);
            bfixstr(&body, "tags"); bfixmap(&body, 1); bfixstr(&body, "a");
               bbyte(&body, 0x92); bbyte(&body, 1); buint16(&body, 2);
            bfixstr(&body, "crc");      bbin(&body, crc, 4);
            bfixstr(&body, "serial");   bfixstr(&body, "SER-1");
            bfixstr(&body, "size");     bbyte(&body, 77);
            bfixstr(&body, "region");   bbin(&body, "Japan", 5);
            bfixstr(&body, "name");     bfixstr(&body, "Strings");
            break;
         case 2: /* the wrong types: none taken */
            bfixmap(&body, 6);
            bfixstr(&body, "crc");      bbin(&body, crc, 4);
            bfixstr(&body, "name");     bbin(&body, "binname", 7);
            bfixstr(&body, "rom_name"); buint8(&body, 3);
            bfixstr(&body, "md5");      bfixstr(&body, "notbinary");
            bfixstr(&body, "size");     bfixstr(&body, "big");
            bfixstr(&body, "serial");   buint16(&body, 9);
            break;
         case 3: /* empty strings, a key that is not a string */
            bfixmap(&body, 5);
            buint16(&body, 0x1234);     bfixstr(&body, "v");
            bfixstr(&body, "crc");      bbin(&body, crc, 4);
            bfixstr(&body, "name");     bfixstr(&body, "");
            bfixstr(&body, "serial");   bbin(&body, "", 0);
            bfixstr(&body, "rom_name"); bfixstr(&body, "after.bin");
            break;
         case 4: /* a short crc, size uint32 */
            bfixmap(&body, 4);
            bfixstr(&body, "crc");      bbin(&body, crc, 4);
            bfixstr(&body, "name");     bfixstr(&body, "Short");
            bfixstr(&body, "size");     bbyte(&body, 0xce); bbyte(&body, 1);
               bbyte(&body, 2); bbyte(&body, 3); bbyte(&body, 4);
            bfixstr(&body, "sha1");     bbin(&body, "\1\2\3", 3);
            break;
         case 6: /* indexed extraction keeps the last nonempty value */
            bfixmap(&body, 9);
            bfixstr(&body, "crc");      bbin(&body, crc, 4);
            bfixstr(&body, "name");     bfixstr(&body, "First Name");
            bfixstr(&body, "name");     bfixstr(&body, "Last Name");
            bfixstr(&body, "name");     bfixstr(&body, "");
            bfixstr(&body, "serial");   bbin(&body, "FIRST-SERIAL", 12);
            bfixstr(&body, "serial");   bbin(&body, "LAST-SERIAL", 11);
            bfixstr(&body, "region");   bfixstr(&body, "Europe");
            bfixstr(&body, "region");   bfixstr(&body, "Asia");
            bfixstr(&body, "genre");    bfixstr(&body, "Action");
            break;
         case 7: /* C strings still stop at the first embedded NUL */
            bfixmap(&body, 4);
            bfixstr(&body, "crc");      bbin(&body, crc, 4);
            bfixstr(&body, "name");     bbyte(&body, 0xac);
               bput(&body, "Label\0unused", 12);
            bfixstr(&body, "serial");   bbin(&body, "EMBED\0tail", 10);
            bfixstr(&body, "region");   bbin(&body, "Region\0tail", 11);
            break;
         default: /* the crc alone */
            bfixmap(&body, 1);
            bfixstr(&body, "crc");      bbin(&body, crc, 4);
            break;
      }
   }
   return write_rdb(path, &body);
}

/* A record's fields as text */
static void fields_line(const database_info_t *r, char *out, size_t len)
{
   snprintf(out, len, "%s|%08x|%s|%u|%s|%s|%s|%s|%d%d%d",
         r->name ? r->name : "-", (unsigned)r->crc32,
         r->serial ? r->serial : "-", (unsigned)r->size,
         r->md5 ? r->md5 : "-", r->sha1 ? r->sha1 : "-",
         r->rom_name ? r->rom_name : "-", r->region ? r->region : "-",
         r->analog_supported, r->rumble_supported, r->coop_supported);
}

/* Equal-capacity tables share a spare block, across odd and even passes. */
static void sort_storage_test(const char *dir, unsigned records)
{
   buf_t body;
   char path[1024], detail[96];
   database_info_index_job_t *job;
   database_info_crc_index_t *ci = NULL;
   database_info_serial_index_t *si = NULL;
   unsigned i, correct = 0, steps = 0;
   bool ok, has_serial = false;
   memset(&body, 0, sizeof(body));
   for (i = 0; i < records; i++)
   {
      uint32_t key = many_crc((int)i);
      uint8_t crc[4];
      char serial[16];
      crc[0] = (uint8_t)(key >> 24); crc[1] = (uint8_t)(key >> 16);
      crc[2] = (uint8_t)(key >> 8); crc[3] = (uint8_t)key;
      sprintf(serial, "Sort-%04u", i);
      bfixmap(&body, 5);
      bfixstr(&body, "name"); bfixstr(&body, serial);
      bfixstr(&body, "serial"); bbin(&body, serial, (uint8_t)strlen(serial));
      bfixstr(&body, "crc"); bbin(&body, crc, 4);
      bfixstr(&body, "size"); buint16(&body, (uint16_t)(1000 + i));
      bfixstr(&body, "rom_name"); bfixstr(&body, "game.zip");
   }
   sprintf(path, "%s/sort_storage_%u.rdb", dir, records);
   ok = write_rdb(path, &body) != 0;
   job = ok ? database_info_index_job_new(path, 0,
         DATABASE_INFO_INDEX_CRC | DATABASE_INFO_INDEX_SERIAL
         | DATABASE_INFO_INDEX_ARCHIVE_SIZES) : NULL;
   ok = job && !database_info_index_job_step(job, 4000, 0);
   sort_block_bytes = records <= 2048 ? 2048 * 8 : 4096 * 8;
   sort_block_allocations = 0;
   count_sort_blocks = true;
   while (job && !database_info_index_job_step(job, 7, 5))
      steps++;
   count_sort_blocks = false;
   database_info_index_job_finish(job, &ci, &si, &has_serial);
   sprintf(detail, "3 tables, %u scratch allocations, %u small steps",
         sort_block_allocations, steps);
   check(ok && ci && si && has_serial && sort_block_allocations == 1,
         "index sorts reuse equal-capacity storage", detail);
   for (i = 0; ci && si && i < records; i++)
   {
      char serial[16], got[64], want[16];
      sprintf(serial, "Sort-%04u", i);
      serial_lookup(si, path, serial, got, sizeof(got));
      if (!strcmp(serial, got))
         correct++;
      sprintf(want, "Sort-%04u", i % 100 == 99 ? i - 1 : i);
      crc_lookup(ci, path, many_crc((int)i), got, sizeof(got));
      if (!strcmp(want, got))
         correct++;
   }
   check(correct == records * 2 && database_info_crc_index_may_hold_archive(ci,
            "zip", 1000) && database_info_crc_index_may_hold_archive(ci,
            "zip", 999 + records) && !database_info_crc_index_may_hold_archive(ci,
            "zip", 999),
         "reused sort buffers keep every table", "all CRCs, serials and archive sizes");
   database_info_crc_index_free(ci);
   database_info_serial_index_free(si);
   /* Each phase boundary and each suspended sort owns a distinct spare. */
   for (i = 0; i < 6; i++)
   {
      unsigned phase;
      job = database_info_index_job_new(path, 0,
            DATABASE_INFO_INDEX_CRC | DATABASE_INFO_INDEX_SERIAL
            | DATABASE_INFO_INDEX_ARCHIVE_SIZES);
      if (!job)
      {
         ok = false;
         continue;
      }
      database_info_index_job_step(job, 4000, 0);
      for (phase = 0; phase < i / 2; phase++)
         database_info_index_job_step(job, 7, (size_t)-1);
      if (i % 2)
         database_info_index_job_step(job, 7, 5);
      database_info_index_job_free(job);
   }
   check(ok, "reused sort storage cancels in every phase",
         "between and within CRC, serial and archive sorts");
   job = database_info_index_job_new(path, 0,
         DATABASE_INFO_INDEX_CRC | DATABASE_INFO_INDEX_SERIAL
         | DATABASE_INFO_INDEX_ARCHIVE_SIZES);
   if (job)
      database_info_index_job_step(job, 4000, 0);
   count_sort_blocks = true;
   fail_sort_block = true;
   while (job && !database_info_index_job_step(job, 7, 5))
      ;
   count_sort_blocks = false;
   fail_sort_block = false;
   database_info_index_job_finish(job, &ci, &si, NULL);
   check(!ci && si && database_info_serial_index_count(si) == records,
         "failed sort storage leaves independent indexes usable", "CRC allocation fails, serial succeeds");
   database_info_crc_index_free(ci);
   database_info_serial_index_free(si);
}

static void crc_payload_test(const char *dir)
{
   buf_t body;
   char path[1024], detail[96];
   database_info_crc_index_t *idx;
   database_info_list_t result;
   database_info_t row;
   uint8_t bytes[300];
   unsigned i, correct = 0;
   static const uint32_t want[] = { 0x7f, 0x1234, 0x89abcdefu,
      0, 0, 0, 0xF1A00006u, 0xF1A00007u, 0x7f, 0 };
   memset(&body, 0, sizeof(body));
   memset(bytes, 0xab, sizeof(bytes));
   for (i = 0; i < 10; i++)
   {
      uint32_t key = 0xF1A00000u + i;
      uint8_t crc[4];
      crc[0] = (uint8_t)(key >> 24); crc[1] = (uint8_t)(key >> 16);
      crc[2] = (uint8_t)(key >> 8); crc[3] = (uint8_t)key;
      bfixmap(&body, i == 8 ? 3 : 2);
      bfixstr(&body, "crc"); bbin(&body, crc, 4);
      bfixstr(&body, "crc");
      switch (i)
      {
         case 0: bbin(&body, "\177", 1); break;
         case 1: bbin(&body, "\022\064", 2); break;
         case 2: bbin(&body, "\211\253\315\357", 4); break;
         case 3: bbin(&body, "", 0); break;
         case 4: bbin(&body, bytes, 3); break;
         case 5: bbin(&body, bytes, 5); break;
         case 6: bfixstr(&body, "wrong type"); break;
         case 7:
            bfixmap(&body, 1); bfixstr(&body, "nested"); buint8(&body, 1);
            break;
         case 8:
            bbin(&body, "\177", 1);
            bfixstr(&body, "crc"); buint8(&body, 1);
            break;
         default:
            bbyte(&body, 0xc5); bbyte(&body, 1); bbyte(&body, 44);
            bput(&body, bytes, sizeof(bytes));
            break;
      }
   }
   sprintf(path, "%s/crc_payload.rdb", dir);
   idx = write_rdb(path, &body) ? crc_index_new(path, 0) : NULL;
   if (idx)
   {
      for (i = 0; i < 10; i++)
      {
         if (database_info_list_lookup_crc_buffered(&result, idx, path,
                  0xF1A00000u + i, 0, DB_EXTRACT_CRC, &row, 1))
         {
            if (result.count == 1 && row.crc32 == want[i])
               correct++;
            database_info_list_free_buffered(&result, &row);
         }
      }
      crc_payload_allocations = 0;
      count_crc_payloads = true;
      for (i = 0; i < 1000; i++)
         if (database_info_list_lookup_crc_buffered(&result, idx, path,
                  0xF1A00002u, 0, DB_EXTRACT_CRC, &row, 1))
         {
            if (result.count == 1 && row.crc32 == want[2])
               correct++;
            database_info_list_free_buffered(&result, &row);
         }
      count_crc_payloads = false;
      database_info_crc_index_free(idx);
   }
   check(correct == 1010, "CRC payload types and duplicate fields",
         "1/2/4 bytes, invalid lengths, nonbinary and nested values");
   sprintf(detail, "1000 lookups, %u temporary CRC allocations", crc_payload_allocations);
   check(correct == 1010 && !crc_payload_allocations,
         "indexed CRC payloads use caller storage", detail);
}

static void hex_encoding_test(void)
{
   uint8_t input[256];
   char output[515], expected[513];
   char *allocated;
   unsigned i;
   for (i = 0; i < 256; i++)
   {
      input[i] = (uint8_t)i;
      sprintf(expected + i * 2, "%02X", i);
   }
   memset(output, '!', sizeof(output));
   bin_to_hex(input, sizeof(input), output + 1);
   check(output[0] == '!' && output[514] == '!'
         && !strcmp(output + 1, expected),
         "caller-owned hex encoding", "all 256 bytes and buffer guards");
   allocated = bin_to_hex_alloc(input, sizeof(input));
   check(allocated && !strcmp(allocated, expected),
         "allocated hex encoding", "identical uppercase output");
   free(allocated);
   bin_to_hex(NULL, 0, output);
   allocated = bin_to_hex_alloc(NULL, 0);
   check(!output[0] && allocated && !allocated[0],
         "empty hex encoding", "NUL terminated in both forms");
   free(allocated);
   check(!bin_to_hex_alloc(input, (size_t)-1 / 2 + 1),
         "hex allocation overflow", "rejected before reading input");
}

int main(int argc, char **argv)
{
   const char *dir = (argc > 1) ? argv[1] : "/tmp";
   char  path_a[512], path_b[512];
   char  got[256];
   database_info_crc_index_t    *cia, *cib;
   database_info_serial_index_t *sia, *sib;

   setvbuf(stdout, NULL, _IONBF, 0);
   printf("database index pairing test (dir: %s)\n\n", dir);

   hex_encoding_test();
   crc_payload_test(dir);
   sort_storage_test(dir, 1500);
   sort_storage_test(dir, 3000);

   sprintf(path_a, "%s/index_pair_a.rdb", dir);
   sprintf(path_b, "%s/index_pair_b.rdb", dir);

   if (   !write_db(path_a, "Alpha", 0x1000, 40)
       || !write_db(path_b, "Beta",  0x2000, 40))
   {
      check(0, "test databases", "could not be written");
      return 1;
    }

   cia = crc_index_new(path_a, 0);
   cib = crc_index_new(path_b, 0);
   sia = serial_index_new(path_a, 0);
   sib = serial_index_new(path_b, 0);

   if (!cia || !cib || !sia || !sib)
   {
      check(0, "index construction", "failed");
      return 1;
   }

   check(   database_info_crc_index_count(cia) == 40
         && database_info_crc_index_count(cib) == 40,
         "indexes cover every record", "40 each");

   {
      database_info_list_t result;
      check(database_info_list_lookup_crc(&result, cia, path_a,
               0x2007, 0, DB_EXTRACT_SCAN_FIELDS)
            && !result.list && !result.count,
            "caller-owned CRC miss", "empty result");
      check(!database_info_list_lookup_crc(&result, cia, path_b,
               0x1005, 0, DB_EXTRACT_SCAN_FIELDS),
            "caller-owned CRC mismatch", "query fallback");
      check(database_info_list_lookup_crc(&result, cia, path_a,
               0x1005, 0, DB_EXTRACT_SCAN_FIELDS)
            && result.count == 1 && result.list[0].name
            && !strcmp(result.list[0].name, "Alpha 005"),
            "caller-owned CRC hit", "Alpha 005");
      database_info_list_free(&result);
   }

   {
      database_info_list_t result;
      bool ok = database_info_list_lookup_serial(&result, sia, path_a,
            "Alpha-012", DB_EXTRACT_SCAN_FIELDS);
      check(ok && result.count == 1 && result.list[0].name
            && !strcmp(result.list[0].name, "Alpha 012"),
            "caller-owned serial hit", "Alpha 012");
      database_info_list_free(&result);
      check(database_info_list_lookup_serial(&result, sia, path_a,
               "not-in-database", DB_EXTRACT_SCAN_FIELDS)
            && !result.list && !result.count,
            "caller-owned serial miss", "empty result");
      check(!database_info_list_lookup_serial(&result, sia, path_b,
               "Alpha-012", DB_EXTRACT_SCAN_FIELDS)
            && !result.list && !result.count,
            "caller-owned serial mismatch", "query fallback");
      check(!database_info_list_lookup_serial(&result, NULL, path_a,
               "Alpha-012", DB_EXTRACT_SCAN_FIELDS)
            && !result.list && !result.count,
            "caller-owned serial missing index", "query fallback");
      deny_result_items = true;
      ok = database_info_list_lookup_serial(&result, sia, path_a,
            "Alpha-012", DB_EXTRACT_SCAN_FIELDS);
      deny_result_items = false;
      check(!ok && !result.list && !result.count,
            "caller-owned serial allocation failure", "query fallback");
   }
   {
      unsigned i, correct = 0, legacy_allocations, caller_allocations;
      char detail[96];
      result_header_allocations = 0;
      count_result_headers = true;
      for (i = 0; i < 1000; i++)
      {
         database_info_list_t *crc = database_info_list_new_crc(cia, path_a,
               0x77777777u, 0, DB_EXTRACT_SCAN_FIELDS);
         database_info_list_t *ser = database_info_list_new_serial(sia, path_a,
               "not-in-database", DB_EXTRACT_SCAN_FIELDS);
         if (crc && ser && !crc->count && !ser->count)
            correct++;
         if (crc) { database_info_list_free(crc); free(crc); }
         if (ser) { database_info_list_free(ser); free(ser); }
      }
      count_result_headers = false;
      legacy_allocations = result_header_allocations;
      result_header_allocations = 0;
      count_result_headers = true;
      for (i = 0; i < 1000; i++)
      {
         database_info_list_t crc, ser;
         bool crc_ok = database_info_list_lookup_crc(&crc, cia, path_a,
               0x77777777u, 0, DB_EXTRACT_SCAN_FIELDS);
         bool ser_ok = database_info_list_lookup_serial(&ser, sia, path_a,
               "not-in-database", DB_EXTRACT_SCAN_FIELDS);
         if (crc_ok && ser_ok && !crc.count && !ser.count)
            correct++;
         database_info_list_free(&crc);
         database_info_list_free(&ser);
      }
      count_result_headers = false;
      caller_allocations = result_header_allocations;
      snprintf(detail, sizeof(detail), "%u results, %u owned vs %u caller-owned allocations",
            correct, legacy_allocations, caller_allocations);
      check(correct == 2000 && legacy_allocations == 2000 && caller_allocations == 0,
            "lookup containers allocate only when requested", detail);
   }

   {
      struct
      {
         uint32_t before;
         database_info_t row;
         uint32_t after;
      } guarded;
      database_info_list_t result;
      bool ok;
      memset(&guarded, 0xa5, sizeof(guarded));
      deny_result_items = true;
      ok = database_info_list_lookup_crc_buffered(&result, cia, path_a,
            0x1005, 0, DB_EXTRACT_SCAN_FIELDS, &guarded.row, 1);
      deny_result_items = false;
      check(ok && result.count == 1 && result.list == &guarded.row
            && result.list[0].name && !strcmp(result.list[0].name, "Alpha 005"),
            "buffered CRC hit without row allocation", "caller storage");
      database_info_list_free_buffered(&result, &guarded.row);
      deny_result_items = true;
      ok = database_info_list_lookup_serial_buffered(&result, sia, path_a,
            "Alpha-012", DB_EXTRACT_SCAN_FIELDS, &guarded.row, 1);
      deny_result_items = false;
      check(ok && result.count == 1 && result.list == &guarded.row
            && result.list[0].serial && !strcmp(result.list[0].serial, "Alpha-012"),
            "buffered serial hit without row allocation", "caller storage");
      database_info_list_free_buffered(&result, &guarded.row);
      ok = database_info_list_lookup_crc_buffered(&result, cia, path_a,
            0x1005, 0x1006, DB_EXTRACT_SCAN_FIELDS, &guarded.row, 1);
      check(ok && result.count == 2 && result.list != &guarded.row
            && result.list[0].name && !strcmp(result.list[0].name, "Alpha 005")
            && result.list[1].name && !strcmp(result.list[1].name, "Alpha 006"),
            "buffered CRC grows to owned rows", "both records in file order");
      database_info_list_free_buffered(&result, &guarded.row);
      deny_result_items = true;
      ok = database_info_list_lookup_crc_buffered(&result, cia, path_a,
            0x1005, 0x1006, DB_EXTRACT_SCAN_FIELDS, &guarded.row, 1);
      deny_result_items = false;
      check(!ok && !result.list && !result.count,
            "buffered CRC allocation failure", "query fallback, unused buffer");
      check(guarded.before == (uint32_t)0xa5a5a5a5
            && guarded.after == (uint32_t)0xa5a5a5a5,
            "buffered lookup stays within capacity", "row guards unchanged");
   }
   {
      unsigned i, correct = 0, owned, buffered;
      char detail[96];
      result_item_allocations = 0;
      count_result_items = true;
      for (i = 0; i < 1000; i++)
      {
         database_info_list_t crc, ser;
         bool a = database_info_list_lookup_crc(&crc, cia, path_a,
               0x1005, 0, DB_EXTRACT_SCAN_FIELDS);
         bool b = database_info_list_lookup_serial(&ser, sia, path_a,
               "Alpha-012", DB_EXTRACT_SCAN_FIELDS);
         if (a && b && crc.count == 1 && ser.count == 1)
            correct++;
         database_info_list_free(&crc);
         database_info_list_free(&ser);
      }
      count_result_items = false;
      owned = result_item_allocations;
      result_item_allocations = 0;
      count_result_items = true;
      for (i = 0; i < 1000; i++)
      {
         database_info_list_t crc, ser;
         database_info_t crc_row, ser_row;
         bool a = database_info_list_lookup_crc_buffered(&crc, cia, path_a,
               0x1005, 0, DB_EXTRACT_SCAN_FIELDS, &crc_row, 1);
         bool b = database_info_list_lookup_serial_buffered(&ser, sia, path_a,
               "Alpha-012", DB_EXTRACT_SCAN_FIELDS, &ser_row, 1);
         if (a && b && crc.count == 1 && ser.count == 1
               && crc.list == &crc_row && ser.list == &ser_row)
            correct++;
         database_info_list_free_buffered(&crc, &crc_row);
         database_info_list_free_buffered(&ser, &ser_row);
      }
      count_result_items = false;
      buffered = result_item_allocations;
      snprintf(detail, sizeof(detail), "%u results, %u owned vs %u buffered allocations",
            correct, owned, buffered);
      check(correct == 2000 && owned == 2000 && buffered == 0,
            "single hits use caller-owned records", detail);
   }
   {
      char path[1024];
      buf_t body;
      database_info_serial_index_t *idx;
      unsigned i;
      memset(&body, 0, sizeof(body));
      for (i = 0; i < 2; i++)
      {
         bfixmap(&body, 2);
         bfixstr(&body, "name"); bfixstr(&body, i ? "Second" : "First");
         bfixstr(&body, "serial"); bbin(&body, "SHARED", 6);
      }
      sprintf(path, "%s/buffered_serial.rdb", dir);
      idx = write_rdb(path, &body) ? serial_index_new(path, 0) : NULL;
      check(idx != NULL, "buffered serial fixture", "two records share one serial");
      if (idx)
      {
         database_info_list_t result;
         database_info_t rows[2];
         bool ok = database_info_list_lookup_serial_buffered(&result, idx, path,
               "SHARED", DB_EXTRACT_SCAN_FIELDS, rows, 1);
         check(ok && result.count == 2 && result.list != rows,
               "buffered serial grows to owned rows", "no truncation");
         database_info_list_free_buffered(&result, rows);
         ok = database_info_list_lookup_serial_buffered(&result, idx, path,
               "SHARED", DB_EXTRACT_SCAN_FIELDS, rows, 2);
         check(ok && result.count == 2 && result.list == rows
               && rows[0].name && !strcmp(rows[0].name, "First")
               && rows[1].name && !strcmp(rows[1].name, "Second"),
               "buffered serial uses full caller capacity", "file order");
         database_info_list_free_buffered(&result, rows);
      }
      database_info_serial_index_free(idx);
   }

   /* Correct pairing resolves. */
   crc_lookup(cia, path_a, 0x1005, got, sizeof(got));
   check(!strcmp(got, "Alpha 005"), "crc lookup, index matches database",
         got);
   crc_lookup(cib, path_b, 0x2007, got, sizeof(got));
   check(!strcmp(got, "Beta 007"), "crc lookup, other database", got);

   serial_lookup(sia, path_a, "Alpha-012", got, sizeof(got));
   check(!strcmp(got, "Alpha 012"), "serial lookup, index matches database",
         got);

   /* The scanner compares db_info->serial against the serial it read
    * off the disc, so that field has to survive extraction.  Every
    * shipped database stores serial as binary rather than string -
    * 27056 binary and 0 string in Sony - PlayStation 2 - and a type
    * check that accepted only RDT_STRING left it NULL, which silently
    * stopped every disc system matching while crc-based ones kept
    * working. */
   {
      database_info_list_t *l = database_info_list_new_serial(sia, path_a,
            "Alpha-012", DB_EXTRACT_SCAN_FIELDS);
      const char *got_serial = (l && l->count) ? l->list[0].serial : NULL;
      check(got_serial && !strcmp(got_serial, "Alpha-012"),
            "binary serial survives extraction",
            got_serial ? got_serial : "(NULL)");
      if (l) { database_info_list_free(l); free(l); }
   }

   /* Mismatched pairing must be refused, not answered.  Without the
    * check these return the other database's record, which is how the
    * scanner came to file content under the wrong system. */
   crc_lookup(cib, path_a, 0x2007, got, sizeof(got));
   check(!strcmp(got, "(refused)"),
         "crc lookup, index from another database", got);

   serial_lookup(sib, path_a, "Beta-012", got, sizeof(got));
   check(!strcmp(got, "(refused)"),
         "serial lookup, index from another database", got);

   /* A crc that only the other database holds must not resolve even
    * with the pairing correct. */
   crc_lookup(cia, path_a, 0x2007, got, sizeof(got));
   check(got[0] == '\0', "crc absent from this database",
         got[0] ? got : "no match");

   /* A budget too small to hold the table must yield nothing rather
    * than a short one: a partial index misses matches silently, which
    * is the failure the whole fallback design exists to avoid. */
   {
      database_info_crc_index_t *tiny =
         crc_index_new(path_a, 64);
      check(tiny == NULL, "index refused when over budget",
            tiny ? "built anyway" : "refused");
      database_info_crc_index_free(tiny);
   }
   {
      database_info_crc_index_t *ample =
         crc_index_new(path_a, 1024 * 1024);
      char tmp[256];
      check(ample != NULL, "index built when within budget",
            ample ? "built" : "refused");
      if (ample)
      {
         crc_lookup(ample, path_a, 0x1005, tmp, sizeof(tmp));
         check(!strcmp(tmp, "Alpha 005"), "budgeted index still complete",
               tmp);
         check(database_info_crc_index_bytes(ample) > 0,
               "index reports its size",
               database_info_crc_index_bytes(ample) ? "non-zero" : "zero");
      }
      database_info_crc_index_free(ample);
   }

   /* A database view read a record at a time, yielding between every
    * other one, is the list the one-shot read gives: the names-only
    * browse and a query alike. */
   {
      static const char *queries[] = { NULL, "{'name':'Alpha 007'}",
         "{'name':'nothing'}" };
      unsigned q;
      for (q = 0; q < sizeof(queries) / sizeof(queries[0]); q++)
      {
         database_info_list_t *one = database_info_list_new(path_a,
               queries[q]);
         database_info_list_t *got_list = NULL;
         database_info_list_read_t *r = database_info_list_read_begin(
               path_a, queries[q], 0);
         unsigned steps = 0;
         int rr = -1;
         bool same;
         char detail[96];
         budget_flip = false;
         while (r && !(rr = database_info_list_read_step(r,
               flip_budget, NULL)))
            steps++;
         if (r && rr > 0)
            got_list = database_info_list_read_end(r);
         else
            database_info_list_read_abort(r);
         same = one && got_list && one->count == got_list->count;
         if (same)
         {
            size_t i;
            for (i = 0; i < one->count; i++)
               if (strcmp(one->list[i].name ? one->list[i].name : "",
                     got_list->list[i].name ? got_list->list[i].name : ""))
                  same = false;
         }
         snprintf(detail, sizeof(detail), "%u records, %u steps",
               got_list ? (unsigned)got_list->count : 0, steps);
         check(same && steps > 10,
               queries[q] ? "stepped read, query" : "stepped read, names",
               detail);
         if (one) { database_info_list_free(one); free(one); }
         if (got_list) { database_info_list_free(got_list); free(got_list); }
      }
      /* More records than the read first has room for: it grows, and
       * the records read are the one-shot read's, every field of them
       * set (valgrind's memcheck reads them all freeing the lists) */
      {
         static const char *grow_queries[] = { NULL,
            "{'name':glob('Sized*')}" };
         char grow_path[1024];
         sprintf(grow_path, "%s/grow.rdb", dir);
         if (write_db_sizes(grow_path, 600, 7, 19))
         {
            for (q = 0; q < 2; q++)
            {
               database_info_list_t *one = database_info_list_new(
                     grow_path, grow_queries[q]);
               database_info_list_t *got_list = NULL;
               database_info_list_read_t *r = database_info_list_read_begin(
                     grow_path, grow_queries[q], 0);
               int rr = -1;
               bool same;
               char detail[96];
               budget_flip = false;
               while (r && !(rr = database_info_list_read_step(r,
                     flip_budget, NULL)))
                  ;
               if (r && rr > 0)
                  got_list = database_info_list_read_end(r);
               else
                  database_info_list_read_abort(r);
               same = one && got_list && one->count == got_list->count
                  && one->count == 600;
               if (same)
               {
                  size_t i;
                  for (i = 0; i < one->count; i++)
                     if (     strcmp(one->list[i].name ? one->list[i].name : "",
                                 got_list->list[i].name ? got_list->list[i].name : "")
                           || one->list[i].size != got_list->list[i].size
                           || one->list[i].crc32 != got_list->list[i].crc32
                           || one->list[i].serial || got_list->list[i].serial)
                        same = false;
               }
               snprintf(detail, sizeof(detail), "%u records",
                     got_list ? (unsigned)got_list->count : 0);
               check(same, grow_queries[q] ? "stepped read grows, query"
                     : "stepped read grows, names", detail);
               if (one) { database_info_list_free(one); free(one); }
               if (got_list) { database_info_list_free(got_list); free(got_list); }
            }
         }
         else
            check(false, "stepped read grows", "fixture");
      }
      /* Abandoned part way: freed, nothing leaks (LSan) */
      {
         database_info_list_read_t *r = database_info_list_read_begin(
               path_a, NULL, 0);
         budget_flip = false;
         check(r && !database_info_list_read_step(r, flip_budget, NULL),
               "stepped read stops part way", r ? "yes" : "no read");
         database_info_list_read_abort(r);
      }
   }

   /* The string-field read gives each record the name the whole
    * record's read gave, odd records included, and ends the same way:
    * at the end, and on a database cut short at every byte past its
    * header */
   {
      char names_path[1024], cut_path[1024];
      sprintf(names_path, "%s/names.rdb", dir);
      sprintf(cut_path, "%s/names_cut.rdb", dir);
      if (write_db_names(names_path))
      {
         char *a = read_names(names_path, true);
         char *b = read_names(names_path, false);
         unsigned cuts = 0, same_cuts = 0;
         FILE *f;
         long size = 0;
         char *whole = NULL;
         check(compact_names_match(names_path), "compact browse names", "odd records");
         check(a && b && !strcmp(a, b) && strstr(a,
                  "Plain\nAfter crc\n-\nSecond\n-\nTyped later\n"
                  "After int key\n-\nNested\nLLLL")
               && strstr(a, "L\nAb\n0123456789012345678901234567890123456789"
                  "\n-\n-\nAfter long key\nLast\nend eof"),
               "string-field read, odd records", a && strstr(a, "Plain")
               ? "same names" : "differ");
         free(a);
         free(b);
         if ((f = fopen(names_path, "rb")))
         {
            fseek(f, 0, SEEK_END);
            size = ftell(f);
            fseek(f, 0, SEEK_SET);
            if (     (whole = (char*)malloc((size_t)size))
                  && fread(whole, 1, (size_t)size, f) != (size_t)size)
            {
               free(whole);
               whole = NULL;
            }
            fclose(f);
         }
         /* Cut inside the records (the header still points at the
          * metadata, which is gone: the reads must stop, not run on) */
         if (whole)
         {
            long c;
            for (c = 17; c < size - 8; c++)
            {
               FILE *g = fopen(cut_path, "wb");
               if (!g)
                  break;
               fwrite(whole, 1, (size_t)c, g);
               fclose(g);
               a = read_names(cut_path, true);
               b = read_names(cut_path, false);
               cuts++;
               if (a && b && !strcmp(a, b))
                  same_cuts++;
               else if (same_cuts + 1 == cuts)
                  printf("        cut at %ld:\n%s\n--- whole read:\n%s\n", c,
                        a ? a : "", b ? b : "");
               free(a);
               free(b);
            }
            free(whole);
         }
         {
            char detail[64];
            snprintf(detail, sizeof(detail), "%u of %u cuts", same_cuts, cuts);
            check(cuts && same_cuts == cuts, "string-field read, cut short",
                  detail);
         }
      }
      else
         check(false, "string-field read", "fixture");
      /* Records across many of the reader's 64 KiB windows */
      sprintf(names_path, "%s/names_big.rdb", dir);
      if (write_db_sizes(names_path, 8000, 7, 19))
      {
         char *a = read_names(names_path, true);
         char *b = read_names(names_path, false);
         check(compact_names_match(names_path), "compact browse names", "8000 records");
         check(a && b && !strcmp(a, b) && strstr(a, "Sized 7999\nend eof"),
               "string-field read, across windows", "8000 records");
         free(a);
         free(b);
      }
      else
         check(false, "string-field read, across windows", "fixture");
   }

   /* Fixed points on both sides of a swap retain their records
    * and consume their order entries just like moved rows. */
   {
      size_t order[6], i;
      database_info_list_t *list = reorder_fixture(6, order, 7);
      database_info_reorder_t r;
      const size_t want[] = {0, 4, 2, 3, 1, 5};
      bool ok;
      memcpy(order, want, sizeof(order));
      memset(&r, 0, sizeof(r));
      ok = database_info_list_reorder_step(list, &r, order,
            sizeof(size_t), reorder_never, NULL);
      for (i = 0; i < 6; i++)
         if (order[i] != (size_t)-1 ||
               reorder_name_index(&list->list[i]) != (int)want[i])
            ok = false;
      check(ok, "sparse reorder consumes every index", "one swap");
      database_info_list_free(list);
      free(list);
   }

   /* Records moved into a sorted order a batch of moves at a time end
    * in that order; stopped at any point and abandoned, every record is
    * in the list exactly once (and ASan sees each freed once) */
   {
      size_t n = 3000, i, *order = (size_t*)malloc(n * sizeof(size_t));
      size_t *want = (size_t*)malloc(n * sizeof(size_t));
      unsigned steps = 0, stops, bad_abort = 0;
      bool in_order = true;
      database_info_list_t *list = reorder_fixture(n, order, 7);
      database_info_reorder_t r;
      memcpy(want, order, n * sizeof(size_t));
      memset(&r, 0, sizeof(r));
      while (!database_info_list_reorder_step(list, &r, order,
               sizeof(size_t), reorder_never, NULL))
         steps++;
      for (i = 0; i < n; i++)
         if (reorder_name_index(&list->list[i]) != (int)want[i])
            in_order = false;
      {
         char detail[64];
         snprintf(detail, sizeof(detail), "%u records, %u steps",
               (unsigned)n, steps);
         check(in_order && steps > 10, "records reordered in steps", detail);
      }
      database_info_list_free(list);
      free(list);
      for (stops = 1; stops < steps; stops += 1 + stops / 4)
      {
         unsigned k;
         unsigned char *seen = (unsigned char*)calloc(n, 1);
         list = reorder_fixture(n, order, 7);
         memset(&r, 0, sizeof(r));
         for (k = 0; k < stops; k++)
            database_info_list_reorder_step(list, &r, order,
                  sizeof(size_t), reorder_never, NULL);
         database_info_list_reorder_abort(list, &r);
         for (i = 0; i < n; i++)
         {
            int x = reorder_name_index(&list->list[i]);
            if (x < 0 || (size_t)x >= n || seen[x]++)
               bad_abort++;
         }
         free(seen);
         database_info_list_free(list);
         free(list);
      }
      check(!bad_abort, "reorder abandoned part way", bad_abort
            ? "a record lost or twice" : "each record once");
      free(order);
      free(want);
   }

   /* A query walks each record's fields and reads only those it names;
    * the records it picks are the ones the query picks from the records
    * read whole: odd records, many records, and a database cut short */
   {
      static const char *rich_queries[] = { "{'developer':'Dev 07'}",
         "{'developer':'Dev 07','releaseyear':1997}",
         "{'releaseyear':1997,'developer':'Dev 07'}",
         "{'name':glob('Game Title 001*')}", "{'developer':'Nobody'}",
         "{'size':1500}", "{'crc':b'00000064'}" };
      /* Not a field the record names twice: there the walk has always
       * taken the first, the whole-record filter otherwise */
      static const char *odd_queries[] = { "{'name':'After int key'}",
         "{'name':'Nested'}", "{'name':glob('A*')}",
         "{'name':'Plain','size':300}", "{'size':300}", "{'v':'x'}",
         "{'tags':'x'}", "{'name':'After long key'}" };
      char rich_path[1024], odd_path[1024], cut_path[1024];
      unsigned qi, same = 0, total = 0;
      sprintf(rich_path, "%s/rich_q.rdb", dir);
      sprintf(odd_path, "%s/names.rdb", dir);
      sprintf(cut_path, "%s/rich_q_cut.rdb", dir);
      if (write_db_rich(rich_path, 3000) && write_db_names(odd_path))
      {
         for (qi = 0; qi < sizeof(rich_queries) / sizeof(*rich_queries); qi++)
         {
            char *a = read_query_names(rich_path, rich_queries[qi], true);
            char *b = read_query_names(rich_path, rich_queries[qi], false);
            total++;
            if (a && b && !strcmp(a, b))
               same++;
            else
               printf("        %s:\n%.200s\n--- whole read:\n%.200s\n",
                     rich_queries[qi], a ? a : "", b ? b : "");
            free(a);
            free(b);
         }
         for (qi = 0; qi < sizeof(odd_queries) / sizeof(*odd_queries); qi++)
         {
            char *a = read_query_names(odd_path, odd_queries[qi], true);
            char *b = read_query_names(odd_path, odd_queries[qi], false);
            total++;
            if (a && b && !strcmp(a, b))
               same++;
            else
               printf("        %s:\n%s\n--- whole read:\n%s\n",
                     odd_queries[qi], a ? a : "", b ? b : "");
            free(a);
            free(b);
         }
         /* Cut short every 37 octets through the first records */
         {
            FILE *f = fopen(rich_path, "rb");
            char *whole = (char*)malloc(16 + 37 * 300);
            size_t got = f ? fread(whole, 1, 16 + 37 * 300, f) : 0;
            size_t c;
            if (f)
               fclose(f);
            for (c = 17; c < got; c += 37)
            {
               FILE *g = fopen(cut_path, "wb");
               char *a, *b;
               if (!g)
                  break;
               fwrite(whole, 1, c, g);
               fclose(g);
               a = read_query_names(cut_path, "{'developer':'Dev 01'}", true);
               b = read_query_names(cut_path, "{'developer':'Dev 01'}", false);
               total++;
               if (a && b && !strcmp(a, b))
                  same++;
               else if (same + 1 == total)
                  printf("        cut at %u:\n%s\n--- whole read:\n%s\n",
                        (unsigned)c, a ? a : "", b ? b : "");
               free(a);
               free(b);
            }
            free(whole);
         }
         {
            char detail[64];
            snprintf(detail, sizeof(detail), "%u of %u", same, total);
            check(total > 300 && same == total,
                  "query field walk, same records", detail);
         }
      }
      else
         check(false, "query field walk", "fixture");
   }

   /* The index walk reports what each record holds: the first binary
    * crc and serial, string name and unsigned size, a key that is not a
    * string stepped over whole with its value, and a record that is not
    * a map ending the walk with an error */
   {
      static const char want_names[] =
         "@16 k s n5:Plain a-0\n"
         "@28 k01020304 s n9:After crc a300\n"
         "@63 k s n0: a-0\n"
         "@90 k s n11:Typed later a-0\n"
         "@115 k s n13:After int key a-0\n"
         "@155 k s n6:Nested a-0\n"
         "@490 k s n5:Ab a-0\n"
         "@502 k s n40:0123456789012345678901234567890123456789 a-0\n"
         "end -1 -1";
      char p1[1024], p2[1024];
      unsigned lines = 0;
      char *a, *q;
      bool names_ok, rich_ok;
      sprintf(p1, "%s/names.rdb", dir);
      sprintf(p2, "%s/rich_q.rdb", dir);
      a        = scan_lines(p1);
      names_ok = a && !strcmp(a, want_names);
      if (!names_ok)
         printf("        %s\n", a ? a : "");
      free(a);
      a = scan_lines(p2);
      for (q = a; q && (q = strchr(q, '\n')); q++)
         lines++;
      rich_ok = a && lines == 3000
         && !strncmp(a, "@16 k00000000 s534e532d41424345 n22:Game Title "
               "00000 (USA) a1000\n", 59)
         && strstr(a, "n22:Game Title 02999 (USA) a3999\nend 0 ");
      free(a);
      check(names_ok && rich_ok, "index walk, every field read",
            "odd records, 3000 records");
   }

   /* A crc lookup reads only the fields asked for from the record, in
    * place: they are what the query path fills from the record read
    * whole, every field and every mask alike */
   {
      static const unsigned masks[] = { DB_EXTRACT_SCAN_FIELDS,
         DB_EXTRACT_NAME, DB_EXTRACT_SIZE | DB_EXTRACT_MD5,
         DB_EXTRACT_NAME | DB_EXTRACT_CRC | DB_EXTRACT_SERIAL
            | DB_EXTRACT_SIZE | DB_EXTRACT_MD5 | DB_EXTRACT_SHA1
            | DB_EXTRACT_ROM_NAME | DB_EXTRACT_REGION };
      char fpath[1024];
      unsigned same = 0, total = 0, m, i;
      database_info_crc_index_t *fidx;
      sprintf(fpath, "%s/fields.rdb", dir);
      if (write_db_fields(fpath) && (fidx = crc_index_new(fpath, 0)))
      {
         field_string_copies = 0;
         track_field_strings = true;
         for (m = 0; m < sizeof(masks) / sizeof(*masks); m++)
            for (i = 0; i < 8; i++)
            {
               char q[64], a[512], b[512];
               database_info_list_t *x;
               database_info_list_t *y;
               /* The query reader keeps first duplicates, checked below. */
               if (i == 6)
                  continue;
               x = database_info_list_new_crc(fidx,
                     fpath, 0xF1E1D000u + i, 0, masks[m]);
               snprintf(q, sizeof(q), "{'crc':b'%08X'}", 0xF1E1D000u + i);
               y = database_info_list_new_filtered(fpath, q, masks[m]);
               a[0] = b[0] = '\0';
               if (x && x->count == 1)
                  fields_line(&x->list[0], a, sizeof(a));
               if (y && y->count == 1)
                  fields_line(&y->list[0], b, sizeof(b));
               total++;
               if (*a && !strcmp(a, b))
                  same++;
               else
                  printf("        mask %x record %u:\n        %s\n        %s\n",
                        masks[m], i, a, b);
               if (x) { database_info_list_free(x); free(x); }
               if (y) { database_info_list_free(y); free(y); }
            }
         {
            database_info_list_t *all = database_info_list_new(fpath, "{}");
            check(all && all->count == 8 && all->list[6].name
                  && !strcmp(all->list[6].name, "First Name")
                  && all->list[6].serial && !strcmp(all->list[6].serial, "FIRST-SERIAL")
                  && all->list[7].name && !strcmp(all->list[7].name, "Label")
                  && all->list[7].serial && !strcmp(all->list[7].serial, "EMBED"),
                  "transferred strings outlive records", "repeated keys and embedded NULs");
            if (all) { database_info_list_free(all); free(all); }
            all = database_info_list_new_crc(fidx, fpath, 0xF1E1D006u, 0,
                  DB_EXTRACT_SCAN_FIELDS);
            check(all && all->count == 1 && all->list[0].name
                  && !strcmp(all->list[0].name, "Last Name")
                  && all->list[0].serial && !strcmp(all->list[0].serial, "LAST-SERIAL"),
                  "indexed duplicate fields retain reader order", "last nonempty value");
            if (all) { database_info_list_free(all); free(all); }
         }
         track_field_strings = false;
         check(field_string_copies == 0, "record text buffers transfer without strdup",
               "filtered, indexed and full reads");
         database_info_crc_index_free(fidx);
      }
      {
         char detail[64];
         snprintf(detail, sizeof(detail), "%u of %u", same, total);
         check(total == 28 && same == total, "crc lookup fills as the query",
               detail);
      }
   }

   {
      char path[1024], detail[96];
      database_info_crc_index_t *ci = NULL;
      database_info_serial_index_t *si = NULL;
      unsigned i, correct = 0;
      sprintf(path, "%s/transfer.rdb", dir);
      if (write_db(path, "Transfer", 0x7A000000u, 1000))
      {
         ci = crc_index_new(path, 0);
         si = serial_index_new(path, 0);
      }
      field_string_copies = 0;
      track_field_strings = true;
      if (ci && si)
      {
         for (i = 0; i < 1000; i++)
         {
            char name[64], serial[64];
            database_info_list_t *crc, *ser;
            sprintf(name, "Transfer %03u", i);
            sprintf(serial, "Transfer-%03u", i);
            crc = database_info_list_new_crc(ci, path, 0x7A000000u + i,
                  0, DB_EXTRACT_SCAN_FIELDS);
            ser = database_info_list_new_serial(si, path, serial,
                  DB_EXTRACT_SCAN_FIELDS);
            if (crc && ser && crc->count == 1 && ser->count == 1
                  && crc->list[0].name && ser->list[0].name
                  && !strcmp(crc->list[0].name, name) && !strcmp(ser->list[0].name, name)
                  && crc->list[0].serial && ser->list[0].serial
                  && !strcmp(crc->list[0].serial, serial)
                  && !strcmp(ser->list[0].serial, serial))
               correct++;
            if (crc) { database_info_list_free(crc); free(crc); }
            if (ser) { database_info_list_free(ser); free(ser); }
         }
         {
            database_info_list_t *all = database_info_list_new_filtered(path,
                  "{}", DB_EXTRACT_SCAN_FIELDS);
            if (all && all->count == 1000)
               correct++;
            if (all) { database_info_list_free(all); free(all); }
         }
      }
      track_field_strings = false;
      snprintf(detail, sizeof(detail), "%u results, %u text copies", correct,
            field_string_copies);
      check(correct == 1001 && field_string_copies == 0,
            "1000 records transfer text in each read path", detail);
      database_info_crc_index_free(ci);
      database_info_serial_index_free(si);
   }

   database_info_crc_index_free(cia);
   database_info_crc_index_free(cib);
   database_info_serial_index_free(sia);
   database_info_serial_index_free(sib);

   /* Both of these produced a size range narrower than the data, and a
    * range used to decide which databases to skip is a missed match
    * when it is too narrow rather than a slow scan. */
   {
      char  path[1024];
      int64_t lo = -1, hi = -1;
      database_info_crc_index_t *idx;
      char  detail[128];

      /* 20 records, sizes 100..290 by tens, except: index 7 has size 0,
       * and index 19 - which holds the largest size - has no crc. */
      sprintf(path, "%s/sizes.rdb", dir);
      if (!write_db_sizes(path, 20, 7, 19))
      {
         check(0, "size-range fixture written", "write failed");
      }
      else if (!(idx = crc_index_new(path, 0)))
      {
         check(0, "size-range index built", "no index");
      }
      else
      {
         int got = database_info_crc_index_size_range(idx, &lo, &hi);

         sprintf(detail, "[%ld, %ld]", (long)lo, (long)hi);
         check(got && hi == 290,
               "size range covers a record with no crc", detail);
         check(got && lo == 0,
               "a zero size does not truncate the range", detail);
         database_info_crc_index_free(idx);
      }
   }

   check_one_walk(dir, path_a);
   check_index_job(dir);
   check_index_job_edges(dir);
   check_archive_sizes(dir);
   check_setfp_index(dir);

   printf("\n%d checks, %d failures\n", checks, failures);
   return failures ? 1 : 0;
}
