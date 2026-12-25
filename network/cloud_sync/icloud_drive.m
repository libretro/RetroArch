#import <Foundation/Foundation.h>

#include <stdio.h>
#include <string.h>
#include <time.h>

#include <streams/file_stream.h>

#include "../cloud_sync_driver.h"
#include "../../configuration.h"
#include "../../verbosity.h"

#define ICLOUD_CONTAINER_NAME @"iCloud.com.libretro.dist.RetroArch"
#define DOCUMENTS_BASE_FOLDER @"Documents"

/* How long a device that has no server manifest waits to hear of one.
 * A test can set its own. */
#ifndef ICLOUD_DRIVE_LISTING_WAIT_SEC
#define ICLOUD_DRIVE_LISTING_WAIT_SEC 20
#endif

/* This sync has waited for the server manifest (icloud_drive_wait_listed()) */
static bool icloud_drive_waited;

/* Cloud sync counts its outstanding requests and waits for each one
 * to report, so every request below calls @cb exactly once, on every
 * path.  Without a container nothing could be checked, so that is a
 * failure too - never "not present", which cloud sync reads as the
 * server not having the file, or "deleted".
 *
 * All of it runs on a queue of its own: looking up the container, and a
 * file iCloud has to download first, can each take a while.
 *
 * With destructive sync off, the copy an upload replaces or a delete
 * removes is kept beside it as <path>-<yymmdd-hhmmss>. The server
 * manifest is rewritten every sync and is not kept. */

static NSURL *icloud_file_url(const char *path)
{
   NSURL *base = [[NSFileManager defaultManager] URLForUbiquityContainerIdentifier:ICLOUD_CONTAINER_NAME];
   if (!base)
      return nil;
   return [[base URLByAppendingPathComponent:DOCUMENTS_BASE_FOLDER]
      URLByAppendingPathComponent:[NSString stringWithUTF8String:path]];
}

/* What stands in for @url while iCloud has its contents and this device
 * does not: .<name>.icloud beside it. Newer systems keep the name. */
static NSURL *icloud_drive_placeholder(NSURL *url)
{
   return [[url URLByDeletingLastPathComponent] URLByAppendingPathComponent:
      [NSString stringWithFormat:@".%@.icloud", [url lastPathComponent]]];
}

/* Where @url's file is on disk, itself or its placeholder; nil when it
 * is in iCloud under neither name. */
static NSURL *icloud_drive_on_disk(NSURL *url)
{
   NSFileManager *fm = [NSFileManager defaultManager];
   NSURL *placeholder;
   if ([fm fileExistsAtPath:[url path]])
      return url;
   placeholder = icloud_drive_placeholder(url);
   return [fm fileExistsAtPath:[placeholder path]] ? placeholder : nil;
}

/* A device new to the container hears of what is in it bit by bit, and
 * nothing says when that is all. Searches for @url's file until it turns
 * up or the wait is over: only the server manifest is worth that, which
 * every container but an unused one has, and that once a sync, whose
 * reads of it come one after the other. The search runs on the main
 * queue, which it needs, and the wait on the caller's. */
static bool icloud_drive_wait_listed(NSURL *url)
{
   __block NSMetadataQuery *query;
   __block id gathered            = nil;
   __block id updated             = nil;
   NSString *name                 = [url lastPathComponent];
   NSNotificationCenter *nc       = [NSNotificationCenter defaultCenter];
   dispatch_semaphore_t found;
   void (^look)(NSNotification *);

   if (icloud_drive_waited)
      return false;
   icloud_drive_waited = true;
   query               = nil;
   found               = dispatch_semaphore_create(0);
   look                = ^(NSNotification *note) {
      if ([(NSMetadataQuery *)[note object] resultCount])
         dispatch_semaphore_signal(found);
   };

   dispatch_async(dispatch_get_main_queue(), ^{
      query = [[NSMetadataQuery alloc] init];
      [query setSearchScopes:[NSArray arrayWithObject:NSMetadataQueryUbiquitousDocumentsScope]];
      [query setPredicate:[NSPredicate predicateWithFormat:@"%K == %@", NSMetadataItemFSNameKey, name]];
      gathered = [nc addObserverForName:NSMetadataQueryDidFinishGatheringNotification
                                 object:query queue:nil usingBlock:look];
      updated  = [nc addObserverForName:NSMetadataQueryDidUpdateNotification
                                 object:query queue:nil usingBlock:look];
      [query startQuery];
   });
   dispatch_semaphore_wait(found, dispatch_time(DISPATCH_TIME_NOW,
            (int64_t)ICLOUD_DRIVE_LISTING_WAIT_SEC * NSEC_PER_SEC));
   dispatch_async(dispatch_get_main_queue(), ^{
      [query stopQuery];
      if (gathered)
         [nc removeObserver:gathered];
      if (updated)
         [nc removeObserver:updated];
      query = nil;
   });
   return icloud_drive_on_disk(url) != nil;
}

/* Runs @use on @url's file with its contents on this device: a
 * coordinated read downloads them first. False when they could not be
 * had, or @use says so. */
static bool icloud_drive_with_contents(NSURL *url, bool (^use)(NSURL *at))
{
   __block bool ok  = false;
   NSError *error   = nil;
   NSFileCoordinator *fc = [[NSFileCoordinator alloc] initWithFilePresenter:nil];
   [fc coordinateReadingItemAtURL:url options:0 error:&error
                       byAccessor:^(NSURL *at) { ok = use(at); }];
   if (error)
      RARCH_WARN("[iCloudDrive] %s could not be read: %s\n",
            [[url path] UTF8String], [[error debugDescription] UTF8String]);
   return ok && !error;
}

static bool icloud_drive_write(NSURL *url, NSFileCoordinatorWritingOptions options,
      bool (^use)(NSURL *at))
{
   __block bool ok  = false;
   NSError *error   = nil;
   NSFileCoordinator *fc = [[NSFileCoordinator alloc] initWithFilePresenter:nil];
   [fc coordinateWritingItemAtURL:url options:options error:&error
                       byAccessor:^(NSURL *at) { ok = use(at); }];
   if (error)
      RARCH_WARN("[iCloudDrive] %s could not be changed: %s\n",
            [[url path] UTF8String], [[error debugDescription] UTF8String]);
   return ok && !error;
}

/* Read on the main thread, as the request is made */
static bool icloud_drive_wants_backup(const char *path)
{
   settings_t *settings = config_get_ptr();
   return settings
       && !settings->bools.cloud_sync_destructive
       && strcmp(path, CLOUD_SYNC_SERVER_MANIFEST) != 0;
}

/* Copies @url's file to its backup name. A name that is taken is left
 * alone and the next one tried. */
static bool icloud_drive_backup(NSURL *url)
{
   char      ts[32];
   time_t    now = time(NULL);
   struct tm tm_;
   NSString *base;

   localtime_r(&now, &tm_);
   strftime(ts, sizeof(ts), "-%y%m%d-%H%M%S", &tm_);
   base = [[url path] stringByAppendingFormat:@"%s", ts];
   return icloud_drive_with_contents(url, ^bool(NSURL *at) {
      NSFileManager *fm    = [NSFileManager defaultManager];
      NSString      *to    = base;
      NSError       *error = nil;
      unsigned       n    = 1;

      while (icloud_drive_on_disk([NSURL fileURLWithPath:to]))
      {
         if (++n > CLOUD_SYNC_BACKUP_NAMES)
            return false;
         to = [base stringByAppendingFormat:@"-%u", n];
      }
      if ([fm copyItemAtPath:[at path] toPath:to error:&error])
         return true;
      RARCH_WARN("[iCloudDrive] Could not back up to %s: %s\n",
            [to UTF8String], [[error debugDescription] UTF8String]);
      return false;
   });
}

static bool icloud_drive_sync_begin(cloud_sync_complete_handler_t cb, void *user_data)
{
   icloud_drive_waited = false;
   dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
      bool available = [[NSFileManager defaultManager] URLForUbiquityContainerIdentifier:ICLOUD_CONTAINER_NAME] != nil;
      cb(user_data, NULL, available, NULL);
   });
   return true;
}

static bool icloud_drive_sync_end(cloud_sync_complete_handler_t cb, void *user_data)
{
   cb(user_data, NULL, true, NULL);
   return true;
}

static bool icloud_drive_read(const char *p, const char *f, cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data)
{
   char *path = strdup(p);
   char *file = strdup(f);

   dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
      NSURL *url   = icloud_file_url(path);
      RFILE *rfile = NULL;
      bool   ok    = false;

      if (!url)
         RARCH_DBG("[iCloudDrive] iCloud is not available for %s\n", path);
      else if (!icloud_drive_on_disk(url)
            && (   strcmp(path, CLOUD_SYNC_SERVER_MANIFEST) != 0
                || !icloud_drive_wait_listed(url)))
      {
         RARCH_DBG("[iCloudDrive] File %s is not present\n", path);
         ok = true;
      }
      /* From file to file, in the system: a clone where it has them */
      else if (icloud_drive_with_contents(url, ^bool(NSURL *at) {
                  return filestream_copy([[at path] fileSystemRepresentation], file) == 0;
               }))
         ok = (rfile = filestream_open(file, RETRO_VFS_FILE_ACCESS_READ,
                  RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK)) != NULL;

      if (!ok)
         RARCH_WARN("[iCloudDrive] Could not fetch %s\n", path);
      cb(user_data, path, ok, rfile);
      free(path);
      free(file);
   });
   return true;
}

/* Puts a copy of @file in place of @url's, in one step: the copy is made
 * in a directory the system keeps for this on the same volume, outside
 * iCloud. */
static bool icloud_drive_replace(NSURL *url, NSString *file)
{
   NSFileManager *fm    = [NSFileManager defaultManager];
   NSError       *error = nil;
   NSURL         *dir   = [fm URLForDirectory:NSItemReplacementDirectory
                                     inDomain:NSUserDomainMask
                            appropriateForURL:[url URLByDeletingLastPathComponent]
                                       create:YES error:&error];
   NSString      *tmp   = [[dir path] stringByAppendingPathComponent:@"upload"];
   bool           ok    = false;

   if (!dir)
      RARCH_WARN("[iCloudDrive] No place for a copy: %s\n",
            [[error debugDescription] UTF8String]);
   else if (filestream_copy([file fileSystemRepresentation],
            [tmp fileSystemRepresentation]) != 0)
      RARCH_WARN("[iCloudDrive] Could not read %s\n", [file UTF8String]);
   else
      ok = icloud_drive_write(url, NSFileCoordinatorWritingForReplacing, ^bool(NSURL *at) {
         return rename([tmp fileSystemRepresentation],
               [[at path] fileSystemRepresentation]) == 0;
      });
   if (dir)
      [fm removeItemAtURL:dir error:NULL];
   return ok;
}

static bool icloud_drive_update(const char *p, RFILE *rfile, cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data)
{
   char     *path = strdup(p);
   NSString *file = [NSString stringWithUTF8String:filestream_get_path(rfile)];
   bool      keep = icloud_drive_wants_backup(p);

   dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
      NSURL *url = icloud_file_url(path);
      bool   ok  = false;

      if (!url)
         RARCH_DBG("[iCloudDrive] iCloud is not available for %s\n", path);
      else if (keep && icloud_drive_on_disk(url) && !icloud_drive_backup(url))
         RARCH_WARN("[iCloudDrive] Not replacing %s: it could not be backed up\n", path);
      else
      {
         NSError *error = nil;
         /* Should this fail, so does the replacing */
         if (![[NSFileManager defaultManager]
                  createDirectoryAtURL:[url URLByDeletingLastPathComponent]
           withIntermediateDirectories:YES attributes:nil error:&error])
            RARCH_WARN("[iCloudDrive] Failed to create directory: %s\n",
                  [[error debugDescription] UTF8String]);
         ok = icloud_drive_replace(url, file);
         RARCH_DBG("[iCloudDrive] %s writing %s\n", ok ? "succeeded" : "failed", path);
      }
      cb(user_data, path, ok, rfile);
      free(path);
   });
   return true;
}

static bool icloud_drive_delete(const char *p, cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data)
{
   char *path = strdup(p);
   bool  keep = icloud_drive_wants_backup(p);

   dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
      NSURL *url = icloud_file_url(path);
      bool   ok  = false;

      if (!url)
         RARCH_DBG("[iCloudDrive] iCloud is not available for %s\n", path);
      else if (!icloud_drive_on_disk(url))
         ok = true;
      else if (keep && !icloud_drive_backup(url))
         RARCH_WARN("[iCloudDrive] Not deleting %s: it could not be backed up\n", path);
      else
      {
         ok = icloud_drive_write(url, NSFileCoordinatorWritingForDeleting, ^bool(NSURL *at) {
            NSError *error = nil;
            NSURL   *it    = icloud_drive_on_disk(at);
            if (!it || [[NSFileManager defaultManager] removeItemAtURL:it error:&error])
               return true;
            RARCH_WARN("[iCloudDrive] error: %s\n", [[error debugDescription] UTF8String]);
            return false;
         });
         RARCH_DBG("[iCloudDrive] delete %s %s\n", path, ok ? "succeeded" : "failed");
      }
      cb(user_data, path, ok, NULL);
      free(path);
   });
   return true;
}

cloud_sync_driver_t cloud_sync_icloud_drive = {
   icloud_drive_sync_begin,
   icloud_drive_sync_end,
   icloud_drive_read,
   icloud_drive_update,
   icloud_drive_delete,
   "icloud_drive", /* ident */
   0 /* flags */
};
