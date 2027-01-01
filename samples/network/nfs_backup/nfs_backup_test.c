/* Harness for the NFS cloud sync driver (network/cloud_sync/nfs.c).
 *
 * Runs the driver as shipped against an in-memory export (fake_nfs.c)
 * that keeps net_nfs3.c's status contract, and checks what the export
 * and the local disk hold after each call:
 *
 * - a download replaces the local file only once complete: a failed
 *   open, a read failing part way and an unanswered call each leave the
 *   local file as it was and no <file>.rafetching behind; an empty file
 *   comes back as an open, empty stream;
 * - only the server answering NOENT reads as "not there": an
 *   unanswered open, stat or unlink fails instead of reporting a
 *   missing file or a completed delete;
 * - an upload goes through a file of its own and one RENAME over the
 *   old file - never an unlink first; with destructive sync off the
 *   old file is kept as <path>-<yymmdd-hhmmss>, a second backup in the
 *   same second gets its own name, and a stat, backup or final rename
 *   that fails leaves the old file in place and no temporary file;
 * - the server manifest is replaced without a backup;
 * - a name that does not fit is refused, never truncated;
 * - the configured subdirectory and the directories under it are made,
 *   including one another client makes at the same moment.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ctype.h>

#include <boolean.h>
#include <streams/file_stream.h>
#include <file/file_path.h>
#include <vfs/vfs_implementation.h>

/* not a tenth of a second */
#define CLOUD_SYNC_LOCK_TRIES 4
#define CLOUD_SYNC_LOCK_WAIT  0
/* as with a thread; the clock is this test's */
#define CLOUD_SYNC_LOST_USEC ((retro_time_t)30 * 1000000)
#define CLOUD_SYNC_LOST_WAIT 1000
#define CLOUD_SYNC_SENT_LARGE 64
#include "../../../network/cloud_sync/nfs.c"

#include "fake_nfs.h"

void RARCH_LOG(const char *fmt, ...)
{ va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap); }
void RARCH_WARN(const char *fmt, ...)
{ va_list ap; va_start(ap, fmt); printf("WARN: "); vprintf(fmt, ap); va_end(ap); }
void RARCH_ERR(const char *fmt, ...)
{ va_list ap; va_start(ap, fmt); printf("ERR: "); vprintf(fmt, ap); va_end(ap); }
void RARCH_DBG(const char *fmt, ...)
{ va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap); }

bool network_init(void) { return true; }

/* Without HAVE_CRYPTO a name is made of the clocks */
static retro_time_t clock_usec = 1000;
retro_time_t cpu_features_get_time_usec(void) { return clock_usec++; }
/* What the user is told, and whether it was that it waits */
static enum cloud_sync_server server_is;
static bool server_waited;
void cloud_sync_server_is(enum cloud_sync_server status)
{
   server_is      = status;
   server_waited |= status == CLOUD_SYNC_SERVER_WAITS;
}
bool cloud_sync_wait(unsigned ms) { clock_usec += (retro_time_t)ms * 1000; return true; }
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
   RFILE   *file;
} done_t;

static void on_done(void *user_data, const char *path, bool success,
      RFILE *file)
{
   done_t *d = (done_t*)user_data;
   (void)path;
   d->calls++;
   d->success = success;
   d->file    = file;
}

static char dir[64];
static char upload_src[96];
static char local_save[96];
static char local_tmp[128];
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

static void write_local(const char *path, const char *text, size_t len)
{
   FILE *f = fopen(path, "wb");
   if (f)
   {
      fwrite(text, 1, len, f);
      fclose(f);
   }
}

/* the file's content, or NULL when it does not exist */
static char *read_local(const char *path)
{
   FILE *f = fopen(path, "rb");
   char *buf;
   long  len;
   if (!f)
      return NULL;
   fseek(f, 0, SEEK_END);
   len = ftell(f);
   fseek(f, 0, SEEK_SET);
   buf = (char*)calloc(1, (size_t)len + 1);
   if (fread(buf, 1, (size_t)len, f) != (size_t)len)
      buf[0] = '\0';
   fclose(f);
   return buf;
}

static bool local_is(const char *path, const char *text)
{
   char *s = read_local(path);
   bool  ok = s && !strcmp(s, text);
   free(s);
   return ok;
}

static bool remote_is(const char *path, const char *text)
{
   fake_node_t *n = fake_nfs_find(path);
   return n && !n->dir && n->size == strlen(text)
      && (!n->size || !memcmp(n->data, text, n->size));
}

/* A sync on the export as it is */
static void start(void)
{
   done_t d;
   nfs_sync_capture();
   memset(&d, 0, sizeof(d));
   nfs_sync_begin(on_done, &d);
   CHECK(d.calls == 1 && d.success, "begin");
}

static void begin_subdirs(const char *subdir, const char *sync_subdir)
{
   settings_t *settings = config_get_ptr();
   fake_nfs_reset();
   memset(settings, 0, sizeof(*settings));
   strlcpy(settings->arrays.nfs_server, "server", sizeof(settings->arrays.nfs_server));
   strlcpy(settings->arrays.nfs_export, "/export", sizeof(settings->arrays.nfs_export));
   strlcpy(settings->arrays.nfs_subdir, subdir, sizeof(settings->arrays.nfs_subdir));
   strlcpy(settings->arrays.cloud_sync_nfs_subdir, sync_subdir,
         sizeof(settings->arrays.cloud_sync_nfs_subdir));
   strlcpy(settings->paths.directory_core_assets, dir,
         sizeof(settings->paths.directory_core_assets));
   start();
}

static void begin(const char *subdir)
{
   begin_subdirs(subdir, "");
}

static void finish(void)
{
   done_t d;
   memset(&d, 0, sizeof(d));
   nfs_sync_end(on_done, &d);
   CHECK(d.calls == 1 && d.success, "end");
}

static void end(void)
{
   finish();
   fake_nfs_reset();
}

static cloud_sync_version_t *upload_version;
static void upload(const char *path, const char *text, bool destructive,
      done_t *done)
{
   RFILE *rfile;
   write_local(upload_src, text, strlen(text));
   rfile = filestream_open(upload_src, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   /* left where a caller might leave it: at its end */
   filestream_seek(rfile, 0, SEEK_END);
   config_get_ptr()->bools.cloud_sync_destructive = destructive;
   nfs_sync_capture();
   memset(done, 0, sizeof(*done));
   nfs_update(path, rfile, upload_version, on_done, done);
   filestream_close(rfile);
}

static void download(const char *path, done_t *done)
{
   memset(done, 0, sizeof(*done));
   nfs_read(path, local_save, NULL, on_done, done);
}

static void delete_remote(const char *path, bool destructive, done_t *done)
{
   config_get_ptr()->bools.cloud_sync_destructive = destructive;
   nfs_sync_capture();
   memset(done, 0, sizeof(*done));
   nfs_free(path, NULL, on_done, done);
}

/* files named <prefix>-yymmdd-hhmmss[-n] */
static unsigned backups_of(const char *prefix, fake_node_t **first)
{
   unsigned n = 0;
   size_t   len = strlen(prefix);
   int      i, j;

   if (first)
      *first = NULL;
   for (i = 0; i < FAKE_NFS_MAX_NODES; i++)
   {
      fake_node_t *node = &fake_nfs.nodes[i];
      const char  *p;
      bool         ok = true;
      if (!node->used || node->dir || strncmp(node->path, prefix, len)
            || node->path[len] != '-')
         continue;
      p = node->path + len + 1;
      for (j = 0; j < 13; j++)
         if (j == 6 ? p[j] != '-' : !isdigit((unsigned char)p[j]))
            ok = false;
      if (!ok || (p[13] && !(p[13] == '-' && isdigit((unsigned char)p[14]) && !p[15])))
         continue;
      if (!n++ && first)
         *first = node;
   }
   return n;
}

static bool no_temp_files(void)
{
   int i;
   for (i = 0; i < FAKE_NFS_MAX_NODES; i++)
   {
      const char *p = fake_nfs.nodes[i].path;
      size_t      l = strlen(p);
      if (fake_nfs.nodes[i].used && l >= 12 && !strcmp(p + l - 12, ".rauploading"))
         return false;
   }
   return !path_is_valid(local_tmp);
}

static void test_download(void)
{
   done_t   d;
   char    *big;
   unsigned i;

   begin("");
   CHECK(fake_nfs_find("cloud_sync") && fake_nfs_find("cloud_sync")->dir,
         "base directory made");

   /* complete download replaces the local file */
   write_local(local_save, "local", 5);
   fake_nfs_put("cloud_sync/saves/a.srm", "remote save");
   download("saves/a.srm", &d);
   CHECK(d.calls == 1 && d.success && d.file, "download reported");
   if (d.file)
   {
      char buf[32] = {0};
      CHECK(filestream_read(d.file, buf, sizeof(buf)) == 11
            && !strcmp(buf, "remote save"), "returned stream reads the download");
      filestream_close(d.file);
   }
   CHECK(local_is(local_save, "remote save"), "local file replaced");
   CHECK(no_temp_files(), "no temporary after a download");

   /* not on the server: success, no file, local untouched */
   write_local(local_save, "local", 5);
   download("saves/missing.srm", &d);
   CHECK(d.calls == 1 && d.success && !d.file, "missing file reported as missing");
   CHECK(local_is(local_save, "local"), "missing file leaves the local file");

   /* an unanswered open is a failure, not "missing", and touches nothing */
   fake_nfs_fail(FAKE_OP_OPEN, fake_nfs.calls[FAKE_OP_OPEN] + 1, RNFS_STATUS_NONE);
   download("saves/a.srm", &d);
   CHECK(d.calls == 1 && !d.success && !d.file, "unanswered open fails");
   CHECK(local_is(local_save, "local"), "unanswered open leaves the local file");
   CHECK(no_temp_files(), "no temporary after an unanswered open");

   /* a refused open (not NOENT) also fails */
   fake_nfs_fail(FAKE_OP_OPEN, fake_nfs.calls[FAKE_OP_OPEN] + 1, 13);
   download("saves/a.srm", &d);
   CHECK(d.calls == 1 && !d.success, "refused open fails");
   CHECK(local_is(local_save, "local"), "refused open leaves the local file");

   /* a read failing after what came with the opening */
   big = (char*)malloc(200001);
   for (i = 0; i < 200000; i++)
      big[i] = (char)('a' + i % 26);
   big[200000] = '\0';
   fake_nfs_put("cloud_sync/saves/big.srm", big);
   fake_nfs_fail(FAKE_OP_READ, fake_nfs.calls[FAKE_OP_READ] + 1, RNFS_STATUS_NONE);
   download("saves/big.srm", &d);
   CHECK(d.calls == 1 && !d.success && !d.file, "partial read fails");
   CHECK(local_is(local_save, "local"), "partial read leaves the local file");
   CHECK(no_temp_files(), "no temporary after a partial read");

   /* and the same file in full */
   fake_nfs.fail_op = -1;
   download("saves/big.srm", &d);
   CHECK(d.calls == 1 && d.success && d.file, "large download");
   if (d.file)
      filestream_close(d.file);
   CHECK(local_is(local_save, big), "large download content");
   free(big);

   /* an empty file comes back as an open, empty stream */
   fake_nfs_put("cloud_sync/manifest.server", "");
   download("manifest.server", &d);
   CHECK(d.calls == 1 && d.success && d.file
         && filestream_get_size(d.file) == 0, "empty download");
   if (d.file)
      filestream_close(d.file);
   end();
}

static void test_upload(void)
{
   int    i;
   done_t       d;
   fake_node_t *bk;

   begin("");

   /* new file, non-destructive: no backup, parent directories made */
   upload("saves/core/a.srm", "v1", false, &d);
   CHECK(d.calls == 1 && d.success, "new upload");
   CHECK(remote_is("cloud_sync/saves/core/a.srm", "v1"), "new upload content");
   CHECK(backups_of("cloud_sync/saves/core/a.srm", NULL) == 0, "no backup for a new file");
   CHECK(no_temp_files(), "no temporary after a new upload");

   /* replace, non-destructive: old kept */
   upload("saves/core/a.srm", "v2", false, &d);
   CHECK(d.calls == 1 && d.success, "replace upload");
   CHECK(remote_is("cloud_sync/saves/core/a.srm", "v2"), "replaced content");
   CHECK(backups_of("cloud_sync/saves/core/a.srm", &bk) == 1
         && bk && bk->size == 2 && !memcmp(bk->data, "v1", 2), "old copy kept");

   /* again in the same second: a second backup, the first untouched */
   upload("saves/core/a.srm", "v3", false, &d);
   CHECK(d.calls == 1 && d.success, "second replace");
   CHECK(remote_is("cloud_sync/saves/core/a.srm", "v3"), "second replaced content");
   CHECK(backups_of("cloud_sync/saves/core/a.srm", NULL) == 2, "both backups kept");

   /* destructive: one RENAME over the old file, no unlink, no backup */
   fake_nfs.calls[FAKE_OP_UNLINK] = 0;
   upload("saves/core/b.srm", "b1", true, &d);
   upload("saves/core/b.srm", "b2", true, &d);
   CHECK(d.calls == 1 && d.success, "destructive replace");
   CHECK(remote_is("cloud_sync/saves/core/b.srm", "b2"), "destructive content");
   CHECK(fake_nfs.calls[FAKE_OP_UNLINK] == 0, "the old file was never unlinked");
   CHECK(backups_of("cloud_sync/saves/core/b.srm", NULL) == 0, "no backup when destructive");

   /* the server manifest is replaced without a backup */
   upload(CLOUD_SYNC_SERVER_MANIFEST, "m1", false, &d);
   upload(CLOUD_SYNC_SERVER_MANIFEST, "m2", false, &d);
   CHECK(d.success && remote_is("cloud_sync/" CLOUD_SYNC_SERVER_MANIFEST, "m2"), "manifest replaced");
   CHECK(backups_of("cloud_sync/" CLOUD_SYNC_SERVER_MANIFEST, NULL) == 0, "no manifest backup");

   /* an empty upload */
   upload("saves/core/empty.srm", "", false, &d);
   CHECK(d.success && remote_is("cloud_sync/saves/core/empty.srm", ""), "empty upload");

   /* a write failing part way: old file intact, no temporary */
   fake_nfs_fail(FAKE_OP_WRITE, fake_nfs.calls[FAKE_OP_WRITE] + 1, RNFS_STATUS_NONE);
   upload("saves/core/b.srm", "b3", false, &d);
   CHECK(d.calls == 1 && !d.success, "failed write reported");
   CHECK(remote_is("cloud_sync/saves/core/b.srm", "b2"), "failed write leaves the old file");
   CHECK(no_temp_files(), "no temporary after a failed write");
   fake_nfs_reset_fail();

   /* an unanswered stat of the old file: fail closed, no unguarded replace */
   fake_nfs_fail_path(FAKE_OP_STAT, "cloud_sync/saves/core/b.srm", RNFS_STATUS_NONE);
   upload("saves/core/b.srm", "b3", false, &d);
   fake_nfs_reset_fail();
   CHECK(d.calls == 1 && !d.success, "unanswered stat fails the upload");
   CHECK(remote_is("cloud_sync/saves/core/b.srm", "b2"), "unanswered stat leaves the old file");
   CHECK(backups_of("cloud_sync/saves/core/b.srm", NULL) == 0, "unanswered stat makes no backup");
   CHECK(no_temp_files(), "no temporary after an unanswered stat");

   /* the backup's rename, or its link, not answered */
   i = fake_nfs_no_links ? FAKE_OP_RENAME : FAKE_OP_LINK;
   fake_nfs_fail(i, fake_nfs.calls[i] + 1, RNFS_STATUS_NONE);
   upload("saves/core/b.srm", "b3", false, &d);
   CHECK(d.calls == 1 && !d.success, "failed backup reported");
   CHECK(remote_is("cloud_sync/saves/core/b.srm", "b2"), "failed backup leaves the old file");
   CHECK(no_temp_files(), "no temporary after a failed backup");

   /* the final rename failing: the old file is put back */
   fake_nfs_fail(FAKE_OP_RENAME, fake_nfs.calls[FAKE_OP_RENAME] + (fake_nfs_no_links ? 2 : 1), 13);
   upload("saves/core/b.srm", "b3", false, &d);
   CHECK(d.calls == 1 && !d.success, "failed final rename reported");
   CHECK(remote_is("cloud_sync/saves/core/b.srm", "b2"), "failed final rename restores the old file");
   CHECK(backups_of("cloud_sync/saves/core/b.srm", NULL) == 0, "restored backup is gone");
   CHECK(no_temp_files(), "no temporary after a failed final rename");
   end();
}

static void test_delete(void)
{
   done_t d;

   begin("");
   fake_nfs_put("cloud_sync/saves/a.srm", "a");
   fake_nfs_put("cloud_sync/saves/b.srm", "b");
   fake_nfs_mkdir_node("cloud_sync/saves");

   delete_remote("saves/missing.srm", false, &d);
   CHECK(d.calls == 1 && d.success, "missing file counts as removed");
   delete_remote("saves/missing.srm", true, &d);
   CHECK(d.calls == 1 && d.success, "missing file counts as removed (destructive)");

   fake_nfs_fail_path(FAKE_OP_STAT, "cloud_sync/saves/a.srm", RNFS_STATUS_NONE);
   delete_remote("saves/a.srm", false, &d);
   fake_nfs_reset_fail();
   CHECK(d.calls == 1 && !d.success, "unanswered stat is not a delete");
   CHECK(remote_is("cloud_sync/saves/a.srm", "a"), "unanswered stat keeps the file");

   fake_nfs_fail_path(FAKE_OP_UNLINK, "cloud_sync/saves/a.srm", RNFS_STATUS_NONE);
   delete_remote("saves/a.srm", true, &d);
   fake_nfs_reset_fail();
   CHECK(d.calls == 1 && !d.success, "unanswered unlink is not a delete");
   CHECK(remote_is("cloud_sync/saves/a.srm", "a"), "unanswered unlink keeps the file");

   delete_remote("saves/a.srm", false, &d);
   CHECK(d.calls == 1 && d.success, "non-destructive delete");
   CHECK(!fake_nfs_find("cloud_sync/saves/a.srm")
         && backups_of("cloud_sync/saves/a.srm", NULL) == 1, "delete keeps a backup");

   delete_remote("saves/b.srm", true, &d);
   CHECK(d.calls == 1 && d.success, "destructive delete");
   CHECK(!fake_nfs_find("cloud_sync/saves/b.srm")
         && backups_of("cloud_sync/saves/b.srm", NULL) == 0, "destructive delete keeps nothing");
   end();
}

static void test_paths(void)
{
   done_t   d;
   char    *key;
   unsigned before;

   /* subdirectory with surrounding slashes, made level by level */
   begin("/games//retro/");
   CHECK(fake_nfs_find("games") && fake_nfs_find("games/retro")
         && fake_nfs_find("games/retro/cloud_sync"), "subdirectory made");
   upload("saves/x.srm", "x", false, &d);
   CHECK(d.success && remote_is("games/retro/cloud_sync/saves/x.srm", "x"), "upload under the subdirectory");
   end();

   begin_subdirs("roms", "/retroarch//sync/");
   CHECK(fake_nfs_find("retroarch/sync/cloud_sync")
         && !fake_nfs_find("roms"), "sync subdirectory overrides content subdirectory");
   upload("states/x.state", "state", false, &d);
   CHECK(d.success && remote_is("retroarch/sync/cloud_sync/states/x.state", "state"),
         "state upload uses sync subdirectory");
   upload("saves/x.srm", "save", false, &d);
   CHECK(d.success && remote_is("retroarch/sync/cloud_sync/saves/x.srm", "save"),
         "save upload uses sync subdirectory");
   download("states/x.state", &d);
   CHECK(d.success && local_is(local_save, "state"), "download uses sync subdirectory");
   if (d.file)
      filestream_close(d.file);
   delete_remote("states/x.state", true, &d);
   CHECK(d.success && !fake_nfs_find("retroarch/sync/cloud_sync/states/x.state"),
         "delete uses sync subdirectory");
   CHECK(string_is_equal(config_get_ptr()->arrays.nfs_subdir, "roms"),
         "content subdirectory is unchanged");
   end();

   begin_subdirs("roms", "/");
   upload("states/x.state", "root", false, &d);
   CHECK(d.success && remote_is("cloud_sync/states/x.state", "root")
         && !fake_nfs_find("roms"), "slash overrides content subdirectory with export root");
   end();

   /* a directory another client makes between the lookup and MKDIR */
   begin("");
   fake_nfs.mkdir_race = 1;
   upload("states/y.state", "y", false, &d);
   CHECK(d.success && remote_is("cloud_sync/states/y.state", "y"), "mkdir race accepted");
   fake_nfs.mkdir_race = 0;

   /* a name that fits but whose temporary name does not: refused, and
    * nothing written under a truncated name */
   key = (char*)malloc(PATH_MAX_LENGTH);
   memset(key, 'k', PATH_MAX_LENGTH - 20);
   key[PATH_MAX_LENGTH - 26] = '/';
   key[PATH_MAX_LENGTH - 20] = '\0';
   before = fake_nfs_count();
   upload(key, "z", false, &d);
   CHECK(d.calls == 1 && !d.success, "over-long temporary name refused");
   CHECK(fake_nfs_count() == before, "nothing written for an over-long name");
   /* one that does not fit at all */
   memset(key, 'k', PATH_MAX_LENGTH - 5);
   key[PATH_MAX_LENGTH - 5] = '\0';
   write_local(local_save, "local", 5);
   download(key, &d);
   CHECK(d.calls == 1 && !d.success, "over-long name refused on download");
   CHECK(local_is(local_save, "local"), "over-long download leaves the local file");
   before = fake_nfs.calls[FAKE_OP_UNLINK];
   delete_remote(key, true, &d);
   CHECK(d.calls == 1 && !d.success, "over-long name refused on delete");
   CHECK(fake_nfs.calls[FAKE_OP_UNLINK] == before, "nothing unlinked for an over-long name");
   free(key);
   end();
}

static bool list_has(const char *listed, const char *line)
{
   char        want[160];
   const char *at;
   snprintf(want, sizeof(want), "%s\n", line);
   at = strstr(listed, want);
   return at && (at == listed || at[-1] == '\n');
}

/* The export's files are listed by walking its directories: the sync's
 * files, and none of what the driver keeps beside them */
static void test_list(void)
{
   char     listed[512];
   char     list_path[128];
   done_t   d;
   int64_t  n;

   snprintf(list_path, sizeof(list_path), "%s/list", dir);
   begin("");
   fake_nfs_put("elsewhere.srm", "x");
   fake_nfs_mkdir_node("cloud_sync/saves");
   fake_nfs_mkdir_node("cloud_sync/saves/sub dir");
   fake_nfs_mkdir_node("cloud_sync/states");
   fake_nfs_mkdir_node("cloud_sync/empty");
   fake_nfs_put("cloud_sync/manifest.server", "[]");
   fake_nfs_put("cloud_sync/top.cfg", "t");
   fake_nfs_put("cloud_sync/saves/a.srm", "a");
   fake_nfs_put("cloud_sync/saves/a.srm-261225-010203", "old a");
   fake_nfs_put("cloud_sync/saves/a.srm-261225-010203-9", "older a");
   fake_nfs_put("cloud_sync/saves/b.srm.rauploading", "half");
   fake_nfs_put("cloud_sync/saves/c-261225-01020.srm", "a name of its own");
   fake_nfs_put("cloud_sync/saves/d-2612ab-010203", "another");
   fake_nfs_put("cloud_sync/saves/manifest.server", "a save of that name");
   fake_nfs_put("cloud_sync/saves/sub dir/it's #1.srm", "deep");
   fake_nfs_put("cloud_sync/states/x.state", "s");
   memset(&d, 0, sizeof(d));
   CHECK(nfs_list(list_path, on_done, &d), "the list must start");
   CHECK(d.calls == 1 && d.success && d.file, "and be handed over, once");
   n = d.file ? filestream_read(d.file, listed, sizeof(listed) - 1) : 0;
   listed[n > 0 ? n : 0] = '\0';
   if (d.file)
      filestream_close(d.file);
   CHECK(list_has(listed, "top.cfg") && list_has(listed, "saves/a.srm")
         && list_has(listed, "saves/c-261225-01020.srm") && list_has(listed, "saves/d-2612ab-010203")
         && list_has(listed, "saves/manifest.server")
         && list_has(listed, "saves/sub dir/it's #1.srm") && list_has(listed, "states/x.state"),
         "every file of the sync's, got \"%s\"", listed);
   CHECK(strlen(listed) == strlen("top.cfg\nsaves/a.srm\nsaves/c-261225-01020.srm\nsaves/d-2612ab-010203\n"
            "saves/manifest.server\nsaves/sub dir/it's #1.srm\nstates/x.state\n"),
         "and nothing else, got \"%s\"", listed);
   CHECK(!fake_nfs.open_dirs, "every directory is closed again");

   /* A directory that cannot be listed leaves no list at all */
   fake_nfs.fail_opendir_of = "cloud_sync/saves/sub dir";
   memset(&d, 0, sizeof(d));
   nfs_list(list_path, on_done, &d);
   CHECK(d.calls == 1 && !d.success && !d.file && !path_is_valid(list_path)
         && !fake_nfs.open_dirs, "a directory unread: no list, no file");
   fake_nfs.fail_opendir_of = "cloud_sync";
   memset(&d, 0, sizeof(d));
   nfs_list(list_path, on_done, &d);
   CHECK(d.calls == 1 && !d.success, "nor the sync's own unread");
   end();

   /* No directory of the sync's is an empty list */
   begin("");
   memset(&fake_nfs.nodes, 0, sizeof(fake_nfs.nodes));
   memset(&d, 0, sizeof(d));
   nfs_list(list_path, on_done, &d);
   CHECK(d.calls == 1 && d.success && !d.file && !path_is_valid(list_path),
         "nothing there: an empty list, and no file");
   end();
}

static bool fake_nfs_is(const char *path, const char *text)
{
   fake_node_t *n = fake_nfs_find(path);
   return n && n->size == strlen(text) && !memcmp(n->data, text, n->size);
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
   unsigned             then, op, keep, sent, reads, looks;

   CHECK((cloud_sync_nfs.flags & CLOUD_SYNC_DRIVER_FLG_VERSIONS) != 0, "it keeps versions");
   for (then = 0; then < THEN_COUNT; then++)
   for (op = 0; op < OP_COUNT; op++)
   for (keep = 0; keep < 2; keep++)
   for (sent = 0; sent < 2; sent++)
   {
      const char *what = op == REPLACE ? "replace" : "remove";
      bool        ok   = goes[then] || (then == GONE && op == REMOVE);
      begin("");
      /* or not all of it comes with the opening */
      if (then == SAME_AGAIN)
         fake_nfs.brings = sent ? 1 : -1;
      if (then >= SECONDS)
      {
         fake_nfs.clock      = (uint64_t)1700000000u * 1000000000u;
         fake_nfs.clock_step = 0;
      }
      memset(&v, 0, sizeof(v));
      memset(&d, 0, sizeof(d));
      upload_version = &v;
      if (sent)
         upload("saves/a.srm", "one", true, &d);
      else
      {
         fake_nfs_mkdir_node("cloud_sync/saves");
         fake_nfs_put("cloud_sync/saves/a.srm", "one");
         nfs_read("saves/a.srm", local_save, &v, on_done, &d);
      if (d.file)
         filestream_close(d.file);
      }
      CHECK(d.success && v.known && *v.etag && !v.refused, "it has a version, \"%s\"", v.etag);
      was = v;
      switch (then)
      {
         case ANOTHER:
         case SECONDS_ANOTHER: fake_nfs_put("cloud_sync/saves/a.srm", "two"); break;
         case SAME_AGAIN:      fake_nfs_put("cloud_sync/saves/a.srm", "one"); break;
         case GONE:
         {
            fake_node_t *n = fake_nfs_find("cloud_sync/saves/a.srm");
            free(n->data);
            n->data = NULL;
            n->used = 0;
            break;
         }
      }
      reads = fake_nfs.gets;
      memset(&d, 0, sizeof(d));
      if (op == REPLACE)
         upload("saves/a.srm", "new", !keep, &d);
      else
      {
         config_get_ptr()->bools.cloud_sync_destructive = !keep;
         nfs_sync_capture();
         nfs_free("saves/a.srm", &v, on_done, &d);
      }
      CHECK(d.calls == 1 && d.success == ok && v.refused == !ok,
            "%s, case %u, keep %u, sent %u: success %d, refused %d", what, then, keep, sent, d.success, v.refused);
      CHECK((fake_nfs.gets != reads) == hashed[then], "%s, case %u: its MD5 is taken only when it must be", what, then);
      if (!ok)
         CHECK(!v.known && !*v.etag && (then == GONE ? !fake_nfs_find("cloud_sync/saves/a.srm")
                  : fake_nfs_is("cloud_sync/saves/a.srm", "two")), "%s, case %u: the other is left as it is", what, then);
      else if (op == REPLACE)
         CHECK(fake_nfs_is("cloud_sync/saves/a.srm", "new") && v.known && *v.etag && strcmp(v.etag, was.etag),
               "%s, case %u: replaced, with a version of its own", what, then);
      else
         CHECK(!fake_nfs_find("cloud_sync/saves/a.srm"), "%s, case %u, keep %u, sent %u: removed", what, then, keep, sent);
      CHECK(no_temp_files(), "%s, case %u: nothing left of the upload", what, then);
      end();
   }

   /* A file that is not to be there yet */
   for (then = 0; then < 2; then++)
   {
      begin("");
      memset(&v, 0, sizeof(v));
      memset(&d, 0, sizeof(d));
      nfs_read("saves/a.srm", local_save, &v, on_done, &d);
      if (d.file)
         filestream_close(d.file);
      CHECK(d.success && v.known && !*v.etag, "that there is none is known");
      fake_nfs_mkdir_node("cloud_sync/saves");
      if (then)
         fake_nfs_put("cloud_sync/saves/a.srm", "two");
      looks = fake_nfs.calls[FAKE_OP_STAT];
      upload("saves/a.srm", "new", true, &d);
      /* nor is it asked for where the link says so */
      looks = fake_nfs.calls[FAKE_OP_STAT] - looks;
      CHECK(looks == (fake_nfs_no_links ? 1u : 0u) + (fake_nfs_no_put ? 1u : 0u), "none, case %u: %u looks", then, looks);
      CHECK(fake_nfs.places == (fake_nfs_version == 4 && !fake_nfs_no_same ? 1u : 0u)
            && no_temp_files(), "none, case %u: %u in one request", then, fake_nfs.places);
      CHECK(d.success == !then && v.refused == (then != 0)
            && fake_nfs_is("cloud_sync/saves/a.srm", then ? "two" : "new"), "none, case %u", then);
      end();
   }

   /* One whose version is not known is replaced as it is */
   begin("");
   fake_nfs_put("cloud_sync/saves/a.srm", "two");
   memset(&v, 0, sizeof(v));
   upload("saves/a.srm", "new", true, &d);
   CHECK(d.success && !v.refused && fake_nfs_is("cloud_sync/saves/a.srm", "new"), "not known: replaced");
   end();

   /* A copy is kept as set, whatever the version */
   for (keep = 0; keep < 2; keep++)
   {
      int i, kept = 0;
      begin("");
      memset(&v, 0, sizeof(v));
      upload("saves/a.srm", "one", true, &d);
      upload("saves/a.srm", "new", !keep, &d);
      for (i = 0; i < FAKE_NFS_MAX_NODES; i++)
         kept += fake_nfs.nodes[i].used
            && !strncmp(fake_nfs.nodes[i].path, "cloud_sync/saves/a.srm-", 23);
      CHECK(d.success && kept == (int)keep, "keep %u: %d kept", keep, kept);
      end();
   }

   /* What arrived is not what was sent */
   begin("");
   fake_nfs_mkdir_node("cloud_sync/saves");
   fake_nfs_put("cloud_sync/saves/a.srm", "two");
   memset(&v, 0, sizeof(v));
   fake_nfs.close_drops = 1;
   upload("saves/a.srm", "new", true, &d);
   CHECK(!d.success && !v.refused && fake_nfs_is("cloud_sync/saves/a.srm", "two")
         && no_temp_files(), "a short one is not put in place");
   fake_nfs.close_drops = 0;
   upload_version = NULL;
   end();
}

/* Where an upload to saves/ goes first */
static const char *own_file(void)
{
   static char s[128];
   snprintf(s, sizeof(s), "cloud_sync/saves/%s", nfs_st.s->upload.name);
   return s;
}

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
   begin("");
   if (!fake_nfs_find("cloud_sync"))
         fake_nfs_mkdir_node("cloud_sync");
      fake_nfs_mkdir_node("cloud_sync/saves");
   fake_nfs_put("cloud_sync/saves/a.srm.rauploading", "older");
   fake_nfs_put("cloud_sync/saves/0123456789abcdef.rauploading", "other");
   upload("saves/a.srm", "one", true, &d);
   CHECK(d.success && fake_nfs_is("cloud_sync/saves/a.srm", "one")
         && fake_nfs_is("cloud_sync/saves/a.srm.rauploading", "older")
         && fake_nfs_is("cloud_sync/saves/0123456789abcdef.rauploading", "other"), "another device's is left alone");
   CHECK(path_is_valid(note), "it is noted while the sync lasts");
   end();
   CHECK(!path_is_valid(note), "and not after");
   begin("");
   end();
   CHECK(!path_is_valid(note), "with nothing sent there is no note");

   /* Cut off: it cannot be written to its end, nor removed */
   for (i = 0; i < 4; i++)
   {
      begin("");
      if (!fake_nfs_find("cloud_sync"))
         fake_nfs_mkdir_node("cloud_sync");
      fake_nfs_mkdir_node("cloud_sync/saves");
      /* the note follows from one directory to another */
      upload("states/a.state", "one", true, &d);
      fake_nfs.close_drops = 1;
      fake_nfs_fail_path(FAKE_OP_UNLINK, own_file(), RNFS_STATUS_NONE);
      upload("saves/a.srm", "one two", true, &d);
      CHECK(!d.success, "cut off");
      strlcpy(was, nfs_st.s->upload.path, sizeof(was));
      CHECK(fake_nfs_find(was) && !strncmp(was, "cloud_sync/saves/", strlen("cloud_sync/saves/")), "it is there, \"%s\"", was);
      CHECK(note_is(was), "and noted");
      switch (i)
      {
         case 0: /* The same sync, and the same directory: written over */
            fake_nfs.close_drops = 0;
            fake_nfs_reset_fail();
            upload("saves/b.srm", "two", true, &d);
            CHECK(d.success && fake_nfs_is("cloud_sync/saves/b.srm", "two") && !fake_nfs_find(was), "used again");
            break;
         case 1: /* another directory */
            fake_nfs.close_drops = 0;
            fake_nfs_reset_fail();
            upload("states/b.state", "two", true, &d);
            CHECK(d.success && !fake_nfs_find(was), "removed before the note is written over");
            break;
         case 2: /* the next sync */
            finish();
            CHECK(note_is(was), "the note stays");
            fake_nfs.close_drops = 0;
            fake_nfs_reset_fail();
            start();
            CHECK(!fake_nfs_find(was) && !path_is_valid(note), "removed by the next sync");
            break;
         case 3: /* the next sync cannot either */
            finish();
            start();
            CHECK(fake_nfs_find(was) && note_is(was), "still there, and noted");
            fake_nfs.close_drops = 0;
            fake_nfs_reset_fail();
            finish();
            start();
            CHECK(!fake_nfs_find(was) && !path_is_valid(note), "removed by the one after it");
            break;
      }
      end();
      CHECK(!path_is_valid(note), "case %u: no note is left", i);
   }

   /* A note of something else removes nothing */
   for (i = 0; i < 3; i++)
   {
      static const char *says[] = { "cloud_sync/saves/a.srm", ".rauploading", "" };
      FILE *f = fopen(note, "wb");
      fputs(says[i], f);
      fclose(f);
      fake_nfs_reset();
      if (!fake_nfs_find("cloud_sync"))
         fake_nfs_mkdir_node("cloud_sync");
      fake_nfs_mkdir_node("cloud_sync/saves");
      fake_nfs_put(".rauploading", "one");
      fake_nfs_put("cloud_sync/saves/a.srm", "one");
      start();
      CHECK(fake_nfs_is(".rauploading", "one")
            && fake_nfs_is("cloud_sync/saves/a.srm", "one"), "a note of \"%s\" removes nothing", says[i]);
      end();
      remove(note);
   }

   /* Nowhere to write the note */
   begin("");
   strlcpy(nfs_set.note, "/nonexistent/dir/note", sizeof(nfs_set.note));
   nfs_st.s->upload.path[0] = '\0';
   {
      char keep_dir[256];
      settings_t *settings = config_get_ptr();
      strlcpy(keep_dir, settings->paths.directory_core_assets, sizeof(keep_dir));
      strlcpy(settings->paths.directory_core_assets, "/nonexistent/dir",
            sizeof(settings->paths.directory_core_assets));
      upload("saves/a.srm", "one", true, &d);
      CHECK(d.success && fake_nfs_is("cloud_sync/saves/a.srm", "one"), "the upload goes ahead without one");
      end();
      strlcpy(settings->paths.directory_core_assets, keep_dir,
            sizeof(settings->paths.directory_core_assets));
   }
}

/* Whether a server that replaces a file in one request finds out only then
 * that it makes no links, and it is done the other way */
static unsigned fake_twice(unsigned keep)
{
   return keep && fake_nfs_no_links && fake_nfs_version == 4 && !fake_nfs_no_same;
}

/* The old one is there until the new one is, and what another device has
 * put there in between stays */
static void test_links(void)
{
   cloud_sync_version_t v;
   done_t               d;
   fake_node_t         *kept;
   unsigned             i, known;

   begin("");
   fake_nfs_mkdir_node("cloud_sync/saves");
   fake_nfs_put("cloud_sync/saves/a.srm", "old");
   fake_nfs.gap_of = "cloud_sync/saves/a.srm";
   upload("saves/a.srm", "new", false, &d);
   CHECK(d.success && backups_of("cloud_sync/saves/a.srm", &kept) == 1
         && kept->size == 3 && !memcmp(kept->data, "old", 3), "the old one is kept");
   CHECK((fake_nfs.gaps != 0) == (fake_nfs_no_links != 0), "%d time(s) without one", fake_nfs.gaps);
   CHECK(fake_nfs.calls[FAKE_OP_LINK] == 1u + fake_twice(1), "one request for it");
   upload("saves/a.srm", "newer", false, &d);
   upload("saves/a.srm", "newest", false, &d);
   CHECK(d.success && backups_of("cloud_sync/saves/a.srm", NULL) == 3, "each is kept");
   if (fake_nfs_no_links)
      CHECK(fake_nfs.calls[FAKE_OP_LINK] == 1u + fake_twice(1), "a server without links is asked once");
   fake_nfs.gap_of = NULL;
   end();

   if (fake_nfs_no_links)
      return;

   /* a name beside it for every one of the second's, and no more */
   begin("");
   fake_nfs_mkdir_node("cloud_sync/saves");
   fake_nfs_put("cloud_sync/saves/a.srm", "old");
   for (i = 0; i < 12; i++)
      upload("saves/a.srm", i & 1 ? "odd" : "even", false, &d);
   CHECK(backups_of("cloud_sync/saves/a.srm", NULL) >= 9, "nine names in a second");
   CHECK(no_temp_files(), "nothing left");
   end();

   /* the last rename not answered, or refused: the file is asked for, and
    * its other name goes as it was not made */
   for (i = 0; i < 2; i++)
   {
      begin("");
      fake_nfs_mkdir_node("cloud_sync/saves");
      fake_nfs_put("cloud_sync/saves/a.srm", "old");
      fake_nfs_fail(FAKE_OP_RENAME, 1, i ? 13 : RNFS_STATUS_NONE);
      upload("saves/a.srm", "new", false, &d);
      CHECK(!d.success && remote_is("cloud_sync/saves/a.srm", "old"), "it stays");
      CHECK(backups_of("cloud_sync/saves/a.srm", NULL) == 0, "case %u: its other name", i);
      fake_nfs_reset_fail();
      end();
   }

   /* another device's is put there between the look and the link */
   for (known = 0; known < 2; known++)
   {
      begin("");
      memset(&v, 0, sizeof(v));
      v.known          = known != 0;
      upload_version   = &v;
      fake_nfs.race_to = "cloud_sync/saves/a.srm";
      upload("saves/a.srm", "new", false, &d);
      CHECK(!d.success && remote_is("cloud_sync/saves/a.srm", "other") && no_temp_files(),
            "known %u: the other's stays", known);
      CHECK(v.refused == (known != 0), "known %u: refused %d", known, v.refused);
      fake_nfs.race_to = NULL;
      /* and an answer that does not come is no other device's */
      memset(&v, 0, sizeof(v));
      v.known          = known != 0;
      fake_nfs_fail(FAKE_OP_LINK, fake_nfs.calls[FAKE_OP_LINK] + 1, RNFS_STATUS_NONE);
      upload("saves/b.srm", "new", false, &d);
      CHECK(!d.success && !v.refused && !fake_nfs_find("cloud_sync/saves/b.srm") && no_temp_files(),
            "known %u: no answer", known);
      fake_nfs_reset_fail();
      upload_version   = NULL;
      end();
   }

   /* The upload's own name for a new save cannot be removed: the save is
    * there, and the next upload does not write to it by that name */
   begin("");
   fake_nfs_mkdir_node("cloud_sync/saves");
   fake_nfs_fail_path(FAKE_OP_UNLINK, own_file(), RNFS_STATUS_NONE);
   upload("saves/a.srm", "one", false, &d);
   CHECK(d.success && remote_is("cloud_sync/saves/a.srm", "one"), "it is there");
   upload("saves/b.srm", "two", false, &d);
   CHECK(!d.success && !fake_nfs.wrote_linked && remote_is("cloud_sync/saves/a.srm", "one"),
         "the save is not written to by its other name");
   fake_nfs_reset_fail();
   upload("saves/b.srm", "two", false, &d);
   CHECK(d.success && !fake_nfs.wrote_linked && remote_is("cloud_sync/saves/a.srm", "one")
         && remote_is("cloud_sync/saves/b.srm", "two") && no_temp_files(), "after it is gone");
   end();
}

/* A file comes whole, whatever part of it came with its opening */
static void test_get(void)
{
   static const long   brings[] = { -1, 1, 8, 70000, 100000 };
   static const size_t sizes[]  = { 0, 1, 8, 65536, 70001, 2500000 };
   cloud_sync_version_t v;
   done_t               d;
   unsigned             i, k;
   size_t               n;

   for (i = 0; i < 5; i++)
   for (k = 0; k < 6; k++)
   {
      fake_node_t *node;
      uint8_t     *got  = (uint8_t*)malloc(sizes[k] + 2);
      begin("");
      node       = fake_nfs_put("cloud_sync/saves/a.srm", "");
      node->data = (uint8_t*)realloc(node->data, sizes[k] + 1);
      node->size = sizes[k];
      for (n = 0; n < sizes[k]; n++)
         node->data[n] = (uint8_t)((n * 2654435761u) >> 11);
      fake_nfs.brings = brings[i];
      memset(&v, 0, sizeof(v));
      memset(&d, 0, sizeof(d));
      nfs_read("saves/a.srm", local_save, &v, on_done, &d);
      CHECK(d.calls == 1 && d.success && d.file, "it comes");
      n = d.file ? (size_t)filestream_read(d.file, got, (int64_t)sizes[k] + 2) : 0;
      if (d.file)
         filestream_close(d.file);
      CHECK(n == sizes[k] && (!n || !memcmp(got, node->data, n)), "%ld of %u: whole", brings[i], (unsigned)sizes[k]);
      CHECK(v.known && !strncmp(v.etag, v.md5, 32), "its version");
      CHECK(!fake_nfs.open_files, "%d left open", fake_nfs.open_files);
      /* no request to find out that there is no more */
      if (brings[i] == 70000)
         CHECK(fake_nfs.calls[FAKE_OP_READ] == (sizes[k] <= 70000 ? 0u : sizes[k] == 70001 ? 1u : 3u),
               "%u: %u read(s)", (unsigned)sizes[k], fake_nfs.calls[FAKE_OP_READ]);
      nfs_free("saves/a.srm", &v, on_done, &d);
      CHECK(d.success && !v.refused, "the version is that of the file");
      free(got);
      end();
   }
}

/* What an upload asks for, and what a small one is told */
static void test_put(void)
{
   static const char big[] = "more than the request takes, in the fake: 64 octets, and so this one goes in pieces";
   cloud_sync_version_t v;
   done_t               d;
   unsigned             i;

   begin("");
   memset(&v, 0, sizeof(v));
   upload_version = &v;
   upload("saves/a/one.srm", "one", true, &d);
   CHECK(d.success && remote_is("cloud_sync/saves/a/one.srm", "one"), "a directory that is not there is made");
   i = fake_nfs.calls[FAKE_OP_MKDIR];
   memset(&v, 0, sizeof(v));
   upload("saves/b/one.srm", "one", true, &d);
   CHECK(d.success && remote_is("cloud_sync/saves/b/one.srm", "one")
         && fake_nfs.calls[FAKE_OP_MKDIR] == i + 1, "one beside it at once");
   for (i = 0; i < 4; i++)
   {
      const char *text  = i == 1 ? "" : i == 2 ? big : "two";
      unsigned    looks = fake_nfs.calls[FAKE_OP_STAT];
      unsigned    dirs  = fake_nfs.calls[FAKE_OP_MKDIR];
      fake_nfs.puts     = 0;
      memset(&v, 0, sizeof(v));
      upload("saves/a/two.srm", text, true, &d);
      CHECK(d.success && remote_is("cloud_sync/saves/a/two.srm", text) && no_temp_files(), "upload %u", i);
      CHECK(v.known && !strncmp(v.etag, v.md5, 32), "its version");
      CHECK(fake_nfs.puts == (i != 2 && !fake_nfs_no_put), "%u in one request", fake_nfs.puts);
      looks = fake_nfs.calls[FAKE_OP_STAT] - looks;
      CHECK(looks == (fake_nfs_no_put ? 1u : 0u), "upload %u: %u looks", i, looks);
      CHECK(dirs == fake_nfs.calls[FAKE_OP_MKDIR], "no directory is asked for again");
      /* it is the version that a look finds */
      nfs_free("saves/a/two.srm", &v, on_done, &d);
      CHECK(d.success && !v.refused, "the version is that of the file");
   }
   upload_version = NULL;
   end();

   if (fake_nfs_no_put)
      return;
   for (i = 0; i < 2; i++)
   {
      begin("");
      fake_nfs_mkdir_node("cloud_sync/saves");
      memset(&v, 0, sizeof(v));
      upload_version    = &v;
      fake_nfs.put_says = i ? -1 : 1;
      upload("saves/a.srm", "text", true, &d);
      upload_version    = NULL;
      CHECK(d.calls == 1 && d.success == !i && no_temp_files(), "told %d", i ? -1 : 1);
      CHECK(i ? !fake_nfs_find("cloud_sync/saves/a.srm")
            : remote_is("cloud_sync/saves/a.srm", "text") && !strcmp(v.md5, "1cb251ec0d568de6a929b520c4aed8d1"),
            "told %d: \"%s\"", i ? -1 : 1, v.md5);
      end();
   }
}

static void set_destructive(bool on)
{
   config_get_ptr()->bools.cloud_sync_destructive = on;
   nfs_sync_capture();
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

static uint64_t busy_at, busy_step;
static unsigned busy_removed;
static int busy_make(const char *path)
{ return strstr(path, "now-") || busy_removed ? 1 : -1; }
static void busy_remove(const char *path)
{ busy_removed += !strstr(path, "now-"); }
static bool busy_made(const char *path, uint64_t *when)
{ *when = strstr(path, "now-") ? busy_at : (busy_at += busy_step); return true; }

/* A lock that may be this device's own, as making it got no answer: the one
 * that is there all the while is, and others' come and go */
static void test_lock_ours(void)
{
   static const cloud_sync_lock_t busy = { busy_make, busy_remove, busy_made };
   cloud_sync_tmp_t t;
   char             probe[64];
   unsigned         i;
   cloud_sync_tmp_init(&t);
   for (i = 0; i < 3; i++)
   {
      int rc;
      busy_at      = 1000;
      busy_step    = i == 2 ? 1 : 0;
      busy_removed = 0;
      rc = cloud_sync_lock(&busy, &t, "a/lock", probe, sizeof(probe), i != 0);
      CHECK(rc == (i == 1 ? 1 : -1) && busy_removed == (i == 1 ? 1u : 0u), "case %u: %d", i, rc);
   }
}

/* Each request there is gets no answer, done or not, and things come to
 * what they would have */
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
      { 'd', "old", NULL,   false, false, "saves/a.srm" },
      { 'd', NULL,  NULL,   false, false, "saves/a.srm" },
      { 'r', "0123456789012345678901234567", NULL, false, false, "saves/a.srm" },
      { 'r', NULL,  NULL,   false, false, "saves/a.srm" },
      { 'l', "old", NULL,   false, false, "saves/a.srm" } };
   unsigned i, n, done;
   char     remote[64];
   for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
   for (done = 0; done < 2; done++)
   {
      snprintf(remote, sizeof(remote), "cloud_sync/%s", t[i].path);
      for (n = 1; ; n++)
      {
         cloud_sync_version_t v;
         done_t               d;
         fake_node_t         *kept;
         unsigned             k;
         char                 md5[33];
         begin("");
         fake_nfs_mkdir_node("cloud_sync/saves");
         if (t[i].old)
            fake_nfs_put(remote, t[i].old);
         memset(&v, 0, sizeof(v));
         if ((v.known = t[i].known) && t[i].old)
            md5_of(v.etag, t[i].old);
         memset(&d, 0, sizeof(d));
         fake_nfs.requests  = 0;
         fake_nfs.drop_at   = n;
         fake_nfs.drop_done = (int)done;
         upload_version     = &v;
         if (t[i].what == 'u')
            upload(t[i].path, t[i].text, t[i].destructive, &d);
         else if (t[i].what == 'd')
         {
            config_get_ptr()->bools.cloud_sync_destructive = t[i].destructive;
            nfs_sync_capture();
            nfs_free(t[i].path, &v, on_done, &d);
         }
         else if (t[i].what == 'r')
            nfs_read(t[i].path, local_save, &v, on_done, &d);
         else
            nfs_list(local_save, on_done, &d);
         upload_version = NULL;
         CHECK(d.calls == 1 && d.success, "%u: lost at %u, %u: failed", i, n, done);
         CHECK(!v.refused, "%u: lost at %u, %u: refused", i, n, done);
         CHECK(!fake_nfs.open_files && !fake_nfs.open_dirs, "%u: lost at %u, %u: open", i, n, done);
         CHECK(!fake_nfs.wrote_linked, "%u: lost at %u, %u: written over", i, n, done);
         if (t[i].what == 'u')
         {
            CHECK(remote_is(remote, t[i].text), "%u: lost at %u, %u: what is there", i, n, done);
            md5_of(md5, t[i].text);
            CHECK(!strcmp(v.md5, md5) && !strncmp(v.etag, md5, 32), "%u: lost at %u, %u: its version", i, n, done);
         }
         if (t[i].what == 'd')
            CHECK(!fake_nfs_find(remote), "%u: lost at %u, %u: gone", i, n, done);
         if (t[i].what == 'r' || t[i].what == 'l')
         {
            const char *want = t[i].what == 'l' ? "saves/a.srm\n" : t[i].old;
            char        got[64];
            int64_t     len = d.file ? filestream_read(d.file, got, sizeof(got) - 1) : -1;
            got[len > 0 ? len : 0] = '\0';
            CHECK(want ? d.file && !strcmp(got, want) : !d.file, "%u: lost at %u, %u: read %s", i, n, done, got);
            if (d.file)
               filestream_close(d.file);
         }
         CHECK(no_temp_files(), "%u: lost at %u, %u: something is left", i, n, done);
         k = backups_of(remote, &kept);
         if (t[i].old && !t[i].destructive && strchr("ud", t[i].what) && strchr(t[i].path, '/'))
            CHECK(k == 1 && remote_is(kept->path, t[i].old), "%u: lost at %u, %u: %u kept", i, n, done, k);
         else
            CHECK(!k, "%u: lost at %u, %u: %u kept", i, n, done, k);
         k = fake_nfs.drops;
         end();
         if (!k)
            break;
      }
      CHECK(n > 1, "%u: %u requests", i, n);
   }
   /* another's: refused, whatever is lost; or in between, with what is
    * said what is so */
   for (n = 4; n < 160; n++)
   {
      cloud_sync_version_t v;
      done_t               d;
      begin("");
      fake_nfs_mkdir_node("cloud_sync/saves");
      fake_nfs_put("cloud_sync/saves/a.srm", "other");
      memset(&v, 0, sizeof(v));
      v.known = true;
      if (n & 2)
         md5_of(v.etag, "old");
      fake_nfs.requests  = 0;
      fake_nfs.drop_at   = n / 4;
      fake_nfs.drop_done = n & 1;
      upload_version     = &v;
      upload("saves/a.srm", "new", false, &d);
      CHECK(!d.success && v.refused && remote_is("cloud_sync/saves/a.srm", "other"), "another's, lost at %u", n);
      end();

      begin("");
      fake_nfs_mkdir_node("cloud_sync/saves");
      if (n & 2)
         fake_nfs_put("cloud_sync/saves/a.srm", "old");
      memset(&v, 0, sizeof(v));
      if ((v.known = true) && (n & 2))
         md5_of(v.etag, "old");
      fake_nfs.race_to   = "cloud_sync/saves/a.srm";
      fake_nfs.requests  = 0;
      fake_nfs.drop_at   = n / 4;
      fake_nfs.drop_done = n & 1;
      if (fake_nfs_no_links && !(n & 2))
         fake_nfs.race_to = NULL;    /* nothing there keeps another's */
      upload("saves/a.srm", "new", false, &d);
      upload_version     = NULL;
      CHECK(d.success ? remote_is("cloud_sync/saves/a.srm", "new")
            : remote_is("cloud_sync/saves/a.srm", "other"), "%d in between, lost at %u", d.success, n);
      end();
   }
   /* the new one is refused its place, and the old one is put back */
   for (n = 4; n < 160; n++)
   {
      done_t d;
      begin("");
      fake_nfs_mkdir_node("cloud_sync/saves");
      fake_nfs_put("cloud_sync/saves/a.srm", "old");
      fake_nfs.requests  = 0;
      fake_nfs.drop_at   = n / 4;
      fake_nfs.drop_done = n & 1;
      fake_nfs_fail(FAKE_OP_RENAME, fake_nfs_no_links ? 2 : 1, 13);
      upload("saves/a.srm", "new", (n & 2) != 0, &d);
      CHECK(remote_is("cloud_sync/saves/a.srm", d.success ? "new" : "old"), "%d, and lost at %u", d.success, n);
      fake_nfs_reset_fail();
      end();
   }
   /* a listing that breaks off each time is none */
   {
      done_t d;
      begin("");
      fake_nfs_mkdir_node("cloud_sync/saves");
      fake_nfs_put("cloud_sync/saves/a.srm", "old");
      fake_nfs_put("cloud_sync/saves/b.srm", "old");
      fake_nfs.cuts = 1;
      memset(&d, 0, sizeof(d));
      nfs_list(local_save, on_done, &d);
      CHECK(d.calls == 1 && !d.success && !d.file && !fake_nfs.open_dirs, "not all of it");
      end();
   }
   /* at the start: cut once it was there, which is tried again, a few
    * times; refused, which is not, first or after that; and as the
    * directory is made */
   for (i = 0; i < 9; i++)
   {
      static const int cuts[]       = { 1, 100, 0, 1, 0, 0, 0,   0, 1 };
      static const int silent[]     = { 0, 0, 0, 0, 0, 0, 2, 100, 1 };
      static const int refused[]    = { 0, 0, 1, 1, 0, 0, 1,   0, 3 };
      static const unsigned asked[] = { 2, 32, 1, 3, 2, 2, 4,   6, 6 };
      done_t   d;
      begin("");
      finish();
      memset(&d, 0, sizeof(d));
      fake_nfs.connects        = 0;
      fake_nfs.requests        = 0;
      fake_nfs.cut_connects    = cuts[i];
      fake_nfs.refuse_connects = refused[i];
      fake_nfs.silent_connects = silent[i];
      fake_nfs.drop_at         = i == 4 || i == 5;
      fake_nfs.drop_done       = i == 5;
      server_is     = CLOUD_SYNC_SERVER_OK;
      server_waited = false;
      nfs_sync_begin(on_done, &d);
      CHECK(server_waited == (asked[i] > 1), "begin %u: the user is told that it waits", i);
      CHECK(server_is == (d.success ? CLOUD_SYNC_SERVER_OK : CLOUD_SYNC_SERVER_LOST),
            "begin %u: the user is told %d", i, (int)server_is);
      CHECK(d.calls == 1 && d.success == (i != 1 && i != 2 && i != 7), "begin %u: %d", i, d.success);
      CHECK(fake_nfs.connects == asked[i], "begin %u: asked %u times", i, fake_nfs.connects);
      CHECK(!nfs_st.ctx == !d.success && !nfs_st.s == !d.success, "begin %u: what is left", i);
      if (d.success)
         finish();
      fake_nfs_reset();
   }
   /* away for a while, whatever it was asked for last: a lock too is gone
    * with the rest */
   for (n = 2; n < 160; n++)
   {
      cloud_sync_version_t v;
      done_t               d;
      begin("");
      fake_nfs_mkdir_node("cloud_sync/saves");
      fake_nfs_put("cloud_sync/saves/a.srm", "old");
      memset(&v, 0, sizeof(v));
      v.known = true;
      md5_of(v.etag, "old");
      fake_nfs.requests  = 0;
      fake_nfs.drop_at   = n / 2;
      fake_nfs.drop_done = n & 1;
      fake_nfs.away      = 12;
      upload_version     = &v;
      upload("saves/a.srm", "new", false, &d);
      upload_version     = NULL;
      CHECK(d.success && remote_is("cloud_sync/saves/a.srm", "new"), "away from %u: %d", n, d.success);
      CHECK(no_temp_files(), "away from %u: something is left", n);
      fake_nfs.away      = 0;
      end();
   }
   /* a server that is not back at once, and one that is not back */
   for (i = 0; i < 2; i++)
   {
      done_t   d;
      unsigned was;
      begin("");
      fake_nfs_mkdir_node("cloud_sync/saves");
      fake_nfs.requests  = 0;
      fake_nfs.drop_at   = 1;
      fake_nfs.away      = i ? 1000 : 20;
      upload("saves/a.srm", "new", false, &d);
      CHECK(d.calls == 1 && d.success == !i, "back in time: %d", d.success);
      CHECK(server_is == (i ? CLOUD_SYNC_SERVER_LOST : CLOUD_SYNC_SERVER_OK),
            "the user is told %d", (int)server_is);
      was = fake_nfs.away;
      upload("saves/b.srm", "new", false, &d);
      CHECK(d.calls == 1 && d.success == !i, "and the next");
      if (i)
      {
         done_t e;
         memset(&e, 0, sizeof(e));
         nfs_free("saves/b.srm", NULL, on_done, &e);
         nfs_read("saves/b.srm", local_save, NULL, on_done, &e);
         nfs_list(local_save, on_done, &e);
         CHECK(e.calls == 3 && !e.success, "nor for another thing");
         CHECK(was == fake_nfs.away, "which are not asked for");
         CHECK(note_is(nfs_st.s->upload.path) && *nfs_st.s->upload.path, "what may be left is noted");
      }
      end();
   }
}

/* A large one goes in pieces that are not waited for, and from its start
 * again when that did not do */
static void test_ahead(void)
{
   cloud_sync_version_t v;
   done_t               done;
   unsigned             i;
   size_t               n;
   static char          big[200001 + 1];

   for (n = 0; n < 200001; n++)
      big[n] = (char)('a' + (n * 2654435761u >> 11) % 26);
   for (i = 0; i < 6; i++)
   {
      /* all; one fails early, late; there is no more place; none at all;
       * one fails, and then the other way does too */
      begin("");
      fake_nfs_mkdir_node("cloud_sync/saves");
      memset(&v, 0, sizeof(v));
      upload_version     = &v;
      fake_nfs.ahead_fails = i == 1 || i == 5 ? 1 : 0;
      fake_nfs.ahead_ends  = i == 3 ? 3 : i == 4 ? 1 : 0;
      if (i == 2)
         fake_nfs.ahead_ends = 201;
      if (i == 5)
         fake_nfs_fail(FAKE_OP_WRITE, 2, RNFS_STATUS_NONE);
      upload("saves/a.srm", big, true, &done);
      upload_version     = NULL;
      CHECK(done.calls == 1 && done.success == (i != 5) && no_temp_files(), "case %u: %d", i, done.success);
      if (i != 5)
      {
         char md5[33];
         unsigned char digest[16];
         MD5_CTX ctx;
         MD5_Init(&ctx);
         MD5_Update(&ctx, big, 200001);
         MD5_Final(digest, &ctx);
         cloud_sync_md5_hex(md5, digest);
         CHECK(remote_is("cloud_sync/saves/a.srm", big), "case %u: all of it", i);
         CHECK(!strcmp(v.md5, md5) && !strncmp(v.etag, md5, 32), "case %u: and its MD5, once", i);
      }
      if (!i)
         CHECK(fake_nfs.aheads == 201, "in %u pieces", fake_nfs.aheads);
      CHECK(!fake_nfs.open_files, "case %u: closed", i);
      fake_nfs_reset_fail();
      end();
   }
}

/* What is done to a save that is there is done with a lock on it */
static void test_lock(void)
{
   cloud_sync_version_t v;
   done_t               done;
   char                 lock[64];
   unsigned             i, keep;

   CHECK(cloud_sync_lock_path(lock, sizeof(lock), "cloud_sync/saves/a.srm") && !strncmp(lock, "cloud_sync/saves/" "lock-", strlen("cloud_sync/saves/") + 5)
         && !strcmp(lock + strlen(lock) - 12, ".rauploading"), "beside it, \"%s\"", lock);
   CHECK(!cloud_sync_lock_path(lock, strlen("cloud_sync/saves/") + 5 + 16 + 12, "cloud_sync/saves/a.srm"), "or none that is cut short");
   CHECK(cloud_sync_lock_path(lock, sizeof(lock), "cloud_sync/saves/a.srm"), "it fits");
   begin("");
   fake_nfs_mkdir_node("cloud_sync/saves");
   memset(&v, 0, sizeof(v));
   v.known        = true;
   upload_version = &v;
   upload("saves/a.srm", "one", true, &done);
   CHECK(done.success && !fake_nfs.locks, "a new one needs none");
   for (keep = 0; keep < 2; keep++)
   {
      fake_nfs.want_lock = true;
      fake_nfs.locks     = 0;
      upload("saves/a.srm", "two", !keep, &done);
      CHECK(done.success && !v.refused && fake_nfs.locks == 1 && !fake_nfs.unlocked_change && no_temp_files(),
            "keep %u: replaced under %u", keep, fake_nfs.locks);
      fake_nfs.want_lock = false;
   }
   set_destructive(true);
   fake_nfs.locks     = 0;
   fake_nfs.want_lock = true;
   nfs_free("saves/a.srm", &v, on_done, &done);
   CHECK(done.success && fake_nfs.locks == 1 && !fake_nfs.unlocked_change && no_temp_files(), "removed under %u", fake_nfs.locks);
   upload_version = NULL;
   end();

   /* another device has it: for a while; for good; so long that it is gone;
    * and where none can be made */
   for (i = 0; i < 4; i++)
   for (keep = 0; keep < 3; keep++)
   {
      begin("");
   fake_nfs_mkdir_node("cloud_sync/saves");
      memset(&v, 0, sizeof(v));
      upload_version = &v;
      upload("saves/a.srm", "one", true, &done);
      if (i < 3)
         fake_nfs_dir_now(lock);
      if (i == 2)
         fake_nfs.clock += (uint64_t)61 * 1000000000u;
      fake_nfs.lock_goes_after = i ? 0 : 2;
      fake_nfs.no_locks        = i == 3;
      memset(&done, 0, sizeof(done));
      if (keep < 2)
         upload("saves/a.srm", "two", !keep, &done);
      else
      {
         set_destructive(true);
         nfs_free("saves/a.srm", &v, on_done, &done);
      }
      CHECK(done.calls == 1 && done.success == (i != 1) && !v.refused, "case %u, %u: %d", i, keep, done.success);
      if (i == 1)
      {
         CHECK(remote_is("cloud_sync/saves/a.srm", "one") && fake_nfs_find(lock), "left as it is, and so is the lock");
         rnfs_rmdir(nfs_st.ctx, lock);
      }
      else
         CHECK(keep < 2 ? remote_is("cloud_sync/saves/a.srm", "two") : !fake_nfs_find("cloud_sync/saves/a.srm"), "case %u, %u: done", i, keep);
      CHECK(no_temp_files(), "case %u, %u: nothing left", i, keep);
      upload_version = NULL;
      end();
   }

   /* another device changes it before it lets go, or right before the server
    * looks itself: it stays */
   for (i = 0; i < 2; i++)
   for (keep = 0; keep < 4; keep++)
   {
      if (i && (fake_nfs_version != 4 || fake_nfs_no_same || (fake_nfs_no_links && (keep & 1))))
         continue;
      begin("");
      fake_nfs_mkdir_node("cloud_sync/saves");
      memset(&v, 0, sizeof(v));
      v.known        = true;
      upload_version = &v;
      upload("saves/a.srm", "one", true, &done);
      if (i)
         fake_nfs.race_to = "cloud_sync/saves/a.srm";
      else
      {
         fake_nfs_dir_now(lock);
         fake_nfs.lock_goes_after = 2;
         fake_nfs.lock_leaves     = "cloud_sync/saves/a.srm";
      }
      memset(&done, 0, sizeof(done));
      if (keep < 2)
         upload("saves/a.srm", "two", !keep, &done);
      else
      {
         set_destructive(keep == 2);
         nfs_free("saves/a.srm", &v, on_done, &done);
      }
      CHECK(done.calls == 1 && !done.success && v.refused && !v.known, "%u, %u: refused %d", i, keep, v.refused);
      CHECK(remote_is("cloud_sync/saves/a.srm", "other") && no_temp_files(), "%u, %u: the other's stays", i, keep);
      upload_version = NULL;
      end();
   }

   /* what a delete keeps takes no other's name */
   begin("");
      fake_nfs_mkdir_node("cloud_sync/saves");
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
         snprintf(name, sizeof(name), "%s%s", "cloud_sync/saves/a.srm", ts);
         fake_nfs_put(name, "taken");
      }
      set_destructive(false);
      nfs_free("saves/a.srm", &v, on_done, &done);
      CHECK(done.success && !fake_nfs_find("cloud_sync/saves/a.srm"), "removed");
      for (i = 0, keep = 0; i < FAKE_NFS_MAX_NODES; i++)
         keep += fake_nfs.nodes[i].used && !fake_nfs.nodes[i].dir && fake_nfs.nodes[i].size == 5 && !memcmp(fake_nfs.nodes[i].data, "taken", 5);
      CHECK(keep == 4, "%u of 4 are what they were", keep);
   }

   /* and a list does not go into one: it may be gone by then */
   fake_nfs_dir_now(lock);
   fake_nfs.fail_opendir_of = lock;
   memset(&done, 0, sizeof(done));
   nfs_list(local_save, on_done, &done);
   CHECK(done.calls == 1 && done.success, "a list past a lock");
   if (done.file)
      filestream_close(done.file);
   end();
}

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
      const char *held = c[i].dir ? c[i].dir : lock;
      FILE       *f;
      begin("");
      if (!fake_nfs_find("cloud_sync"))
         fake_nfs_mkdir_node("cloud_sync");
      if (!fake_nfs_find("cloud_sync/saves"))
         fake_nfs_mkdir_node("cloud_sync/saves");
      finish();
      if (!fake_nfs_find(held))
         fake_nfs_dir_now(held);
      if ((f = fopen(path, "wb")))
      {
         snprintf(text, sizeof(text), "%lu %s", (unsigned long)time(NULL) - c[i].age, held);
         fputs(text, f);
         fclose(f);
      }
      start();
      CHECK(!fake_nfs_find(held) == c[i].gone, "%u: a lock noted %d s ago", i, c[i].age);
      CHECK(!path_is_valid(path), "%u: and the note", i);
      if (fake_nfs_find(held) && strcmp(held, "cloud_sync/saves"))
         rnfs_rmdir(nfs_st.ctx, held);
      upload("saves/a.srm", "one", true, &d);
      CHECK(d.success && !path_is_valid(path), "%u: one that ends leaves none", i);
      end();
   }
   /* what is noted is what is read */
   cloud_sync_lock_note(path, lock);
   CHECK(path_is_valid(path) && cloud_sync_lock_noted(path, text, sizeof(text))
         && !strcmp(text, lock) && !path_is_valid(path), "noted \"%s\"", text);
   CHECK(!cloud_sync_lock_noted(path, text, sizeof(text)), "no note");
   cloud_sync_lock_note(path, lock);
   CHECK(!cloud_sync_lock_noted(path, text, strlen(lock)), "nor one cut short");
}

/* An upload is hashed as it goes */
static void test_upload_hashed(void)
{
   cloud_sync_version_t v;
   done_t               d;

   begin("");
   upload_version = &v;
   memset(&v, 0, sizeof(v));
   upload("saves/a.srm", "one", true, &d);
   CHECK(d.success && !strcmp(v.md5, "f97c5d29941bfb1b2fdab0874906ab82"), "MD5 of what was sent, got \"%s\"", v.md5);
   memset(&v, 0, sizeof(v));
   upload("saves/a.srm", "", false, &d);
   CHECK(d.success && !strcmp(v.md5, "d41d8cd98f00b204e9800998ecf8427e"), "of an empty one too, got \"%s\"", v.md5);
   fake_nfs_fail(FAKE_OP_WRITE, fake_nfs.calls[FAKE_OP_WRITE] + 1, RNFS_STATUS_NONE);
   memset(&v, 0, sizeof(v));
   upload("saves/a.srm", "one", false, &d);
   CHECK(!d.success && !*v.md5, "one not written has none");
   fake_nfs_reset_fail();
   upload_version = NULL;
   end();
}

/* A download is hashed as it comes */
static void test_download_hashed(void)
{
   cloud_sync_version_t v;
   done_t               d;

   begin("");
   fake_nfs_put("cloud_sync/saves/a.srm", "one");
   memset(&v, 0, sizeof(v));
   memset(&d, 0, sizeof(d));
   nfs_read("saves/a.srm", local_save, &v, on_done, &d);
   CHECK(d.calls == 1 && d.success && d.file, "the file comes");
   if (d.file)
      filestream_close(d.file);
   CHECK(!strcmp(v.md5, "f97c5d29941bfb1b2fdab0874906ab82"), "with its MD5, got \"%s\"", v.md5);
   fake_nfs_put("cloud_sync/saves/e.srm", "");
   memset(&v, 0, sizeof(v));
   memset(&d, 0, sizeof(d));
   nfs_read("saves/e.srm", local_save, &v, on_done, &d);
   if (d.file)
      filestream_close(d.file);
   CHECK(!strcmp(v.md5, "d41d8cd98f00b204e9800998ecf8427e"), "an empty one too, got \"%s\"", v.md5);
   /* failing part way, there is none to take for the whole file's */
   fake_nfs.brings = 1;
   fake_nfs_fail(FAKE_OP_READ, fake_nfs.calls[FAKE_OP_READ] + 1, RNFS_STATUS_NONE);
   memset(&v, 0, sizeof(v));
   memset(&d, 0, sizeof(d));
   nfs_read("saves/a.srm", local_save, &v, on_done, &d);
   CHECK(d.calls == 1 && !d.success && !*v.md5, "a failed download has no MD5");
   fake_nfs_reset_fail();
   end();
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
      begin("");
      finish();
      if (!fake_nfs_find("cloud_sync"))
         fake_nfs_mkdir_node("cloud_sync");
      fake_nfs_mkdir_node("cloud_sync/saves");
      /* what came after those 50 is not all there */
      if (i != 2)
         fake_nfs_put(path, i == 3 ? "0123" :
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
      start();
      CHECK(!fake_nfs_find(path) == (i == 2 || i == 4), "%u: it is left for its save", i);
      was = fake_nfs.written;
      if (i == 5)
         upload("saves/b.srm", "another", true, &d);
      else
      {
         char s[128];
         strlcpy(s, text, sizeof(s));
         if (i == 1)
            s[0] = 'x';
         upload("saves/a.srm", s, true, &d);
         CHECK(d.success && fake_nfs_is("cloud_sync/saves/a.srm", s), "%u: the save is whole", i);
         CHECK(fake_nfs.written - was == strlen(text) - (i ? 0 : 50),
               "%u: %u bytes were sent", i, (unsigned)(fake_nfs.written - was));
      }
      CHECK(d.success, "%u: sent", i);
      finish();
      CHECK(!fake_nfs_find(path) && !path_is_valid(part) && !path_is_valid(note),
            "%u: nothing is left of it", i);
      end();
   }
}

int main(void)
{
   int i;
#ifdef _WIN32
   snprintf(dir, sizeof(dir), "nfs_backup_%lu_%lu",
         (unsigned long)time(NULL), (unsigned long)clock());
   if (path_is_valid(dir) || !path_mkdir(dir))
      return 2;
#else
   strcpy(dir, "/tmp/nfs_backup_XXXXXX");
   if (!mkdtemp(dir))
      return 2;
#endif
   snprintf(upload_src, sizeof(upload_src), "%s/upload", dir);
   snprintf(local_save, sizeof(local_save), "%s/save.srm", dir);
   snprintf(local_tmp, sizeof(local_tmp), "%s" NFS_LOCAL_TMP_SUFFIX, local_save);
   snprintf(note, sizeof(note), "%s/cloud_sync_nfs.upload", dir);

   /* NFS4ERR_NOTSUPP and NFS3ERR_NOTSUPP */
   for (i = 0; i < 12; i++)
   {
      /* 3; 4; and 4 that is as 3 in this */
      fake_nfs_version  = i < 4 ? 3 : 4;
      fake_nfs_no_same  = i >= 8;
      fake_nfs_no_links = (i & 1) ? 10004 : 0;
      fake_nfs_no_put   = i & 2;
      test_download();
      test_upload();
      test_delete();
      test_paths();
      test_list();
      test_download_hashed();
      test_upload_hashed();
      test_versions();
      test_own_upload_file();
      test_part_there();
      test_links();
      test_get();
      test_put();
      test_ahead();
      test_link_lost();
      test_lock_ours();
      test_lock();
      test_lock_noted();
   }

   remove(note);
   remove(upload_src);
   remove(local_save);
   remove(local_tmp);
   retro_vfs_rmdir_impl(dir);
   if (failures)
   {
      printf("[FAIL] nfs_backup_test: %u failure(s)\n", failures);
      return 1;
   }
   printf("[pass] nfs_backup_test\n");
   return 0;
}
