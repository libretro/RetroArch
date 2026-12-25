/* Harness for the iCloud Drive cloud sync driver.
 *
 * Cloud sync counts its outstanding requests and waits for every one
 * to report back, so a driver must call the completion handler exactly
 * once per request.  The iCloud Drive driver broke that both ways:
 *
 * - a read whose local destination could not be created never called
 *   it at all, so the sync waited forever;
 * - a read whose cloud file existed but could not be loaded (a
 *   directory, an unreadable file), and an upload whose local file
 *   could not be read, reported failure and then carried on, reporting
 *   again - a second decrement of the outstanding count and a second
 *   use of state the first report had already released.
 *
 * It also treated an unavailable iCloud container as "file not
 * present", which cloud sync takes as the server not having the file
 * and a delete as done.  Without a container nothing was checked, so
 * those are failures.
 *
 * A file iCloud has taken off the device is there all the same: it is
 * downloaded to be read, and when that cannot be done the request fails.
 * With destructive sync off, what an upload replaces or a delete removes
 * is kept as <path>-<yymmdd-hhmmss>.
 *
 * Coordinated reads are answered here, in a category too: they move a
 * file "evicted" by the test back into place, or fail as they do without
 * a network.
 *
 * The server manifest is waited for on a device that does not have it, as
 * long as iCloud may still be telling it what there is.
 *
 * The container is redirected to a temporary directory by overriding
 * URLForUbiquityContainerIdentifier: in a category, so the driver's
 * own code runs unchanged; a nil answer stands for "iCloud
 * unavailable".  Each request waits for its first report and then a
 * little longer, to catch a second one.
 *
 * Includes the driver's translation unit so it is tested as shipped.
 */

#import <Foundation/Foundation.h>

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <streams/file_stream.h>

#define ICLOUD_DRIVE_LISTING_WAIT_SEC 2
#include "../../../network/cloud_sync/icloud_drive.m"

void RARCH_LOG(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   vprintf(fmt, ap);
   va_end(ap);
}

void RARCH_WARN(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   printf("WARN: ");
   vprintf(fmt, ap);
   va_end(ap);
}

void RARCH_ERR(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   printf("ERR: ");
   vprintf(fmt, ap);
   va_end(ap);
}

void RARCH_DBG(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   vprintf(fmt, ap);
   va_end(ap);
}

settings_t *config_get_ptr(void)
{
   static settings_t settings;
   return &settings;
}

static NSURL *test_container = nil;
static bool   offline        = false;
static int    downloads      = 0;
/* Contents of evicted files, by the name of the file */
static char   cloud_only[320];
/* A search finds the manifest, this much later; -1: never */
static int    listed_after = -1;
static int    searches     = 0;
static int    stopped      = 0;
static bool   listed       = false;
static char   manifest_at[400];

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wobjc-protocol-method-implementation"
@implementation NSFileManager (ICloudDriveTest)
- (NSURL *)URLForUbiquityContainerIdentifier:(NSString *)identifier
{
   (void)identifier;
   return test_container;
}
@end

@implementation NSFileCoordinator (ICloudDriveTest)
- (void)coordinateReadingItemAtURL:(NSURL *)url
                           options:(NSFileCoordinatorReadingOptions)options
                             error:(NSError **)outError
                        byAccessor:(void (^)(NSURL *newURL))reader
{
   NSString *name = [url lastPathComponent];
   NSString *mark = [[[url path] stringByDeletingLastPathComponent]
      stringByAppendingPathComponent:[NSString stringWithFormat:@".%@.icloud", name]];
   (void)options;
   if (!access([mark fileSystemRepresentation], F_OK))
   {
      NSString *held = [[NSString stringWithUTF8String:cloud_only]
         stringByAppendingPathComponent:name];
      if (offline)
      {
         if (outError)
            *outError = [NSError errorWithDomain:@"FakeICloud" code:1 userInfo:nil];
         return;
      }
      downloads++;
      rename([held fileSystemRepresentation], [[url path] fileSystemRepresentation]);
      unlink([mark fileSystemRepresentation]);
   }
   reader(url);
}
@end

static void write_file(const char *path, const char *text);

@implementation NSMetadataQuery (ICloudDriveTest)
- (BOOL)startQuery
{
   searches++;
   /* What the device knows at once, which is not the file */
   [[NSNotificationCenter defaultCenter]
      postNotificationName:NSMetadataQueryDidFinishGatheringNotification object:self];
   if (listed_after >= 0)
      dispatch_after(dispatch_time(DISPATCH_TIME_NOW, listed_after * (int64_t)NSEC_PER_MSEC),
            dispatch_get_main_queue(), ^{
         write_file(manifest_at, "[late]");
         listed = true;
         [[NSNotificationCenter defaultCenter]
            postNotificationName:NSMetadataQueryDidUpdateNotification object:self];
      });
   return YES;
}
- (void)stopQuery { stopped++; }
- (NSUInteger)resultCount { return listed ? 1 : 0; }
@end
#pragma clang diagnostic pop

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
   volatile int calls;
   volatile int success;
   RFILE *volatile file;
} report_t;

static void on_report(void *user_data, const char *path, bool success,
      RFILE *file)
{
   report_t *r = (report_t*)user_data;
   (void)path;
   r->success = success;
   r->file    = file;
   __sync_synchronize();
   __sync_fetch_and_add(&r->calls, 1);
}

/* What the driver puts on the main queue runs here */
static void run_main(double seconds)
{
   @autoreleasepool
   {
      NSDate *until = [NSDate dateWithTimeIntervalSinceNow:seconds];
      do
         [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode
                                  beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.005]];
      while ([until timeIntervalSinceNow] > 0);
   }
}

/* Up to 5 s for the first report, then 500 ms more for a second. */
static void wait_reports(report_t *r)
{
   int i;
   for (i = 0; i < 500 && !__sync_fetch_and_add(&r->calls, 0); i++)
      run_main(0.01);
   run_main(0.5);
   __sync_synchronize();
}

static char root[256];
static char docs[300];

static void path_in(char *s, size_t len, const char *base, const char *rel)
{
   snprintf(s, len, "%s/%s", base, rel);
}

static void write_file(const char *path, const char *text)
{
   FILE *f = fopen(path, "wb");
   if (f)
   {
      fputs(text, f);
      fclose(f);
   }
}

static bool file_is(const char *path, const char *text)
{
   char  buf[128] = {0};
   FILE *f        = fopen(path, "rb");
   if (!f)
      return false;
   fread(buf, 1, sizeof(buf) - 1, f);
   fclose(f);
   return !strcmp(buf, text);
}

static bool rfile_is(RFILE *f, const char *text)
{
   char buf[128] = {0};
   filestream_read(f, buf, sizeof(buf) - 1);
   return !strcmp(buf, text);
}

static void check_once(const char *what, report_t *r, bool success)
{
   CHECK(r->calls == 1, "%s: must report once, reported %d time(s)%s",
         what, r->calls, r->calls ? "" : " (the sync would wait forever)");
   if (r->calls >= 1)
      CHECK((bool)r->success == success, "%s: expected %s",
            what, success ? "success" : "failure");
}

static void test_read_present(void)
{
   report_t r = {0};
   char local[320];
   path_in(local, sizeof(local), root, "local_a.srm");

   icloud_drive_read("saves/a.srm", local, NULL, on_report, &r);
   wait_reports(&r);
   check_once("read present", &r, true);
   CHECK(r.file && rfile_is(r.file, "cloud-copy"),
         "read present: must hand back the cloud file's contents");
   if (r.file)
      filestream_close(r.file);
}

static void test_read_missing(void)
{
   report_t r = {0};
   char local[320];
   path_in(local, sizeof(local), root, "local_missing.srm");

   icloud_drive_read("saves/missing.srm", local, NULL, on_report, &r);
   wait_reports(&r);
   check_once("read missing", &r, true);
   CHECK(!r.file, "read missing: must hand back no file");
}

static void test_read_unwritable_local(void)
{
   report_t r = {0};
   char local[320];
   path_in(local, sizeof(local), root, "a_file");
   write_file(local, "not a directory");
   path_in(local, sizeof(local), root, "a_file/local_a.srm");

   icloud_drive_read("saves/a.srm", local, NULL, on_report, &r);
   wait_reports(&r);
   check_once("read, local file cannot be created", &r, false);
   if (r.file)
      filestream_close(r.file);
}

static void test_read_unloadable_cloud_file(void)
{
   report_t r = {0};
   char local[320];
   path_in(local, sizeof(local), root, "local_dir.srm");

   /* saves/dir.srm is a directory: it exists, but has no contents. */
   icloud_drive_read("saves/dir.srm", local, NULL, on_report, &r);
   wait_reports(&r);
   check_once("read, cloud file cannot be loaded", &r, false);
   if (r.file)
      filestream_close(r.file);
}

static void test_update(void)
{
   report_t r = {0};
   char local[320], cloud[320];
   RFILE *rfile;

   path_in(local, sizeof(local), root, "upload.srm");
   path_in(cloud, sizeof(cloud), docs, "saves/new/upload.srm");
   write_file(local, "local-copy");
   rfile = filestream_open(local, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);

   icloud_drive_update("saves/new/upload.srm", rfile, NULL, on_report, &r);
   wait_reports(&r);
   check_once("update", &r, true);
   CHECK(file_is(cloud, "local-copy"),
         "update: cloud file must hold the upload");
   filestream_close(rfile);
}

static void test_update_unreadable_local(void)
{
   report_t r = {0};
   char local[320];
   RFILE *rfile;

   path_in(local, sizeof(local), root, "vanished.srm");
   write_file(local, "gone");
   rfile = filestream_open(local, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   remove(local);

   icloud_drive_update("saves/vanished.srm", rfile, NULL, on_report, &r);
   wait_reports(&r);
   check_once("update, local file cannot be read", &r, false);
   filestream_close(rfile);
}

static void test_delete(void)
{
   report_t r = {0};
   char cloud[320];
   path_in(cloud, sizeof(cloud), docs, "saves/old.srm");
   write_file(cloud, "old");

   icloud_drive_delete("saves/old.srm", NULL, on_report, &r);
   wait_reports(&r);
   check_once("delete", &r, true);
   CHECK(access(cloud, F_OK) != 0, "delete: cloud file must be gone");
}

static void test_no_container(void)
{
   report_t rr = {0}, ru = {0}, rd = {0};
   char local[320];
   RFILE *rfile;
   NSURL *saved = test_container;

   path_in(local, sizeof(local), root, "upload.srm");
   write_file(local, "local-copy");
   rfile = filestream_open(local, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);

   test_container = nil;
   path_in(local, sizeof(local), root, "local_nc.srm");
   icloud_drive_read("saves/a.srm", local, NULL, on_report, &rr);
   wait_reports(&rr);
   check_once("read, no iCloud container", &rr, false);
   if (rr.file)
      filestream_close(rr.file);

   icloud_drive_update("saves/a.srm", rfile, NULL, on_report, &ru);
   wait_reports(&ru);
   check_once("update, no iCloud container", &ru, false);

   icloud_drive_delete("saves/a.srm", NULL, on_report, &rd);
   wait_reports(&rd);
   check_once("delete, no iCloud container", &rd, false);

   test_container = saved;
   filestream_close(rfile);
}

/* ---- kept copies ---- */

static void cloud_put(const char *rel, const char *text)
{
   char path[400];
   path_in(path, sizeof(path), docs, rel);
   write_file(path, text);
}

static bool cloud_is(const char *rel, const char *text)
{
   char path[400];
   path_in(path, sizeof(path), docs, rel);
   return file_is(path, text);
}

/* As iCloud frees the space of saves/<name> */
static void evict(const char *name)
{
   char from[700], to[700];
   snprintf(from, sizeof(from), "%s/saves/%s", docs, name);
   snprintf(to, sizeof(to), "%s/%s", cloud_only, name);
   rename(from, to);
   snprintf(to, sizeof(to), "%s/saves/.%s.icloud", docs, name);
   write_file(to, "placeholder");
}

/* Files in saves/ named <name>-yymmdd-hhmmss, with -2 and on behind it,
 * and how many of them hold @text; everything else that is not <name>
 * is counted in @strays. */
static unsigned kept(const char *name, const char *text, unsigned *holding,
      unsigned *strays)
{
   unsigned n = 0;
   size_t   len = strlen(name);
   NSString *dir = [NSString stringWithFormat:@"%s/saves", docs];
   *holding = *strays = 0;
   for (NSString *f in [[NSFileManager defaultManager] contentsOfDirectoryAtPath:dir error:NULL])
   {
      const char *s = [f UTF8String];
      char        rel[400];
      if (!strcmp(s, name))
         continue;
      if (strncmp(s, name, len) || s[len] != '-' || strlen(s) < len + 14 || s[len + 7] != '-')
      {
         (*strays)++;
         continue;
      }
      n++;
      snprintf(rel, sizeof(rel), "saves/%s", s);
      *holding += cloud_is(rel, text);
   }
   return n;
}

static void fresh_saves(bool destructive)
{
   char cmd[1200];
   config_get_ptr()->bools.cloud_sync_destructive = destructive;
   snprintf(cloud_only, sizeof(cloud_only), "%s/evicted", root);
   snprintf(cmd, sizeof(cmd), "rm -rf '%s/saves' '%s' && mkdir -p '%s/saves' '%s'",
         docs, cloud_only, docs, cloud_only);
   system(cmd);
   offline   = false;
   downloads = 0;
}

static void upload(const char *what, const char *rel, const char *text, bool success)
{
   report_t r = {0};
   char     local[320];
   RFILE   *rfile;
   path_in(local, sizeof(local), root, "upload.srm");
   write_file(local, text);
   rfile = filestream_open(local, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   icloud_drive_update(rel, rfile, NULL, on_report, &r);
   wait_reports(&r);
   check_once(what, &r, success);
   filestream_close(rfile);
}

static void delete_it(const char *what, const char *rel, bool success)
{
   report_t r = {0};
   icloud_drive_delete(rel, NULL, on_report, &r);
   wait_reports(&r);
   check_once(what, &r, success);
}

static void test_kept_copies(void)
{
   unsigned n, holding, strays;

   fresh_saves(false);
   cloud_put("saves/a.srm", "one");
   upload("upload keeping", "saves/a.srm", "two", true);
   n = kept("a.srm", "one", &holding, &strays);
   CHECK(cloud_is("saves/a.srm", "two") && n == 1 && holding == 1 && !strays,
         "an upload must keep what it replaces: %u kept, %u of them it, %u strays", n, holding, strays);
   upload("upload keeping, again", "saves/a.srm", "three", true);
   n = kept("a.srm", "two", &holding, &strays);
   CHECK(cloud_is("saves/a.srm", "three") && n == 2 && holding == 1 && !strays,
         "a second upload must keep both: %u kept", n);
   delete_it("delete keeping", "saves/a.srm", true);
   n = kept("a.srm", "three", &holding, &strays);
   CHECK(!cloud_is("saves/a.srm", "three") && n == 3 && holding == 1 && !strays,
         "a delete must keep what it removes: %u kept", n);

   fresh_saves(false);
   upload("upload of a new file", "saves/a.srm", "one", true);
   CHECK(cloud_is("saves/a.srm", "one") && !kept("a.srm", "", &holding, &strays) && !strays,
         "a new file has nothing to keep");

   fresh_saves(true);
   cloud_put("saves/a.srm", "one");
   upload("destructive upload", "saves/a.srm", "two", true);
   CHECK(cloud_is("saves/a.srm", "two") && !kept("a.srm", "", &holding, &strays) && !strays,
         "a destructive upload keeps nothing");
   delete_it("destructive delete", "saves/a.srm", true);
   CHECK(!cloud_is("saves/a.srm", "two") && !kept("a.srm", "", &holding, &strays) && !strays,
         "a destructive delete keeps nothing");

   fresh_saves(false);
   cloud_put(CLOUD_SYNC_SERVER_MANIFEST, "[1]");
   upload("manifest", CLOUD_SYNC_SERVER_MANIFEST, "[2]", true);
   CHECK(cloud_is(CLOUD_SYNC_SERVER_MANIFEST, "[2]")
         && [[[NSFileManager defaultManager] contentsOfDirectoryAtPath:
               [NSString stringWithUTF8String:docs] error:NULL] count] == 2,
         "the server manifest is replaced, not kept");
}

static void test_evicted(void)
{
   report_t r;
   unsigned n, holding, strays;
   char     local[320];
   path_in(local, sizeof(local), root, "local_ev.srm");

   fresh_saves(false);
   cloud_put("saves/a.srm", "in the cloud");
   evict("a.srm");
   offline = true;
   memset(&r, 0, sizeof(r));
   icloud_drive_read("saves/a.srm", local, NULL, on_report, &r);
   wait_reports(&r);
   check_once("read, evicted, no network", &r, false);
   CHECK(!r.file, "nothing to hand back");
   upload("upload over an evicted file, no network", "saves/a.srm", "new", false);
   delete_it("delete of an evicted file, no network", "saves/a.srm", false);
   CHECK(!downloads, "nothing can have been downloaded");

   offline = false;
   memset(&r, 0, sizeof(r));
   icloud_drive_read("saves/a.srm", local, NULL, on_report, &r);
   wait_reports(&r);
   check_once("read, evicted", &r, true);
   CHECK(r.file && rfile_is(r.file, "in the cloud") && downloads == 1,
         "an evicted file must be downloaded and read");
   if (r.file)
      filestream_close(r.file);

   evict("a.srm");
   upload("upload over an evicted file", "saves/a.srm", "new", true);
   n = kept("a.srm", "in the cloud", &holding, &strays);
   CHECK(cloud_is("saves/a.srm", "new") && n == 1 && holding == 1 && !strays,
         "the evicted file must be kept: %u kept, %u it, %u strays", n, holding, strays);

   evict("a.srm");
   delete_it("delete of an evicted file", "saves/a.srm", true);
   n = kept("a.srm", "new", &holding, &strays);
   CHECK(n == 2 && holding == 1 && !strays,
         "the evicted file must be kept and gone: %u kept, %u strays", n, strays);

   fresh_saves(true);
   cloud_put("saves/a.srm", "in the cloud");
   evict("a.srm");
   delete_it("destructive delete of an evicted file", "saves/a.srm", true);
   CHECK(!kept("a.srm", "", &holding, &strays) && !strays && !downloads,
         "its placeholder must go, with nothing downloaded");
}

static void read_manifest(const char *what, int after, bool present, int want_searches)
{
   report_t r = {0};
   char     local[320];
   NSDate  *start;

   path_in(local, sizeof(local), root, "local_manifest");
   path_in(manifest_at, sizeof(manifest_at), docs, CLOUD_SYNC_SERVER_MANIFEST);
   listed_after = after;
   listed       = false;
   searches     = stopped = 0;
   if (want_searches)
   {
      report_t b = {0};
      icloud_drive_sync_begin(on_report, &b);
      wait_reports(&b);
      check_once("begin", &b, true);
   }
   start = [NSDate date];
   icloud_drive_read(CLOUD_SYNC_SERVER_MANIFEST, local, NULL, on_report, &r);
   wait_reports(&r);
   check_once(what, &r, true);
   /* wait_reports() itself takes half a second more */
   CHECK(!present || -[start timeIntervalSinceNow] < ICLOUD_DRIVE_LISTING_WAIT_SEC,
         "%s: must not wait on once it is there", what);
   CHECK((r.file != NULL) == present, "%s: %s", what,
         present ? "must hand it back" : "there is none");
   if (r.file)
   {
      CHECK(rfile_is(r.file, "[late]"), "%s: contents", what);
      filestream_close(r.file);
   }
   CHECK(searches == want_searches && stopped == searches,
         "%s: %d searches, %d stopped", what, searches, stopped);
}

static void test_manifest_not_listed_yet(void)
{
   report_t r = {0};
   char     local[320];

   path_in(manifest_at, sizeof(manifest_at), docs, CLOUD_SYNC_SERVER_MANIFEST);
   unlink(manifest_at);
   read_manifest("manifest, unused container", -1, false, 1);
   read_manifest("manifest, a second time in one sync", -1, false, 0);
   read_manifest("manifest, listed late", 300, true, 1);
   read_manifest("manifest, on disk", -1, true, 0);

   /* Nothing else is waited for */
   searches = 0;
   path_in(local, sizeof(local), root, "local_none");
   icloud_drive_read("saves/none.srm", local, NULL, on_report, &r);
   wait_reports(&r);
   check_once("read, not there", &r, true);
   CHECK(!r.file && !searches, "a save is not searched for");
}

int main(void)
{
   @autoreleasepool
   {
      char dir[320];
      char cmd[400];

      snprintf(root, sizeof(root), "/tmp/icloud_drive_test_%ld",
            (long)getpid());
      snprintf(docs, sizeof(docs), "%s/container/Documents", root);
      snprintf(cmd, sizeof(cmd), "rm -rf '%s'", root);
      system(cmd);
      path_in(dir, sizeof(dir), docs, "saves/dir.srm");
      [[NSFileManager defaultManager]
            createDirectoryAtPath:[NSString stringWithUTF8String:dir]
            withIntermediateDirectories:YES attributes:nil error:NULL];
      path_in(dir, sizeof(dir), docs, "saves/a.srm");
      write_file(dir, "cloud-copy");

      snprintf(dir, sizeof(dir), "%s/container", root);
      test_container = [NSURL fileURLWithPath:
            [NSString stringWithUTF8String:dir] isDirectory:YES];

      test_read_present();
      test_read_missing();
      test_read_unwritable_local();
      test_read_unloadable_cloud_file();
      test_update();
      test_update_unreadable_local();
      test_delete();
      test_no_container();
      test_kept_copies();
      test_evicted();
      test_manifest_not_listed_yet();

      system(cmd);
   }

   if (failures)
   {
      printf("\n%u check(s) failed\n", failures);
      return 1;
   }
   printf("\nall iCloud Drive driver checks passed\n");
   return 0;
}
