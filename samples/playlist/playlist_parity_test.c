/* Parity oracle for playlist.c's read path (playlist_init /
 * playlist_read_file), compiled from the shipping translation unit.
 *
 * Purpose: pin the reader's observable behaviour BEFORE the
 * follow-up commits restructure it (callback driver to pull loop,
 * then a budgeted resumable parse).  Every lane asserts
 * hand-derived expectations against fixtures this test writes, so
 * a later behavioural drift fails here rather than in someone's
 * library:
 *
 *   json          - the full schema: every header meta field, the
 *                   scan record, and entries carrying every member
 *                   the handler accepts, including subsystem rom
 *                   arrays and runtime/last-played values; unknown
 *                   members (flat and nested) are skipped.
 *   json partial  - malformed JSON WARNS and keeps everything
 *                   parsed up to the error; playlist_init still
 *                   succeeds.  Only allocation failure fails the
 *                   read.  This surprising contract is exactly why
 *                   it is pinned.
 *   old format    - six-line entry groups followed by the metadata
 *                   block (default core, label display mode,
 *                   thumbnail modes, sort mode), Windows and Unix
 *                   line endings.
 *   compressed    - the same JSON document behind the RZIP
 *                   interface (transparent for uncompressed input,
 *                   decompressing for rzip files).
 *   missing file  - an absent playlist reads as an empty playlist,
 *                   successfully.
 *   capacity      - entries beyond config.capacity are dropped,
 *                   entries within it survive.
 *
 * No threads anywhere on this path, so the sanitizer sweep is
 * ASan+UBSan+LSan. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <boolean.h>
#include <streams/interface_stream.h>
#include <streams/file_stream.h>
#include <vfs/vfs_implementation.h>
#include <streams/rzip_stream.h>
#include <vfs/vfs.h>
#include <libretro.h>
#include <file/file_path.h>

#include "../../playlist.h"
#include "../../menu/menu_rows.h"
#include "../../verbosity.h"

/* ------------------------------------------------------------------ */
/* Stubs: the three externs playlist.c references outside the read    */
/* path (dedup matching and core association resolution; none run    */
/* during playlist_init).                                             */
/* ------------------------------------------------------------------ */

#include "../../core_info.h"
#include <compat/strl.h>
#include <rthreads/rthreads.h>

bool core_info_find(const char *core_path, core_info_t **core_info)
{
   (void)core_path;
   if (core_info)
      *core_info = NULL;
   return false;
}

bool core_info_core_file_id_is_equal(const char *core_path_a,
      const char *core_path_b)
{
   (void)core_path_a;
   (void)core_path_b;
   return false;
}

bool play_feature_delivery_enabled(void)
{
   return false;
}

/* verbosity.c console hooks (frontend driver not linked) */
void frontend_driver_attach_console(void) { }
void frontend_driver_detach_console(void) { }

/* ------------------------------------------------------------------ */

static char fixture_dir[256];
static unsigned failures = 0;
static bool count_lookup_malloc;
static bool deny_lookup_malloc;
static unsigned denied_lookup_malloc;
static bool deny_lookup_calloc;
static unsigned denied_lookup_calloc;
static unsigned lookup_calloc_calls;
static unsigned lookup_malloc_calls;

#define CHECK(cond, ...) \
   do { \
      if (!(cond)) \
      { \
         fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
         fprintf(stderr, __VA_ARGS__); \
         fprintf(stderr, "\n"); \
         failures++; \
      } \
   } while (0)

static char *slurp(const char *path, long *len);

static bool write_whole(const char *path, const char *data)
{
   FILE *f = fopen(path, "wb");
   if (!f)
      return false;
   if (data && *data)
      fwrite(data, 1, strlen(data), f);
   fclose(f);
   return true;
}

static void config_defaults(playlist_config_t *config, const char *path)
{
   memset(config, 0, sizeof(*config));
   config->capacity            = 512;
   config->old_format          = false;
   config->compress            = false;
   config->fuzzy_archive_match = false;
   config->autofix_paths       = false;
   playlist_config_set_path(config, path);
}

static bool streq(const char *a, const char *b)
{
   if (!a && !b)
      return true;
   if (!a || !b)
      return false;
   return strcmp(a, b) == 0;
}

/* ------------------------------------------------------------------ */
/* Fixtures                                                           */
/* ------------------------------------------------------------------ */

/* Every member the handler accepts, plus unknown members it must
 * skip (one flat, one nested object, one nested array). */
static const char json_full[] =
"{\n"
"  \"version\": \"1.5\",\n"
"  \"default_core_path\": \"/cores/core_a.so\",\n"
"  \"default_core_name\": \"Core A\",\n"
"  \"label_display_mode\": 2,\n"
"  \"right_thumbnail_mode\": 3,\n"
"  \"left_thumbnail_mode\": 2,\n"
"  \"thumbnail_match_mode\": 1,\n"
"  \"sort_mode\": 1,\n"
"  \"base_content_directory\": \"/games\",\n"
"  \"scan_content_dir\": \"/games/snes\",\n"
"  \"scan_file_exts\": \"sfc|smc\",\n"
"  \"scan_dat_file_path\": \"/dats/snes.dat\",\n"
"  \"scan_database_name\": \"Nintendo - SNES\",\n"
"  \"scan_search_recursively\": true,\n"
"  \"scan_search_archives\": false,\n"
"  \"scan_filter_dat_content\": true,\n"
"  \"scan_overwrite_playlist\": false,\n"
"  \"future_flat_member\": \"ignored\",\n"
"  \"future_object\": { \"nested\": [1, 2, {\"deep\": true}] },\n"
"  \"items\": [\n"
"    {\n"
"      \"path\": \"/games/snes/Game One.sfc\",\n"
"      \"label\": \"Game One\",\n"
"      \"core_path\": \"/cores/core_a.so\",\n"
"      \"core_name\": \"Core A\",\n"
"      \"crc32\": \"AABBCCDD|crc\",\n"
"      \"db_name\": \"Nintendo - SNES.lpl\",\n"
"      \"subsystem_ident\": \"sgb\",\n"
"      \"subsystem_name\": \"Super Game Boy\",\n"
"      \"subsystem_roms\": [ \"/games/snes/SGB.sfc\", \"/games/gb/Game.gb\" ],\n"
"      \"runtime_hours\": 12,\n"
"      \"runtime_minutes\": 34,\n"
"      \"runtime_seconds\": 56,\n"
"      \"last_played_year\": 2026,\n"
"      \"last_played_month\": 8,\n"
"      \"last_played_day\": 15,\n"
"      \"last_played_hour\": 1,\n"
"      \"last_played_minute\": 2,\n"
"      \"last_played_second\": 3,\n"
"      \"future_entry_member\": [ \"ignored\", { \"x\": 1 } ]\n"
"    },\n"
"    {\n"
"      \"path\": \"/games/snes/Game Two.sfc\",\n"
"      \"label\": \"\"\n"
"    },\n"
"    {\n"
"      \"label\": \"Pathless Entry\",\n"
"      \"core_name\": \"Core B\"\n"
"    }\n"
"  ]\n"
"}\n";

/* The same document, truncated mid-entry: everything before the
 * cut must survive, and playlist_init must still succeed. */
static const char json_truncated[] =
"{\n"
"  \"version\": \"1.5\",\n"
"  \"default_core_path\": \"/cores/core_a.so\",\n"
"  \"default_core_name\": \"Core A\",\n"
"  \"items\": [\n"
"    {\n"
"      \"path\": \"/games/snes/Game One.sfc\",\n"
"      \"label\": \"Game One\"\n"
"    },\n"
"    {\n"
"      \"path\": \"/games/snes/Game Two.sfc\",\n"
"      \"lab";

/* Old format: six lines per entry, then the metadata block the
 * old writer appends.  Mixed line endings on purpose. */
static const char old_format[] =
"/games/md/Alpha.md\r\n"
"Alpha\r\n"
"/cores/core_md.so\r\n"
"Core MD\r\n"
"11223344|crc\r\n"
"Sega - Mega Drive.lpl\r\n"
"/games/md/Beta.md\n"
"Beta\n"
"DETECT\n"
"DETECT\n"
"00000000|crc\n"
"Sega - Mega Drive.lpl\n"
"default_core_path = \"/cores/core_md.so\"\n"
"default_core_name = \"Core MD\"\n"
"label_display_mode = \"1\"\n"
"thumbnail_mode = \"2|3\"\n"
"sort_mode = \"1\"\n";

/* ------------------------------------------------------------------ */
/* Lanes                                                              */
/* ------------------------------------------------------------------ */

static void check_json_full_contents(playlist_t *pl, const char *lane)
{
   const struct playlist_entry *e = NULL;

   CHECK(playlist_size(pl) == 3, "%s: size %u, wanted 3",
         lane, (unsigned)playlist_size(pl));

   CHECK(streq(playlist_get_default_core_path(pl), "/cores/core_a.so"),
         "%s: default_core_path", lane);
   CHECK(streq(playlist_get_default_core_name(pl), "Core A"),
         "%s: default_core_name", lane);
   CHECK(playlist_get_label_display_mode(pl) == LABEL_DISPLAY_MODE_REMOVE_BRACKETS,
         "%s: label_display_mode", lane);
   CHECK(playlist_get_thumbnail_mode(pl, PLAYLIST_THUMBNAIL_RIGHT)
            == PLAYLIST_THUMBNAIL_MODE_TITLE_SCREENS,
         "%s: right_thumbnail_mode", lane);
   CHECK(playlist_get_thumbnail_mode(pl, PLAYLIST_THUMBNAIL_LEFT)
            == PLAYLIST_THUMBNAIL_MODE_SCREENSHOTS,
         "%s: left_thumbnail_mode", lane);
   CHECK(playlist_get_sort_mode(pl) == PLAYLIST_SORT_MODE_ALPHABETICAL,
         "%s: sort_mode", lane);
   CHECK(streq(playlist_get_scan_content_dir(pl), "/games/snes"),
         "%s: scan_content_dir", lane);
   CHECK(streq(playlist_get_scan_file_exts(pl), "sfc|smc"),
         "%s: scan_file_exts", lane);
   CHECK(streq(playlist_get_scan_dat_file_path(pl), "/dats/snes.dat"),
         "%s: scan_dat_file_path", lane);

   playlist_get_index(pl, 0, &e);
   CHECK(e != NULL, "%s: entry 0 missing", lane);
   if (e)
   {
      CHECK(streq(e->path, "/games/snes/Game One.sfc"), "%s: e0 path", lane);
      CHECK(streq(e->label, "Game One"), "%s: e0 label", lane);
      CHECK(streq(e->core_path, "/cores/core_a.so"), "%s: e0 core_path", lane);
      CHECK(streq(e->core_name, "Core A"), "%s: e0 core_name", lane);
      CHECK(streq(e->crc32, "AABBCCDD|crc"), "%s: e0 crc32", lane);
      CHECK(streq(e->db_name, "Nintendo - SNES.lpl"), "%s: e0 db_name", lane);
      CHECK(streq(e->subsystem_ident, "sgb"), "%s: e0 subsystem_ident", lane);
      CHECK(streq(e->subsystem_name, "Super Game Boy"), "%s: e0 subsystem_name", lane);
      CHECK(e->subsystem_roms && e->subsystem_roms->size == 2
            && streq(subsystem_path_at(e->subsystem_roms, 0), "/games/snes/SGB.sfc")
            && streq(subsystem_path_at(e->subsystem_roms, 1), "/games/gb/Game.gb"),
            "%s: e0 subsystem_roms", lane);
      CHECK(PLAYLIST_RUNTIME_HOURS(e) == 12 && PLAYLIST_RUNTIME_MINUTES(e) == 34
            && PLAYLIST_RUNTIME_SECONDS(e) == 56, "%s: e0 runtime", lane);
      CHECK(PLAYLIST_LAST_PLAYED_YEAR(e) == 2026 && PLAYLIST_LAST_PLAYED_MONTH(e) == 8
            && PLAYLIST_LAST_PLAYED_DAY(e) == 15 && PLAYLIST_LAST_PLAYED_HOUR(e) == 1
            && PLAYLIST_LAST_PLAYED_MINUTE(e) == 2 && PLAYLIST_LAST_PLAYED_SECOND(e) == 3,
            "%s: e0 last_played", lane);
   }

   e = NULL;
   playlist_get_index(pl, 1, &e);
   CHECK(e && streq(e->path, "/games/snes/Game Two.sfc"),
         "%s: e1 path", lane);
   /* An empty JSON string value is treated as absent: no
    * allocation, member stays NULL.  Pinned as-is. */
   CHECK(e && !e->label, "%s: e1 empty label is NULL", lane);
   CHECK(e && !e->core_path && !e->crc32, "%s: e1 absent members", lane);

   e = NULL;
   playlist_get_index(pl, 2, &e);
   CHECK(e && !e->path && streq(e->label, "Pathless Entry")
         && streq(e->core_name, "Core B"),
         "%s: e2 pathless entry survives", lane);
}

static void lane_json_full(void)
{
   unsigned had = failures;
   char path[512];
   playlist_config_t config;
   playlist_t *pl = NULL;
   playlist_lend_t *original, *edited;
   struct playlist_entry update = {0};

   snprintf(path, sizeof(path), "%s/full.lpl", fixture_dir);
   CHECK(write_whole(path, json_full), "fixture write");
   config_defaults(&config, path);

   pl = playlist_init(&config);
   CHECK(pl != NULL, "json full: init failed");
   if (!pl)
      return;
   check_json_full_contents(pl, "json full");
   original = playlist_lend(pl);
   update.label = (char*)"Edited";
   playlist_update(pl, 0, &update);
   edited = playlist_lend(pl);
   playlist_free(pl);
   CHECK(original && original->count == 3 && !original->own
         && streq(original->rows[0].label, "Game One")
         && streq(original->rows[0].crc32, "AABBCCDD|crc")
         && !original->rows[1].label && !original->rows[2].path,
         "loaded snapshot survives edit and playlist teardown");
   CHECK(edited && edited->count == 3 && edited->own
         && streq(edited->rows[0].label, "Edited")
         && streq(edited->rows[0].core_path, "/cores/core_a.so")
         && streq(edited->rows[0].db_name, "Nintendo - SNES.lpl"),
         "edited snapshot keeps both copied and borrowed strings");
   playlist_lend_free(original);
   CHECK(edited && edited->count == 3
         && streq(edited->rows[0].path, "/games/snes/Game One.sfc"),
         "edited snapshot retains its own reference");
   playlist_lend_free(edited);
   if (failures == had)
      fprintf(stderr, "[pass] json full-schema lane\n");
}

static void lane_json_truncated(void)
{
   unsigned had = failures;
   char path[512];
   playlist_config_t config;
   playlist_t *pl = NULL;
   const struct playlist_entry *e = NULL;

   snprintf(path, sizeof(path), "%s/trunc.lpl", fixture_dir);
   CHECK(write_whole(path, json_truncated), "fixture write");
   config_defaults(&config, path);

   pl = playlist_init(&config);
   CHECK(pl != NULL,
         "truncated JSON must warn, keep partial data and succeed");
   if (!pl)
      return;
   CHECK(streq(playlist_get_default_core_path(pl), "/cores/core_a.so"),
         "truncated: header meta before the cut survives");
   CHECK(playlist_size(pl) >= 1, "truncated: first entry survives");
   playlist_get_index(pl, 0, &e);
   CHECK(e && streq(e->path, "/games/snes/Game One.sfc")
         && streq(e->label, "Game One"),
         "truncated: entry 0 contents");
   {
      /* What could not be read is not lost with the next write */
      long len, bad_len;
      char bad_path[520];
      char *doc, *bad;
      struct playlist_entry entry = {0};
      entry.path      = (char*)"/games/new.bin";
      entry.core_path = (char*)"DETECT";
      entry.core_name = (char*)"DETECT";
      snprintf(bad_path, sizeof(bad_path), "%s.bad", path);
      playlist_push(pl, &entry);
      playlist_write_file(pl);
      bad = slurp(bad_path, &bad_len);
      CHECK(bad && streq(bad, json_truncated), "truncated: kept beside it");
      free(bad);
      /* one that is whole now is not kept again */
      remove(bad_path);
      entry.path      = (char*)"/games/new2.bin";
      playlist_push(pl, &entry);
      playlist_write_file(pl);
      CHECK(!path_is_valid(bad_path), "truncated: kept once");
      doc = slurp(path, &len);
      CHECK(doc && strstr(doc, "new.bin") && strstr(doc, "new2.bin")
            && strstr(doc, "Game One"), "truncated: written with the rest");
      free(doc);
   }
   playlist_free(pl);
   if (failures == had)
      fprintf(stderr, "[pass] json truncated lane\n");
}

static void lane_old_format(void)
{
   unsigned had = failures;
   char path[512];
   playlist_config_t config;
   playlist_t *pl = NULL;
   const struct playlist_entry *e = NULL;

   snprintf(path, sizeof(path), "%s/old.lpl", fixture_dir);
   CHECK(write_whole(path, old_format), "fixture write");
   config_defaults(&config, path);

   pl = playlist_init(&config);
   CHECK(pl != NULL, "old format: init failed");
   if (!pl)
      return;
   CHECK(playlist_size(pl) == 2, "old format: size %u, wanted 2",
         (unsigned)playlist_size(pl));

   playlist_get_index(pl, 0, &e);
   CHECK(e && streq(e->path, "/games/md/Alpha.md")
         && streq(e->label, "Alpha")
         && streq(e->core_path, "/cores/core_md.so")
         && streq(e->core_name, "Core MD")
         && streq(e->crc32, "11223344|crc")
         && streq(e->db_name, "Sega - Mega Drive.lpl"),
         "old format: entry 0 (CRLF endings)");

   e = NULL;
   playlist_get_index(pl, 1, &e);
   CHECK(e && streq(e->path, "/games/md/Beta.md")
         && streq(e->core_path, "DETECT"),
         "old format: entry 1 (LF endings)");

   CHECK(streq(playlist_get_default_core_path(pl), "/cores/core_md.so")
         && streq(playlist_get_default_core_name(pl), "Core MD"),
         "old format: default core metadata");
   CHECK(playlist_get_label_display_mode(pl)
            == LABEL_DISPLAY_MODE_REMOVE_PARENTHESES,
         "old format: label_display_mode 1");
   CHECK(playlist_get_thumbnail_mode(pl, PLAYLIST_THUMBNAIL_RIGHT)
            == PLAYLIST_THUMBNAIL_MODE_SCREENSHOTS
         && playlist_get_thumbnail_mode(pl, PLAYLIST_THUMBNAIL_LEFT)
            == PLAYLIST_THUMBNAIL_MODE_TITLE_SCREENS,
         "old format: thumbnail_mode \"2|3\" is right|left");
   CHECK(playlist_get_sort_mode(pl) == PLAYLIST_SORT_MODE_ALPHABETICAL,
         "old format: sort_mode");
   playlist_free(pl);
   if (failures == had)
      fprintf(stderr, "[pass] old-format lane\n");
}

static void lane_compressed(void)
{
#if defined(HAVE_COMPRESSION)
   unsigned had = failures;
   char path[512];
   playlist_config_t config;
   playlist_t *pl       = NULL;
   intfstream_t *stream = NULL;

   snprintf(path, sizeof(path), "%s/comp.lpl", fixture_dir);

   /* Write the full-schema document through the RZIP writer, so the
    * on-disk bytes are an actual rzip container. */
   stream = intfstream_open_rzip_file(path, RETRO_VFS_FILE_ACCESS_WRITE);
   CHECK(stream != NULL, "rzip open for write");
   if (!stream)
      return;
   CHECK(intfstream_write(stream, json_full,
         (int64_t)strlen(json_full)) == (int64_t)strlen(json_full),
         "rzip write");
   intfstream_close(stream);
   free(stream);

   config_defaults(&config, path);
   pl = playlist_init(&config);
   CHECK(pl != NULL, "compressed: init failed");
   if (!pl)
      return;
   check_json_full_contents(pl, "compressed");
   playlist_free(pl);
   if (failures == had)
      fprintf(stderr, "[pass] compressed lane\n");
#else
   fprintf(stderr, "[skip] compressed lane (no HAVE_COMPRESSION)\n");
#endif
}

static void lane_missing(void)
{
   unsigned had = failures;
   char path[512];
   playlist_config_t config;
   playlist_t *pl = NULL;

   snprintf(path, sizeof(path), "%s/does_not_exist.lpl", fixture_dir);
   config_defaults(&config, path);

   pl = playlist_init(&config);
   CHECK(pl != NULL, "missing file must init an empty playlist");
   CHECK(pl && playlist_size(pl) == 0, "missing file: size 0");
   playlist_free(pl);
   if (failures == had)
      fprintf(stderr, "[pass] missing-file lane\n");
}

static void lane_capacity(void)
{
   unsigned had = failures;
   char path[512];
   char *doc = NULL;
   size_t doc_cap = 64 * 1024;
   size_t _len = 0;
   unsigned i;
   playlist_config_t config;
   playlist_t *pl = NULL;
   const struct playlist_entry *e = NULL;

   if (!(doc = (char*)malloc(doc_cap)))
   {
      CHECK(false, "capacity: doc alloc");
      return;
   }

   _len += (size_t)snprintf(doc + _len, doc_cap - _len,
         "{\n  \"version\": \"1.5\",\n  \"items\": [\n");
   for (i = 0; i < 8; i++)
      _len += (size_t)snprintf(doc + _len, doc_cap - _len,
            "    { \"path\": \"/games/cap/%02u.bin\", \"label\": \"L%02u\" }%s\n",
            i, i, (i < 7) ? "," : "");
   _len += (size_t)snprintf(doc + _len, doc_cap - _len, "  ]\n}\n");

   snprintf(path, sizeof(path), "%s/cap.lpl", fixture_dir);
   CHECK(write_whole(path, doc), "fixture write");
   free(doc);

   config_defaults(&config, path);
   config.capacity = 5;

   pl = playlist_init(&config);
   CHECK(pl != NULL, "capacity: init failed");
   if (!pl)
      return;
   CHECK(playlist_size(pl) == 5, "capacity: size %u, wanted 5",
         (unsigned)playlist_size(pl));
   playlist_get_index(pl, 4, &e);
   CHECK(e && streq(e->path, "/games/cap/04.bin"),
         "capacity: last surviving entry is the fifth");
   playlist_free(pl);
   if (failures == had)
      fprintf(stderr, "[pass] capacity lane\n");
}


/* The settings after the entries are read, and written back, whether or
 * not there are more entries than are kept */
static void lane_old_format_settings(void)
{
   unsigned had = failures;
   unsigned entries;

   for (entries = 3; entries < 9; entries += 2)
   {
      unsigned i, pass;
      char path[512];
      playlist_config_t config;
      FILE *f;

      snprintf(path, sizeof(path), "%s/oldset.lpl", fixture_dir);
      if (!(f = fopen(path, "wb")))
      {
         CHECK(false, "old settings: fixture");
         return;
      }
      for (i = 0; i < entries; i++)
         fprintf(f, "/games/%u.bin\nL%u\nDETECT\nDETECT\n0|crc\nx.lpl\n", i, i);
      fputs("default_core_path = \"/cores/a.so\"\n"
            "default_core_name = \"Core A\"\n"
            "label_display_mode = \"3\"\n"
            "thumbnail_mode = \"2|3\"\n"
            "sort_mode = \"2\" view_sort_mode = \"1\" view_group_mode = \"1\""
            " thumbnail_match_mode = \"1\"\n", f);
      fclose(f);

      config_defaults(&config, path);
      config.capacity   = 5;
      config.old_format = true;
      for (pass = 0; pass < 2; pass++)
      {
         struct playlist_entry entry = {0};
         playlist_t *pl              = playlist_init(&config);
         CHECK(pl != NULL, "old settings: init failed");
         if (!pl)
            return;
         CHECK(playlist_size(pl) == (entries + pass > 5 ? 5 : entries + pass),
               "old settings, %u: size %u", entries,
               (unsigned)playlist_size(pl));
         CHECK(   streq(playlist_get_default_core_path(pl), "/cores/a.so")
               && streq(playlist_get_default_core_name(pl), "Core A"),
               "old settings, %u: default core", entries);
         CHECK(playlist_get_label_display_mode(pl) == 3,
               "old settings, %u: labels", entries);
         CHECK(   playlist_get_thumbnail_mode(pl, PLAYLIST_THUMBNAIL_RIGHT) == 2
               && playlist_get_thumbnail_mode(pl, PLAYLIST_THUMBNAIL_LEFT) == 3
               && playlist_thumbnail_match_with_filename(pl),
               "old settings, %u: thumbnails", entries);
         CHECK(   playlist_get_sort_mode(pl) == PLAYLIST_SORT_MODE_OFF
               && playlist_get_view_sort_mode(pl) == 1
               && playlist_get_view_group_mode(pl) == 1,
               "old settings, %u: order", entries);
         entry.path      = (char*)"/games/new.bin";
         entry.core_path = (char*)"DETECT";
         entry.core_name = (char*)"DETECT";
         playlist_push(pl, &entry);
         playlist_write_file(pl);
         playlist_free(pl);
      }
   }
   if (failures == had)
      fprintf(stderr, "[pass] old-format settings lane\n");
}

/* With portable paths, a file of the old format, which cannot record the
 * directory, is not written by being read; one of the new format is, once */
static void lane_portable_read(void)
{
   unsigned had = failures;
   unsigned old;

   for (old = 0; old < 2; old++)
   {
      unsigned pass;
      long before, after;
      char path[512];
      playlist_config_t config;

      snprintf(path, sizeof(path), "%s/port%u.lpl", fixture_dir, old);
      CHECK(write_whole(path, old ? old_format
               : "{\"version\":\"1.5\",\"items\":[{\"path\":\"/games/a.bin\"}]}"),
            "fixture write");
      config_defaults(&config, path);
      config.old_format = old != 0;
      playlist_config_set_base_content_directory(&config, "/games");
      for (pass = 0; pass < 2; pass++)
      {
         char *a = slurp(path, &before);
         playlist_t *pl = playlist_init(&config);
         char *b = slurp(path, &after);
         bool same = a && b && before == after && !memcmp(a, b, (size_t)after);
         CHECK(pl != NULL, "portable: init failed");
         CHECK(same == (old || pass), "portable, %s, read %u: %s",
               old ? "old" : "new", pass, same ? "not written" : "written");
         playlist_free(pl);
         free(a);
         free(b);
      }
   }
   if (failures == had)
      fprintf(stderr, "[pass] portable read lane\n");
}

/* No slot (-1) neither replaces one that is there nor is written */
static void lane_entry_slot(void)
{
   static const int slots[]  = { -1, 5, -1, 0, 7 };
   static const int wanted[] = { -1, 5,  5, 5, 7 };
   unsigned had = failures;
   unsigned i;
   char path[512];
   char num[32];
   playlist_config_t config;

   snprintf(path, sizeof(path), "%s/slot.lpl", fixture_dir);
   remove(path);
   config_defaults(&config, path);
   for (i = 0; i < ARRAY_SIZE(slots); i++)
   {
      long len;
      char *doc;
      struct playlist_entry entry   = {0};
      const struct playlist_entry *e = NULL;
      playlist_t *pl                = playlist_init(&config);
      CHECK(pl != NULL, "slot: init failed");
      if (!pl)
         return;
      entry.path      = (char*)"/games/one.bin";
      entry.core_path = (char*)"DETECT";
      entry.core_name = (char*)"DETECT";
      PLAYLIST_SET_ENTRY_SLOT(&entry, slots[i]);
      playlist_push(pl, &entry);
      playlist_get_index(pl, 0, &e);
      CHECK(e && PLAYLIST_ENTRY_SLOT(e) == wanted[i],
            "slot, launch %u: %d, wanted %d", i,
            e ? PLAYLIST_ENTRY_SLOT(e) : 0, wanted[i]);
      playlist_write_file(pl);
      playlist_free(pl);
      doc = slurp(path, &len);
      snprintf(num, sizeof(num), "\"entry_slot\": %d", wanted[i]);
      CHECK(doc && (wanted[i] > 0 ? strstr(doc, num) != NULL
               : strstr(doc, "entry_slot") == NULL),
            "slot, launch %u: the file", i);
      free(doc);
   }
   if (failures == had)
      fprintf(stderr, "[pass] entry slot lane\n");
}

/* ------------------------------------------------------------------ */
/* Budgeted lanes: the resumable API must produce byte-identical      */
/* playlists to the blocking path, yielding along the way.            */
/* ------------------------------------------------------------------ */

static bool budget_countdown(void *ud)
{
   int *k = (int*)ud;
   if (*k <= 0)
      return false;
   (*k)--;
   return true;
}

static char *big_fixture_doc(unsigned entries, const char *base_dir)
{
   size_t cap  = (size_t)entries * 160 + 512;
   char *doc   = (char*)malloc(cap);
   size_t _len = 0;
   unsigned i;

   if (!doc)
      return NULL;
   _len += (size_t)snprintf(doc + _len, cap - _len,
         "{\n  \"version\": \"1.5\",\n"
         "  \"base_content_directory\": \"%s\",\n"
         "  \"items\": [\n", base_dir);
   for (i = 0; i < entries; i++)
      _len += (size_t)snprintf(doc + _len, cap - _len,
            "    { \"path\": \"%s/dir%03u/game%05u.bin\","
            " \"label\": \"Game %05u\" }%s\n",
            base_dir, i % 251, i, i, (i + 1 < entries) ? "," : "");
   _len += (size_t)snprintf(doc + _len, cap - _len, "  ]\n}\n");
   return doc;
}

static void check_playlists_equal(playlist_t *a, playlist_t *b,
      const char *lane)
{
   size_t i, n = playlist_size(a);
   CHECK(n == playlist_size(b), "%s: sizes differ (%u vs %u)",
         lane, (unsigned)n, (unsigned)playlist_size(b));
   if (n != playlist_size(b))
      return;
   for (i = 0; i < n; i++)
   {
      const struct playlist_entry *ea = NULL;
      const struct playlist_entry *eb = NULL;
      playlist_get_index(a, i, &ea);
      playlist_get_index(b, i, &eb);
      if (!ea || !eb
            || !streq(ea->path, eb->path)
            || !streq(ea->label, eb->label))
      {
         CHECK(false, "%s: entry %u differs", lane, (unsigned)i);
         return;
      }
   }
   CHECK(streq(playlist_get_default_core_path(a),
               playlist_get_default_core_path(b)),
         "%s: default_core_path differs", lane);
}

static void lane_budgeted_json(void)
{
   char path[512];
   char *doc = NULL;
   playlist_config_t config;
   playlist_t *blocking = NULL;
   playlist_t *stepped  = NULL;
   playlist_parse_t *p  = NULL;
   unsigned had = failures;
   unsigned yields = 0;
   int r;

   if (!(doc = big_fixture_doc(5000, "/games")))
   {
      CHECK(false, "budgeted json: doc alloc");
      return;
   }
   snprintf(path, sizeof(path), "%s/big.lpl", fixture_dir);
   CHECK(write_whole(path, doc), "fixture write");
   free(doc);
   config_defaults(&config, path);
   config.capacity = 8192;

   blocking = playlist_init(&config);
   CHECK(blocking && playlist_size(blocking) == 5000,
         "budgeted json: blocking reference");

   p = playlist_parse_begin(&config);
   CHECK(p != NULL, "budgeted json: begin");
   for (;;)
   {
      int k = 4;   /* four event batches per slice */
      r = playlist_parse_step(p, budget_countdown, &k);
      if (r != 0)
         break;
      yields++;
   }
   CHECK(r == 1, "budgeted json: step result %d", r);
   stepped = playlist_parse_end(p);
   CHECK(stepped != NULL, "budgeted json: end");

   /* 5000 entries at ~14 events each vs 4*256-event slices: the
    * parse cannot possibly fit one slice. */
   CHECK(yields >= 10, "budgeted json: only %u yields", yields);

   if (blocking && stepped)
      check_playlists_equal(blocking, stepped, "budgeted json");

   playlist_free(blocking);
   playlist_free(stepped);
   if (failures == had)
      fprintf(stderr, "[pass] budgeted json lane (%u yields)\n", yields);
}

static void lane_budgeted_old_format(void)
{
   char path[512];
   playlist_config_t config;
   playlist_t *blocking = NULL;
   playlist_t *stepped  = NULL;
   playlist_parse_t *p  = NULL;
   unsigned had = failures;
   unsigned yields = 0;
   int r;

   snprintf(path, sizeof(path), "%s/old.lpl", fixture_dir);
   CHECK(write_whole(path, old_format), "fixture write");
   config_defaults(&config, path);

   blocking = playlist_init(&config);

   p = playlist_parse_begin(&config);
   CHECK(p != NULL, "budgeted old: begin");
   for (;;)
   {
      int k = 1;   /* one line group per slice */
      r = playlist_parse_step(p, budget_countdown, &k);
      if (r != 0)
         break;
      yields++;
   }
   CHECK(r == 1, "budgeted old: step result %d", r);
   stepped = playlist_parse_end(p);
   CHECK(stepped && blocking, "budgeted old: results");
   CHECK(yields >= 1, "budgeted old: no yields at group granularity");
   if (blocking && stepped)
      check_playlists_equal(blocking, stepped, "budgeted old");
   playlist_free(blocking);
   playlist_free(stepped);
   if (failures == had)
      fprintf(stderr, "[pass] budgeted old-format lane (%u yields)\n", yields);
}

static void lane_budgeted_autofix(void)
{
   char path[512];
   char *doc = NULL;
   playlist_config_t config;
   playlist_t *blocking = NULL;
   playlist_t *stepped  = NULL;
   playlist_parse_t *p  = NULL;
   const struct playlist_entry *e = NULL;
   unsigned had = failures;
   int r;

   if (!(doc = big_fixture_doc(600, "/games")))
   {
      CHECK(false, "autofix: doc alloc");
      return;
   }
   snprintf(path, sizeof(path), "%s/fix.lpl", fixture_dir);
   CHECK(write_whole(path, doc), "fixture write");

   config_defaults(&config, path);
   config.capacity      = 8192;
   config.autofix_paths = true;
   strlcpy_lit(config.base_content_directory, "/mnt/newgames",
         sizeof(config.base_content_directory));

   blocking = playlist_init(&config);
   CHECK(blocking && playlist_size(blocking) == 600,
         "autofix: blocking reference");
   playlist_get_index(blocking, 0, &e);
   /* the rest of the path in the local form, as autofix converts it */
   CHECK(e && e->path && strncmp(e->path, "/mnt/newgames", 13) == 0
         && (e->path[13] == '/'
#ifdef _WIN32
            || e->path[13] == '\\'
#endif
         ), "autofix: blocking rewrote paths (got \"%s\")",
         (e && e->path) ? e->path : "(null)");

   /* The fixture write above rewrote the file (autofix saves), so
    * regenerate it for the stepped run to see identical input. */
   CHECK(write_whole(path, doc), "fixture rewrite");
   free(doc);

   p = playlist_parse_begin(&config);
   CHECK(p != NULL, "autofix: begin");
   for (;;)
   {
      int k = 2;
      r = playlist_parse_step(p, budget_countdown, &k);
      if (r != 0)
         break;
   }
   CHECK(r == 1, "autofix: step result %d", r);
   stepped = playlist_parse_end(p);
   CHECK(stepped != NULL, "autofix: end");
   if (blocking && stepped)
      check_playlists_equal(blocking, stepped, "autofix");
   playlist_free(blocking);
   playlist_free(stepped);
   if (failures == had)
      fprintf(stderr, "[pass] budgeted autofix lane\n");
}

static void lane_abort_midway(void)
{
   char path[512];
   playlist_config_t config;
   playlist_parse_t *p = NULL;
   unsigned had = failures;
   int k;

   /* Reuse the big fixture from the budgeted lane. */
   snprintf(path, sizeof(path), "%s/big.lpl", fixture_dir);
   config_defaults(&config, path);
   config.capacity = 8192;

   p = playlist_parse_begin(&config);
   CHECK(p != NULL, "abort: begin");
   k = 2;
   CHECK(playlist_parse_step(p, budget_countdown, &k) == 0,
         "abort: expected a yield mid-parse");
   /* Abandon with entries staged and the parser mid-document: LSan
    * verifies nothing leaks. */
   playlist_parse_abort(p);

   /* Abort immediately after begin, and end-after-abort misuse
    * guards. */
   p = playlist_parse_begin(&config);
   CHECK(p != NULL, "abort: second begin");
   playlist_parse_abort(p);
   CHECK(playlist_parse_end(NULL) == NULL, "end(NULL)");
   CHECK(playlist_parse_step(NULL, NULL, NULL) == -1, "step(NULL)");
   if (failures == had)
      fprintf(stderr, "[pass] abort lane\n");
}


/* ------------------------------------------------------------------ */
/* Cache-reuse invariant.                                             */
/*                                                                    */
/* playlist_cached_is_reusable() decides whether the cached playlist  */
/* can stand in for a request by comparing the size recorded at read  */
/* time against path_get_size() now.  Whatever the read path records  */
/* must therefore be the ON-DISK size - which is not the same number  */
/* the stream reports for a compressed playlist, where rzip yields    */
/* the uncompressed size from its header.  Recording the wrong one    */
/* costs no correctness but defeats the cache completely: every menu  */
/* navigation would re-read and re-parse the file.                    */
/*                                                                    */
/* Observable via pointer identity: a reused cache returns the same   */
/* playlist object, a defeated one a freshly parsed object.           */
/* ------------------------------------------------------------------ */

static void check_cache_reuse(const char *path, bool compressed,
      const char *base_content_dir, const char *lane)
{
   playlist_config_t config;
   playlist_t *first  = NULL;
   playlist_t *second = NULL;

   config_defaults(&config, path);
   config.capacity = 8192;
   /* Match the on-disk format so the cached init does not rewrite
    * the file underneath the comparison, and the recorded base
    * content directory so reuse is not rejected before the size
    * comparison is even reached. */
   config.compress = compressed;
   playlist_config_set_base_content_directory(&config, base_content_dir);

   playlist_free_cached();

   CHECK(playlist_init_cached(&config), "%s: first cached init", lane);
   if (!(first = playlist_get_cached()))
   {
      CHECK(false, "%s: first cached playlist", lane);
      return;
   }

   /* Mark the cached object in memory only.  Pointer identity is
    * not a sound observable here - a re-parse frees the old
    * playlist and the allocator hands the same address straight
    * back - but a marker cannot survive a re-read from disk. */
   playlist_set_default_core_name(first, "CACHE_REUSE_SENTINEL");

   CHECK(playlist_init_cached(&config), "%s: second cached init", lane);
   second = playlist_get_cached();

   CHECK(second && streq(playlist_get_default_core_name(second),
            "CACHE_REUSE_SENTINEL"),
         "%s: cache was not reused - the size recorded at read time "
         "does not match path_get_size(), so every request re-parses",
         lane);

   playlist_free_cached();
}


/* A task on a worker writes the playlist file the menu has cached.
 * The writer leaves a note for the main thread rather than touching
 * the cached playlist, which the main thread frees and installs at
 * will; the main thread applies the note when it next asks the cache.
 * The worker's write keeps the file's size, so the note alone must
 * keep the cache from serving what is on disk no longer.  A stress
 * round follows: the worker rewrites while the main thread reuses and
 * frees the cache (under ASan, and TSan with SANITIZER=thread). */
struct cache_writer
{
   const char *path;
   unsigned    rounds;
};

static void cache_writer_name(const char *path, const char *name)
{
   playlist_config_t config;
   playlist_t *pl;
   config_defaults(&config, path);
   if (!(pl = playlist_init(&config)))
      return;
   playlist_set_default_core_name(pl, name);
   playlist_write_file(pl);
   playlist_free(pl);
}

static void cache_writer_run(void *arg)
{
   struct cache_writer *w = (struct cache_writer*)arg;
   unsigned i;
   for (i = 0; i < w->rounds; i++)
      cache_writer_name(w->path, (i & 1) ? "Core X" : "Core Y");
}

static void lane_cache_worker_write(void)
{
   char path[512];
   playlist_config_t config;
   struct cache_writer w;
   sthread_t *t;
   playlist_t *pl;
   unsigned had = failures;
   unsigned i;

   snprintf(path, sizeof(path), "%s/worker.lpl", fixture_dir);
   CHECK(write_whole(path, json_full), "worker lane: fixture write");
   /* the writer's own form, so every later write has its size */
   cache_writer_name(path, "Core Z");
   config_defaults(&config, path);

   playlist_free_cached();
   CHECK(playlist_init_cached(&config), "worker lane: cached init");
   pl = playlist_get_cached();
   CHECK(pl && streq(playlist_get_default_core_name(pl), "Core Z"),
         "worker lane: cached playlist");

   w.path   = path;
   w.rounds = 1;
   CHECK((t = sthread_create(cache_writer_run, &w)) != NULL,
         "worker lane: writer thread");
   if (t)
      sthread_join(t);

   CHECK(playlist_init_cached(&config), "worker lane: cached init after");
   pl = playlist_get_cached();
   CHECK(pl && streq(playlist_get_default_core_name(pl), "Core Y"),
         "worker lane: a same-size write from a worker was served "
         "from the stale cache");

   /* concurrent: the worker writes while the main thread reuses,
    * reads and frees */
   w.rounds = 200;
   if ((t = sthread_create(cache_writer_run, &w)))
   {
      for (i = 0; i < 400; i++)
      {
         /* Windows replaces the file with MoveFileExW, and an open
          * that meets it fails: that read is an empty playlist. */
         if (playlist_init_cached(&config) && (pl = playlist_get_cached()))
            CHECK(   playlist_get_default_core_name(pl) != NULL
#ifdef _WIN32
                  || !playlist_size(pl)
#endif
                  , "worker lane: stress read");
         if (i & 1)
            playlist_free_cached();
      }
      sthread_join(t);
   }
   CHECK(playlist_init_cached(&config), "worker lane: final init");
   pl = playlist_get_cached();
   /* the last of 200 writes, round 199, wrote "Core X" */
   CHECK(pl && streq(playlist_get_default_core_name(pl), "Core X"),
         "worker lane: the cache missed the worker's last write");
   playlist_free_cached();
   if (failures == had)
      fprintf(stderr, "[pass] worker-write cache lane\n");
}

/* The whole file, for comparing it before and after; caller frees. */
static char *slurp(const char *path, long *len)
{
   char *buf = NULL;
   FILE *f   = fopen(path, "rb");
   *len      = -1;
   if (!f)
      return NULL;
   if (     !fseek(f, 0, SEEK_END)
         && (*len = ftell(f)) >= 0
         && !fseek(f, 0, SEEK_SET)
         && (buf = (char*)malloc((size_t)*len + 1)))
   {
      if (fread(buf, 1, (size_t)*len, f) != (size_t)*len)
      {
         free(buf);
         buf = NULL;
      }
      else
         buf[*len] = '\0';
   }
   fclose(f);
   return buf;
}

static playlist_t *header_read(const playlist_config_t *config)
{
   playlist_parse_t *p = playlist_parse_begin_header(config);
   if (!p)
      return NULL;
   if (playlist_parse_step(p, NULL, NULL) < 0)
   {
      playlist_parse_abort(p);
      return NULL;
   }
   return playlist_parse_end(p);
}

/* playlist_parse_begin_header(): what comes ahead of the entries and
 * nothing after; under a moved base content directory the scan record
 * moves in memory while the file stays as it was; the result is never
 * written; the old format, which has no scan settings, reads empty. */
static void lane_header_only(void)
{
   char path[512];
   playlist_config_t config;
   playlist_t *pl;
   char *before, *after;
   long blen, alen;
   unsigned had = failures;

   snprintf(path, sizeof(path), "%s/header.lpl", fixture_dir);
   CHECK(write_whole(path, json_full), "header lane: fixture write");
   config_defaults(&config, path);

   pl = header_read(&config);
   CHECK(pl != NULL, "header lane: read");
   if (pl)
   {
      CHECK(playlist_size(pl) == 0, "header lane: %u entries read",
            (unsigned)playlist_size(pl));
      CHECK(streq(playlist_get_default_core_name(pl), "Core A"),
            "header lane: default core name");
      CHECK(streq(playlist_get_scan_content_dir(pl), "/games/snes"),
            "header lane: scan content dir");
      playlist_free(pl);
   }

   /* a base moved since the save: autofix's move, in memory only */
   before = slurp(path, &blen);
   playlist_config_set_base_content_directory(&config, "/moved");
   pl = header_read(&config);
   /* the suffix in the local form, as autofix converts it */
   CHECK(pl && streq(playlist_get_scan_content_dir(pl),
#ifdef _WIN32
            "/moved\\snes"
#else
            "/moved/snes"
#endif
            ), "header lane: scan content dir under the moved base");
   if (pl)
   {
      /* and never written, even when asked */
      playlist_set_default_core_name(pl, "Core Changed");
      playlist_write_file(pl);
      playlist_free(pl);
   }
   after = slurp(path, &alen);
   CHECK(before && after && blen == alen && !memcmp(before, after, (size_t)blen),
         "header lane: the file changed under a header read");
   free(before);
   free(after);

   CHECK(write_whole(path, old_format), "header lane: old format write");
   config_defaults(&config, path);
   pl = header_read(&config);
   CHECK(pl && playlist_size(pl) == 0
         && !playlist_get_scan_content_dir(pl),
         "header lane: the old format reads empty");
   playlist_free(pl);

   if (failures == had)
      fprintf(stderr, "[pass] header-only lane\n");
}

static void lane_cache_reuse(void)
{
   char path[512];
   unsigned had = failures;

   /* Uncompressed JSON */
   snprintf(path, sizeof(path), "%s/full.lpl", fixture_dir);
   CHECK(write_whole(path, json_full), "fixture write");
   check_cache_reuse(path, false, "/games", "cache reuse (json)");

   /* Old format, with the configuration asking for the new one: the
    * cached init converts the file on the spot.  That rewrite
    * changes the on-disk size out from under the stamp taken while
    * reading, so this case is the one that catches a stamp left
    * stale after a format or compression conversion - the state in
    * which the cache can never be reused again. */
   snprintf(path, sizeof(path), "%s/old.lpl", fixture_dir);
   CHECK(write_whole(path, old_format), "fixture write");
   check_cache_reuse(path, false, "", "cache reuse (old format converted)");

   /* Autofix with a base differing in length: the pass rewrites
    * the entries and SAVES the file, changing the on-disk size out
    * from under the stamp taken at open - the format conversion's
    * hazard on the read path's other write. */
   snprintf(path, sizeof(path), "%s/fixed.lpl", fixture_dir);
   CHECK(write_whole(path, json_full), "fixture write");
   check_cache_reuse(path, false, "/nb", "cache reuse (after autofix save)");

#if defined(HAVE_COMPRESSION)
   /* RZIP compressed: the case where the stream size and the
    * on-disk size differ. */
   {
      intfstream_t *stream = NULL;
      snprintf(path, sizeof(path), "%s/comp.lpl", fixture_dir);
      stream = intfstream_open_rzip_file(path,
            RETRO_VFS_FILE_ACCESS_WRITE);
      CHECK(stream != NULL, "cache reuse: rzip open");
      if (stream)
      {
         intfstream_write(stream, json_full, (int64_t)strlen(json_full));
         intfstream_close(stream);
         free(stream);
         check_cache_reuse(path, true, "/games", "cache reuse (compressed)");
      }
   }
#endif

   if (failures == had)
      fprintf(stderr, "[pass] cache-reuse lane\n");
}


/* Switching playlists must never expose the previous one.
 *
 * Reported on MaterialUI/Android: open the N64 playlist, go back,
 * open the NES one, and the N64 titles are listed under the NES
 * heading - selecting a row launches the wrong system's content.
 * The blocking init swaps the cache within one call; the deferred
 * one yields, and the menu reads playlist_get_cached() while
 * building its list.  Invariant: from the moment a different
 * playlist is requested the cache must never return the old one.
 * NULL while the new one parses is correct and callers handle it. */

static void lane_switch_playlist_never_shows_previous(void)
{
   char path_a[512];
   char path_b[512];
   char *doc_a          = NULL;
   char *doc_b          = NULL;
   playlist_config_t cfg_a;
   playlist_config_t cfg_b;
   playlist_t *cached   = NULL;
   unsigned had         = failures;
   unsigned yields      = 0;
   int r;

   /* Two distinct playlists, distinguishable by their entries. */
   if (!(doc_a = big_fixture_doc(400, "/games/n64")))
   {
      CHECK(false, "switch lane: fixture alloc");
      return;
   }
   if (!(doc_b = big_fixture_doc(400, "/games/nes")))
   {
      free(doc_a);
      CHECK(false, "switch lane: fixture alloc");
      return;
   }

   snprintf(path_a, sizeof(path_a), "%s/n64.lpl", fixture_dir);
   snprintf(path_b, sizeof(path_b), "%s/nes.lpl", fixture_dir);
   CHECK(write_whole(path_a, doc_a), "fixture write");
   CHECK(write_whole(path_b, doc_b), "fixture write");
   free(doc_a);
   free(doc_b);

   config_defaults(&cfg_a, path_a);
   cfg_a.capacity = 8192;
   playlist_config_set_base_content_directory(&cfg_a, "/games/n64");
   config_defaults(&cfg_b, path_b);
   cfg_b.capacity = 8192;
   playlist_config_set_base_content_directory(&cfg_b, "/games/nes");

   playlist_free_cached();

   /* Step 1-2: open the first playlist. */
   CHECK(playlist_init_cached(&cfg_a), "switch lane: first init");
   cached = playlist_get_cached();
   CHECK(cached && streq(playlist_get_conf_path(cached), path_a),
         "switch lane: first playlist not cached");

   /* Step 3-4: open the second.  Budget it so it MUST yield part
    * way, which is the window the bug lived in. */
   for (;;)
   {
      int k = 2;

      r = playlist_init_cached_deferred(&cfg_b, budget_countdown, &k);

      /* The assertion, checked on every single yield: whatever the
       * cache holds now, it is not the playlist we navigated away
       * from. */
      cached = playlist_get_cached();
      if (cached)
         CHECK(streq(playlist_get_conf_path(cached), path_b),
               "switch lane: while loading \"%s\", the cache still "
               "returned \"%s\" - the menu would draw the previous "
               "playlist's entries under the new one's heading",
               path_b, playlist_get_conf_path(cached));

      if (r != 0)
         break;
      yields++;
   }

   CHECK(r == 1, "switch lane: deferred init returned %d", r);
   CHECK(yields > 0,
         "switch lane: the parse never yielded, so the window this "
         "lane exists to cover was not exercised");

   /* Step 5: the second playlist, and its own entries. */
   cached = playlist_get_cached();
   CHECK(cached != NULL, "switch lane: nothing cached at the end");
   if (cached)
   {
      const struct playlist_entry *e = NULL;
      CHECK(streq(playlist_get_conf_path(cached), path_b),
            "switch lane: wrong playlist cached at the end");
      CHECK(playlist_size(cached) == 400,
            "switch lane: %u entries, wanted 400",
            (unsigned)playlist_size(cached));
      playlist_get_index(cached, 0, &e);
      CHECK(e && e->path && strncmp(e->path, "/games/nes/", 11) == 0,
            "switch lane: first entry is \"%s\", not from the "
            "requested playlist",
            (e && e->path) ? e->path : "(null)");
   }

   playlist_free_cached();

   if (failures == had)
      fprintf(stderr, "[pass] playlist-switch lane (%u yields)\n",
            yields);
}


/* Same invariant under the impatient case: the user opens one
 * playlist, backs out and opens another before the first has
 * finished loading.  Each request supersedes the last, and at no
 * point may the cache hand back a playlist that is not the one
 * currently being asked for. */
static void lane_switch_supersedes_pending(void)
{
   char path_a[512], path_b[512], path_c[512];
   playlist_config_t cfg_a, cfg_b, cfg_c;
   playlist_t *cached = NULL;
   unsigned had       = failures;
   char *doc          = NULL;
   int k, r;

   if (!(doc = big_fixture_doc(400, "/games/sw")))
   {
      CHECK(false, "supersede lane: fixture alloc");
      return;
   }
   snprintf(path_a, sizeof(path_a), "%s/sw_a.lpl", fixture_dir);
   snprintf(path_b, sizeof(path_b), "%s/sw_b.lpl", fixture_dir);
   snprintf(path_c, sizeof(path_c), "%s/sw_c.lpl", fixture_dir);
   CHECK(write_whole(path_a, doc), "fixture write");
   CHECK(write_whole(path_b, doc), "fixture write");
   CHECK(write_whole(path_c, doc), "fixture write");
   free(doc);

   config_defaults(&cfg_a, path_a);
   cfg_a.capacity = 8192;
   playlist_config_set_base_content_directory(&cfg_a, "/games/sw");
   config_defaults(&cfg_b, path_b);
   cfg_b.capacity = 8192;
   playlist_config_set_base_content_directory(&cfg_b, "/games/sw");
   config_defaults(&cfg_c, path_c);
   cfg_c.capacity = 8192;
   playlist_config_set_base_content_directory(&cfg_c, "/games/sw");

   playlist_free_cached();

   /* Start A, yield part way. */
   k = 2;
   r = playlist_init_cached_deferred(&cfg_a, budget_countdown, &k);
   CHECK(r == 0, "supersede lane: A did not yield (%d)", r);
   cached = playlist_get_cached();
   CHECK(!cached, "supersede lane: something was cached mid-parse");

   /* Switch to B before A finishes, yield again. */
   k = 2;
   r = playlist_init_cached_deferred(&cfg_b, budget_countdown, &k);
   cached = playlist_get_cached();
   if (cached)
      CHECK(streq(playlist_get_conf_path(cached), path_b),
            "supersede lane: cache returned \"%s\" while B was "
            "loading", playlist_get_conf_path(cached));

   /* And again to C, then run it out. */
   for (;;)
   {
      k = 2;
      r = playlist_init_cached_deferred(&cfg_c, budget_countdown, &k);
      cached = playlist_get_cached();
      if (cached)
         CHECK(streq(playlist_get_conf_path(cached), path_c),
               "supersede lane: cache returned \"%s\" while C was "
               "the requested playlist",
               playlist_get_conf_path(cached));
      if (r != 0)
         break;
   }

   CHECK(r == 1, "supersede lane: C did not complete (%d)", r);
   cached = playlist_get_cached();
   CHECK(cached && streq(playlist_get_conf_path(cached), path_c),
         "supersede lane: C is not the cached playlist at the end");

   playlist_free_cached();

   if (failures == had)
      fprintf(stderr, "[pass] playlist-supersede lane\n");
}


/* Android/SAF timing.
 *
 * Local stdio reads a playlist inside the first budgeted slice, so
 * the yield path is never taken and its bugs are invisible - both
 * field reports came from Android and neither reproduced on a PC.
 * Content outside the app sandbox goes through SAF, which RetroArch
 * reaches through a VFS, and it is slow enough that the parse really
 * stops part way.  This installs such a VFS through the seam the
 * frontend uses and drives the same navigation over it. */

/* Cap on a single read, whatever was asked for. */
#define SAF_SHORT_READ 512

static unsigned saf_read_calls;
static unsigned saf_stat_calls;
static int64_t saf_read_left = -1; /* then each read fails; -1: never */
static int64_t saf_read_stop_at = -1;

static int64_t saf_read(libretro_vfs_implementation_file *stream,
      void *s, uint64_t len)
{
   saf_read_calls++;
   if (len > SAF_SHORT_READ)
      len = SAF_SHORT_READ;
   if (!saf_read_left)
      return -1;
   if (saf_read_left > 0)
   {
      if (len > (uint64_t)saf_read_left)
         len = saf_read_left;
      saf_read_left -= len;
   }
   if (saf_read_stop_at >= 0)
   {
      int64_t pos = retro_vfs_file_tell_impl(stream);
      if (pos < 0 || pos >= saf_read_stop_at)
         return -1;
      if (len > (uint64_t)(saf_read_stop_at - pos))
         len = saf_read_stop_at - pos;
   }
   return retro_vfs_file_read_impl(stream, s, len);
}

/* What the share does not tell: the size of an open file, which is then 0,
 * or of a path */
enum { SAF_TELLS, SAF_NO_FILE_SIZE, SAF_NO_STAT };
static int saf_silent = SAF_TELLS;

static int64_t saf_size(libretro_vfs_implementation_file *stream)
{
   return saf_silent == SAF_NO_FILE_SIZE ? 0 : retro_vfs_file_size_impl(stream);
}

static int saf_stat(const char *path, int32_t *size)
{
   saf_stat_calls++;
   return saf_silent == SAF_NO_STAT ? 0 : retro_vfs_stat_impl(path, size);
}

static struct retro_vfs_interface saf_vfs;
static struct retro_vfs_interface_info saf_vfs_info;

static void saf_vfs_install(void)
{
   saf_vfs.get_path        = retro_vfs_file_get_path_impl;
   saf_vfs.open            = retro_vfs_file_open_impl;
   saf_vfs.close           = retro_vfs_file_close_impl;
   saf_vfs.size            = saf_size;
   saf_vfs.tell            = retro_vfs_file_tell_impl;
   saf_vfs.seek            = retro_vfs_file_seek_impl;
   saf_vfs.read            = saf_read;   /* the slow bit */
   saf_vfs.write           = retro_vfs_file_write_impl;
   saf_vfs.flush           = retro_vfs_file_flush_impl;
   saf_vfs.remove          = retro_vfs_file_remove_impl;
   saf_vfs.rename          = retro_vfs_file_rename_impl;
   saf_vfs.truncate        = retro_vfs_file_truncate_impl;
   saf_vfs.stat            = saf_stat;
   saf_vfs.mkdir           = retro_vfs_mkdir_impl;
   saf_vfs.opendir         = retro_vfs_opendir_impl;
   saf_vfs.readdir         = retro_vfs_readdir_impl;
   saf_vfs.dirent_get_name = retro_vfs_dirent_get_name_impl;
   saf_vfs.dirent_is_dir   = retro_vfs_dirent_is_dir_impl;
   saf_vfs.closedir        = retro_vfs_closedir_impl;

   saf_vfs_info.required_interface_version = 3;
   saf_vfs_info.iface                      = &saf_vfs;

   filestream_vfs_init(&saf_vfs_info);
}

static void saf_vfs_remove(void)
{
   struct retro_vfs_interface_info none;
   none.required_interface_version = 0;
   none.iface                      = NULL;
   filestream_vfs_init(&none);
}

/* What the share says of a playlist that did not open */
static int share_answer;
static unsigned share_asked;
int __real_path_presence(const char *path);
int __wrap_path_presence(const char *path);
int __wrap_path_presence(const char *path)
{
   if (!path_is_share(path) && strncmp(path, "local/", 6))
      return __real_path_presence(path);
   share_asked++;
   return share_answer;
}

#ifndef _WIN32
static const char *pl_first_path(playlist_t *pl)
{
   const struct playlist_entry *e = NULL;
   playlist_get_index(pl, 0, &e);
   return e ? e->path : NULL;
}

static playlist_t *read_interrupted(const playlist_config_t *config,
      int64_t stop_at)
{
   playlist_t *pl;
   saf_vfs_install();
   /* A physical offset keeps the same prefix readable after a rewind. */
   saf_read_stop_at = stop_at;
   pl = playlist_init(config);
   saf_read_stop_at = -1;
   saf_vfs_remove();
   return pl;
}

static void check_original_bytes(const char *path, const char *before,
      long was, const char *lane)
{
   long len;
   char *after = slurp(path, &len);
   CHECK(after && len == was && !memcmp(after, before, (size_t)was),
         "%s: original length and bytes preserved", lane);
   free(after);
}

static void lane_share_unread_old(const char *path,
      const struct playlist_entry *entry)
{
   static const char *lanes[] = {
      "share legacy: interrupted in first entry",
      "share legacy: interrupted after a complete entry"
   };
   const char *second = strstr(old_format, "/games/md/Beta.md");
   const struct playlist_entry *alpha = NULL;
   const struct playlist_entry *beta = NULL;
   playlist_config_t config;
   playlist_t *pl;
   unsigned i;

   CHECK(second, "share legacy: second entry in fixture");
   if (!second)
      return;

   config_defaults(&config, path);
   config.old_format = true;
   for (i = 0; i < 2; i++)
   {
      CHECK(write_whole(path, old_format), "%s: fixture", lanes[i]);
      pl = read_interrupted(&config, i ? second - old_format : 32);
      CHECK(pl && playlist_size(pl) == i, "%s: partial read", lanes[i]);
      if (i)
         CHECK(streq(pl_first_path(pl), "/games/md/Alpha.md"),
               "%s: first entry retained", lanes[i]);
      playlist_push(pl, entry);
      CHECK(streq(pl_first_path(pl), entry->path), "%s: push", lanes[i]);
      playlist_write_file(pl);
      playlist_free(pl);
      check_original_bytes(path, old_format, sizeof(old_format) - 1, lanes[i]);
   }

   CHECK(write_whole(path, old_format), "share legacy EOF: fixture");
   pl = playlist_init(&config);
   CHECK(playlist_size(pl) == 2, "share legacy EOF: read both entries");
   playlist_push(pl, entry);
   playlist_write_file(pl);
   playlist_free(pl);
   pl = playlist_init(&config);
   playlist_get_index(pl, 1, &alpha);
   playlist_get_index(pl, 2, &beta);
   CHECK(playlist_size(pl) == 3 && streq(pl_first_path(pl), entry->path)
         && alpha && streq(alpha->path, "/games/md/Alpha.md")
         && beta && streq(beta->path, "/games/md/Beta.md"),
         "share legacy EOF: edit written with original entries");
   playlist_free(pl);

   CHECK(write_whole(path, old_format), "share legacy capacity: fixture");
   config.capacity = 1;
   pl = playlist_init(&config);
   CHECK(playlist_size(pl) == 1
         && streq(pl_first_path(pl), "/games/md/Alpha.md"),
         "share legacy capacity: stopped at configured limit");
   playlist_push(pl, entry);
   playlist_write_file(pl);
   playlist_free(pl);
   config_defaults(&config, path);
   pl = playlist_init(&config);
   CHECK(playlist_size(pl) == 1 && streq(pl_first_path(pl), entry->path),
         "share legacy capacity: edit written at capacity");
   playlist_free(pl);

   config_defaults(&config, "./legacy-local.lpl");
   config.old_format = true;
   CHECK(write_whole(config.path, old_format), "local legacy: fixture");
   pl = read_interrupted(&config, second - old_format);
   CHECK(playlist_size(pl) == 1, "local legacy: partial read");
   playlist_push(pl, entry);
   playlist_write_file(pl);
   playlist_free(pl);
   check_original_bytes(config.path, old_format, sizeof(old_format) - 1,
         "local legacy: interrupted after a complete entry");
}

static void lane_share_legacy_end(const char *path,
      const struct playlist_entry *entry)
{
   const char *second = strstr(old_format, "/games/md/Beta.md");
   const char *last = second ? strstr(second, "Sega - Mega Drive.lpl\n") : NULL;
   const struct playlist_entry *beta = NULL;
   struct retro_vfs_interface_info none = {0};
   char without_newline[sizeof(old_format)];
   playlist_config_t config;
   playlist_parse_t *parse;
   playlist_t *pl;
   int result;
   size_t end;

   CHECK(last, "share legacy line end: sixth field in fixture");
   if (!last)
      return;
   config_defaults(&config, path);
   config.old_format = true;
   config.capacity = 2;

   CHECK(write_whole(path, old_format), "share legacy sixth field: fixture");
   pl = read_interrupted(&config, last - old_format + 8);
   CHECK(playlist_size(pl) == 1 && streq(pl_first_path(pl), "/games/md/Alpha.md"),
         "share legacy sixth field: interrupted entry must not fill capacity");
   playlist_push(pl, entry);
   CHECK(streq(pl_first_path(pl), entry->path), "share legacy sixth field: push");
   playlist_write_file(pl);
   playlist_free(pl);
   check_original_bytes(path, old_format, sizeof(old_format) - 1,
         "share legacy sixth field at capacity");

   end = (size_t)(strchr(last, '\n') - old_format);
   memcpy(without_newline, old_format, end);
   without_newline[end] = '\0';
   CHECK(write_whole(path, without_newline), "share legacy final line: fixture");
   pl = playlist_init(&config);
   playlist_get_index(pl, 1, &beta);
   CHECK(playlist_size(pl) == 2 && beta && streq(beta->db_name, "Sega - Mega Drive.lpl"),
         "share legacy final line: real EOF completes an unterminated sixth field");
   playlist_push(pl, entry);
   playlist_write_file(pl);
   playlist_free(pl);
   pl = playlist_init(&config);
   CHECK(playlist_size(pl) == 2 && streq(pl_first_path(pl), entry->path),
         "share legacy final line: edit written at real EOF");
   playlist_free(pl);

   CHECK(write_whole(path, old_format), "share legacy unknown size: fixture");
   saf_vfs_install();
   path_vfs_init(&saf_vfs_info);
   saf_silent = SAF_NO_FILE_SIZE;
   saf_read_stop_at = second - old_format;
   parse = playlist_parse_begin(&config);
   saf_stat_calls = 0;
   result = parse ? playlist_parse_step(parse, NULL, NULL) : -1;
   pl = playlist_parse_end(parse);
   saf_read_stop_at = -1;
   saf_silent = SAF_TELLS;
   path_vfs_init(&none);
   saf_vfs_remove();
   CHECK(saf_stat_calls == 0, "share legacy unknown size: no pathname stat (got %u)",
         saf_stat_calls);
   CHECK(result == 1 && playlist_size(pl) == 1
         && streq(pl_first_path(pl), "/games/md/Alpha.md"),
         "share legacy unknown size: partial read");
   playlist_push(pl, entry);
   CHECK(streq(pl_first_path(pl), entry->path), "share legacy unknown size: push");
   playlist_write_file(pl);
   playlist_free(pl);
   check_original_bytes(path, old_format, sizeof(old_format) - 1,
         "share legacy unknown size");
}

static int RETRO_CALLCONV full_disk_close(struct retro_vfs_file_handle *f)
{
   retro_vfs_file_close_impl((libretro_vfs_implementation_file*)f);
   return -1;
}

/* A full disk may only say so at the close: what is there stays, and the
 * change is written once there is room */
static void lane_full_disk(void)
{
   unsigned had = failures;
   unsigned format;
   for (format = 0; format < 3; format++)
   {
      long len, was;
      char path[512], tmp[520];
      char *a, *b;
      playlist_t *pl;
      playlist_config_t config;
      struct playlist_entry entry = {0};

      snprintf(path, sizeof(path), "%s/full%u.lpl", fixture_dir, format);
      snprintf(tmp, sizeof(tmp), "%s.tmp", path);
      config_defaults(&config, path);
      config.old_format = format == 1;
#ifdef HAVE_COMPRESSION
      config.compress   = format == 2;
#endif
      entry.path        = (char*)"/games/one.bin";
      entry.core_path   = (char*)"DETECT";
      entry.core_name   = (char*)"DETECT";
      pl = playlist_init(&config);
      playlist_push(pl, &entry);
      playlist_write_file(pl);
      a  = slurp(path, &was);
      entry.path        = (char*)"/games/two.bin";
      playlist_push(pl, &entry);

      saf_vfs_install();
      saf_vfs.close     = full_disk_close;
      filestream_vfs_init(&saf_vfs_info);
      playlist_write_file(pl);
      saf_vfs_remove();
      b  = slurp(path, &len);
      CHECK(a && b && was == len && !memcmp(a, b, (size_t)len),
            "full disk, format %u: the file is as it was", format);
      CHECK(!path_is_valid(tmp), "full disk, format %u: nothing left", format);
      free(b);

      playlist_write_file(pl);
      playlist_free(pl);
      pl = playlist_init(&config);
      CHECK(playlist_size(pl) == 2, "full disk, format %u: written later", format);
      playlist_free(pl);
      free(a);
   }
   if (failures == had)
      fprintf(stderr, "[pass] full disk lane\n");
}

#ifdef HAVE_COMPRESSION
/* Transparent RZIP first rewinds after checking the header. */
#define SHARE_SNIFF_REWIND 2
#else
#define SHARE_SNIFF_REWIND 1
#endif

static unsigned share_rewinds;
static unsigned share_rewind_failures;
static bool share_fail_rewind;

static int64_t RETRO_CALLCONV share_rewind_seek(struct retro_vfs_file_handle *f,
      int64_t offset, int origin)
{
   libretro_vfs_implementation_file *stream =
         (libretro_vfs_implementation_file*)f;
   if (origin == RETRO_VFS_SEEK_POSITION_START && offset == 0
         && ++share_rewinds == SHARE_SNIFF_REWIND && share_fail_rewind)
   {
      share_rewind_failures++;
      return -1;
   }
   return retro_vfs_file_seek_impl(stream, offset, origin);
}

static void lane_share_sniff_rewind(const char *path,
      const struct playlist_entry *entry, bool legacy)
{
   static const char json_rewind[] =
         "{\n  \"version\": \"1.5\",\n"
         "  \"items\": [{\"path\": \"/games/md/Alpha.md\"},"
         "{\"path\": \"/games/md/Beta.md\"}]\n}\n";
   const char *fixture = legacy ? old_format : json_rewind;
   playlist_config_t config;
   unsigned unknown, reject;

   config_defaults(&config, path);
   config.old_format = legacy;
   config.capacity = 3;
   for (unknown = 0; unknown < 2; unknown++)
      for (reject = 0; reject < 2; reject++)
      {
         const char *lane = unknown
               ? (reject ? "unknown size, failed rewind" : "unknown size, clean rewind")
               : (reject ? "known size, failed rewind" : "known size, clean rewind");
         char label[192];
         playlist_t *pl;
         snprintf(label, sizeof(label), "%s (%s)", path, lane);
         CHECK(write_whole(path, fixture), "%s: fixture", label);
         saf_vfs_install();
         saf_vfs.seek = share_rewind_seek;
         filestream_vfs_init(&saf_vfs_info);
         saf_silent = unknown ? SAF_NO_FILE_SIZE : SAF_TELLS;
         share_rewinds = share_rewind_failures = 0;
         share_fail_rewind = reject != 0;
         pl = playlist_init(&config);
         saf_silent = SAF_TELLS;
         saf_vfs_remove();
         CHECK(share_rewinds == SHARE_SNIFF_REWIND && share_rewind_failures == reject,
               "%s: targeted only the rewind after sniffing", label);
         if (!reject)
            CHECK(playlist_size(pl) == 2 && streq(pl_first_path(pl), "/games/md/Alpha.md"),
                  "%s: original paths loaded", label);
         CHECK(pl && playlist_push(pl, entry), "%s: edit made in memory", label);
         playlist_write_file(pl);
         playlist_free(pl);
         if (reject)
            check_original_bytes(path, fixture, (long)strlen(fixture), label);
         else
         {
            pl = playlist_init(&config);
            CHECK(playlist_size(pl) == 3
                  && streq(pl_first_path(pl), entry->path),
                  "%s: edit persisted", label);
            playlist_free(pl);
         }
      }
}

static void lane_share_legacy_unknown_eof(const char *path,
      const struct playlist_entry *entry)
{
   const char *metadata = strstr(old_format, "\ndefault_core_path");
   struct retro_vfs_interface_info none = {0};
   char without_newline[sizeof(old_format)];
   char extended[sizeof(old_format) + sizeof("\nextra data\n")];
   playlist_config_t config;
   unsigned i;
   size_t end;

   CHECK(metadata, "share legacy unknown EOF: metadata in fixture");
   if (!metadata)
      return;
   end = (size_t)(metadata - old_format);
   memcpy(without_newline, old_format, end);
   without_newline[end] = '\0';
   config_defaults(&config, path);
   config.old_format = true;
   config.capacity = 3;

   for (i = 0; i < 2; i++)
   {
      const char *fixture = i ? without_newline : old_format;
      unsigned interrupted;

      /* Present the same bytes in each run, but leave bytes unread
       * behind the fault so the writer must not replace the prefix. */
      snprintf(extended, sizeof(extended), "%s\nextra data\n", fixture);
      for (interrupted = 0; interrupted < 2; interrupted++)
      {
         const char *ending = i ? "no final LF" : "with final LF";
         playlist_parse_t *parse;
         playlist_t *pl;
         int result;

         CHECK(write_whole(path, interrupted ? extended : fixture),
               "share legacy unknown EOF: fixture %u", i);
         saf_vfs_install();
         path_vfs_init(&saf_vfs_info);
         saf_silent = SAF_NO_FILE_SIZE;
         saf_read_stop_at = interrupted ? (int64_t)strlen(fixture) : -1;
         parse = playlist_parse_begin(&config);
         saf_stat_calls = 0;
         result = parse ? playlist_parse_step(parse, NULL, NULL) : -1;
         pl = playlist_parse_end(parse);
         saf_read_stop_at = -1;
         saf_silent = SAF_TELLS;
         path_vfs_init(&none);
         saf_vfs_remove();
         CHECK(saf_stat_calls == 0,
               "share legacy unknown EOF: no pathname stat (%s, fault %u)",
               ending, interrupted);
         CHECK(result == 1 && playlist_size(pl) == (i && interrupted ? 1u : 2u),
               "share legacy unknown EOF: expected entries (%s, fault %u)",
               ending, interrupted);
         playlist_push(pl, entry);
         CHECK(streq(pl_first_path(pl), entry->path), "share legacy unknown EOF: push");
         playlist_write_file(pl);
         playlist_free(pl);
         if (interrupted)
            check_original_bytes(path, extended, (long)strlen(extended), ending);
         else
         {
            pl = playlist_init(&config);
            CHECK(playlist_size(pl) == 3 && streq(pl_first_path(pl), entry->path),
                  "share legacy unknown EOF: edit persisted (%s)", ending);
            playlist_free(pl);
         }
      }
   }
}

#ifdef HAVE_COMPRESSION
static void lane_share_unread_compressed(const char *path,
      const struct playlist_entry *entry)
{
   const unsigned entries = 2000;
   playlist_config_t config;
   playlist_t *pl;
   char *doc = big_fixture_doc(entries, "/games/share");
   char *before;
   const unsigned char *chunk;
   long was;
   int64_t stop_at;
   bool written = doc && rzipstream_write_file(path, doc, strlen(doc));

   free(doc);
   CHECK(written, "share RZIP: fixture");
   if (!written)
      return;
   before = slurp(path, &was);
   CHECK(before && was > 24, "share RZIP: encoded fixture");
   if (before && was > 24)
   {
      /* The second chunk starts after the header, length and first payload. */
      chunk = (const unsigned char *)before + 20;
      stop_at = 24 + (int64_t)chunk[0] + ((int64_t)chunk[1] << 8)
            + ((int64_t)chunk[2] << 16) + ((int64_t)chunk[3] << 24);
      CHECK(stop_at > 24 && stop_at < was, "share RZIP: multiple chunks");
      if (stop_at > 24 && stop_at < was)
      {
         config_defaults(&config, path);
         config.compress = true;
         config.capacity = entries + 1;
         pl = playlist_init(&config);
         CHECK(playlist_size(pl) == entries, "share RZIP: full read");
         playlist_free(pl);
         pl = read_interrupted(&config, stop_at);
         CHECK(playlist_size(pl) > 0 && playlist_size(pl) < entries,
               "share RZIP: interrupted after a readable chunk");
         playlist_push(pl, entry);
         CHECK(streq(pl_first_path(pl), entry->path), "share RZIP: push");
         playlist_write_file(pl);
         playlist_free(pl);
         check_original_bytes(path, before, was, "share RZIP: interrupted");
      }
   }
   free(before);
}
/* A chunk damaged on the share's disk fails every read. The menu's frame
 * finishes the read and builds the list again: that must show what was
 * read, and the next visit must read again. */
static void lane_share_damaged_deferred(const char *path)
{
   const unsigned entries = 2000;
   playlist_config_t config;
   playlist_t *shown      = NULL;
   unsigned char *raw;
   long len;
   long at                = 0;
   int k                  = 2;
   int r;
   unsigned frames        = 0;
   char *doc              = big_fixture_doc(entries, "/games/share");
   bool written           = doc && rzipstream_write_file(path, doc, strlen(doc));

   free(doc);
   raw = written ? (unsigned char*)slurp(path, &len) : NULL;
   if (raw && len > 24)
      at = 24 + (long)raw[20] + ((long)raw[21] << 8)
         + ((long)raw[22] << 16) + ((long)raw[23] << 24);
   CHECK(at > 24 && at + 68 < len, "share damaged: a second chunk");
   if (at > 24 && at + 68 < len)
   {
      FILE *f;
      memset(raw + at + 4, 0xff, 64);
      if ((f = fopen(path, "wb")))
      {
         CHECK(fwrite(raw, 1, (size_t)len, f) == (size_t)len, "share damaged: fixture");
         fclose(f);
      }
      config_defaults(&config, path);
      config.compress = true;
      config.capacity = entries + 1;
      playlist_free_cached();
      saf_vfs_install();
      r = playlist_init_cached_deferred(&config, budget_countdown, &k);
      CHECK(r == 0, "share damaged: the read takes more than a slice");
      while (playlist_init_cached_pending() && frames++ < 10000)
      {
         k = 2;
         if ((r = playlist_init_cached_continue(budget_countdown, &k)) > 0)
            playlist_init_cached_finish();
      }
      k     = 2;
      r     = playlist_init_cached_deferred(&config, budget_countdown, &k);
      shown = playlist_get_cached();
      CHECK(r == 1 && !playlist_init_cached_pending() && shown
            && playlist_size(shown) > 0 && playlist_size(shown) < entries,
            "share damaged: the list shows what was read (r=%d)", r);
      k     = 2;
      r     = playlist_init_cached_deferred(&config, budget_countdown, &k);
      CHECK(r == 0, "share damaged: the next visit reads again (r=%d)", r);
      playlist_init_cached_defer_abort();
      saf_vfs_remove();
      playlist_free_cached();
   }
   free(raw);
}
#endif
#endif

/* A playlist whose folder is gone with its drive is not one with nothing
 * in it: what is added to that is not written over it when it is back. */
static void lane_drive_away(void)
{
   static const char path[] = "drive/pl/a.lpl";
   char cwd[PATH_MAX_LENGTH];
   playlist_t *pl;
   playlist_config_t config;
   struct playlist_entry entry;
   unsigned was, had = failures;

   memset(&entry, 0, sizeof(entry));
   entry.path      = (char*)"/games/b.sfc";
   entry.core_path = (char*)"DETECT";
   entry.core_name = (char*)"DETECT";
   if (     !getcwd(cwd, sizeof(cwd)) || chdir(fixture_dir) != 0
         || !path_mkdir("drive/pl"))
   {
      CHECK(false, "drive: fixture folder");
      return;
   }
   config_defaults(&config, path);
   for (was = 0; was < 2; was++)
   {
      /* with one that is there, and none yet */
      if (was)
      {
         char *doc = big_fixture_doc(20, "/games/drive");
         CHECK(doc && write_whole(path, doc), "drive: fixture");
         free(doc);
      }
      CHECK(!rename("drive/pl", "drive/away"), "drive: gone");
      pl = playlist_init(&config);
      CHECK(pl && !playlist_size(pl), "drive: nothing is read");
      playlist_push(pl, &entry);
      playlist_write_file(pl);
      CHECK(!playlist_is_saved(pl), "drive: nothing is written");
      CHECK(!rename("drive/away", "drive/pl"), "drive: back");
      playlist_write_file(pl);
      CHECK(!playlist_is_saved(pl), "drive: nor over the one that is back");
      playlist_free(pl);
      pl = playlist_init(&config);
      CHECK(playlist_size(pl) == (was ? 20 : 0), "drive: which has its entries");
      playlist_push(pl, &entry);
      playlist_write_file(pl);
      CHECK(playlist_is_saved(pl), "drive: and is written once it was read");
      playlist_free(pl);
      filestream_delete(path);
   }
   rmdir("drive/pl");
   rmdir("drive");
   CHECK(chdir(cwd) == 0, "drive: back in %s", cwd);
   if (had == failures)
      printf("  [pass] a playlist whose drive is gone is not written over\n");
}

/* A playlist on a share that was not read whole is never written. The
 * share is a folder that the URL names as a relative path, which
 * Windows does not allow. */
static void lane_share_unread(const char *path, const char *dir)
{
#ifndef _WIN32
   unsigned had = failures;
   char cwd[512];
   long len, was;
   char *got, *doc;
   int64_t left;
   playlist_t *pl;
   playlist_config_t config;
   struct playlist_entry entry;
   struct retro_vfs_interface_info none;

   memset(&entry, 0, sizeof(entry));
   entry.path      = (char*)"/games/b.sfc";
   entry.core_path = (char*)"DETECT";
   entry.core_name = (char*)"DETECT";
   if (     !getcwd(cwd, sizeof(cwd)) || chdir(fixture_dir) != 0
         || !path_mkdir(dir))
   {
      CHECK(false, "share: fixture folder");
      return;
   }
   config_defaults(&config, path);

   share_answer = -1;
   pl = playlist_init(&config);
   CHECK(pl && share_asked == 1, "share: a playlist that did not open is asked for");
   playlist_push(pl, &entry);
   playlist_write_file(pl);
   CHECK(!path_is_valid(path), "share: no answer, nothing written");
   playlist_free(pl);

   share_answer = 0;
   pl = playlist_init(&config);
   playlist_push(pl, &entry);
   playlist_write_file(pl);
   CHECK(path_is_valid(path), "share: a first playlist is written");
   playlist_free(pl);

   /* One with nothing in it is there, and is written */
   share_answer = 1;
   CHECK(write_whole(path, ""), "share: fixture");
   pl = playlist_init(&config);
   playlist_push(pl, &entry);
   playlist_write_file(pl);
   playlist_free(pl);
   pl = playlist_init(&config);
   CHECK(playlist_size(pl) == 1, "share: an empty playlist is written");
   playlist_free(pl);

   /* Reads that break off at once, and part-way */
   doc = big_fixture_doc(20, "/games/share");
   was = doc ? (long)strlen(doc) : 0;
   CHECK(was > 1000 && write_whole(path, doc), "share: fixture");
   share_answer = 1;
   saf_vfs_install();
   for (left = 0; was && left <= 1200; left += 60)
   {
      saf_read_left = left;
      pl            = playlist_init(&config);
      saf_read_left = -1;
      CHECK(pl && playlist_size(pl) < 20, "share: the read broke off");
      playlist_push(pl, &entry);
      playlist_write_file(pl);
      playlist_free(pl);
      got = slurp(path, &len);
      CHECK(got && len == was && !memcmp(got, doc, len),
            "share: one read in part is left as it is");
      free(got);
   }

   /* The six-line format says nothing of its length either */
   {
      char   old_doc[20 * 64];
      size_t n = 0;
      int    i;
      for (i = 0; i < 20; i++)
         n += snprintf(old_doc + n, sizeof(old_doc) - n,
               "/games/old%02d.sfc\nOld %02d\nDETECT\nDETECT\n00000000|crc\nx.lpl\n",
               i, i);
      CHECK(write_whole(path, old_doc), "share: fixture");
      for (left = 0; left < (int64_t)n; left += 31)
      {
         saf_read_left = left;
         pl            = playlist_init(&config);
         saf_read_left = -1;
         CHECK(pl && playlist_size(pl) < 20, "share: the old format's read broke off");
         playlist_push(pl, &entry);
         playlist_write_file(pl);
         playlist_free(pl);
         got = slurp(path, &len);
         CHECK(got && len == (long)n && !memcmp(got, old_doc, len),
               "share: an old format one read in part is left as it is, %d",
               (int)left);
         free(got);
      }
      pl = playlist_init(&config);
      CHECK(playlist_size(pl) == 20, "share: an old format one is read");
      playlist_push(pl, &entry);
      playlist_write_file(pl);
      playlist_free(pl);
      pl = playlist_init(&config);
      CHECK(playlist_size(pl) == 21, "share: and written once it was read whole");
      playlist_free(pl);
      CHECK(doc && write_whole(path, doc), "share: fixture");
   }

   /* Nor is one of unknown size taken for an empty one. The first read,
    * of 20 bytes, looks for a compressed file. */
   share_answer = -1;
   path_vfs_init(&saf_vfs_info);
   for (left = SAF_NO_FILE_SIZE; was && left <= SAF_NO_STAT; left++)
   {
      saf_silent    = (int)left;
      saf_read_left = 20;
      pl            = playlist_init(&config);
      saf_read_left = -1;
      saf_silent    = SAF_TELLS;
      playlist_push(pl, &entry);
      playlist_write_file(pl);
      playlist_free(pl);
      got = slurp(path, &len);
      CHECK(got && len == was && !memcmp(got, doc, len),
            "share: one of unknown size is left as it is, %d", (int)left);
      free(got);
   }
   /* Read whole, it is written with all it had */
   saf_silent = SAF_NO_FILE_SIZE;
   pl         = playlist_init(&config);
   saf_silent = SAF_TELLS;
   CHECK(playlist_size(pl) == 20, "share: one of unknown size is read");
   playlist_push(pl, &entry);
   playlist_write_file(pl);
   playlist_free(pl);
   pl = playlist_init(&config);
   CHECK(playlist_size(pl) == 21, "share: one of unknown size is written");
   playlist_free(pl);
   share_answer = 1;
   none.required_interface_version = 0;
   none.iface                      = NULL;
   path_vfs_init(&none);
   saf_vfs_remove();

   /* A damaged one that was read whole is written, as on a disk */
   for (left = 0; was && left < 2; left++)
   {
      if (left)
         doc[was / 2] = '\0';
      else
         doc[was / 2] = '}';
      CHECK(write_whole(path, doc), "share: fixture");
      pl = playlist_init(&config);
      playlist_push(pl, &entry);
      playlist_write_file(pl);
      playlist_free(pl);
      pl = playlist_init(&config);
      CHECK(playlist_size(pl) > 1
            && streq(pl_first_path(pl), "/games/b.sfc"),
            "share: a damaged playlist is written again");
      playlist_free(pl);
   }
   free(doc);

   lane_share_unread_old("smb://host/legacy.lpl", &entry);
   lane_share_legacy_end("smb://host/legacy-end.lpl", &entry);
   lane_share_legacy_unknown_eof("smb://host/legacy-unknown-eof.lpl", &entry);
   lane_share_sniff_rewind("smb://host/legacy-rewind.lpl", &entry, true);
   lane_share_sniff_rewind("smb://host/json-rewind.lpl", &entry, false);
   lane_share_sniff_rewind("json-rewind-local.lpl", &entry, false);
   {
      const char *cpath = "smb://host/cached-unread.lpl";
      struct retro_vfs_interface_info zero_info = {0};
      char *cdoc = big_fixture_doc(20, "/games/share");
      long cwas  = cdoc ? (long)strlen(cdoc) : 0;
      unsigned mode;

      CHECK(cwas > 1000, "share cached unread: fixture alloc");
      for (mode = 0; cwas > 1000 && mode < 3; mode++)
      {
         playlist_config_t cfg;
         playlist_t *cached;

         CHECK(write_whole(cpath, cdoc), "share cached unread: fixture %u", mode);
         config_defaults(&cfg, cpath);
         cfg.capacity = 32;
         if (mode == 1)
            cfg.old_format = true;
         if (mode == 2)
         {
            cfg.autofix_paths = true;
            playlist_config_set_base_content_directory(&cfg, "/games/moved");
         }
         playlist_free_cached();
         saf_vfs_install();
         if (mode == 1)
         {
            saf_vfs.seek = share_rewind_seek;
            filestream_vfs_init(&saf_vfs_info);
            share_rewinds = share_rewind_failures = 0;
            share_fail_rewind = true;
         }
         else
            saf_read_left = 120;
         CHECK(playlist_init_cached(&cfg), "share cached unread: init %u", mode);
         saf_read_left     = -1;
         share_fail_rewind = false;
         saf_vfs_remove();

         cached = playlist_get_cached();
         CHECK(cached && playlist_size(cached) < 20,
               "share cached unread: partial load %u", mode);

         /* Direct recovery on the next refresh when the share is healthy:
          * without resetting file_size to -1, the partial cache matches
          * path_get_size() and stays pinned unread. */
         CHECK(playlist_init_cached(&cfg), "share cached unread: direct reload %u", mode);
         cached = playlist_get_cached();
         CHECK(cached && playlist_size(cached) == 20,
               "share cached unread: direct recovery 20 entries (mode %u, got %u)",
               mode, cached ? (unsigned)playlist_size(cached) : 0);

         /* Cut again, then check that an offline share (-1) reuses the
          * same cached instance without re-opening, and recovers afterward. */
         playlist_free_cached();
         saf_vfs_install();
         if (mode == 1)
         {
            saf_vfs.seek = share_rewind_seek;
            filestream_vfs_init(&saf_vfs_info);
            share_rewinds = share_rewind_failures = 0;
            share_fail_rewind = true;
         }
         else
            saf_read_left = 120;
         CHECK(playlist_init_cached(&cfg), "share cached unread: second cut %u", mode);
         saf_read_left     = -1;
         share_fail_rewind = false;
         saf_vfs_remove();
         cached = playlist_get_cached();

         saf_vfs_install();
         path_vfs_init(&saf_vfs_info);
         saf_silent  = SAF_NO_STAT;
         share_asked = 0;
         CHECK(playlist_init_cached(&cfg)
               && playlist_get_cached() == cached
               && share_asked == 0,
               "share cached unread: offline reuse keeps instance %u", mode);
         saf_silent = SAF_TELLS;
         path_vfs_init(&zero_info);
         saf_vfs_remove();

         CHECK(playlist_init_cached(&cfg), "share cached unread: post-offline reload %u", mode);
         cached = playlist_get_cached();
         CHECK(cached && playlist_size(cached) == 20,
               "share cached unread: post-offline recovery 20 entries (mode %u, got %u)",
               mode, cached ? (unsigned)playlist_size(cached) : 0);
      }
      if (cwas > 1000)
      {
         playlist_config_t cfg;
         playlist_t *unread_pl;

         CHECK(write_whole(cpath, cdoc), "share runtime write: fixture");
         config_defaults(&cfg, cpath);
         cfg.capacity = 32;
         unread_pl = read_interrupted(&cfg, 120);
         CHECK(unread_pl && playlist_size(unread_pl) < 20,
               "share runtime write: partial parse");
         if (unread_pl)
         {
            playlist_push(unread_pl, &entry);
            playlist_write_runtime_file(unread_pl);
            playlist_free(unread_pl);
         }
         check_original_bytes(cpath, cdoc, cwas, "share cached unread: runtime write refused");

         CHECK(write_whole(cpath, cdoc), "share cached adopt: fixture");
         config_defaults(&cfg, cpath);
         cfg.capacity = 32;
         playlist_free_cached();
         CHECK(playlist_init_cached(&cfg)
               && playlist_get_cached()
               && playlist_size(playlist_get_cached()) == 20,
               "share cached adopt: healthy cache");
         unread_pl = read_interrupted(&cfg, 120);
         CHECK(unread_pl && playlist_size(unread_pl) < 20,
               "share cached adopt: partial parse");
         {
            bool adopted = playlist_cached_adopt(unread_pl);
            CHECK(!adopted,
                  "share cached adopt: unread playlist rejected");
            CHECK(playlist_get_cached()
                  && playlist_size(playlist_get_cached()) == 20,
                  "share cached adopt: healthy cache preserved");
            if (!adopted)
               playlist_free(unread_pl);
            playlist_free_cached();
         }
      }
      free(cdoc);
   }
#ifdef HAVE_COMPRESSION
   lane_share_unread_compressed("smb://host/compressed.lpl", &entry);
   lane_share_damaged_deferred("smb://host/damaged.lpl");
#endif
   if (chdir(cwd) != 0)
      CHECK(false, "share: back to the folder");
   if (failures == had)
      fprintf(stderr, "[pass] share lane\n");
#endif
}

static void lane_saf_slow_reads(void)
{
   char path_a[512];
   char path_b[512];
   char *doc            = NULL;
   playlist_config_t cfg_a;
   playlist_config_t cfg_b;
   playlist_t *cached   = NULL;
   unsigned had         = failures;
   unsigned yields      = 0;
   int r;

   if (!(doc = big_fixture_doc(600, "/games/saf")))
   {
      CHECK(false, "saf lane: fixture alloc");
      return;
   }
   snprintf(path_a, sizeof(path_a), "%s/saf_a.lpl", fixture_dir);
   snprintf(path_b, sizeof(path_b), "%s/saf_b.lpl", fixture_dir);
   CHECK(write_whole(path_a, doc), "fixture write");
   CHECK(write_whole(path_b, doc), "fixture write");
   free(doc);

   config_defaults(&cfg_a, path_a);
   cfg_a.capacity = 8192;
   playlist_config_set_base_content_directory(&cfg_a, "/games/saf");
   config_defaults(&cfg_b, path_b);
   cfg_b.capacity = 8192;
   playlist_config_set_base_content_directory(&cfg_b, "/games/saf");

   playlist_free_cached();
   saf_vfs_install();
   saf_read_calls = 0;

   CHECK(playlist_init_cached(&cfg_a), "saf lane: first init");
   CHECK(saf_read_calls > 1,
         "the slow VFS was not used - %u reads", saf_read_calls);

   /* Now switch, under the same slow reads. */
   for (;;)
   {
      int k = 2;

      r      = playlist_init_cached_deferred(&cfg_b,
            budget_countdown, &k);
      cached = playlist_get_cached();

      if (cached)
         CHECK(streq(playlist_get_conf_path(cached), path_b),
               "saf lane: cache returned \"%s\" while loading "
               "\"%s\"", playlist_get_conf_path(cached), path_b);

      if (r != 0)
         break;
      yields++;
   }

   CHECK(r == 1, "saf lane: deferred init returned %d", r);
   CHECK(yields > 0,
         "saf lane: the parse never yielded even over a slow VFS - "
         "this lane is no longer covering the Android timing it "
         "exists for");

   cached = playlist_get_cached();
   CHECK(cached && streq(playlist_get_conf_path(cached), path_b),
         "saf lane: wrong playlist cached at the end");
   CHECK(cached && playlist_size(cached) == 600,
         "saf lane: %u entries, wanted 600",
         cached ? (unsigned)playlist_size(cached) : 0);

   saf_vfs_remove();
   playlist_free_cached();

   if (failures == had)
      fprintf(stderr, "[pass] SAF slow-read lane (%u yields, %u reads)\n",
            yields, saf_read_calls);
}


/* The pump: a yielded parse must finish without user input.
 *
 * ENTRIES_NEED_REFRESH is consumed only in
 * generic_menu_entry_action(), so before menu_driver_iterate() got a
 * pump, a read that yielded stayed unfinished until the next
 * keypress - the playlist came up empty and populated only after
 * backing out and re-entering.  This drives the same
 * continue/finish pair the pump calls, over the slow VFS, and
 * asserts that repeated frames alone complete it. */
static void lane_pump_completes_without_input(void)
{
   char path_a[512];
   char path_b[512];
   char *doc          = NULL;
   playlist_config_t cfg_a;
   playlist_config_t cfg_b;
   playlist_t *cached = NULL;
   unsigned had       = failures;
   unsigned frames    = 0;
   int r;

   if (!(doc = big_fixture_doc(600, "/games/pump")))
   {
      CHECK(false, "pump lane: fixture alloc");
      return;
   }
   snprintf(path_a, sizeof(path_a), "%s/pump_a.lpl", fixture_dir);
   snprintf(path_b, sizeof(path_b), "%s/pump_b.lpl", fixture_dir);
   CHECK(write_whole(path_a, doc), "fixture write");
   CHECK(write_whole(path_b, doc), "fixture write");
   free(doc);

   config_defaults(&cfg_a, path_a);
   cfg_a.capacity = 8192;
   playlist_config_set_base_content_directory(&cfg_a, "/games/pump");
   config_defaults(&cfg_b, path_b);
   cfg_b.capacity = 8192;
   playlist_config_set_base_content_directory(&cfg_b, "/games/pump");

   playlist_free_cached();
   saf_vfs_install();

   CHECK(playlist_init_cached(&cfg_a), "pump lane: first init");

   /* The first touch, as the displaylist makes it: one budgeted
    * slice, which over SAF-speed reads does not finish. */
   {
      int k = 2;
      r = playlist_init_cached_deferred(&cfg_b, budget_countdown, &k);
   }
   CHECK(r == 0,
         "pump lane: the first slice finished the read, so this lane "
         "is not exercising the case it exists for");
   CHECK(playlist_init_cached_pending(),
         "pump lane: nothing reported as pending after a yield");

   /* Now only frames - no further requests, no input at all. */
   while (playlist_init_cached_pending() && frames < 10000)
   {
      int k = 2;
      frames++;
      r = playlist_init_cached_continue(budget_countdown, &k);
      if (r > 0)
         playlist_init_cached_finish();
      else if (r < 0)
         break;
   }

   CHECK(frames > 0, "pump lane: no frames were needed");
   CHECK(!playlist_init_cached_pending(),
         "pump lane: still pending after %u frames - a read that "
         "yields never completes on its own", frames);

   cached = playlist_get_cached();
   CHECK(cached && streq(playlist_get_conf_path(cached), path_b),
         "pump lane: the pump did not install the requested "
         "playlist");
   CHECK(cached && playlist_size(cached) == 600,
         "pump lane: %u entries, wanted 600",
         cached ? (unsigned)playlist_size(cached) : 0);

   saf_vfs_remove();
   playlist_free_cached();

   if (failures == had)
      fprintf(stderr, "[pass] pump lane (%u frames, no input)\n",
            frames);
}


/* Issue #19427 (large playlists flashing "No playlist entries
 * available" on Android): the rebuild after a completed deferred
 * read must be served from the cache just installed.  A restart
 * there frees that playlist and begins the read over, one
 * placeholder flash per completion; small playlists hide the cycle
 * by finishing inside one slice.  This drives the pump's frame
 * shape - yielding first touch, frames to completion, re-request -
 * and asserts no new parse, sentinel still present. */
static void lane_rebuild_reuses_deferred_install(void)
{
   char path[512];
   char *doc          = NULL;
   playlist_config_t cfg;
   playlist_t *cached = NULL;
   unsigned had       = failures;
   unsigned frames    = 0;
   int r;

   /* The file records a base_content_directory; the config has
    * autofix off and no base - the #19427 shape.  A fresh parse
    * leaves the record alone, so the cache must be reusable. */
   if (!(doc = big_fixture_doc(600, "/games/recorded_base")))
   {
      CHECK(false, "rebuild-reuse lane: fixture alloc");
      return;
   }
   snprintf(path, sizeof(path), "%s/rebuild.lpl", fixture_dir);
   CHECK(write_whole(path, doc), "fixture write");
   free(doc);

   config_defaults(&cfg, path);
   cfg.capacity = 8192;
   playlist_config_set_base_content_directory(&cfg, "");

   playlist_free_cached();
   saf_vfs_install();

   /* First touch, as the displaylist makes it: one budgeted slice,
    * which over SAF-speed reads does not finish. */
   {
      int k = 2;
      r = playlist_init_cached_deferred(&cfg, budget_countdown, &k);
   }
   CHECK(r == 0,
         "rebuild-reuse lane: the first slice finished the read, so "
         "this lane is not exercising the case it exists for");

   /* Frames to completion, as menu_driver_pump_pending() drives. */
   while (playlist_init_cached_pending() && frames < 10000)
   {
      int k = 2;
      frames++;
      r = playlist_init_cached_continue(budget_countdown, &k);
      if (r > 0)
         playlist_init_cached_finish();
      else if (r < 0)
         break;
   }
   CHECK(!playlist_init_cached_pending(),
         "rebuild-reuse lane: read never completed");

   if (!(cached = playlist_get_cached()))
   {
      CHECK(false, "rebuild-reuse lane: nothing installed");
      saf_vfs_remove();
      return;
   }

   /* In-memory sentinel: cannot survive a re-read from disk. */
   playlist_set_default_core_name(cached, "REBUILD_REUSE_SENTINEL");

   /* The rebuild: same request, same config. */
   {
      int k = 2;
      r = playlist_init_cached_deferred(&cfg, budget_countdown, &k);
   }
   CHECK(r == 1,
         "rebuild-reuse lane: re-request was not served from the "
         "cache (r=%d) - the rebuild frees the playlist it just "
         "installed and starts the read over", r);
   CHECK(!playlist_init_cached_pending(),
         "rebuild-reuse lane: re-request left a parse pending");
   cached = playlist_get_cached();
   CHECK(cached && streq(playlist_get_default_core_name(cached),
            "REBUILD_REUSE_SENTINEL"),
         "rebuild-reuse lane: cache was re-read from disk instead "
         "of reused");

   saf_vfs_remove();
   playlist_free_cached();

   if (failures == had)
      fprintf(stderr,
            "[pass] rebuild-reuse lane (%u frames to install)\n",
            frames);
}


/* --- a copy that cannot be made must not take the old value with it -- */

/* strdup() is wrapped so the failure is produced on demand. Only the
 * copies playlist.c makes while replacing an entry field are denied;
 * everything else the harness needs keeps working. */
static bool deny_strdup;
/* Or denied from the Nth copy on: -1 is off, 0 denies the next one. */
static int  strdup_allowance = -1;

char *__real_strdup(const char *s);

char *__wrap_strdup(const char *s)
{
   if (deny_strdup)
      return NULL;
   if (strdup_allowance >= 0)
   {
      if (strdup_allowance == 0)
         return NULL;
      strdup_allowance--;
   }
   return __real_strdup(s);
}

static void lane_view_strings(void)
{
   playlist_t *view = playlist_view_new();
   struct playlist_entry src = {0};
   const struct playlist_entry *first = NULL, *second = NULL;
   playlist_lend_t *snapshot;
   char path[] = "one.rom";
   char db[] = "System.lpl";
   char core[] = "Core";

   CHECK(view, "create mixed-source view");
   if (!view)
      return;
   src.path      = path;
   src.label     = (char*)"";
   src.core_path = (char*)"core.so";
   src.core_name = core;
   deny_strdup = true;
   CHECK(playlist_view_append(view, &src, db), "pool first view row");
   src.path = (char*)"two.rom";
   src.db_name = db;
   CHECK(playlist_view_append(view, &src, NULL), "pool second view row");
   deny_strdup = false;
   path[0] = db[0] = core[0] = 'X';
   playlist_get_index(view, 0, &first);
   playlist_get_index(view, 1, &second);
   CHECK(first && second && streq(first->path, "one.rom")
         && first->label && !*first->label
         && streq(first->db_name, "System.lpl") && streq(first->core_name, "Core")
         && first->core_name == second->core_name
         && first->core_path == second->core_path
         && first->db_name == second->db_name,
         "view owns its strings and shares repeated metadata");
   snapshot = playlist_lend(view);
   CHECK(snapshot && snapshot->held && !snapshot->own,
         "view lends its own strings");
   strdup_allowance = 1;
   CHECK(!playlist_view_append(view, &src, NULL) && playlist_size(view) == 2,
         "failed append while lent leaves the view intact");
   strdup_allowance = -1;
   CHECK(playlist_view_append(view, &src, NULL), "append while lent");
   playlist_free(view);
   CHECK(snapshot && snapshot->count == 2
         && streq(snapshot->rows[0].path, "one.rom")
         && streq(snapshot->rows[1].db_name, "System.lpl"),
         "view snapshot outlives the source and view");
   playlist_lend_free(snapshot);
}

/* @in as a push stores it: playlist_resolve_path(), which leaves an
 * absolute POSIX path as it is and makes "/games/x" "C:\games\x" on
 * Windows.  Returns @s. */
static const char *pushed_path(char *s, size_t len, const char *in,
      bool is_core)
{
   strlcpy(s, in, len);
   playlist_resolve_path(PLAYLIST_SAVE, is_core, s, len);
   return s;
}

/* playlist_update() used to free an entry's string and then assign the
 * result of strdup(). With no memory to copy into, the field was left
 * NULL and the entry marked modified, so a complete entry became an
 * incomplete one and the next write put that on disk. The update has to
 * leave the entry exactly as it found it instead. */
static void lane_update_survives_failed_copy(void)
{
   unsigned had = failures;
   playlist_config_t cfg;
   playlist_t *pl;
   struct playlist_entry push;
   struct playlist_entry upd;
   const struct playlist_entry *got = NULL;
   char path[512];
   char want[512];

   memset(&cfg, 0, sizeof(cfg));
   snprintf(path, sizeof(path), "%s/oom.lpl", fixture_dir);
   strlcpy(cfg.path, path, sizeof(cfg.path));
   cfg.capacity = 16;

   if (!(pl = playlist_init(&cfg)))
   {
      CHECK(false, "playlist_init failed");
      return;
   }

   memset(&push, 0, sizeof(push));
   push.path      = (char*)"/games/game.bin";
   push.label     = (char*)"Original Label";
   push.core_path = (char*)"/cores/core.so";
   push.core_name = (char*)"Original Core";
   playlist_push(pl, &push);

   CHECK(playlist_size(pl) == 1, "the entry was not pushed");
   playlist_get_index(pl, 0, &got);
   CHECK(got && got->label && !strcmp(got->label, "Original Label"),
         "the pushed label is not what was pushed");

   memset(&upd, 0, sizeof(upd));
   upd.label     = (char*)"Replacement Label";
   upd.core_name = (char*)"Replacement Core";

   deny_strdup = true;
   playlist_update(pl, 0, &upd);
   deny_strdup = false;

   playlist_get_index(pl, 0, &got);
   CHECK(got != NULL, "the entry disappeared");
   if (got)
   {
      CHECK(got->label != NULL,
            "a failed copy left the label NULL instead of keeping it");
      CHECK(got->label && !strcmp(got->label, "Original Label"),
            "a failed copy did not keep the label that was there");
      CHECK(got->core_name != NULL,
            "a failed copy left the core name NULL instead of keeping it");
      CHECK(got->path && !strcmp(got->path,
               pushed_path(want, sizeof(want), "/games/game.bin", false)),
            "a failed copy disturbed a field it was not replacing");
   }
   /* With memory again, the same update lands. */
   playlist_update(pl, 0, &upd);
   playlist_get_index(pl, 0, &got);
   CHECK(got && got->label && !strcmp(got->label, "Replacement Label"),
         "the update did not land once the copy could be made");

   playlist_free(pl);

   if (failures == had)
      fprintf(stderr, "  [pass] a failed copy keeps the entry it could not replace\n");
}

/* playlist_push_runtime() shifted every entry up and then filled the
 * new top one with strdup() results it never checked, so a copy that
 * failed partway left the list one entry longer with no path or no
 * core on top - and the next write put that on disk. The strings are
 * now made first, and a push that cannot make them leaves the list as
 * it was. Every point the copies can fail at is tried: for each, the
 * push either reports failure with the list untouched, or lands
 * complete. */
static void lane_push_runtime_survives_failed_copy(void)
{
   unsigned had = failures;
   int      allow;

   for (allow = 0; allow < 8; allow++)
   {
      playlist_config_t cfg;
      playlist_t *pl;
      struct playlist_entry push;
      struct playlist_entry rt;
      const struct playlist_entry *got = NULL;
      char path[512];
      char want[512];
      bool ok;

      memset(&cfg, 0, sizeof(cfg));
      snprintf(path, sizeof(path), "%s/oom_rt.lpl", fixture_dir);
      strlcpy(cfg.path, path, sizeof(cfg.path));
      cfg.capacity = 16;

      if (!(pl = playlist_init(&cfg)))
      {
         CHECK(false, "playlist_init failed");
         return;
      }

      memset(&push, 0, sizeof(push));
      push.path      = (char*)"/games/first.bin";
      push.label     = (char*)"First";
      push.core_path = (char*)"/cores/core.so";
      push.core_name = (char*)"Core";
      playlist_push(pl, &push);
      CHECK(playlist_size(pl) == 1, "the first entry was not pushed");

      memset(&rt, 0, sizeof(rt));
      rt.path            = (char*)"/games/second.bin";
      rt.core_path       = (char*)"/cores/core.so";
      rt.runtime_str     = (char*)"00:01:00";
      rt.last_played_str = (char*)"2026-09-29 19:00:00";

      strdup_allowance = allow;
      ok = playlist_push_runtime(pl, &rt);
      strdup_allowance = -1;

      if (!ok)
      {
         CHECK(playlist_size(pl) == 1,
               "after %d copies: a failed push changed the number of entries",
               allow);
         playlist_get_index(pl, 0, &got);
         CHECK(got && got->path && !strcmp(got->path,
                  pushed_path(want, sizeof(want), "/games/first.bin", false)),
               "after %d copies: a failed push disturbed the entry on top",
               allow);
      }
      else
      {
         CHECK(playlist_size(pl) == 2,
               "after %d copies: a push that reported success added nothing",
               allow);
         playlist_get_index(pl, 0, &got);
         CHECK(got && got->path && !strcmp(got->path,
                  pushed_path(want, sizeof(want), "/games/second.bin", false)),
               "after %d copies: a push that reported success has no path on top",
               allow);
         CHECK(got && got->core_path && !strcmp(got->core_path,
                  pushed_path(want, sizeof(want), "/cores/core.so", true)),
               "after %d copies: a push that reported success has no core on top",
               allow);
         CHECK(got && got->runtime_str && !strcmp(got->runtime_str, "00:01:00"),
               "after %d copies: a push that reported success lost its runtime",
               allow);
         CHECK(got && got->last_played_str
               && !strcmp(got->last_played_str, "2026-09-29 19:00:00"),
               "after %d copies: a push that reported success lost its last-played",
               allow);
         playlist_get_index(pl, 1, &got);
         CHECK(got && got->path && !strcmp(got->path,
                  pushed_path(want, sizeof(want), "/games/first.bin", false)),
               "after %d copies: the entry that was on top did not move down intact",
               allow);
      }
      playlist_free(pl);
   }

   if (failures == had)
      fprintf(stderr, "  [pass] a push that cannot copy its strings leaves the list alone\n");
}

/* A pushed entry starts with no thumbnail-name flags.  The push
 * shifts the list down one and builds the new entry in slot 0 with
 * read-modify-write setters, so the flag bits it never cleared came
 * from the entry that had been on top. */
static void lane_push_starts_without_thumbnail_flags(void)
{
   unsigned had = failures;
   playlist_config_t cfg;
   playlist_t *pl;
   struct playlist_entry push;
   char path[512];

   memset(&cfg, 0, sizeof(cfg));
   snprintf(path, sizeof(path), "%s/thumb_flags.lpl", fixture_dir);
   strlcpy(cfg.path, path, sizeof(cfg.path));
   cfg.capacity = 16;

   if (!(pl = playlist_init(&cfg)))
   {
      CHECK(false, "playlist_init failed");
      return;
   }

   memset(&push, 0, sizeof(push));
   push.path      = (char*)"/games/first.bin";
   push.core_path = (char*)"/cores/core.so";
   push.core_name = (char*)"Core";
   playlist_push(pl, &push);
   playlist_update_thumbnail_name_flag(pl, 0,
         (enum playlist_thumbnail_name_flags)(PLAYLIST_THUMBNAIL_FLAG_FULL_NAME
         | PLAYLIST_THUMBNAIL_FLAG_STD_NAME
         | PLAYLIST_THUMBNAIL_FLAG_SHORT_NAME
         | PLAYLIST_THUMBNAIL_FLAG_NONE));

   push.path = (char*)"/games/second.bin";
   playlist_push(pl, &push);
   CHECK(playlist_size(pl) == 2, "the second entry was not pushed");
   CHECK(playlist_get_curr_thumbnail_name_flag(pl, 0)
            == PLAYLIST_THUMBNAIL_FLAG_INVALID,
         "a new entry inherited thumbnail flags 0x%x from the old top entry",
         (unsigned)playlist_get_curr_thumbnail_name_flag(pl, 0));
   CHECK(playlist_get_curr_thumbnail_name_flag(pl, 1)
            == (PLAYLIST_THUMBNAIL_FLAG_FULL_NAME
              | PLAYLIST_THUMBNAIL_FLAG_STD_NAME
              | PLAYLIST_THUMBNAIL_FLAG_SHORT_NAME
              | PLAYLIST_THUMBNAIL_FLAG_NONE),
         "the old top entry lost its thumbnail flags when it moved down");

   playlist_free(pl);
   if (failures == had)
      fprintf(stderr, "  [pass] a pushed entry starts without thumbnail flags\n");
}

/* ------------------------------------------------------------------ */
/* push order: pushes put the newest first, a push of what is there  */
/* moves it to the top, a full playlist drops its last entry; checked */
/* against a list kept here through pushes, unchecked pushes, deletes */
/* and clears, on a playlist that was loaded first and one that grows */
/* past where its storage started.                                     */
/* ------------------------------------------------------------------ */

#define ORDER_MAX 4096
#define ORDER_LOADED 10

static unsigned order_seed = 0x9e3779b9u;

static unsigned order_rnd(unsigned n)
{
   order_seed ^= order_seed << 13;
   order_seed ^= order_seed >> 17;
   order_seed ^= order_seed << 5;
   return n ? order_seed % n : 0;
}

static bool order_push(playlist_t *pl, unsigned id, bool unchecked)
{
   char p[64];
   struct playlist_entry e;
   memset(&e, 0, sizeof(e));
   snprintf(p, sizeof(p), "/games/order/%04u.bin", id);
   e.path      = p;
   e.label     = p + 13;
   e.core_path = (char*)"/cores/order_libretro.so";
   e.core_name = (char*)"Order";
   return unchecked ? playlist_push_unchecked(pl, &e)
                    : playlist_push(pl, &e);
}

/* The playlist holds @model[0..@n), newest first */
static bool order_matches(playlist_t *pl, const unsigned *model,
      size_t n, const char *what, unsigned step)
{
   size_t i;
   if (playlist_size(pl) != n)
   {
      CHECK(false, "%s: step %u: size %u, wanted %u", what, step,
            (unsigned)playlist_size(pl), (unsigned)n);
      return false;
   }
   for (i = 0; i < n; i++)
   {
      char want[64];
      const struct playlist_entry *e = NULL;
      playlist_get_index(pl, i, &e);
      snprintf(want, sizeof(want), "/games/order/%04u.bin", model[i]);
      /* Loaded entries retain the JSON spelling. Pushes resolve the
       * path, including the drive and separators on Windows. */
      if (model[i] >= ORDER_LOADED)
         playlist_resolve_path(PLAYLIST_SAVE, false, want, sizeof(want));
      if (!e || !e->path || strcmp(e->path, want))
      {
         CHECK(false, "%s: step %u: entry %u is %s, wanted %s", what,
               step, (unsigned)i, (e && e->path) ? e->path : "(none)",
               want);
         return false;
      }
   }
   return true;
}

/* the model's push: to the front, the last out when full */
static size_t order_model_push(unsigned *model, size_t n, size_t cap,
      unsigned id)
{
   if (n == cap)
      n--;
   memmove(model + 1, model, n * sizeof(*model));
   model[0] = id;
   return n + 1;
}

/* ------------------------------------------------------------------ */
/* dedup push: an entry pushed after its dedup check takes the check's */
/* path ID rather than resolving its path again, and ends the same as */
/* one pushed after the check the usual way: same entries, same paths, */
/* found by later checks and by playlist_entry_exists().              */
/* ------------------------------------------------------------------ */

static void lane_dedup_push(void)
{
   static const char *paths[] = { "/games/dd/a.bin", "/games/dd/b.zip",
      "/games/dd/c.zip#inner.bin", "/games/dd/./d.bin", "/games/dd/a.bin",
      "/games/dd/e.7z", "/games/dd/c.zip#inner.bin", "/games/dd/f.bin",
      "/games/dd/c.zip#other.bin", "/games/dd/b.zip" };
   unsigned had = failures;
   playlist_config_t config;
   char pa[512], pb[512];
   playlist_t *a, *b;
   playlist_dedup_t *da, *db;
   size_t i;

   snprintf(pa, sizeof(pa), "%s/dedup_a.lpl", fixture_dir);
   snprintf(pb, sizeof(pb), "%s/dedup_b.lpl", fixture_dir);
   config_defaults(&config, pa);
   a = playlist_init(&config);
   config_defaults(&config, pb);
   b = playlist_init(&config);
   da = playlist_dedup_init();
   db = playlist_dedup_init();
   CHECK(a && b && da && db, "dedup push: setup");
   if (!a || !b || !da || !db)
      goto done;
   playlist_dedup_seed_step(da, a, NULL, NULL);
   playlist_dedup_seed_step(db, b, NULL, NULL);
   for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++)
   {
      struct playlist_entry e;
      char path[256];
      bool fa, fb;
      memset(&e, 0, sizeof(e));
      strlcpy(path, paths[i], sizeof(path));
      e.path      = path;
      e.label     = path + 10;
      e.core_path = (char*)"DETECT";
      e.core_name = (char*)"DETECT";
      fa = playlist_dedup_check_add(da, a, path, true);
      fb = playlist_dedup_check_add(db, b, path, true);
      CHECK(fa == fb, "dedup push: %s found %d and %d", path, fa, fb);
      if (!fa)
      {
         playlist_push_unchecked(a, &e);
         /* every other one through a copy of the path: not the string
          * the check was given, so pushed the usual way */
         if (i & 1)
         {
            char copy[256];
            strlcpy(copy, path, sizeof(copy));
            e.path = copy;
            playlist_push_unchecked_dedup(b, &e, db);
         }
         else
            playlist_push_unchecked_dedup(b, &e, db);
      }
   }
   CHECK(playlist_size(a) == playlist_size(b) && playlist_size(a) == 7,
         "dedup push: %u and %u entries", (unsigned)playlist_size(a),
         (unsigned)playlist_size(b));
   for (i = 0; i < playlist_size(a) && i < playlist_size(b); i++)
   {
      const struct playlist_entry *x = NULL, *y = NULL;
      playlist_get_index(a, i, &x);
      playlist_get_index(b, i, &y);
      CHECK(x && y && x->path && y->path && !strcmp(x->path, y->path),
            "dedup push: entry %u is %s and %s", (unsigned)i,
            x && x->path ? x->path : "-", y && y->path ? y->path : "-");
   }
   for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++)
      CHECK(     playlist_entry_exists(a, paths[i])
            &&   playlist_entry_exists(b, paths[i])
            &&   playlist_dedup_check_add(db, b, paths[i], false),
            "dedup push: %s not found after", paths[i]);
done:
   playlist_dedup_free(da);
   playlist_dedup_free(db);
   playlist_free(a);
   playlist_free(b);
   if (failures == had)
      fprintf(stderr, "[pass] dedup pushes resolve each path once and match\n");
}

static void dedup_release_run(void *userdata)
{
   playlist_dedup_free((playlist_dedup_t*)userdata);
}

/* Shared path IDs must survive either owner's cleanup, entry replacement
 * and eviction. Include both archive aliasing and separate member paths. */
static void lane_dedup_id_lifetimes(void)
{
   unsigned had = failures;
   unsigned mode;
   for (mode = 0; mode < 5; mode++)
   {
      playlist_config_t config;
      playlist_t *pl;
      playlist_dedup_t *dedup;
      struct playlist_entry e;
      char target[512];
      unsigned i;
      snprintf(target, sizeof(target), "%s/id_lifetime_%u.lpl", fixture_dir, mode);
      config_defaults(&config, target);
      config.capacity = mode == 4 ? 1000 : 3;
      pl = playlist_init(&config);
      dedup = playlist_dedup_init();
      CHECK(pl && dedup, "ID lifetime: setup");
      if (!pl || !dedup)
      {
         playlist_free(pl);
         playlist_dedup_free(dedup);
         continue;
      }
      playlist_dedup_seed_step(dedup, pl, NULL, NULL);
      memset(&e, 0, sizeof(e));
      e.core_path = (char*)"DETECT";
      e.core_name = (char*)"DETECT";
      for (i = 0; i < (mode == 1 || mode == 4 ? 1000 : 30); i++)
      {
         char path[128];
         snprintf(path, sizeof(path), i % 3 == 0 ? "/games/shared/%u.zip"
               : i % 3 == 1 ? "/games/shared/%u.zip#member.bin"
               : "/games/shared/%u.bin", i);
         e.path = path;
         CHECK(!playlist_dedup_check_add(dedup, pl, path, true),
               "ID lifetime: unique path");
         CHECK(playlist_push_unchecked_dedup(pl, &e, dedup),
               "ID lifetime: insert");
         if (mode == 2)
            playlist_delete_index(pl, 0);
      }
      if (mode == 4)
      {
         sthread_t *thread = sthread_create(dedup_release_run, dedup);
         CHECK(thread != NULL, "ID lifetime: release thread");
         if (thread)
         {
            playlist_free(pl);
            pl = NULL;
            sthread_join(thread);
            dedup = NULL;
         }
      }
      else if (mode == 0)
      {
         const struct playlist_entry *entry = NULL;
         playlist_dedup_free(dedup);
         dedup = NULL;
         CHECK(playlist_entry_exists(pl, "/games/shared/29.bin"),
               "ID lifetime: entry survives index");
         playlist_get_index(pl, 0, &entry);
         CHECK(entry && entry->path_id && entry->path_id->real_path,
               "ID lifetime: retained ID");
      }
      else
      {
         if (mode == 3)
         {
            e.path = (char*)"/games/shared/replaced.bin";
            playlist_update(pl, 0, &e);
         }
         playlist_clear(pl);
         CHECK(playlist_dedup_check_add(dedup, pl,
                  "/games/shared/27.zip", false),
               "ID lifetime: index survives removed entries");
      }
      playlist_free(pl);
      playlist_dedup_free(dedup);
   }
   if (failures == had)
      fprintf(stderr, "[pass] shared path ID lifetimes\n");
}

void *__real_calloc(size_t count, size_t size);

void *__wrap_calloc(size_t count, size_t size)
{
   if (deny_lookup_calloc)
   {
      denied_lookup_calloc++;
      return NULL;
   }
   if (count_lookup_malloc)
      lookup_calloc_calls++;
   return __real_calloc(count, size);
}

void *__real_malloc(size_t size);

void *__wrap_malloc(size_t size)
{
   if (deny_lookup_malloc)
   {
      denied_lookup_malloc++;
      return NULL;
   }
   if (count_lookup_malloc)
      lookup_malloc_calls++;
   return __real_malloc(size);
}

static void lane_path_lookup_views(void)
{
   static const char *paths[] = { "/games/views/a.zip",
      "/games/views/a.zip#x.bin", "/games/views/a.zip#y.bin",
      "/games/views/ab.zip", "/games/views/ab.zip#x.bin" };
   unsigned had = failures;
   unsigned fuzzy, i, j;
   for (fuzzy = 0; fuzzy < 2; fuzzy++)
      for (i = 0; i < 5; i++)
      {
         playlist_config_t config;
         playlist_t *pl;
         playlist_dedup_t *dedup;
         struct playlist_entry e;
         char target[512];
         snprintf(target, sizeof(target), "%s/view_%u_%u.lpl", fixture_dir, fuzzy, i);
         config_defaults(&config, target);
         config.fuzzy_archive_match = fuzzy != 0;
         pl = playlist_init(&config);
         dedup = playlist_dedup_init();
         CHECK(pl && dedup, "lookup views: setup");
         if (!pl || !dedup)
         {
            playlist_free(pl);
            playlist_dedup_free(dedup);
            continue;
         }
         memset(&e, 0, sizeof(e));
         e.path = (char*)paths[i];
         e.core_path = (char*)"DETECT";
         e.core_name = (char*)"DETECT";
         playlist_dedup_seed_step(dedup, pl, NULL, NULL);
         CHECK(!playlist_dedup_check_add(dedup, pl, e.path, true),
               "lookup views: new path");
         CHECK(playlist_push_unchecked_dedup(pl, &e, dedup),
               "lookup views: insert view into owned storage");
         for (j = 0; j < 5; j++)
         {
            const struct playlist_entry *found = NULL;
            bool expected = i == j || (fuzzy && (
                     (i == 0 && (j == 1 || j == 2))
                  || (j == 0 && (i == 1 || i == 2))
                  || (i == 3 && j == 4) || (i == 4 && j == 3)));
            bool exists, indexed;
            lookup_malloc_calls = 0;
            count_lookup_malloc = true;
            exists = playlist_entry_exists(pl, paths[j]);
            playlist_get_index_by_path(pl, paths[j], &found);
            indexed = playlist_dedup_check_add(dedup, pl, paths[j], false);
            if (expected)
               indexed = indexed && playlist_dedup_check_add(dedup, pl, paths[j], true);
            count_lookup_malloc = false;
            CHECK(lookup_malloc_calls == 0, "lookup views: %u temporary allocations",
                  lookup_malloc_calls);
            CHECK(exists == expected,
                  "lookup views: exists %u/%u/%u", fuzzy, i, j);
            CHECK((found != NULL) == expected,
                  "lookup views: get %u/%u/%u", fuzzy, i, j);
            CHECK(indexed == expected,
                  "lookup views: index %u/%u/%u", fuzzy, i, j);
         }
         {
            const struct playlist_entry *entry = NULL;
            playlist_get_index(pl, 0, &entry);
            lookup_malloc_calls = 0;
            count_lookup_malloc = true;
            if (entry)
               playlist_delete_by_path(pl, entry->path);
            count_lookup_malloc = false;
            CHECK(lookup_malloc_calls == 0, "lookup views: delete temporary allocation");
            CHECK(playlist_size(pl) == 0, "lookup views: delete borrowed entry path");
         }
         playlist_dedup_free(dedup);
         dedup = playlist_dedup_init();
         CHECK(dedup != NULL, "lookup views: fresh failure index");
         playlist_dedup_seed_step(dedup, pl, NULL, NULL);
         e.path = (char*)"/games/views/new.bin";
         denied_lookup_malloc = 0;
         deny_lookup_malloc = true;
         CHECK(!playlist_dedup_check_add(dedup, pl, e.path, true),
               "lookup views: failed owned ID copy");
         deny_lookup_malloc = false;
         CHECK(denied_lookup_malloc != 0, "lookup views: ID allocation denied");
         CHECK(playlist_push_unchecked_dedup(pl, &e, dedup),
               "lookup views: fallback push after ID allocation failure");
         CHECK(playlist_dedup_check_add(dedup, pl, e.path, false),
               "lookup views: fallback index includes inserted path");
         playlist_dedup_free(dedup);
         playlist_free(pl);
      }
   if (failures == had)
      fprintf(stderr, "[pass] temporary path lookup views\n");
}

static void lane_dedup_id_blocks(void)
{
   unsigned had = failures;
   unsigned i;
   playlist_config_t config;
   playlist_t *pl;
   playlist_dedup_t *dedup, *seeded;
   struct playlist_entry e;
   char target[512];
   snprintf(target, sizeof(target), "%s/id_blocks.lpl", fixture_dir);
   config_defaults(&config, target);
   config.capacity = 2048;
   pl = playlist_init(&config);
   dedup = playlist_dedup_init();
   seeded = playlist_dedup_init();
   CHECK(pl && dedup && seeded, "ID blocks: setup");
   if (!pl || !dedup || !seeded)
      goto done;
   playlist_dedup_seed_step(dedup, pl, NULL, NULL);
   memset(&e, 0, sizeof(e));
   e.core_path = (char*)"DETECT";
   e.core_name = (char*)"DETECT";
   lookup_malloc_calls = 0;
   count_lookup_malloc = true;
   for (i = 0; i < 1000; i++)
   {
      char path[128];
      snprintf(path, sizeof(path), "/games/blocks/%u.zip#member.bin", i);
      e.path = path;
      CHECK(!playlist_dedup_check_add(dedup, pl, path, true), "ID blocks: unique");
      CHECK(playlist_push_unchecked_dedup(pl, &e, dedup), "ID blocks: insert");
   }
   count_lookup_malloc = false;
   CHECK(lookup_malloc_calls < 128, "ID blocks: %u mallocs for 1000 entries",
         lookup_malloc_calls);
   e.path = (char*)"/games/blocks/standalone.bin";
   CHECK(!playlist_dedup_check_add(dedup, pl, e.path, true), "ID blocks: standalone path");
   CHECK(playlist_push_unchecked(pl, &e), "ID blocks: standalone insert");
   {
      char path[PATH_MAX_LENGTH];
      const struct playlist_entry *entry = NULL;
      size_t prefix = sizeof(path) - 24;
      memset(path, 'a', prefix);
      path[0] = '/';
      for (i = 8; i < prefix; i += 8)
         path[i] = '/';
      strlcpy(path + prefix, "set.zip#member.rom", sizeof(path) - prefix);
      e.path = path;
      CHECK(!playlist_dedup_check_add(dedup, pl, path, true), "ID blocks: long path");
      CHECK(playlist_push_unchecked_dedup(pl, &e, dedup), "ID blocks: long insert");
      playlist_get_index(pl, 0, &entry);
      CHECK(entry && entry->path_id && entry->path_id->archive_path
            && !strchr(entry->path_id->archive_path, '#'),
            "ID blocks: oversized ID owns its archive prefix");
      CHECK(playlist_entry_exists(pl, path), "ID blocks: long path lookup");
   }
   lookup_malloc_calls = 0;
   count_lookup_malloc = true;
   playlist_dedup_seed_step(seeded, pl, NULL, NULL);
   count_lookup_malloc = false;
   CHECK(lookup_malloc_calls == 0, "ID blocks: seeding copied %u cached IDs",
         lookup_malloc_calls);
   playlist_dedup_free(dedup);
   dedup = NULL;
   CHECK(playlist_entry_exists(pl, "/games/blocks/0.zip#member.bin"),
         "ID blocks: playlist survives original index");
   playlist_clear(pl);
   CHECK(playlist_dedup_check_add(seeded, pl,
            "/games/blocks/999.zip#member.bin", false),
         "ID blocks: second index survives entries and original index");
   CHECK(playlist_dedup_check_add(seeded, pl, "/games/blocks/standalone.bin", false),
         "ID blocks: retained standalone ID survives entry cleanup");

   /* Keep one populated block alive, then deny its successor. */
   playlist_dedup_free(seeded);
   seeded = playlist_dedup_init();
   CHECK(seeded != NULL, "ID blocks: failure index");
   playlist_dedup_seed_step(seeded, pl, NULL, NULL);
   e.path = (char*)"/games/blocks/first.bin";
   CHECK(!playlist_dedup_check_add(seeded, pl, e.path, true), "ID blocks: first");
   CHECK(playlist_push_unchecked_dedup(pl, &e, seeded), "ID blocks: first insert");
   denied_lookup_malloc = 0;
   for (i = 0; i < 1000 && !denied_lookup_malloc; i++)
   {
      char path[128];
      snprintf(path, sizeof(path), "/games/blocks/fill_%u.bin", i);
      e.path = path;
      deny_lookup_malloc = true;
      CHECK(!playlist_dedup_check_add(seeded, pl, path, true), "ID blocks: fill");
      deny_lookup_malloc = false;
      CHECK(playlist_push_unchecked_dedup(pl, &e, seeded), "ID blocks: fill insert");
      CHECK(playlist_dedup_check_add(seeded, pl, path, false),
            "ID blocks: fallback includes inserted entry");
   }
   CHECK(denied_lookup_malloc != 0, "ID blocks: successor allocation denied");
   playlist_dedup_free(seeded);
   seeded = NULL;
   CHECK(playlist_entry_exists(pl, "/games/blocks/first.bin"),
         "ID blocks: old block survives degradation and index cleanup");
done:
   playlist_dedup_free(dedup);
   playlist_dedup_free(seeded);
   playlist_free(pl);
   if (failures == had)
      fprintf(stderr, "[pass] pooled path IDs, seeding and failed block growth\n");
}

static void lane_dedup_uncached_seed_blocks(void)
{
   unsigned had = failures;
   playlist_config_t config;
   playlist_t *pl;
   playlist_dedup_t *dedup;
   char target[512];
   char *doc = big_fixture_doc(1000, "/games");
   CHECK(doc != NULL, "seed blocks: document");
   if (!doc)
      return;
   snprintf(target, sizeof(target), "%s/seed_blocks.lpl", fixture_dir);
   CHECK(write_whole(target, doc), "seed blocks: write");
   free(doc);
   config_defaults(&config, target);
   config.capacity = 2048;
   pl = playlist_init(&config);
   dedup = playlist_dedup_init();
   CHECK(pl && dedup, "seed blocks: setup");
   if (pl && dedup)
   {
      lookup_malloc_calls = 0;
      lookup_calloc_calls = 0;
      count_lookup_malloc = true;
      playlist_dedup_seed_step(dedup, pl, NULL, NULL);
      count_lookup_malloc = false;
      CHECK(lookup_malloc_calls < 128, "seed blocks: %u mallocs for 1000 uncached IDs",
            lookup_malloc_calls);
      CHECK(lookup_calloc_calls == 1, "seed blocks: %u table allocations",
            lookup_calloc_calls);
      playlist_clear(pl);
      CHECK(playlist_dedup_check_add(dedup, pl, "/games/dir000/game00000.bin", false),
            "seed blocks: index survives source entries");
   }
   playlist_dedup_free(dedup);
   playlist_free(pl);
   if (failures == had)
      fprintf(stderr, "[pass] pooled IDs while seeding parsed entries\n");
}

static void lane_dedup_table_ownership(void)
{
   static const char *collisions[] = { "/games/tag/a517c8b817a3748b.bin",
      "/games/tag/98ea75f203160261.bin" };
   unsigned had = failures;
   unsigned i;
   uint32_t first_hash = 0;
   playlist_config_t config;
   playlist_t *pl;
   playlist_dedup_t *dedup;
   struct playlist_entry e;
   char target[512];
   snprintf(target, sizeof(target), "%s/table_owners.lpl", fixture_dir);
   config_defaults(&config, target);
   config.capacity = 1;
   pl = playlist_init(&config);
   dedup = playlist_dedup_init();
   CHECK(pl && dedup, "table owners: setup");
   if (!pl || !dedup)
      goto done;
   playlist_dedup_seed_step(dedup, pl, NULL, NULL);
   memset(&e, 0, sizeof(e));
   e.core_path = (char*)"DETECT";
   e.core_name = (char*)"DETECT";
   for (i = 0; i < 2; i++)
   {
      const struct playlist_entry *entry = NULL;
      e.path = (char*)collisions[i];
      CHECK(!playlist_dedup_check_add(dedup, pl, e.path, true),
            "table owners: distinct paths with matching cached hash bits");
      CHECK(playlist_push_unchecked_dedup(pl, &e, dedup), "table owners: collision insert");
      playlist_get_index(pl, 0, &entry);
      if (entry && entry->path_id)
      {
#ifndef _WIN32
         if (i)
            CHECK((first_hash ^ entry->path_id->real_path_hash) == (uint32_t)0x80000000,
                  "table owners: fixture differs only in the ownership bit");
#endif
         first_hash = entry->path_id->real_path_hash;
      }
   }
   (void)first_hash;
   for (i = 0; i < 1100; i++)
   {
      char path[128];
      snprintf(path, sizeof(path), "/games/owners/%u.zip#member.bin", i);
      e.path = path;
      CHECK(!playlist_dedup_check_add(dedup, pl, path, true), "table owners: unique");
      CHECK(playlist_push_unchecked_dedup(pl, &e, dedup), "table owners: insert");
   }
   CHECK(playlist_dedup_check_add(dedup, pl, collisions[0], false)
         && playlist_dedup_check_add(dedup, pl, collisions[1], false),
         "table owners: both hashes survive rehash and eviction");
   denied_lookup_calloc = 0;
   for (i = 0; i < 4096 && !denied_lookup_calloc; i++)
   {
      char path[128];
      snprintf(path, sizeof(path), "/games/owners/grow_%u.zip#member.bin", i);
      e.path = path;
      deny_lookup_calloc = true;
      CHECK(!playlist_dedup_check_add(dedup, pl, path, true), "table owners: grow");
      deny_lookup_calloc = false;
      CHECK(playlist_push_unchecked_dedup(pl, &e, dedup), "table owners: fallback push");
      CHECK(playlist_dedup_check_add(dedup, pl, path, false), "table owners: fallback lookup");
   }
   CHECK(denied_lookup_calloc != 0, "table owners: failed table growth");
   CHECK(!playlist_dedup_check_add(dedup, pl, collisions[0], false),
         "table owners: degraded lookup uses the remaining entry");
done:
   playlist_dedup_free(dedup);
   playlist_free(pl);
   if (failures == had)
      fprintf(stderr, "[pass] table-owned IDs, cached hash collisions and failed growth\n");
}

static void lane_push_order(void)
{
   unsigned had = failures;
   static unsigned model[ORDER_MAX];
   char path[512];
   char doc[4096];
   size_t _len = 0, n = 0, cap = 37;
   unsigned i, step, next_id = 0;
   playlist_config_t config;
   playlist_t *pl;

   /* loaded first: ten entries appended where the file lists them */
   _len += (size_t)snprintf(doc + _len, sizeof(doc) - _len,
         "{\n  \"version\": \"1.5\",\n  \"items\": [\n");
   for (i = 0; i < ORDER_LOADED; i++)
      _len += (size_t)snprintf(doc + _len, sizeof(doc) - _len,
            "    { \"path\": \"/games/order/%04u.bin\", \"label\": \"%04u.bin\","
            " \"core_path\": \"/cores/order_libretro.so\", \"core_name\": \"Order\" }%s\n",
            next_id + i, next_id + i, (i + 1 < ORDER_LOADED) ? "," : "");
   _len += (size_t)snprintf(doc + _len, sizeof(doc) - _len, "  ]\n}\n");
   snprintf(path, sizeof(path), "%s/order.lpl", fixture_dir);
   CHECK(write_whole(path, doc), "fixture write");
   config_defaults(&config, path);
   config.capacity = cap;
   if (!(pl = playlist_init(&config)))
   {
      CHECK(false, "push order: init failed");
      return;
   }
   for (i = 0; i < ORDER_LOADED; i++)
      model[n++] = next_id++;
   order_matches(pl, model, n, "push order: loaded", 0);

   for (step = 1; step <= 3000 && failures == had; step++)
   {
      unsigned op = order_rnd(100);
      if (op < 40)
      {
         /* new: either push puts it first */
         unsigned id = next_id++;
         CHECK(order_push(pl, id, op < 20), "push order: step %u: new push failed", step);
         n = order_model_push(model, n, cap, id);
      }
      else if (op < 70 && n)
      {
         /* there already: to the top, or nothing where it is first */
         size_t at   = order_rnd((unsigned)n);
         unsigned id = model[at];
         bool pushed = order_push(pl, id, false);
         CHECK(pushed == (at != 0), "push order: step %u: push of entry %u returned %d",
               step, (unsigned)at, (int)pushed);
         if (at)
         {
            memmove(model + 1, model, at * sizeof(*model));
            model[0] = id;
         }
      }
      else if (op < 90 && n)
      {
         size_t at = order_rnd((unsigned)n);
         playlist_delete_index(pl, at);
         memmove(model + at, model + at + 1, (n - at - 1) * sizeof(*model));
         n--;
      }
      else if (op < 92)
      {
         playlist_clear(pl);
         n = 0;
      }
      else
         continue;
      order_matches(pl, model, n, "push order", step);
   }
   playlist_free(pl);

   /* grown: thousands of pushes to the front of one playlist */
   config_defaults(&config, path);
   config.capacity = ORDER_MAX;
   remove(path);
   if (!(pl = playlist_init(&config)))
   {
      CHECK(false, "push order: second init failed");
      return;
   }
   n = 0;
   for (i = 0; i < ORDER_MAX - 1; i++)
   {
      unsigned id = next_id++;
      CHECK(order_push(pl, id, (i & 1) != 0), "push order: grow push %u failed", i);
      n = order_model_push(model, n, ORDER_MAX, id);
   }
   order_matches(pl, model, n, "push order: grown", 0);
   playlist_free(pl);

   if (failures == had)
      printf("  [pass] pushes keep the newest first, bump, evict and delete as a list would\n");
}

/* A write a batch at a time is byte for byte the one-shot write, in
 * each format; one abandoned part way leaves the file as it was and no
 * temporary behind. */
static bool write_steps_flip;
static bool write_steps_budget(void *ud)
{
   (void)ud;
   write_steps_flip = !write_steps_flip;
   return write_steps_flip;
}

static void write_steps_fixture(const char *path)
{
   unsigned i;
   FILE *f = fopen(path, "wb");
   if (!f)
      return;
   fprintf(f, "{\"version\": \"1.5\", \"base_content_directory\": \"/r\","
         " \"scan_content_dir\": \"/r\", \"scan_file_exts\": \"nes\","
         " \"scan_database_name\": \"T\", \"scan_search_recursively\": true,"
         " \"label_display_mode\": 1, \"sort_mode\": 1, \"items\": [");
   for (i = 0; i < 200; i++)
   {
      fprintf(f, "%s{\"path\": \"/r/g%u.nes\", \"label\": \"Game \\u00e9 %u\","
            " \"core_path\": \"DETECT\", \"core_name\": \"DETECT\","
            " \"crc32\": \"%08X|crc\", \"db_name\": \"T.lpl\"",
            i ? ", " : "", i, i, i * 2654435761u);
      if (i % 7 == 0)
         fprintf(f, ", \"entry_slot\": %u", i % 5 + 1);
      if (i % 11 == 0)
         fprintf(f, ", \"subsystem_ident\": \"sgb\", \"subsystem_name\":"
               " \"S \\\"GB\\\"\", \"subsystem_roms\": [\"/r/a%u.gb\", \"\","
               " \"/r/b.sgb\"]", i);
      fprintf(f, "}");
   }
   fprintf(f, "]}\n");
   fclose(f);
}

static playlist_t *write_steps_load(playlist_config_t *config,
      const char *src, const char *path, unsigned format)
{
   long len;
   char *data = slurp(src, &len);
   playlist_t *pl;
   FILE *f    = fopen(path, "wb");
   if (f)
   {
      if (data)
         fwrite(data, 1, (size_t)len, f);
      fclose(f);
   }
   free(data);
   config_defaults(config, path);
   config->capacity   = 1000;
   config->old_format = format == 1;
   config->compress   = format == 2;
   playlist_config_set_path(config, path);
   if ((pl = playlist_init(config)))
      playlist_set_default_core_path(pl, "/c/new_libretro.so");
   return pl;
}

static void lane_write_steps(void)
{
   char src[512], one[512], step[512], tmp[520];
   unsigned format;
   unsigned had = failures;

   snprintf(src,  sizeof(src),  "%s/ws_src.lpl",  fixture_dir);
   snprintf(one,  sizeof(one),  "%s/ws_one.lpl",  fixture_dir);
   snprintf(step, sizeof(step), "%s/ws_step.lpl", fixture_dir);
   snprintf(tmp,  sizeof(tmp),  "%s.tmp", step);
   write_steps_fixture(src);

   for (format = 0; format < 3; format++)
   {
      playlist_config_t c1, c2;
      playlist_t *a = write_steps_load(&c1, src, one, format);
      playlist_t *b = write_steps_load(&c2, src, step, format);
      playlist_write_t *w;
      char *da, *db, *before;
      long la, lb, lbefore;
      unsigned calls = 0;

      CHECK(a && b && playlist_size(b) == 200, "write steps: load");
      if (!a || !b)
      {
         playlist_free(a);
         playlist_free(b);
         return;
      }
      playlist_write_file(a);
      w = playlist_write_begin(b);
      CHECK(w != NULL, "write steps: begin (format %u)", format);
      while (!playlist_write_step(w, b, write_steps_budget, NULL))
         calls++;
      CHECK(calls > 10, "write steps: %u calls", calls);
      CHECK(playlist_write_end(w, b), "write steps: end (format %u)", format);
      CHECK(!playlist_is_modified(b), "write steps: saved");
      da = slurp(one, &la);
      db = slurp(step, &lb);
      CHECK(da && db && la == lb && !memcmp(da, db, (size_t)la),
            "write steps: format %u differs (%ld vs %ld bytes)", format,
            la, lb);
      free(da);
      free(db);

      /* Abandoned part way */
      before = slurp(step, &lbefore);
      playlist_set_default_core_path(b, "/c/other_libretro.so");
      w = playlist_write_begin(b);
      CHECK(w && !playlist_write_step(w, b, write_steps_budget, NULL),
            "write steps: a step that stops");
      playlist_write_abort(w);
      db = slurp(step, &lb);
      CHECK(before && db && lb == lbefore && !memcmp(before, db,
               (size_t)lb), "write steps: an abort changed the file");
      CHECK(!path_is_valid(tmp), "write steps: an abort left %s", tmp);
      CHECK(playlist_is_modified(b), "write steps: unsaved after abort");
      free(before);
      free(db);
      playlist_free(a);
      playlist_free(b);
   }
   if (failures == had)
      fprintf(stderr, "[pass] write steps lane\n");
}

/* playlist_qsort() leaves a playlist in name order alone (the menu
 * sorts it at every open), and still sorts one that is not. */
static const char *sort_key(const struct playlist_entry *e, char *buf,
      size_t len)
{
   if (e->label && *e->label)
      return e->label;
   buf[0] = '\0';
   if (e->path && *e->path)
      fill_pathname(buf, path_basename_nocompression(e->path), "", len);
   return buf;
}

static void lane_sort(void)
{
   static const char *labels[] = { "Alpha", "alpha", "Beta", "", "gamma",
      "Delta", "beta" };
   unsigned had = failures;
   char path[512];
   char *doc;
   size_t _len = 0, i, n = 200;
   unsigned round;
   playlist_config_t config;
   uint32_t x = 99;

   snprintf(path, sizeof(path), "%s/sort.lpl", fixture_dir);
   if (!(doc = (char*)malloc(64 * 1024)))
      return;
   for (round = 0; round < 2; round++)
   {
      playlist_t *pl;
      const struct playlist_entry *e;
      const char **before;
      _len = (size_t)snprintf(doc, 64 * 1024,
            "{\n  \"version\": \"1.5\",\n  \"items\": [\n");
      for (i = 0; i < n; i++)
      {
         x = x * 1664525u + 1013904223u;
         _len += (size_t)snprintf(doc + _len, 64 * 1024 - _len,
               "    { \"path\": \"/g/%c%03u.bin\", \"label\": \"%s\" }%s\n",
               'a' + (x >> 28) % 5, (unsigned)i,
               labels[(x >> 8) % (sizeof(labels) / sizeof(labels[0]))],
               (i + 1 < n) ? "," : "");
      }
      _len += (size_t)snprintf(doc + _len, 64 * 1024 - _len, "  ]\n}\n");
      CHECK(write_whole(path, doc), "sort: fixture write");
      config_defaults(&config, path);
      config.capacity = 1000;
      if (!(pl = playlist_init(&config)))
      {
         CHECK(false, "sort: init failed");
         break;
      }
      playlist_qsort(pl);
      for (i = 1; i < playlist_size(pl); i++)
      {
         char ba[256], bb[256];
         const struct playlist_entry *a = NULL, *b = NULL;
         playlist_get_index(pl, i - 1, &a);
         playlist_get_index(pl, i, &b);
         CHECK(strcasecmp(sort_key(a, ba, sizeof(ba)),
                  sort_key(b, bb, sizeof(bb))) <= 0,
               "sort: entries %u and %u out of order", (unsigned)i - 1,
               (unsigned)i);
      }
      /* Sorted: a second sort moves nothing */
      before = (const char**)malloc(n * sizeof(*before));
      for (i = 0; before && i < n; i++)
      {
         playlist_get_index(pl, i, &e);
         before[i] = e->path;
      }
      playlist_qsort(pl);
      for (i = 0; before && i < n; i++)
      {
         playlist_get_index(pl, i, &e);
         CHECK(e->path == before[i], "sort: a sorted playlist moved at %u",
               (unsigned)i);
      }
      free(before);
      playlist_free(pl);
   }
   free(doc);
   if (failures == had)
      fprintf(stderr, "[pass] sort lane\n");
}


static void lane_view_metadata(void)
{
   char src[512], dest[512];
   unsigned format;
   const struct playlist_entry *entry;
   struct playlist_entry key_entry;
   static playlist_config_t cfg;
   playlist_t *pl;
   const char *key;
   size_t length;
   snprintf(src, sizeof(src), "%s/view_src.lpl", fixture_dir);
   snprintf(dest, sizeof(dest), "%s/view_dest.lpl", fixture_dir);
   CHECK(write_whole(src, "{\"items\":[{\"path\":\"/a/z.rom\",\"label\":\"Zulu\"},"
            "{\"path\":\"/b/a.rom\",\"label\":\"Alpha\"}]}"), "view fixture");
   for (format = 0; format < 3; format++)
   {
      pl = write_steps_load(&cfg, src, dest, format);
      CHECK(pl != NULL, "view load");
      if (!pl)
         continue;
      CHECK(playlist_get_view_sort_mode(pl) == PLAYLIST_VIEW_SORT_DEFAULT
            && playlist_get_view_group_mode(pl) == PLAYLIST_VIEW_GROUP_NONE,
            "old files default to ungrouped playlist order");
      playlist_set_view_sort_mode(pl, PLAYLIST_VIEW_SORT_TITLE_DESCENDING);
      playlist_set_view_group_mode(pl, PLAYLIST_VIEW_GROUP_FOLDER);
      playlist_set_view_sort_mode(pl, (enum playlist_view_sort_mode)-1);
      playlist_set_view_group_mode(pl, PLAYLIST_VIEW_GROUP_LAST);
      playlist_write_file(pl);
      playlist_free(pl);
      pl = playlist_init(&cfg);
      CHECK(pl && playlist_size(pl) == 2, "view roundtrip format %u", format);
      CHECK(playlist_get_view_sort_mode(pl) == PLAYLIST_VIEW_SORT_TITLE_DESCENDING
            && playlist_get_view_group_mode(pl) == PLAYLIST_VIEW_GROUP_FOLDER,
            "view metadata roundtrip format %u", format);
      if (pl && playlist_size(pl) == 2)
      {
         playlist_get_index(pl, 0, &entry);
         CHECK(streq(entry->label, "Zulu"), "view choice changed saved entry order");
      }
      playlist_free(pl);
   }
   config_defaults(&cfg, src);
   CHECK(write_whole(src, "{\"view_sort_mode\":99,\"view_group_mode\":4294967299,\"items\":[]}"),
         "invalid view metadata fixture");
   pl = playlist_init(&cfg);
   CHECK(playlist_get_view_sort_mode(pl) == PLAYLIST_VIEW_SORT_DEFAULT
         && playlist_get_view_group_mode(pl) == PLAYLIST_VIEW_GROUP_NONE,
         "invalid view enums ignored");
   memset(&key_entry, 0, sizeof(key_entry));
   key_entry.path = "/games/set/archive.zip#nested/game.rom";
   key = playlist_entry_group_key(pl, &key_entry, PLAYLIST_VIEW_GROUP_FOLDER, &length);
   CHECK(length == strlen("/games/set") && !memcmp(key, "/games/set", length),
         "archive groups by containing folder");
   key_entry.path = "C:\\game.rom";
   key = playlist_entry_group_key(pl, &key_entry, PLAYLIST_VIEW_GROUP_FOLDER, &length);
   CHECK(length == 3 && !memcmp(key, "C:\\", length), "drive root folder");
   key_entry.path = "/game.rom";
   key = playlist_entry_group_key(pl, &key_entry, PLAYLIST_VIEW_GROUP_FOLDER, &length);
   CHECK(length == 1 && *key == '/', "POSIX root folder");
   key_entry.path = "game.rom";
   playlist_entry_group_key(pl, &key_entry, PLAYLIST_VIEW_GROUP_FOLDER, &length);
   CHECK(length == 0, "relative filename has no folder");
   key_entry.db_name = "System.lpl";
   key = playlist_entry_group_key(pl, &key_entry, PLAYLIST_VIEW_GROUP_SYSTEM, &length);
   CHECK(key == key_entry.db_name && length == 10, "system key borrows database name");
   key_entry.core_name = "DETECT";
   playlist_set_default_core_name(pl, "Fallback Core");
   key = playlist_entry_group_key(pl, &key_entry, PLAYLIST_VIEW_GROUP_CORE, &length);
   CHECK(length == 13 && !memcmp(key, "Fallback Core", length), "default core group");
   key_entry.core_name = "Specific Core";
   key = playlist_entry_group_key(pl, &key_entry, PLAYLIST_VIEW_GROUP_CORE, &length);
   CHECK(key == key_entry.core_name && length == 13, "entry core takes precedence");
   playlist_free(pl);
}

/* Bulk strings can be lent directly. A shared store makes later pushes
 * use individual copies, whose failure must preserve a full playlist
 * and leave the dedup index answering from the actual entries. */
static void lane_bulk_strings_and_failed_insert(void)
{
   unsigned had = failures;
   playlist_config_t cfg;
   playlist_t *pl = NULL;
   playlist_dedup_t *dedup = NULL;
   playlist_lend_t *view = NULL;
   const struct playlist_entry *kept = NULL;
   struct playlist_entry first, rejected;
   char path[512];

   snprintf(path, sizeof(path), "%s/bulk_owned.lpl", fixture_dir);
   config_defaults(&cfg, path);
   cfg.capacity = 1;
   pl = playlist_init(&cfg);
   dedup = playlist_dedup_init();
   CHECK(pl && dedup, "bulk strings: setup");
   if (!pl || !dedup)
      goto done;
   playlist_dedup_seed_step(dedup, pl, NULL, NULL);
   memset(&first, 0, sizeof(first));
   first.path = (char*)"/games/bulk/first.rom";
   first.label = (char*)"First";
   first.core_path = first.core_name = (char*)"DETECT";
   first.db_name = (char*)"Bulk.lpl";
   first.crc32 = (char*)"00000000|crc";

   deny_strdup = true;
   CHECK(!playlist_dedup_check_add(dedup, pl, first.path, true),
         "bulk strings: first entry absent");
   CHECK(playlist_push_unchecked_dedup(pl, &first, dedup),
         "bulk strings: stored without individual copies");
   deny_strdup = false;
   view = playlist_lend(pl);
   CHECK(view && view->held && !view->own,
         "bulk strings: snapshot retains the store directly");
   if (!view || !view->held || view->own)
      goto done;
   CHECK(!menu_string_store_limit_growth(view->held, 4096),
         "bulk strings: retained storage cannot be changed");

   rejected = first;
   rejected.path = (char*)"/games/bulk/rejected.rom";
   rejected.label = (char*)"Rejected";
   deny_strdup = true;
   CHECK(!playlist_push(pl, &rejected),
         "bulk strings: failed ordinary push is refused");
   deny_strdup = false;
   playlist_get_index(pl, 0, &kept);
   CHECK(playlist_size(pl) == 1 && kept && streq(kept->label, "First"),
         "bulk strings: failed push keeps the full playlist");

   CHECK(!playlist_dedup_check_add(dedup, pl, rejected.path, true),
         "bulk strings: rejected path begins absent");
   strdup_allowance = 2;
   CHECK(!playlist_push_unchecked_dedup(pl, &rejected, dedup),
         "bulk strings: partially copied batch entry is refused");
   strdup_allowance = -1;
   playlist_get_index(pl, 0, &kept);
   CHECK(playlist_size(pl) == 1 && kept && streq(kept->label, "First"),
         "bulk strings: partial copy preserves existing data");
   CHECK(!playlist_dedup_check_add(dedup, pl, rejected.path, false),
         "bulk strings: failed insertion is absent from dedup");
   CHECK(playlist_dedup_check_add(dedup, pl, first.path, false),
         "bulk strings: existing data remains in dedup");
   CHECK(playlist_push_unchecked_dedup(pl, &rejected, dedup),
         "bulk strings: retry succeeds through the fallback");
   playlist_clear(pl);
   playlist_free(pl);
   pl = NULL;
   CHECK(view->count == 1 && streq(view->rows[0].label, "First")
         && streq(view->rows[0].db_name, "Bulk.lpl")
         && streq(view->rows[0].crc32, "00000000|crc"),
         "bulk strings: snapshot outlives mutation, clear and free");

done:
   deny_strdup = false;
   strdup_allowance = -1;
   playlist_dedup_free(dedup);
   playlist_free(pl);
   playlist_lend_free(view);
   if (failures == had)
      fprintf(stderr, "[pass] bulk strings, retained snapshots and failed insertion\n");
}
int main(int argc, char *argv[])
{
   char cmd[600];

   (void)argc;
   (void)argv;

   verbosity_enable();

   {
      /* The system's temporary folder: a native Windows build has no
       * /tmp, and system() runs cmd.exe there, not a POSIX shell. */
#ifdef _WIN32
      const char *tmp = getenv("TEMP");
      if (!tmp || !*tmp)
         tmp = getenv("TMP");
#else
      const char *tmp = getenv("TMPDIR");
#endif
      if (!tmp || !*tmp)
         tmp = "/tmp";
      snprintf(fixture_dir, sizeof(fixture_dir),
            "%s/playlist_fixture_%ld", tmp, (long)getpid());
   }
   if (!path_mkdir(fixture_dir))
   {
      fprintf(stderr, "fixture mkdir failed: %s\n", fixture_dir);
      return 1;
   }

   lane_view_strings();
   lane_json_full();
   lane_json_truncated();
   lane_old_format();
   lane_compressed();
   lane_missing();
   lane_share_unread("smb://host/a.lpl", "./smb:/host");
   lane_drive_away();
   share_asked = 0;
   lane_share_unread("local/a.lpl", "./local");
   lane_capacity();
   lane_old_format_settings();
   lane_entry_slot();
   lane_full_disk();
   lane_portable_read();
   lane_budgeted_json();
   lane_budgeted_old_format();
   lane_budgeted_autofix();
   lane_abort_midway();
   lane_cache_reuse();
   lane_cache_worker_write();
   lane_header_only();
   lane_switch_playlist_never_shows_previous();
   lane_switch_supersedes_pending();
   lane_saf_slow_reads();
   lane_pump_completes_without_input();
   lane_rebuild_reuses_deferred_install();
   lane_update_survives_failed_copy();
   lane_push_runtime_survives_failed_copy();
   lane_push_starts_without_thumbnail_flags();
   lane_push_order();
   lane_dedup_push();
   lane_path_lookup_views();
   lane_dedup_id_blocks();
   lane_dedup_uncached_seed_blocks();
   lane_dedup_table_ownership();
   lane_dedup_id_lifetimes();
   lane_bulk_strings_and_failed_insert();
   lane_write_steps();
   lane_sort();
   lane_view_metadata();

#ifdef _WIN32
   {
      char *c;
      snprintf(cmd, sizeof(cmd), "rmdir /s /q \"%s\" >nul 2>&1",
            fixture_dir);
      for (c = cmd; *c; c++)
         if (*c == '/')
            *c = '\\';
   }
#else
   snprintf(cmd, sizeof(cmd), "rm -rf '%s' 2>/dev/null", fixture_dir);
#endif
   if (system(cmd) != 0) { }

   if (failures)
   {
      fprintf(stderr, "FAIL playlist_parity_test: %u failures\n", failures);
      return 1;
   }
   fprintf(stderr, "PASS playlist_parity_test\n");
   return 0;
}
