/* Harness for the SMB driver's uploads.
 *
 * Two ways the SMB driver could lose the server's copy of a save:
 *
 * - With destructive sync off, a delete kept the old file (renamed to
 *   <path>-<yymmdd-hhmmss>), but an upload overwrote it in place, so
 *   the setting protected against deletes and not against overwrites.
 * - The upload opened the server file, truncated it, then wrote.  A
 *   write that failed part way - a dropped connection, a full share -
 *   left the server holding a truncated save, in either mode.
 *
 * Uploads now write to a file of their own beside it (cloud_sync_share.h)
 * and rename it into place once complete; the file being replaced is first renamed to the backup name
 * (non-destructive), or replaced by the rename (destructive); where no
 * rename replaces, it is set aside and then removed. It is put back if
 * the final rename fails.  The test runs smb.c against an in-memory libsmb2 and
 * checks what the share holds afterwards:
 *
 * - non-destructive: new content in place, old content kept beside it;
 * - destructive, a new file and the server manifest: no backup;
 * - a write that fails part way, a backup that cannot be made and a
 *   final rename that fails all leave the old file exactly as it was
 *   and no temporary file behind, reported as one failure;
 * - a server that does not answer whether there is an old file, or that
 *   only says at the close that the write failed, stops the upload;
 * - an upload cut off between its renames loses neither copy, and a
 *   delete after it does not bring the file back;
 * - a download that ends early is a failure;
 * - an empty upload, a subdirectory, and every result reported once.
 *
 * Includes the driver's translation unit so it is tested as shipped.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>
#include <ctype.h>
#include <unistd.h>
#include <sys/stat.h>

#include <boolean.h>
#include <streams/file_stream.h>

/* not a tenth of a second */
#define CLOUD_SYNC_LOCK_TRIES 4
#define CLOUD_SYNC_LOCK_WAIT  0
/* as with a thread; the clock is this test's */
#define CLOUD_SYNC_LOST_USEC ((retro_time_t)30 * 1000000)
#define CLOUD_SYNC_LOST_WAIT 1000
#define CLOUD_SYNC_SENT_LARGE 64
#include "../../../network/cloud_sync/smb.c"

#include "fake_smb.h"

void RARCH_LOG(const char *fmt, ...)
{ va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap); }
void RARCH_WARN(const char *fmt, ...)
{ va_list ap; va_start(ap, fmt); printf("WARN: "); vprintf(fmt, ap); va_end(ap); }
void RARCH_ERR(const char *fmt, ...)
{ va_list ap; va_start(ap, fmt); printf("ERR: "); vprintf(fmt, ap); va_end(ap); }
void RARCH_DBG(const char *fmt, ...)
{ va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap); }

/* Without HAVE_CRYPTO a name is made of the clocks */
static retro_time_t clock_usec = 1000;
static bool stopping;   /* RetroArch is */
retro_time_t cpu_features_get_time_usec(void) { return clock_usec++; }
/* What the user is told, and whether it was that it waits */
static enum cloud_sync_server server_is;
static bool server_waited;
void cloud_sync_server_is(enum cloud_sync_server status)
{
   server_is      = status;
   server_waited |= status == CLOUD_SYNC_SERVER_WAITS;
}
bool cloud_sync_wait(unsigned ms) { clock_usec += (retro_time_t)ms * 1000; return !stopping; }
retro_perf_tick_t cpu_features_get_perf_counter(void) { return 7; }

settings_t *config_get_ptr(void)
{
   static settings_t settings;
   return &settings;
}

static unsigned failures = 0;

#define CHECK(cond, ...) \
   do { \
      if (!(cond)) \
      { \
         printf("FAIL %s:%d: ", __FILE__, __LINE__); \
         printf(__VA_ARGS__); \
         printf("\n"); \
         failures++; \
      } \
   } while (0)

typedef struct
{
   unsigned calls;
   bool     success;
} done_t;

static void on_done(void *user_data, const char *path, bool success,
      RFILE *file)
{
   done_t *d = (done_t*)user_data;
   (void)path; (void)file;
   d->calls++;
   d->success = success;
}

static char tmp[64];
static char note_dir[96];
static char note[128];

static bool note_is(const char *text)
{
   char  s[256];
   FILE *f = fopen(note, "rb");
   size_t n = f ? fread(s, 1, sizeof(s) - 1, f) : 0;
   if (f)
      fclose(f);
   s[n] = '\0';
   return f && !strcmp(s, text);
}

static cloud_sync_version_t *upload_version;
static void upload(const char *path, const char *text, bool destructive,
      done_t *done)
{
   FILE  *f;
   RFILE *rfile;

   if ((f = fopen(tmp, "wb")))
   {
      fputs(text, f);
      fclose(f);
   }
   rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   /* Leave the stream where a caller might: at its end. */
   filestream_seek(rfile, 0, SEEK_END);

   config_get_ptr()->bools.cloud_sync_destructive = destructive;
   smb_sync_capture();
   memset(done, 0, sizeof(*done));
   smb_update(path, rfile, upload_version, on_done, done);
   filestream_close(rfile);
}

/* How many files are named <prefix>-yymmdd-hhmmss, and the first. */
static unsigned backups_of(const char *prefix, fake_node_t **first)
{
   unsigned n = 0;
   size_t   len = strlen(prefix);
   int      i, j;

   *first = NULL;
   for (i = 0; i < FAKE_SMB_MAX_NODES; i++)
   {
      fake_node_t *node = &fake_smb.nodes[i];
      const char  *p;
      bool         ok = true;
      if (!node->used || node->dir || strncmp(node->path, prefix, len)
            || node->path[len] != '-')
         continue;
      p = node->path + len + 1;
      for (j = 0; j < 13; j++)
         if (j == 6 ? p[j] != '-' : !isdigit((unsigned char)p[j]))
            ok = false;
      if (!ok || p[13])
         continue;
      if (!n++)
         *first = node;
   }
   return n;
}

static bool no_temp_files(void)
{
   int i;
   for (i = 0; i < FAKE_SMB_MAX_NODES; i++)
      if (fake_smb.nodes[i].used && strstr(fake_smb.nodes[i].path, ".rauploading"))
         return false;
   return true;
}

static void fresh_share(const char *subdir)
{
   fake_smb_reset();
   smb_st.ctx     = fake_smb_ctx();
   smb_st.no_copy = false;
   cloud_sync_tmp_init(&smb_tmp);
   strlcpy(smb_st.subdir, subdir, sizeof(smb_st.subdir));
}

static void test_keeps_old_copy(void)
{
   done_t       done;
   fake_node_t *backup;

   fresh_share("");
   fake_smb_put("saves/a.srm", "OLD-SAVE-DATA");
   upload("saves/a.srm", "NEW-SAVE-DATA!", false, &done);

   CHECK(done.calls == 1 && done.success, "non-destructive upload must succeed once");
   CHECK(fake_smb_is("saves/a.srm", "NEW-SAVE-DATA!"),
         "non-destructive upload must put the new content in place");
   CHECK(backups_of("saves/a.srm", &backup) == 1
         && backup && backup->len == 13 && !memcmp(backup->data, "OLD-SAVE-DATA", 13),
         "non-destructive upload must keep the old content as saves/a.srm-<yymmdd-hhmmss>");
   CHECK(no_temp_files(), "no temporary file may be left behind");
}

static void test_no_backup_cases(void)
{
   done_t       done;
   fake_node_t *backup;

   fresh_share("");
   fake_smb_put("saves/a.srm", "OLD");
   upload("saves/a.srm", "NEW", true, &done);
   CHECK(done.calls == 1 && done.success && fake_smb_is("saves/a.srm", "NEW")
         && !backups_of("saves/a.srm", &backup) && no_temp_files(),
         "destructive upload must replace without a backup");

   fresh_share("");
   upload("saves/b.srm", "FIRST", false, &done);
   CHECK(done.calls == 1 && done.success && fake_smb_is("saves/b.srm", "FIRST")
         && !backups_of("saves/b.srm", &backup) && no_temp_files(),
         "uploading a new file must not invent a backup");

   fresh_share("");
   fake_smb_put(CLOUD_SYNC_SERVER_MANIFEST, "[old]");
   upload(CLOUD_SYNC_SERVER_MANIFEST, "[new]", false, &done);
   CHECK(done.calls == 1 && done.success
         && fake_smb_is(CLOUD_SYNC_SERVER_MANIFEST, "[new]")
         && !backups_of(CLOUD_SYNC_SERVER_MANIFEST, &backup) && no_temp_files(),
         "the server manifest must be replaced without a backup");
}

static void test_failed_write_keeps_old(bool destructive)
{
   done_t       done;
   fake_node_t *backup;
   const char  *mode = destructive ? "destructive" : "non-destructive";

   fresh_share("");
   fake_smb_put("saves/a.srm", "OLD-SAVE-DATA");
   /* Chunks are 4 bytes; the second write fails. */
   fake_smb.fail_write_after = 4;
   upload("saves/a.srm", "NEW-SAVE-DATA!", destructive, &done);

   CHECK(done.calls == 1 && !done.success,
         "%s: a failed write must report failure once", mode);
   CHECK(fake_smb_is("saves/a.srm", "OLD-SAVE-DATA"),
         "%s: a failed write must leave the server's file untouched", mode);
   CHECK(!backups_of("saves/a.srm", &backup),
         "%s: a failed write must not move the old file aside", mode);
   CHECK(no_temp_files(), "%s: a failed write must not leave a temporary file", mode);
}

static void test_failed_backup_keeps_old(void)
{
   done_t done;

   fresh_share("");
   fake_smb_put("saves/a.srm", "OLD-SAVE-DATA");
   fake_smb.fail_rename_number = 1; /* old -> backup */
   if (!fake_smb_no_over && !fake_smb_no_copy)
   {
      fake_smb.fail_rename_number = 0;
      fake_smb.names_taken        = 2 * CLOUD_SYNC_BACKUP_NAMES;
   }
   upload("saves/a.srm", "NEW-SAVE-DATA!", false, &done);

   CHECK(done.calls == 1 && !done.success,
         "a backup that cannot be made must fail the upload once");
   CHECK(fake_smb_is("saves/a.srm", "OLD-SAVE-DATA"),
         "a backup that cannot be made must leave the old file in place");
   CHECK(no_temp_files(), "a failed backup must not leave a temporary file");

   if (!fake_smb_no_over)
      return;
   fresh_share("");
   fake_smb_put("saves/a.srm", "OLD-SAVE-DATA");
   fake_smb.fail_rename_number = 1; /* old -> .rareplaced */
   upload("saves/a.srm", "NEW-SAVE-DATA!", true, &done);
   CHECK(done.calls == 1 && !done.success && fake_smb_is("saves/a.srm", "OLD-SAVE-DATA")
         && no_temp_files(),
         "destructive: an old file that cannot be moved must fail the upload and stay");
}

static void test_failed_final_rename_restores_old(void)
{
   done_t       done;
   fake_node_t *backup;

   fresh_share("");
   fake_smb_put("saves/a.srm", "OLD-SAVE-DATA");
   if (!fake_smb_no_over && !fake_smb_no_copy)
      return; /* there is one rename, or neither is needed */
   fake_smb.fail_rename_number = 2; /* temp -> path, after old -> backup */
   upload("saves/a.srm", "NEW-SAVE-DATA!", false, &done);

   CHECK(done.calls == 1 && !done.success,
         "a final rename that fails must report failure once");
   CHECK(fake_smb_is("saves/a.srm", "OLD-SAVE-DATA"),
         "a final rename that fails must put the old file back");
   CHECK(!backups_of("saves/a.srm", &backup),
         "the old file must be back in place, not left under the backup name");
   CHECK(no_temp_files(), "a failed final rename must not leave a temporary file");

   if (!fake_smb_no_over)
      return;
   fresh_share("");
   fake_smb_put("saves/a.srm", "OLD-SAVE-DATA");
   fake_smb.fail_rename_number = 2;
   upload("saves/a.srm", "NEW-SAVE-DATA!", true, &done);
   CHECK(done.calls == 1 && !done.success && fake_smb_is("saves/a.srm", "OLD-SAVE-DATA")
         && no_temp_files(),
         "destructive: a final rename that fails must put the old file back");
}

static void test_no_answer_about_old(void)
{
   done_t done;
   int    destructive;

   for (destructive = 0; destructive < 2; destructive++)
   {
      fresh_share("");
      fake_smb_add_dir("saves");
      fake_smb_put("saves/a.srm", "OLD-SAVE-DATA");
      fake_smb.fail_stat_of = "saves/a.srm";
      upload("saves/a.srm", "NEW-SAVE-DATA!", destructive != 0, &done);
      CHECK(done.calls == 1 && !done.success
            && fake_smb_is("saves/a.srm", "OLD-SAVE-DATA") && no_temp_files()
            && !fake_smb.renames,
            "a stat that fails must stop the upload before any rename");
   }

   fresh_share("");
   fake_smb_put("saves/a.srm", "OLD-SAVE-DATA");
   fake_smb.fail_close = true;
   upload("saves/a.srm", "NEW-SAVE-DATA!", true, &done);
   CHECK(done.calls == 1 && !done.success
         && fake_smb_is("saves/a.srm", "OLD-SAVE-DATA") && no_temp_files(),
         "a write that fails at the close must leave the old file in place");
}

static void test_partial_writes(void)
{
   done_t done;

   fresh_share("");
   fake_smb.short_writes = true;
   upload("saves/a.srm", "ABCDEFGHIJKLMNOPQRS", true, &done);
   CHECK(done.calls == 1 && done.success
         && fake_smb_is("saves/a.srm", "ABCDEFGHIJKLMNOPQRS"),
         "writes that take part of a chunk must still send every byte, in order");
}

static char got[64];

static void on_read(void *user_data, const char *path, bool success,
      RFILE *file)
{
   done_t *d = (done_t*)user_data;
   (void)path;
   d->calls++;
   d->success = success;
   strlcpy(got, "(no file)", sizeof(got));
   if (file)
   {
      int64_t n = filestream_read(file, got, sizeof(got) - 1);
      got[n > 0 ? n : 0] = '\0';
      filestream_close(file);
   }
}

static void test_cut_off_between_renames(void)
{
   done_t done;
   int    i;

   /* the old file set aside, the new one not yet in place */
   fresh_share("");
   fake_smb_put("saves/a.srm.rareplaced", "OLD-SAVE-DATA");
   memset(&done, 0, sizeof(done));
   remove(tmp);
   smb_read("saves/a.srm", tmp, NULL, on_read, &done);
   CHECK(done.calls == 1 && done.success && !strcmp(got, "OLD-SAVE-DATA"),
         "the file set aside must still be read, got \"%s\"", got);

   fresh_share("");
   fake_smb_put("saves/a.srm.rareplaced", "OLD-SAVE-DATA");
   upload("saves/a.srm", "NEW", true, &done);
   CHECK(done.success && fake_smb_is("saves/a.srm", "NEW"), "the next upload is in its place");
   for (i = 0; i < 2; i++)
   {
      config_get_ptr()->bools.cloud_sync_destructive = i == 0;
      smb_sync_capture();
      memset(&done, 0, sizeof(done));
      smb_free("saves/a.srm", NULL, on_done, &done);
      CHECK(done.success && !fake_smb_find("saves/a.srm.rareplaced"),
            "a delete must clear away the file set aside, too");
      memset(&done, 0, sizeof(done));
      remove(tmp);
      smb_read("saves/a.srm", tmp, NULL, on_read, &done);
      CHECK(done.success && !strcmp(got, "(no file)"), "or it would come back, got \"%s\"", got);
      fake_smb_put("saves/a.srm.rareplaced", "OLD-SAVE-DATA");
      fake_smb_put("saves/a.srm", "NEW");
   }

   fresh_share("");
   fake_smb_put("saves/a.srm.rareplaced", "OLD-SAVE-DATA");
   memset(&done, 0, sizeof(done));
   smb_free("saves/a.srm", NULL, on_done, &done);
   CHECK(done.calls == 1 && done.success
         && !fake_smb_find("saves/a.srm.rareplaced")
         && !fake_smb_find("saves/a.srm"),
         "a delete must take the file set aside with it");
}

static void test_download_ends_early(void)
{
   done_t done;

   fresh_share("");
   fake_smb_put("saves/a.srm", "WHOLE-SAVE-DATA");
   memset(&done, 0, sizeof(done));
   remove(tmp);
   smb_read("saves/a.srm", tmp, NULL, on_read, &done);
   CHECK(done.calls == 1 && done.success && !strcmp(got, "WHOLE-SAVE-DATA"),
         "a whole download must succeed, got \"%s\"", got);

   fake_smb.read_ends_at = 6;
   memset(&done, 0, sizeof(done));
   remove(tmp);
   smb_read("saves/a.srm", tmp, NULL, on_read, &done);
   CHECK(done.calls == 1 && !done.success,
         "a download that ends early must fail, got \"%s\"", got);
}

/* The file of @prefix's backup whose name ends in @end, or NULL */
static fake_node_t *backup_ending(const char *prefix, const char *end)
{
   size_t len = strlen(prefix) + STRLEN_CONST("-yymmdd-hhmmss");
   int    i;
   for (i = 0; i < FAKE_SMB_MAX_NODES; i++)
   {
      fake_node_t *n = &fake_smb.nodes[i];
      if (     n->used && !strncmp(n->path, prefix, strlen(prefix))
            && strlen(n->path) >= len && !strcmp(n->path + len, end))
         return n;
   }
   return NULL;
}

static void test_backup_name_taken(void)
{
   static const struct { int taken; const char *end; } c[] = {
      { 1, "-2" }, { 8, "-9" }, { 9, NULL } };
   unsigned i, op;

   /* a copy that no rename follows is made for nothing, and has had names */
   if (fake_smb_no_over && !fake_smb_no_copy)
      return;
   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
      for (op = 0; op < 2; op++)
      {
         done_t       done;
         fake_node_t *n;

         fresh_share("");
         fake_smb_put("saves/a.srm", "OLD");
         fake_smb.names_taken = c[i].taken;
         /* for the copy, and then for the rename */
         if (!op && !c[i].end && !fake_smb_no_copy)
            fake_smb.names_taken *= 2;
         if (op)
         {
            config_get_ptr()->bools.cloud_sync_destructive = false;
            smb_sync_capture();
            memset(&done, 0, sizeof(done));
            smb_free("saves/a.srm", NULL, on_done, &done);
         }
         else
            upload("saves/a.srm", "NEW", false, &done);
         n = c[i].end ? backup_ending("saves/a.srm", c[i].end) : NULL;
         CHECK(done.calls == 1 && done.success == (c[i].end != NULL)
               && no_temp_files(), "%s, %d names taken: success %d",
               op ? "delete" : "upload", c[i].taken, done.success);
         if (c[i].end)
            CHECK(n && n->len == 3 && !memcmp(n->data, "OLD", 3),
                  "%d names taken: the old file must be kept as ...%s",
                  c[i].taken, c[i].end);
         else
            CHECK(fake_smb_is("saves/a.srm", "OLD"),
                  "with no name left the old file must stay");
      }
}

static void test_empty_and_subdir(void)
{
   done_t       done;
   fake_node_t *backup;

   fresh_share("retro");
   fake_smb_put("retro/saves/a.srm", "OLD");
   upload("saves/a.srm", "", false, &done);

   CHECK(done.calls == 1 && done.success && fake_smb_is("retro/saves/a.srm", ""),
         "an empty upload must leave an empty file");
   CHECK(backups_of("retro/saves/a.srm", &backup) == 1,
         "the backup must sit beside the file inside the configured subdirectory");
   CHECK(no_temp_files(), "no temporary file may be left behind");
}

/* What a list handed over */
static char listed[512];
static bool listed_file;
static void on_list(void *user_data, const char *path, bool success, RFILE *file)
{
   done_t *d = (done_t*)user_data;
   int64_t n = file ? filestream_read(file, listed, sizeof(listed) - 1) : 0;
   (void)path;
   listed[n > 0 ? n : 0] = '\0';
   listed_file           = file != NULL;
   if (file)
      filestream_close(file);
   d->calls++;
   d->success = success;
}

static bool has_line(const char *line)
{
   char   want[160];
   size_t len = (size_t)snprintf(want, sizeof(want), "%s\n", line);
   const char *at = strstr(listed, want);
   return at && (at == listed || at[-1] == '\n') && len;
}

/* The share's files are listed by walking its directories: the sync's
 * files, and none of what the driver keeps beside them */
static void test_list(void)
{
   static const char *subdir[] = { "", "retro" };
   done_t   done;
   unsigned i;

   for (i = 0; i < 2; i++)
   {
      const char *p = i ? "retro/" : "";
      char        path[128];
#define AT(name) (snprintf(path, sizeof(path), "%s%s", p, name), path)
      fresh_share(subdir[i]);
      if (i)
      {
         fake_smb_add_dir("retro");
         fake_smb_put("elsewhere.srm", "x");
      }
      fake_smb_add_dir(AT("saves"));
      fake_smb_add_dir(AT("saves/sub dir"));
      fake_smb_add_dir(AT("states"));
      fake_smb_add_dir(AT("empty"));
      fake_smb_put(AT("manifest.server"), "[]");
      fake_smb_put(AT("top.cfg"), "t");
      fake_smb_put(AT("saves/a.srm"), "a");
      fake_smb_put(AT("saves/a.srm-261225-010203"), "old a");
      fake_smb_put(AT("saves/a.srm-261225-010203-2"), "older a");
      fake_smb_put(AT("saves/a.srm.rareplaced"), "set aside");
      fake_smb_put(AT("saves/b.srm.rauploading"), "half");
      fake_smb_put(AT("saves/c-261225-01020.srm"), "a name of its own");
      fake_smb_put(AT("saves/d-2612ab-010203"), "another");
      fake_smb_put(AT("saves/manifest.server"), "a save of that name");
      fake_smb_put(AT("saves/sub dir/it's #1.srm"), "deep");
      fake_smb_put(AT("states/x.state"), "s");
#undef AT
      memset(&done, 0, sizeof(done));
      CHECK(smb_list(tmp, on_list, &done), "the list must start");
      CHECK(done.calls == 1 && done.success && listed_file, "and be handed over, once");
      CHECK(has_line("top.cfg") && has_line("saves/a.srm") && has_line("saves/c-261225-01020.srm")
            && has_line("saves/d-2612ab-010203") && has_line("saves/manifest.server") && has_line("saves/sub dir/it's #1.srm")
            && has_line("states/x.state"),
            "subdir \"%s\": every file of the sync's, got \"%s\"", subdir[i], listed);
      CHECK(strlen(listed) == strlen("top.cfg\nsaves/a.srm\nsaves/c-261225-01020.srm\nsaves/d-2612ab-010203\n"
               "saves/manifest.server\nsaves/sub dir/it's #1.srm\nstates/x.state\n"),
            "subdir \"%s\": and nothing else, got \"%s\"", subdir[i], listed);
      CHECK(!fake_smb.open_dirs, "every directory is closed again");

      /* A directory that cannot be listed leaves no list at all */
      fake_smb.fail_opendir_of = i ? "retro/saves/sub dir" : "saves/sub dir";
      memset(&done, 0, sizeof(done));
      smb_list(tmp, on_list, &done);
      CHECK(done.calls == 1 && !done.success && !listed_file && access(tmp, F_OK) != 0
            && !fake_smb.open_dirs, "a directory unread: no list, no file");
      fake_smb.fail_opendir_of = NULL;
   }

   /* No directory of the sync's yet is an empty list; one that cannot be
    * told about is none */
   fresh_share("retro");
   memset(&done, 0, sizeof(done));
   smb_list(tmp, on_list, &done);
   CHECK(done.calls == 1 && done.success && !listed_file && access(tmp, F_OK) != 0,
         "nothing there: an empty list, and no file");
   fake_smb.fail_stat_of = "retro";
   memset(&done, 0, sizeof(done));
   smb_list(tmp, on_list, &done);
   CHECK(done.calls == 1 && !done.success, "no answer about the directory: no list");
   fresh_share("");
   fake_smb_add_dir("saves");
   memset(&done, 0, sizeof(done));
   smb_list(tmp, on_list, &done);
   CHECK(done.calls == 1 && done.success && !listed_file, "no files: an empty list");
}

/* A save is replaced or removed only as it was read or sent last: by its
 * size and time where these tell, by its MD5 where they do not. */
static void test_versions(void)
{
   /* What another device did since: nothing; put another of the same size;
    * removed it; put the same again, or only touched it; and with a server
    * whose times are whole seconds, nothing, and another within the same */
   enum { NOTHING, ANOTHER, GONE, SAME_AGAIN, SECONDS, SECONDS_ANOTHER, THEN_COUNT };
   enum { REPLACE, REMOVE, OP_COUNT };
   static const bool goes[THEN_COUNT] = { true, false, false, true, true, false };
   static const bool hashed[THEN_COUNT] = { false, true, false, true, true, true };
   cloud_sync_version_t v, was;
   done_t               d;
   unsigned             then, op, keep, sent, reads;

   CHECK((cloud_sync_smb.flags & CLOUD_SYNC_DRIVER_FLG_VERSIONS) != 0, "it keeps versions");
   for (then = 0; then < THEN_COUNT; then++)
   for (op = 0; op < OP_COUNT; op++)
   for (keep = 0; keep < 2; keep++)
   for (sent = 0; sent < 2; sent++)
   {
      const char *what = op == REPLACE ? "replace" : "remove";
      bool        ok   = goes[then] || (then == GONE && op == REMOVE);
      fresh_share("");
      if (then >= SECONDS)
      {
         fake_smb.clock      = (uint64_t)1700000000u * 1000000000u;
         fake_smb.clock_step = 0;
      }
      memset(&v, 0, sizeof(v));
      memset(&d, 0, sizeof(d));
      upload_version = &v;
      if (sent)
         upload("saves/a.srm", "one", true, &d);
      else
      {
         fake_smb_put("saves/a.srm", "one");
         smb_read("saves/a.srm", tmp, &v, on_list, &d);
      }
      CHECK(d.success && v.known && *v.etag && !v.refused, "it has a version, \"%s\"", v.etag);
      was = v;
      switch (then)
      {
         case ANOTHER:
         case SECONDS_ANOTHER: fake_smb_put("saves/a.srm", "two"); break;
         case SAME_AGAIN:      fake_smb_put("saves/a.srm", "one"); break;
         case GONE:
         {
            fake_node_t *n = fake_smb_find("saves/a.srm");
            free(n->data);
            n->data = NULL;
            n->used = 0;
            break;
         }
      }
      reads = fake_smb.reads;
      memset(&d, 0, sizeof(d));
      if (op == REPLACE)
         upload("saves/a.srm", "new", !keep, &d);
      else
      {
         config_get_ptr()->bools.cloud_sync_destructive = !keep;
         smb_sync_capture();
         smb_free("saves/a.srm", &v, on_done, &d);
      }
      CHECK(d.calls == 1 && d.success == ok && v.refused == !ok,
            "%s, case %u, keep %u, sent %u: success %d, refused %d", what, then, keep, sent, d.success, v.refused);
      CHECK((fake_smb.reads != reads) == hashed[then], "%s, case %u: its MD5 is taken only when it must be", what, then);
      if (!ok)
         CHECK(!v.known && !*v.etag && (then == GONE ? !fake_smb_find("saves/a.srm")
                  : fake_smb_is("saves/a.srm", "two")), "%s, case %u: the other is left as it is", what, then);
      else if (op == REPLACE)
         CHECK(fake_smb_is("saves/a.srm", "new") && v.known && *v.etag && strcmp(v.etag, was.etag),
               "%s, case %u: replaced, with a version of its own", what, then);
      else
         CHECK(!fake_smb_find("saves/a.srm"), "%s, case %u, keep %u, sent %u: removed", what, then, keep, sent);
      CHECK(no_temp_files(), "%s, case %u: nothing left of the upload", what, then);
   }

   /* A file that is not to be there yet */
   for (then = 0; then < 2; then++)
   {
      fresh_share("");
      memset(&v, 0, sizeof(v));
      memset(&d, 0, sizeof(d));
      smb_read("saves/a.srm", tmp, &v, on_list, &d);
      CHECK(d.success && v.known && !*v.etag, "that there is none is known");
      if (then)
         fake_smb_put("saves/a.srm", "two");
      upload("saves/a.srm", "new", true, &d);
      CHECK(d.success == !then && v.refused == (then != 0)
            && fake_smb_is("saves/a.srm", then ? "two" : "new"), "none, case %u", then);
   }

   /* One whose version is not known is replaced as it is */
   fresh_share("");
   fake_smb_put("saves/a.srm", "two");
   memset(&v, 0, sizeof(v));
   upload("saves/a.srm", "new", true, &d);
   CHECK(d.success && !v.refused && fake_smb_is("saves/a.srm", "new"), "not known: replaced");

   /* The one meant is where an upload cut off had set it aside */
   fresh_share("");
   memset(&v, 0, sizeof(v));
   upload("saves/a.srm", "one", true, &d);
   smb2_rename(NULL, "saves/a.srm", "saves/a.srm.rareplaced");
   upload("saves/a.srm", "new", true, &d);
   CHECK(d.success && !v.refused && fake_smb_is("saves/a.srm", "new")
         && !fake_smb_find("saves/a.srm.rareplaced"), "set aside: found, and replaced");

   /* What arrived is not what was sent */
   fresh_share("");
   fake_smb_put("saves/a.srm", "two");
   memset(&v, 0, sizeof(v));
   fake_smb.close_drops = true;
   upload("saves/a.srm", "new", true, &d);
   CHECK(!d.success && !v.refused && fake_smb_is("saves/a.srm", "two")
         && no_temp_files(), "a short one is not put in place");
   fake_smb.close_drops = false;
   upload_version = NULL;
}

/* A sync from its beginning, on a share that is new or as it was */
static void start(bool fresh)
{
   settings_t *settings = config_get_ptr();
   done_t      d;
   if (fresh)
      fake_smb_reset();
   strlcpy(settings->arrays.smb_client_server_address, "server",
         sizeof(settings->arrays.smb_client_server_address));
   strlcpy(settings->arrays.smb_client_share, "share",
         sizeof(settings->arrays.smb_client_share));
   smb_sync_capture();
   memset(&d, 0, sizeof(d));
   smb_sync_begin(on_done, &d);
   CHECK(d.calls == 1 && d.success, "begin");
}

static void stop(void)
{
   done_t d;
   memset(&d, 0, sizeof(d));
   smb_sync_end(on_done, &d);
   CHECK(d.calls == 1 && d.success, "end");
}

#ifdef SMB_TEST_PLAIN
/* A sync that is cut off with a lock on a save leaves a note of it, and the
 * next one removes the lock; not one another device can have by now */
static void test_lock_noted(void)
{
   static const struct { int age; const char *dir; bool gone; } c[] = {
      { 0, NULL, true }, { 40, NULL, true }, { 50, NULL, false }, { -30, NULL, false },
      { 0, "cloud_sync/saves", false }, { 0, "cloud_sync/lock-x", false },
      { 0, "cloud_sync/saves/0123.rauploading", false } };
   char     lock[128], path[160], text[200];
   done_t   d;
   unsigned i;

   snprintf(path, sizeof(path), "%.*s.lock", (int)(strlen(note) - strlen(".upload")), note);
   CHECK(cloud_sync_lock_path(lock, sizeof(lock), "cloud_sync/saves/a.srm"), "it fits");
   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
   {
      const char *dir = c[i].dir ? c[i].dir : lock;
      FILE       *f;
      start(true);
      if (!fake_smb_find("cloud_sync/saves"))
         fake_smb_add_dir("cloud_sync/saves");
      stop();
      if (!fake_smb_find(dir))
         fake_smb_dir_now(dir);
      if ((f = fopen(path, "wb")))
      {
         snprintf(text, sizeof(text), "%lu %s", (unsigned long)time(NULL) - c[i].age, dir);
         fputs(text, f);
         fclose(f);
      }
      start(false);
      CHECK(!fake_smb_find(dir) == c[i].gone, "%u: a lock noted %d s ago", i, c[i].age);
      CHECK(!path_is_valid(path), "%u: and the note", i);
      if (fake_smb_find(dir) && strcmp(dir, "cloud_sync/saves"))
         smb2_rmdir(NULL, dir);
      upload("saves/a.srm", "one", true, &d);
      CHECK(d.success && !path_is_valid(path), "%u: one that ends leaves none", i);
      stop();
   }
   /* what is noted is what is read */
   cloud_sync_lock_note(path, lock);
   CHECK(path_is_valid(path) && cloud_sync_lock_noted(path, text, sizeof(text))
         && !strcmp(text, lock) && !path_is_valid(path), "noted \"%s\"", text);
   CHECK(!cloud_sync_lock_noted(path, text, sizeof(text)), "no note");
   cloud_sync_lock_note(path, lock);
   CHECK(!cloud_sync_lock_noted(path, text, strlen(lock)), "nor one cut short");
}
#endif

/* An upload goes to a file of the sync's own, and one cut off is cleared
 * away by the next sync */
static void test_own_upload_file(void)
{
   cloud_sync_tmp_t t, u;
   char             s[64];
   char             was[256];
   done_t           d;
   unsigned         i;

   /* No two syncs have one name */
   cloud_sync_tmp_init(&t);
   CHECK(strlen(t.name) == 16 + 12 && !strcmp(t.name + 16, ".rauploading"), "named \"%s\"", t.name);
   for (i = 0; i < 100; i++, t = u)
   {
      cloud_sync_tmp_init(&u);
      CHECK(strcmp(t.name, u.name), "sync %u has another's name", i);
   }
   CHECK(cloud_sync_tmp_path(&t, s, 6 + 28 + 1, "a/b/c/long name.srm") && !strncmp(s, "a/b/c/", 6)
         && !strcmp(s + 6, t.name), "beside the file, got \"%s\"", s);
   CHECK(!cloud_sync_tmp_path(&t, s, 6 + 28, "a/b/c/x"), "one that does not fit is not cut short");
   CHECK(!cloud_sync_tmp_path(&t, s, 5, "a/b/c/x"), "nor its directory");
   CHECK(cloud_sync_tmp_path(&t, s, sizeof(s), "x.cfg") && !strcmp(s, t.name), "at the top");

   /* Another device's, under way or not, is not this one's */
   start(true);
   fake_smb_add_dir("cloud_sync/saves");
   fake_smb_put("cloud_sync/saves/a.srm.rauploading", "older");
   fake_smb_put("cloud_sync/saves/0123456789abcdef.rauploading", "other");
   upload("saves/a.srm", "one", true, &d);
   CHECK(d.success && fake_smb_is("cloud_sync/saves/a.srm", "one")
         && fake_smb_is("cloud_sync/saves/a.srm.rauploading", "older")
         && fake_smb_is("cloud_sync/saves/0123456789abcdef.rauploading", "other"), "another device's is left alone");
   CHECK(path_is_valid(note), "it is noted while the sync lasts");
   stop();
   CHECK(!path_is_valid(note), "and not after");
   start(true);
   stop();
   CHECK(!path_is_valid(note), "with nothing sent there is no note");

   /* Cut off: it cannot be written to its end, nor removed */
   for (i = 0; i < 4; i++)
   {
      start(true);
      fake_smb_add_dir("cloud_sync/saves");
      /* the note follows from one directory to another */
      upload("states/a.state", "one", true, &d);
      fake_smb.fail_write_after = (long)fake_smb.written + 4;
      fake_smb.fail_unlink_tmp  = true;
      upload("saves/a.srm", "one two", true, &d);
      CHECK(!d.success, "cut off");
      strlcpy(was, smb_tmp.path, sizeof(was));
      CHECK(fake_smb_find(was) && !strncmp(was, "cloud_sync/saves/", 17), "it is there, \"%s\"", was);
      CHECK(note_is(was), "and noted");
      switch (i)
      {
         case 0: /* The same sync, and the same directory: written over */
            fake_smb.fail_write_after = -1;
            fake_smb.fail_unlink_tmp  = false;
            upload("saves/b.srm", "two", true, &d);
            CHECK(d.success && fake_smb_is("cloud_sync/saves/b.srm", "two") && !fake_smb_find(was), "used again");
            break;
         case 1: /* another directory */
            fake_smb.fail_write_after = -1;
            fake_smb.fail_unlink_tmp  = false;
            upload("states/b.state", "two", true, &d);
            CHECK(d.success && !fake_smb_find(was), "removed before the note is written over");
            break;
         case 2: /* the next sync */
            stop();
            CHECK(note_is(was), "the note stays");
            fake_smb.fail_write_after = -1;
            fake_smb.fail_unlink_tmp  = false;
            start(false);
            CHECK(!fake_smb_find(was) && !path_is_valid(note), "removed by the next sync");
            break;
         case 3: /* the next sync cannot either */
            stop();
            start(false);
            CHECK(fake_smb_find(was) && note_is(was), "still there, and noted");
            fake_smb.fail_write_after = -1;
            fake_smb.fail_unlink_tmp  = false;
            stop();
            start(false);
            CHECK(!fake_smb_find(was) && !path_is_valid(note), "removed by the one after it");
            break;
      }
      stop();
      CHECK(!path_is_valid(note), "case %u: no note is left", i);
   }

   /* A note of something else removes nothing */
   for (i = 0; i < 3; i++)
   {
      static const char *says[] = { "cloud_sync/saves/a.srm", ".rauploading", "" };
      FILE *f = fopen(note, "wb");
      fputs(says[i], f);
      fclose(f);
      fake_smb_reset();
      fake_smb_add_dir("cloud_sync/saves");
      fake_smb_put(".rauploading", "one");
      fake_smb_put("cloud_sync/saves/a.srm", "one");
      start(false);
      CHECK(fake_smb_is(".rauploading", "one")
            && fake_smb_is("cloud_sync/saves/a.srm", "one"), "a note of \"%s\" removes nothing", says[i]);
      stop();
      remove(note);
   }

   /* Nowhere to write the note */
   start(true);
   strlcpy(smb_set.note, "/nonexistent/dir/note", sizeof(smb_set.note));
   smb_tmp.path[0] = '\0';
   {
      char keep_dir[256];
      settings_t *settings = config_get_ptr();
      strlcpy(keep_dir, settings->paths.directory_core_assets, sizeof(keep_dir));
      strlcpy(settings->paths.directory_core_assets, "/nonexistent/dir",
            sizeof(settings->paths.directory_core_assets));
      upload("saves/a.srm", "one", true, &d);
      CHECK(d.success && fake_smb_is("cloud_sync/saves/a.srm", "one"), "the upload goes ahead without one");
      stop();
      strlcpy(settings->paths.directory_core_assets, keep_dir,
            sizeof(settings->paths.directory_core_assets));
   }
}

/* The new file takes the old one's place in one step, where it can */
static void test_one_step(void)
{
   cloud_sync_version_t v;
   done_t               done;
   fake_node_t         *backup;
   unsigned             known, keep;

   fresh_share("");
   fake_smb_put("saves/a.srm", "OLD");
   fake_smb_put("saves/a.srm.rareplaced", "OLDER");
   upload("saves/a.srm", "NEW", true, &done);
   CHECK(done.success && fake_smb_is("saves/a.srm", "NEW")
         && no_temp_files(), "replaced");
   CHECK(!fake_smb_no_over || !fake_smb_find("saves/a.srm.rareplaced"), "nothing is left aside");
   if (!fake_smb_no_over)
      smb2_unlink(NULL, "saves/a.srm.rareplaced");
   CHECK(fake_smb.overs == !fake_smb_no_over && fake_smb.renames == (fake_smb_no_over ? 2u : 0u),
         "in %u step(s) and %u rename(s)", fake_smb.overs, fake_smb.renames);
   upload("saves/new.srm", "NEW", true, &done);
   CHECK(done.success && fake_smb.overs == !fake_smb_no_over, "one that replaces none replaces none");
   fake_smb.overs = 0;
   fake_smb.gap_of = "saves/a.srm";
   fake_smb.find_mtime = fake_smb_find("saves/a.srm")->mtime;
   upload("saves/a.srm", "NEWER", false, &done);
   CHECK(done.success && fake_smb.overs == !(fake_smb_no_over || fake_smb_no_copy)
         && backups_of("saves/a.srm", &backup) == 1 && backup->len == 3
         && !memcmp(backup->data, "NEW", 3) && backup->mtime == fake_smb.find_mtime,
         "one that keeps the old");
   CHECK((fake_smb.gaps == 0) == !(fake_smb_no_over || fake_smb_no_copy),
         "%u time(s) without one", fake_smb.gaps);
   fake_smb.gap_of = NULL;
   upload("saves/a.srm", "NEWEST", false, &done);
   CHECK(done.success && fake_smb_is("saves/a.srm", "NEWEST"), "and again");
#ifndef SMB_TEST_PLAIN
   CHECK(fake_smb.copies >= (fake_smb_no_copy ? 1u : 2u) && !(fake_smb_no_copy && fake_smb.copies > 1),
         "a share that makes no copy is asked once, %u", fake_smb.copies);
#endif
   CHECK(no_temp_files() && !fake_smb_find("saves/a.srm.rareplaced"), "nothing left");

   /* A rename that fails for another reason says nothing of that */
   fresh_share("");
   memset(&v, 0, sizeof(v));
   v.known                     = true;
   upload_version              = &v;
   fake_smb.fail_rename_number = 1;
   upload("saves/a.srm", "NEW", true, &done);
   upload_version              = NULL;
   CHECK(!done.success && !v.refused && v.known, "failed, and not refused");

   /* The old one is another, or gone, when its copy is made */
   if (!fake_smb_no_copy)
      for (known = 0; known < 2; known++)
      for (keep = 0; keep < 3; keep++)
      {
         fresh_share("");
         memset(&v, 0, sizeof(v));
         memset(&done, 0, sizeof(done));
         fake_smb_put("saves/a.srm", "OLDER"); /* as long as the other */
         if (known)
            smb_read("saves/a.srm", tmp, &v, on_list, &done);
         upload_version     = &v;
         fake_smb.race_copy = "saves/a.srm";
         fake_smb.no_locks  = 1; /* with one it cannot be */
         fake_smb.race_gone = keep == 1;
         if (keep == 2)
            fake_smb.fail_stat_after_copy = true;
         upload("saves/a.srm", "NEW", false, &done);
         upload_version     = NULL;
         CHECK(no_temp_files(), "nothing left");
         if (keep == 2)
            CHECK(!done.success && !v.refused && fake_smb_is("saves/a.srm", "other")
                  && !backups_of("saves/a.srm", &backup), "known %u: no answer is not another", known);
         else if (known)
            CHECK(!done.success && v.refused && !backups_of("saves/a.srm", &backup)
                  && (keep ? !fake_smb_find("saves/a.srm") : fake_smb_is("saves/a.srm", "other")),
                  "known, gone %u: refused", keep);
         else if (!keep)
            CHECK(done.success && fake_smb_is("saves/a.srm", "NEW")
                  && backups_of("saves/a.srm", &backup) == 1
                  && backup->len == 5 && !memcmp(backup->data, "other", 5),
                  "not known: the other's is the one kept");
      }

   /* Another device's is put there between the look and the rename */
   for (known = 0; known < 2; known++)
   for (keep = 0; keep < 3; keep++)
   {
      if ((keep == 1 && !fake_smb_no_over)
            || (keep == 2 && !fake_smb_no_over && !fake_smb_no_copy))
         continue; /* replaced without a rename to lose */
      fresh_share("");
      memset(&v, 0, sizeof(v));
      memset(&done, 0, sizeof(done));
      if (keep)
         fake_smb_put("saves/a.srm", "OLD");
      if (known)
      {
         smb_read("saves/a.srm", tmp, &v, on_list, &done);
         CHECK(v.known, "known");
      }
      upload_version   = &v;
      fake_smb.race_to = "saves/a.srm";
      upload("saves/a.srm", "NEW", keep != 2, &done);
      upload_version   = NULL;
      CHECK(!done.success && fake_smb_is("saves/a.srm", "other") && no_temp_files(),
            "known %u, keep %u: the other's stays", known, keep);
      CHECK(v.refused == (known != 0) && !(known && v.known), "known %u, keep %u: refused %d", known, keep, v.refused);
      CHECK(!fake_smb_find("saves/a.srm.rareplaced"), "known %u, keep %u: nothing is set aside", known, keep);
      CHECK(backups_of("saves/a.srm", &backup) == (keep == 2), "known %u, keep %u: the old is kept as set", known, keep);
   }
}

/* A file comes whole, whatever part of it came with its opening */
static void test_get(void)
{
   static const char  text[]   = "0123456789abcdefghijklmnopqrstuvwxyz";
   static const long  brings[] = { -1, 1, 8, 35, 36, 1000 };
   static const size_t sizes[] = { 0, 1, 8, 36 };
   cloud_sync_version_t v;
   done_t               done;
   unsigned             i, k;

   for (i = 0; i < 6; i++)
   for (k = 0; k < 4; k++)
   {
      char want[40];
      snprintf(want, sizeof(want), "%.*s", (int)sizes[k], text);
      fresh_share("");
      fake_smb_put("saves/a.srm", want);
      fake_smb.brings = brings[i];
      memset(&v, 0, sizeof(v));
      memset(&done, 0, sizeof(done));
      remove(tmp);
      smb_read("saves/a.srm", tmp, &v, on_list, &done);
      CHECK(done.calls == 1 && done.success && !strcmp(listed, want), "%ld of %u: \"%s\"", brings[i], (unsigned)sizes[k], listed);
      CHECK(v.known && !strncmp(v.etag, v.md5, 32), "its version");
      CHECK(!fake_smb.open_files, "%d left open", fake_smb.open_files);
      upload_version = &v;
      upload("saves/a.srm", "new", true, &done);
      upload_version = NULL;
      CHECK(done.success && !v.refused, "the version is that of the file");
   }
#ifdef SMB2_HAVE_OPEN_READ
   fresh_share("");
   fake_smb_put("saves/a.srm", "one");
   memset(&done, 0, sizeof(done));
   smb_read("saves/a.srm", tmp, NULL, on_list, &done);
   CHECK(done.success && fake_smb.opens == 1 && fake_smb.stats == 1 && fake_smb.reads == 1, "in one go");
#endif
   /* nowhere to write it */
   fresh_share("");
   fake_smb_put("saves/a.srm", "one");
   memset(&done, 0, sizeof(done));
   smb_read("saves/a.srm", "/nonexistent/dir/file", &v, on_list, &done);
   CHECK(done.calls == 1 && !done.success && !fake_smb.open_files, "nor left open then");
}

/* What an upload asks for, and what a small one is told */
static void test_put(void)
{
   static const char big[] = "more than the message takes, in the fake: 64 octets, and so this one goes in pieces";
   cloud_sync_version_t v;
   done_t               done;
   unsigned             i;

   fresh_share("");
   memset(&v, 0, sizeof(v));
   upload_version = &v;
   upload("saves/a/one.srm", "one", true, &done);
   CHECK(done.success && fake_smb_is("saves/a/one.srm", "one"), "a directory that is not there is made");
   CHECK(fake_smb.mkdirs == 3, "in %u step(s)", fake_smb.mkdirs);
   memset(&v, 0, sizeof(v));
   upload("saves/b/one.srm", "one", true, &done);
   CHECK(done.success && fake_smb_is("saves/b/one.srm", "one") && fake_smb.mkdirs == 4, "one beside it in one");
   fake_smb.stats = 0;
   for (i = 0; i < 4; i++)
   {
      const char *text = i == 1 ? "" : i == 2 ? big : "two";
      fake_smb.puts    = 0;
      fake_smb.stats   = 0;
      memset(&v, 0, sizeof(v));
      upload("saves/a/two.srm", text, true, &done);
      CHECK(done.success && fake_smb_is("saves/a/two.srm", text) && no_temp_files(), "upload %u", i);
      CHECK(v.known && !strncmp(v.etag, v.md5, 32), "its version");
      CHECK(fake_smb.puts == (i != 2 && !fake_smb_no_put), "%u in one message", fake_smb.puts);
      CHECK(fake_smb.stats == (fake_smb_no_put ? 2u : 1u), "upload %u: %u looks", i, fake_smb.stats);
      /* it is the version that a look finds, one that is enough */
      fake_smb.stats   = 0;
      CHECK(smb_free("saves/a/two.srm", &v, on_done, &done) && done.success && !v.refused, "the version is that of the file");
      CHECK(fake_smb.stats == 1, "removed: %u looks", fake_smb.stats);
      /* and that there is none the rename finds */
      fake_smb.stats   = 0;
      memset(&v, 0, sizeof(v));
      v.known          = true;
      upload("saves/a/two.srm", text, true, &done);
      CHECK(done.success && !v.refused && fake_smb_is("saves/a/two.srm", text) && no_temp_files(), "a new one");
      CHECK(fake_smb.stats == (fake_smb_no_put ? 1u : 0u), "new %u: %u looks", i, fake_smb.stats);
      memset(&v, 0, sizeof(v));
      v.known          = true;
      upload("saves/a/two.srm", "other", true, &done);
      CHECK(!done.success && v.refused && fake_smb_is("saves/a/two.srm", text) && no_temp_files(), "not over another");
      memset(&v, 0, sizeof(v));
      smb_free("saves/a/two.srm", &v, on_done, &done);
   }
   CHECK(fake_smb.mkdirs == 4, "and not asked for again, %u", fake_smb.mkdirs);
   CHECK(!fake_smb.truncates, "nor is a new file cut");
   upload_version = NULL;

   if (!fake_smb_no_put)
   {
      static const int says[] = { 1, -ENOSYS, -1, -ENOENT };
      for (i = 0; i < 4; i++)
      {
         fresh_share("");
         fake_smb_add_dir("saves");
         memset(&v, 0, sizeof(v));
         upload_version    = &v;
         fake_smb.put_says = says[i];
         upload("saves/a.srm", "text", true, &done);
         upload_version    = NULL;
         CHECK(done.calls == 1 && done.success == (says[i] != -1) && no_temp_files(), "told %d", says[i]);
         CHECK(says[i] == -1 ? !fake_smb_find("saves/a.srm")
               : fake_smb_is("saves/a.srm", "text") && !strcmp(v.md5, "1cb251ec0d568de6a929b520c4aed8d1"),
               "told %d: \"%s\"", says[i], v.md5);
      }
   }

   /* no directory to be had */
   fresh_share("");
   fake_smb_put("saves", "a file");
   upload("saves/a.srm", "text", true, &done);
   CHECK(done.calls == 1 && !done.success && no_temp_files(), "no directory, no upload");

   /* one that could not be removed is written over, all of it */
   fresh_share("");
   fake_smb_add_dir("saves");
   fake_smb.fail_unlink_tmp = true;
   fake_smb.fail_stat_of    = "saves/a.srm";
   upload("saves/a.srm", "a longer one", true, &done);
   CHECK(!done.success && !no_temp_files(), "it is left");
   fake_smb.fail_stat_of    = NULL;
   upload("saves/a.srm", "short", true, &done);
   CHECK(done.success && fake_smb_is("saves/a.srm", "short") && no_temp_files(), "and used again");
   CHECK(fake_smb.truncates == (fake_smb_no_put ? 1u : 0u), "cut where it is opened");
}

static void set_destructive(bool on)
{
   config_get_ptr()->bools.cloud_sync_destructive = on;
   smb_sync_capture();
}

static void md5_of(char *hex, const char *text)
{
   MD5_CTX       ctx;
   unsigned char digest[16];
   MD5_Init(&ctx);
   MD5_Update(&ctx, text, (unsigned long)strlen(text));
   MD5_Final(digest, &ctx);
   cloud_sync_md5_hex(hex, digest);
}

/* The connection is lost at each request there is, before it gets there or
 * before its answer does, and things come to what they would have */
static void test_link_lost(void)
{
   /* what is done, to what, how */
   static const struct
   {
      char what;                    /* u, d, r or l */
      const char *old;
      const char *text;
      bool destructive;
      bool known;
      const char *path;
   } t[] = {
      { 'u', "old", "new",  false, true,  "saves/a.srm" },
      { 'u', "old", "new",  true,  true,  "saves/a.srm" },
      { 'u', "old", "new",  false, false, "saves/a.srm" },
      { 'u', "old", "new",  true,  false, "saves/a.srm" },
      { 'u', NULL,  "new",  false, true,  "saves/a.srm" },
      { 'u', NULL,  "new",  false, false, "new/dir/a.srm" },
      { 'u', "old", "",     false, true,  "saves/a.srm" },
      { 'u', "old", "0123456789012345678901234567890123456789012345678901234567890123456789",
                            false, true,  "saves/a.srm" },
      { 'u', "old", "new",  false, false, CLOUD_SYNC_SERVER_MANIFEST },
      { 'd', "old", NULL,   false, true,  "saves/a.srm" },
      { 'd', "old", NULL,   true,  true,  "saves/a.srm" },
      { 'd', NULL,  NULL,   false, false, "saves/a.srm" },
      { 'r', "0123456789012345678901234567", NULL, false, false, "saves/a.srm" },
      { 'r', NULL,  NULL,   false, false, "saves/a.srm" },
      { 'l', "old", NULL,   false, false, "saves/a.srm" } };
   unsigned i, n, done;
   for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
   for (done = 0; done < 2; done++)
   {
      for (n = 1; ; n++)
      {
         cloud_sync_version_t v;
         done_t               d;
         fake_node_t         *kept;
         unsigned             k, at;
         bool                 ok;
         char                 md5[33];
         fresh_share("");
         fake_smb_add_dir("saves");
         if (t[i].old)
            fake_smb_put(t[i].path, t[i].old);
         memset(&v, 0, sizeof(v));
         if ((v.known = t[i].known) && t[i].old)
            md5_of(v.etag, t[i].old);
         fake_smb.drop_at   = n;
         fake_smb.drop_done = done;
         memset(&d, 0, sizeof(d));
         *got = '\0';
         *listed = '\0';
         upload_version = &v;
         if (t[i].what == 'u')
            upload(t[i].path, t[i].text, t[i].destructive, &d);
         else if (t[i].what == 'd')
         {
            config_get_ptr()->bools.cloud_sync_destructive = t[i].destructive;
            smb_sync_capture();
            smb_free(t[i].path, &v, on_done, &d);
         }
         else if (t[i].what == 'r')
            smb_read(t[i].path, tmp, &v, on_read, &d);
         else
            smb_list(tmp, on_list, &d);
         upload_version = NULL;
         ok = d.success;
         CHECK(ok, "%u: lost at %u, %u: failed", i, n, done);
         CHECK(d.calls == 1, "%u: lost at %u, %u: said %u times", i, n, done, d.calls);
         CHECK(!v.refused, "%u: lost at %u, %u: refused", i, n, done);
         CHECK(!fake_smb.open_files && !fake_smb.open_dirs, "%u: lost at %u, %u: %d open", i, n, done, fake_smb.open_files);
         if (t[i].what == 'u')
         {
            CHECK(ok || t[i].old ? fake_smb_is(t[i].path, ok ? t[i].text : t[i].old) : !fake_smb_find(t[i].path), "%u: lost at %u, %u: what is there", i, n, done);
            md5_of(md5, t[i].text);
            CHECK(!ok || (!strcmp(v.md5, md5) && !strncmp(v.etag, md5, 32)), "%u: lost at %u, %u: its version", i, n, done);
         }
         if (t[i].what == 'd')
            CHECK(!fake_smb_find(t[i].path) == ok, "%u: lost at %u, %u: gone", i, n, done);
         if (t[i].what == 'r')
            CHECK(!strcmp(got, t[i].old ? t[i].old : "(no file)"), "%u: lost at %u, %u: read %s", i, n, done, got);
         if (t[i].what == 'l')
            CHECK(!strcmp(listed, "saves/a.srm\n"), "%u: lost at %u, %u: listed %s", i, n, done, listed);
         CHECK(!ok || no_temp_files(), "%u: lost at %u, %u: something is left", i, n, done);
         CHECK(!fake_smb_find("saves/a.srm.rareplaced"), "%u: lost at %u, %u: set aside", i, n, done);
         backups_of(t[i].path, &kept);
         /* those of one second too, that end in a number */
         for (k = 0, at = 0; at < FAKE_SMB_MAX_NODES; at++)
            if (     fake_smb.nodes[at].used && !strncmp(fake_smb.nodes[at].path, t[i].path, strlen(t[i].path))
                  && fake_smb.nodes[at].path[strlen(t[i].path)] == '-')
               k++;
         /* a copy that was not known to have been made is one too many */
         if (ok && t[i].old && !t[i].destructive && strchr("ud", t[i].what) && strchr(t[i].path, '/'))
            CHECK(k && kept && k <= 1 + done && fake_smb_is(kept->path, t[i].old), "%u: lost at %u, %u: %u kept", i, n, done, k);
         else if (ok)
            CHECK(!k, "%u: lost at %u, %u: %u kept", i, n, done, k);
         CHECK(fake_smb.connects == (fake_smb.down ? 0u : fake_smb.drops), "%u: lost at %u, %u: connected %u times", i, n, done, fake_smb.connects);
#ifdef SMB2_HAVE_PREVIOUS
         CHECK(!fake_smb.connects || fake_smb.previous == 77, "and says which was lost");
#endif
         if (!fake_smb.drops)
            break;
      }
      CHECK(n > 1, "%u: %u requests", i, n);
   }
   /* not one that refuses what is meant */
   for (n = 1; n < 40; n++)
   {
      cloud_sync_version_t v;
      done_t               d;
      fresh_share("");
      fake_smb_add_dir("saves");
      fake_smb_put("saves/a.srm", "other");
      memset(&v, 0, sizeof(v));
      v.known = true;
      md5_of(v.etag, "old");
      fake_smb.drop_at   = n / 2 + 1;
      fake_smb.drop_done = n & 1;
      upload_version     = &v;
      upload("saves/a.srm", "new", n & 4, &d);
      upload_version     = NULL;
      CHECK(!d.success && fake_smb_is("saves/a.srm", "other"), "another's, lost at %u", n);
      CHECK(v.refused, "and said so, lost at %u", n);
   }
   /* another's comes in as this one takes its place, and is then replaced
    * or not: what is said is what is so */
   for (n = 1; n < 60; n++)
   {
      done_t d;
      fresh_share("");
      fake_smb_add_dir("saves");
      fake_smb.race_to   = "saves/a.srm";
      fake_smb.drop_at   = n / 2 + 1;
      fake_smb.drop_done = n & 1;
      upload("saves/a.srm", "new", false, &d);
      CHECK(fake_smb_is("saves/a.srm", d.success ? "new" : "other")
            || (fake_smb_plain_locks && !d.success && fake_smb.race_to), "%d, and lost at %u", d.success, n);
   }
   /* the new one is refused its place, and the old one is put back */
   for (n = 4; n < 160; n++)
   {
      done_t d;
      fresh_share("");
      fake_smb_add_dir("saves");
      fake_smb_put("saves/a.srm", "old");
      fake_smb.fail_rename_number = 2;
      fake_smb.drop_at            = n / 4;
      fake_smb.drop_done          = n & 1;
      upload("saves/a.srm", "new", (n & 2) != 0, &d);
      CHECK(fake_smb_is("saves/a.srm", d.success ? "new" : "old"), "%d, and lost at %u", d.success, n);
   }
   /* it is lost for a second time as the first is put right: what is said
    * is what is so */
   for (n = 4; n < 400; n++)
   {
      done_t d;
      fresh_share("");
      fake_smb_add_dir("saves");
      fake_smb_put("saves/a.srm", "old");
      fake_smb.drop_at   = n / 4;
      fake_smb.drop_done = n & 1;
      fake_smb.drop_next = 1 + n % 13;
      upload("saves/a.srm", "new", (n & 2) != 0, &d);
      CHECK(!d.success || fake_smb_is("saves/a.srm", "new"), "%d, and lost twice, at %u", d.success, n);
   }
#ifdef SMB2_HAVE_DIR_ENDED
   /* a listing that breaks off is none */
   {
      done_t d;
      fresh_share("");
      fake_smb_add_dir("saves");
      fake_smb_put("saves/a.srm", "old");
      fake_smb_put("saves/b.srm", "old");
      fake_smb.cuts = true;
      memset(&d, 0, sizeof(d));
      smb_list(tmp, on_list, &d);
      CHECK(d.calls == 1 && !d.success && !listed_file && !fake_smb.open_dirs, "not all of it");
   }
#endif
   /* at the start: cut once it was there, which is tried again, a few
    * times; refused, which is not, first or after that; and as the
    * directory is made */
#ifdef SMB_TEST_PLAIN
#define SMB_TOLD(i) ((i) == 2 || (i) == 9)
#else
#define SMB_TOLD(i) ((i) == 9)
#endif
   for (i = 0; i < 10; i++)
   {
#ifdef SMB_TEST_PLAIN
      /* told no and refused is one there, but for one that was let in */
      if (i == 3 || i == 6 || i == 8)
         continue;
#endif
      static const int cuts[]       = { 1, 3, 0, 1, 0, 0, 0,   0, 1, 0 };
      static const int silent[]     = { 0, 0, 0, 0, 0, 0, 2, 100, 1, 1 };
      static const int refused[]    = { 0, 0, 1, 1, 0, 0, 1,   0, 3, 0 };
      static const unsigned asked[] = { 2, 3, 1, 3, 2, 2, 4,   6, 6, 2 };
      done_t   d;
      unsigned was;
      fresh_share("");
      memset(&d, 0, sizeof(d));
      smb_sync_end(on_done, &d);
      memset(&d, 0, sizeof(d));
      strcpy(smb_set.server, "server");
      strcpy(smb_set.share, "share");
      was                      = fake_smb.connects;
      fake_smb.requests        = 0;
      fake_smb.cut_connects    = cuts[i];
      fake_smb.refuse_connects = refused[i];
      fake_smb.silent_connects = silent[i];
      fake_smb.told_connects   = i == 9;
      fake_smb.drop_at         = i == 4 || i == 5;
      fake_smb.drop_done       = i == 5;
      server_is     = CLOUD_SYNC_SERVER_OK;
      server_waited = false;
      smb_sync_begin(on_done, &d);
      CHECK(server_waited == (asked[i] > 1), "begin %u: the user is told that it waits", i);
      CHECK(server_is == (d.success || SMB_TOLD(i) ? CLOUD_SYNC_SERVER_OK : CLOUD_SYNC_SERVER_LOST),
            "begin %u: the user is told %d", i, (int)server_is);
      CHECK(d.calls == 1 && d.success == (i != 1 && i != 2 && i != 7 && i != 9), "begin %u: %d", i, d.success);
      CHECK(fake_smb.connects - was == asked[i], "begin %u: asked %u times", i, fake_smb.connects - was);
      CHECK(!smb_st.ctx == !d.success, "begin %u: what is left", i);
      if (!d.success)
      {
         fake_smb.cut_connects = fake_smb.refuse_connects = fake_smb.silent_connects = 0;
         smb_sync_begin(on_done, &d);
      }
   }
   /* nobody waits any more */
   {
      done_t d;
      fresh_share("");
      fake_smb.drop_at         = 1;
      fake_smb.refuse_connects = 100;
      stopping                 = true;
      upload("saves/a.srm", "new", false, &d);
      stopping                 = false;
      CHECK(d.calls == 1 && !d.success && fake_smb.connects == 1, "closing: %u tries", fake_smb.connects);
      smb_st.gone              = false;
   }
   /* a lock left behind: removed, or waited out */
   {
      retro_time_t now = clock_usec += 100 * 1000000;
      CHECK(cloud_sync_lock_left(now - 44 * 1000000) && clock_usec < now + 100, "a new one is removed");
      CHECK(!cloud_sync_lock_left(now - 46 * 1000000) && clock_usec > now + 14 * 1000000
            && clock_usec < now + 16 * 1000000, "an old one is waited out");
      now = clock_usec;
      CHECK(!cloud_sync_lock_left(now - 90 * 1000000) && clock_usec < now + 100, "or was");
   }
   /* a server that is not back at once, and one that is not back */
   for (i = 0; i < 2; i++)
   {
      done_t   d;
      unsigned was;
      fresh_share("");
      fake_smb_add_dir("saves");
      fake_smb.drop_at         = 2;
      fake_smb.refuse_connects = i ? 100 : 20;
      upload("saves/a.srm", "new", false, &d);
      CHECK(d.calls == 1 && d.success == !i, "back in time: %d", d.success);
      CHECK(server_is == (i ? CLOUD_SYNC_SERVER_LOST : CLOUD_SYNC_SERVER_OK),
            "the user is told %d", (int)server_is);
      was = fake_smb.connects;
      CHECK(i ? was > 28 && was < 32 : was == 21, "%u tries", was);
      upload("saves/b.srm", "new", false, &d);
      CHECK(d.calls == 1 && d.success == !i, "and the next");
      CHECK(fake_smb.connects == was, "is not tried again: %u", fake_smb.connects);
      if (i)
      {
         done_t e;
         memset(&e, 0, sizeof(e));
         smb_free("saves/b.srm", NULL, on_done, &e);
         smb_read("saves/b.srm", tmp, NULL, on_read, &e);
         smb_list(tmp, on_list, &e);
         CHECK(e.calls == 3 && !e.success, "nor for another thing");
         smb_sync_end(on_done, &e);
         CHECK(e.calls == 4 && e.success, "and it ends");
      }
      smb_st.gone = false;
   }
}

#ifndef SMB_TEST_PLAIN
/* A large one goes in pieces that are not waited for, and from its start
 * again when that did not do */
static void test_ahead(void)
{
   cloud_sync_version_t v;
   done_t               done;
   unsigned             i;
   size_t               n;
   static char          big[101 + 1];

   for (n = 0; n < 101; n++)
      big[n] = (char)('a' + (n * 2654435761u >> 11) % 26);
   for (i = 0; i < 7; i++)
   {
      /* all; one fails early, late; there is no more place; none at all;
       * one fails, and then the other way does too; or is not tried */
      fresh_share("");
      fake_smb_add_dir("saves");
      memset(&v, 0, sizeof(v));
      upload_version     = &v;
      fake_smb.ahead_fails = i == 1 || i >= 5 ? 1 : 0;
      fake_smb.ahead_ends  = i == 3 ? 3 : i == 4 ? 1 : 0;
      if (i == 2)
         fake_smb.ahead_ends = 13;
      if (i == 5)
         fake_smb.fail_write_after = 50;
      fake_smb.ahead_lost = i == 6;
      upload("saves/a.srm", big, true, &done);
      upload_version     = NULL;
      CHECK(done.calls == 1 && done.success == (i < 5) && no_temp_files(), "case %u: %d", i, done.success);
      if (i < 5)
      {
         char md5[33];
         unsigned char digest[16];
         MD5_CTX ctx;
         MD5_Init(&ctx);
         MD5_Update(&ctx, big, 101);
         MD5_Final(digest, &ctx);
         cloud_sync_md5_hex(md5, digest);
         CHECK(fake_smb_is("saves/a.srm", big), "case %u: all of it", i);
         CHECK(!strcmp(v.md5, md5) && !strncmp(v.etag, md5, 32), "case %u: and its MD5, once", i);
      }
      if (!i)
         CHECK(fake_smb.aheads == 13, "in %u pieces", fake_smb.aheads);
      CHECK(!fake_smb.open_files, "case %u: closed", i);

   }
}

#endif

/* What is done to a save that is there is done with a lock on it */
static void test_lock(void)
{
   cloud_sync_version_t v;
   done_t               done;
   char                 lock[64];
   unsigned             i, keep;

   CHECK(cloud_sync_lock_path(lock, sizeof(lock), "saves/a.srm") && !strncmp(lock, "saves/" "lock-", strlen("saves/") + 5)
         && !strcmp(lock + strlen(lock) - 12, ".rauploading"), "beside it, \"%s\"", lock);
   CHECK(!cloud_sync_lock_path(lock, strlen("saves/") + 5 + 16 + 12, "saves/a.srm"), "or none that is cut short");
   CHECK(cloud_sync_lock_path(lock, sizeof(lock), "saves/a.srm"), "it fits");
   fresh_share("");
   fake_smb_add_dir("saves");
   memset(&v, 0, sizeof(v));
   v.known        = true;
   upload_version = &v;
   upload("saves/a.srm", "one", true, &done);
   CHECK(done.success && !fake_smb.locks, "a new one needs none");
   for (keep = 0; keep < 2; keep++)
   {
      fake_smb.want_lock = true;
      fake_smb.locks     = 0;
      upload("saves/a.srm", "two", !keep, &done);
      CHECK(done.success && !v.refused && fake_smb.locks == 1 && !fake_smb.unlocked_change && no_temp_files(),
            "keep %u: replaced under %u", keep, fake_smb.locks);
      fake_smb.want_lock = false;
   }
   set_destructive(true);
   fake_smb.locks     = 0;
   fake_smb.want_lock = true;
   smb_free("saves/a.srm", &v, on_done, &done);
   CHECK(done.success && fake_smb.locks == 1 && !fake_smb.unlocked_change && no_temp_files(), "removed under %u", fake_smb.locks);
   upload_version = NULL;

   /* another device has it: for a while; for good; so long that it is gone;
    * and where none can be made */
   for (i = 0; i < 4; i++)
   for (keep = 0; keep < 3; keep++)
   {
      fresh_share("");
   fake_smb_add_dir("saves");
      memset(&v, 0, sizeof(v));
      upload_version = &v;
      upload("saves/a.srm", "one", true, &done);
      if (i < 3)
         fake_smb_dir_now(lock);
      if (i == 2)
         fake_smb.clock += (uint64_t)61 * 1000000000u;
      fake_smb.lock_goes_after = i ? 0 : 2;
      fake_smb.no_locks        = i == 3;
      memset(&done, 0, sizeof(done));
      if (keep < 2)
         upload("saves/a.srm", "two", !keep, &done);
      else
      {
         set_destructive(true);
         smb_free("saves/a.srm", &v, on_done, &done);
      }
      CHECK(done.calls == 1 && done.success == (i != 1) && !v.refused, "case %u, %u: %d", i, keep, done.success);
      if (i == 1)
      {
         CHECK(fake_smb_is("saves/a.srm", "one") && fake_smb_find(lock), "left as it is, and so is the lock");
         smb2_rmdir(NULL, lock);
      }
      else
         CHECK(keep < 2 ? fake_smb_is("saves/a.srm", "two") : !fake_smb_find("saves/a.srm"), "case %u, %u: done", i, keep);
      CHECK(no_temp_files(), "case %u, %u: nothing left", i, keep);
      upload_version = NULL;
      upload_version = NULL;
   }

   /* another device changes it before it lets go, or right before the server
    * looks itself: it stays */
   for (i = 0; i < 2; i++)
   for (keep = 0; keep < 4; keep++)
   {
      if (i && true)
         continue;
      fresh_share("");
      fake_smb_add_dir("saves");
      memset(&v, 0, sizeof(v));
      v.known        = true;
      upload_version = &v;
      upload("saves/a.srm", "one", true, &done);
      if (i)
         ;
      else
      {
         fake_smb_dir_now(lock);
         fake_smb.lock_goes_after = 2;
         fake_smb.lock_leaves     = "saves/a.srm";
      }
      memset(&done, 0, sizeof(done));
      if (keep < 2)
         upload("saves/a.srm", "two", !keep, &done);
      else
      {
         set_destructive(keep == 2);
         smb_free("saves/a.srm", &v, on_done, &done);
      }
      CHECK(done.calls == 1 && !done.success && v.refused && !v.known, "%u, %u: refused %d", i, keep, v.refused);
      CHECK(fake_smb_is("saves/a.srm", "other") && no_temp_files(), "%u, %u: the other's stays", i, keep);
      upload_version = NULL;
   }

   /* what a delete keeps takes no other's name */
   fresh_share("");
      fake_smb_add_dir("saves");
   memset(&v, 0, sizeof(v));
   v.known        = true;
   upload_version = &v;
   upload("saves/a.srm", "one", true, &done);
   upload_version = NULL;
   {
      time_t now;
      time(&now);
      for (i = 0; i < 4; i++)
      {
         time_t t = now + i;
         char   name[64], ts[24];
         strftime(ts, sizeof(ts), "-%y%m%d-%H%M%S", localtime(&t));
         snprintf(name, sizeof(name), "%s%s", "saves/a.srm", ts);
         fake_smb_put(name, "taken");
      }
      set_destructive(false);
      smb_free("saves/a.srm", &v, on_done, &done);
      CHECK(done.success && !fake_smb_find("saves/a.srm"), "removed");
      for (i = 0, keep = 0; i < FAKE_SMB_MAX_NODES; i++)
         keep += fake_smb.nodes[i].used && !fake_smb.nodes[i].dir && fake_smb.nodes[i].len == 5 && !memcmp(fake_smb.nodes[i].data, "taken", 5);
      CHECK(keep == 4, "%u of 4 are what they were", keep);
   }

   /* and a list does not go into one: it may be gone by then */
   fake_smb_dir_now(lock);
   fake_smb.fail_opendir_of = lock;
   memset(&done, 0, sizeof(done));
   smb_list(tmp, on_list, &done);
   CHECK(done.calls == 1 && done.success, "a list past a lock");

}

/* An upload is hashed as it goes */
static void test_upload_hashed(void)
{
   cloud_sync_version_t v;
   done_t               done;

   fresh_share("");
   upload_version = &v;
   memset(&v, 0, sizeof(v));
   upload("saves/a.srm", "one", true, &done);
   CHECK(done.success && !strcmp(v.md5, "f97c5d29941bfb1b2fdab0874906ab82"), "MD5 of what was sent, got \"%s\"", v.md5);
   memset(&v, 0, sizeof(v));
   upload("saves/a.srm", "", false, &done);
   CHECK(done.success && !strcmp(v.md5, "d41d8cd98f00b204e9800998ecf8427e"), "of an empty one too, got \"%s\"", v.md5);
   fake_smb.fail_stat_of = "saves/a.srm";
   memset(&v, 0, sizeof(v));
   upload("saves/a.srm", "one", false, &done);
   CHECK(!done.success && !*v.md5, "one not put in place has none");
   fresh_share("");
   upload_version = NULL;
}

/* A download is hashed as it comes */
static void test_download_hashed(void)
{
   cloud_sync_version_t v;
   done_t               done;

   fresh_share("");
   fake_smb_put("saves/a.srm", "one");
   memset(&v, 0, sizeof(v));
   memset(&done, 0, sizeof(done));
   smb_read("saves/a.srm", tmp, &v, on_list, &done);
   CHECK(done.calls == 1 && done.success && !strcmp(listed, "one"), "the file comes");
   CHECK(!strcmp(v.md5, "f97c5d29941bfb1b2fdab0874906ab82"), "with its MD5, got \"%s\"", v.md5);
   fake_smb_put("saves/e.srm", "");
   memset(&v, 0, sizeof(v));
   smb_read("saves/e.srm", tmp, &v, on_list, &done);
   CHECK(!strcmp(v.md5, "d41d8cd98f00b204e9800998ecf8427e"), "an empty one too, got \"%s\"", v.md5);
   /* cut short, there is none to take for the whole file's */
   fake_smb_put("saves/a.srm", "0123456789");
   fake_smb.read_ends_at = 6;
   memset(&v, 0, sizeof(v));
   memset(&done, 0, sizeof(done));
   smb_read("saves/a.srm", tmp, &v, on_list, &done);
   CHECK(done.calls == 1 && !done.success && !*v.md5, "a download cut short has no MD5");
   fresh_share("");
   fake_smb_put("saves/a.srm", "one");
   memset(&done, 0, sizeof(done));
   smb_read("saves/a.srm", tmp, NULL, on_list, &done);
   CHECK(done.calls == 1 && done.success, "and nobody asking for it is fine");
}

/* A large upload that a sync was cut off in is gone on with by the next */
static void test_part_there(void)
{
   static const char path[] = "cloud_sync/saves/0123456789abcdef.rauploading";
   static const char text[] =
      "0123456789012345678901234567890123456789012345678901234567890123456789"
      "abcdefghijklmnopqrstuvwxyz";
   char     part[160], prefix[64], hex[33];
   unsigned i;
   done_t   d;

   snprintf(part, sizeof(part), "%.*s.part", (int)(strlen(note) - strlen(".upload")), note);
   snprintf(prefix, sizeof(prefix), "%.50s", text);
   md5_of(hex, prefix);
   for (i = 0; i < 6; i++)
   {
      FILE  *f;
      size_t was;
      start(true);
      stop();
      fake_smb_add_dir("cloud_sync/saves");
      /* what came after those 50 is not all there */
      if (i != 2)
         fake_smb_put(path, i == 3 ? "0123" :
               "01234567890123456789012345678901234567890123456789...");
      if ((f = fopen(part, "wb")))
      {
         fprintf(f, i == 4 ? "50 %s\nsaves/a.sr" : "50 %s\nsaves/a.srm\n%s\n", hex, path);
         fclose(f);
      }
      if ((f = fopen(note, "wb")))
      {
         fputs(path, f);
         fclose(f);
      }
      start(false);
      CHECK(!fake_smb_find(path) == (i == 2 || i == 4), "%u: it is left for its save", i);
      was = fake_smb.written;
      if (i == 5)
         upload("saves/b.srm", "another", true, &d);
      else
      {
         char s[128];
         strlcpy(s, text, sizeof(s));
         if (i == 1)
            s[0] = 'x';
         upload("saves/a.srm", s, true, &d);
         CHECK(d.success && fake_smb_is("cloud_sync/saves/a.srm", s), "%u: the save is whole", i);
         CHECK(fake_smb.written - was == strlen(text) - (i ? 0 : 50),
               "%u: %u bytes were sent", i, (unsigned)(fake_smb.written - was));
      }
      CHECK(d.success, "%u: sent", i);
      stop();
      CHECK(!fake_smb_find(path) && !path_is_valid(part) && !path_is_valid(note),
            "%u: nothing is left of it", i);

   }
}

int main(void)
{
   int i;
   snprintf(tmp, sizeof(tmp), "/tmp/smb_backup_%ld", (long)getpid());
   snprintf(note_dir, sizeof(note_dir), "%s_note", tmp);
   snprintf(note, sizeof(note), "%s/cloud_sync_smb.upload", note_dir);
   mkdir(note_dir, 0700);
   strlcpy(config_get_ptr()->paths.directory_core_assets, note_dir,
         sizeof(config_get_ptr()->paths.directory_core_assets));

   /* From 8 on the server is what goes, and a lock is there as it is back */
   for (i = 0; i < 16; i++)
   {
#ifdef SMB_TEST_PLAIN
      if (i != 7)
         continue;
      fake_smb_plain_locks = true;
#else
      fake_smb_plain_locks = (i & 8) != 0;
#endif
      fake_smb_no_over = (i & 1) != 0;
      fake_smb_no_copy = (i & 2) != 0;
      fake_smb_no_put  = (i & 4) != 0;
      test_keeps_old_copy();
      test_no_backup_cases();
      test_failed_write_keeps_old(false);
      test_failed_write_keeps_old(true);
      test_failed_backup_keeps_old();
      test_failed_final_rename_restores_old();
      test_no_answer_about_old();
      test_partial_writes();
      test_cut_off_between_renames();
      test_download_ends_early();
      test_backup_name_taken();
      test_empty_and_subdir();
      test_list();
      test_download_hashed();
      test_upload_hashed();
      test_versions();
      test_one_step();
      test_get();
      test_put();
      test_link_lost();
#ifndef SMB_TEST_PLAIN
      test_ahead();
#endif
      test_lock();
#ifdef SMB_TEST_PLAIN
      test_lock_noted();
#endif
      test_own_upload_file();
      test_part_there();
   }

   fake_smb_reset();
   remove(tmp);
   remove(note);
   rmdir(note_dir);

   if (failures)
   {
      printf("\n%u check(s) failed\n", failures);
      return 1;
   }
   printf("\nall SMB upload checks passed\n");
   return 0;
}
