/*  RetroArch - A frontend for libretro.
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

#ifndef __CLOUD_SYNC_DRIVER__H
#define __CLOUD_SYNC_DRIVER__H

#include <boolean.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <retro_common_api.h>
#include <retro_inline.h>
#include <streams/file_stream.h>

RETRO_BEGIN_DECLS

/*
 * For a read, `success' indicates whether we successfully communicated with the
 * server. We may ask to read a file that doesn't exist; in that case, `success'
 * is true and `file' is NULL. `file' is expected to be close()'d by the handler
 * if non-NULL.
 */
/* The key cloud sync keeps its server manifest under.  Drivers that
 * treat ordinary files specially (such as backing up the copy an
 * upload replaces) leave this one alone: it is rewritten every sync. */
#define CLOUD_SYNC_SERVER_MANIFEST "manifest.server"

/* A file's version on the server, for replacing it only if no other
 * device has since, where the driver can ask that of the server
 * (CLOUD_SYNC_DRIVER_FLG_VERSIONS). The caller's, until the handler runs.
 * A read leaves what it read here. An update replaces only this version
 * - with an empty @etag, only if there is no file - or whatever is there
 * when it is not known; it leaves the new file's version, or @refused
 * when the server's was another. A free removes only this version, and
 * is @refused the same way.
 *
 * @have is the MD5, in hex, of a file the caller has already, or empty:
 * a read may answer that the server's is that file (@same, with no file
 * handed over) where it can tell without sending it. For an update it is
 * that of the file to send, as far as the caller knows.
 *
 * @md5 is that of the file a read hands over, where its driver took it
 * as the file came (CLOUD_SYNC_DRIVER_FLG_HASHES), and empty otherwise:
 * the file need not be read again for it. After an update it is that of
 * the file as it was sent, or as the server says it has it, which can be
 * another than it was before: it may have been written to meanwhile.
 *
 * @keep asks a read to go on from what is in its file, left by an earlier
 * one of the version named here, if any is, and to leave there what it got
 * when it fails; the caller sees to a file that is of no use. Where it did
 * go on, @resumed, only the hash of the whole tells that the parts belong
 * together, and @md5 may be empty. */
typedef struct
{
   char etag[160];
   char have[33];
   char md5[33];
   bool known;
   bool refused;
   bool same;
   bool keep;
   bool resumed;
} cloud_sync_version_t;

/* Backups are named by the second. A name that is taken is left alone
 * and the next tried: <name>-2, up to this. */
#define CLOUD_SYNC_BACKUP_NAMES 9

typedef void (*cloud_sync_complete_handler_t)(void *user_data, const char *path, bool success, RFILE *file);

/* Whether an HTTP server refuses (412) a file sent on condition that it
 * has none (If-None-Match: *). One that does needs no backup made ahead of
 * a file that is new to it: there is nothing to replace, or the upload is
 * refused. Not all do, nor say so, and it is tried: an empty file is sent
 * twice, among the backups, once there were enough new files in a sync for
 * that to be worth its requests. */
enum cloud_sync_refuses
{
   CLOUD_SYNC_REFUSES_UNTRIED = 0,
   CLOUD_SYNC_REFUSES_NOT,    /* or it is being tried */
   CLOUD_SYNC_REFUSES
};
#define CLOUD_SYNC_TRIAL_NAME  "deleted/cloudsync-trial"
#define CLOUD_SYNC_TRIAL_AFTER 4

/* The requests of it */
enum cloud_sync_trial
{
   CLOUD_SYNC_TRIAL_FIRST = 0,
   CLOUD_SYNC_TRIAL_AGAIN,
   CLOUD_SYNC_TRIAL_REMOVE,
   CLOUD_SYNC_TRIAL_DONE
};

typedef struct cloud_sync_driver
{
   bool (*cloud_sync_begin)(cloud_sync_complete_handler_t cb, void *user_data);
   bool (*cloud_sync_end)(cloud_sync_complete_handler_t cb, void *user_data);

   /* @version may be NULL */
   bool (*cloud_sync_read)(const char *path, const char *file, cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data);
   bool (*cloud_sync_update)(const char *path, RFILE *file, cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data);
   bool (*cloud_sync_free)(const char *path, cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data);

   const char *ident;
   unsigned flags;

   /* Optional. Copies the settings the calls above read, on the main
    * thread as a sync is pushed, so none of them reads the live
    * settings - a blocking driver's calls run on a worker, and one may
    * still be running when the frontend frees them on exit. */
   void (*cloud_sync_capture)(void);

   /* Optional. Writes to @file a line for each file the server has, its
    * manifest and the backups it keeps aside: the key, and after a tab
    * each, the file's version (cloud_sync_version_t::etag) and its MD5 in
    * hex where the server says them. The handler gets the file open, or
    * success with none where the server has no files. All or nothing: a
    * list with a file missing is a failure. */
   bool (*cloud_sync_list)(const char *file, cloud_sync_complete_handler_t cb, void *user_data);
   /* Files that a sync has under way at a time; 0 is five. A transfer ends
    * and the next begins on a frame, so what is not limited by the link is
    * by this */
   unsigned transfers;
} cloud_sync_driver_t;

/* The driver's calls block on the network until they are done and
 * call back before returning (SMB, NFS). With threads they are run on
 * a worker, and their results are handed back by cloud_sync_poll(). */
#define CLOUD_SYNC_DRIVER_FLG_BLOCKING (1 << 0)
/* The driver reads and writes cloud_sync_version_t; without it, it is
 * handed none. */
#define CLOUD_SYNC_DRIVER_FLG_VERSIONS (1 << 1)
/* The driver leaves cloud_sync_version_t::md5 on a read and an update, and
 * is handed the version for that and for @have alone when it keeps none. */
#define CLOUD_SYNC_DRIVER_FLG_HASHES   (1 << 2)
/* The driver tells of a server gone silent, and calls back on the thread
 * that called it: cloud_sync_silent(). Its calls may be made again, and
 * one to begin that has to ask the user something says that the server was
 * heard before it does: then it is not, and may call back on another. */
#define CLOUD_SYNC_DRIVER_FLG_TELLS    (1 << 3)
/* An update to where there is to be no file is refused if there is one,
 * whatever the server does, unless cloud_sync_destructive is on: the backup
 * made ahead of it finds the file. */
#define CLOUD_SYNC_DRIVER_FLG_FINDS    (1 << 4)

/* Whether @name is one a driver gives the copy it keeps of a file,
 * beside it: <name>-<yymmdd-hhmmss>, or that and -2 to
 * -CLOUD_SYNC_BACKUP_NAMES. */
static INLINE bool cloud_sync_backup_name(const char *name)
{
   size_t i, _len = strlen(name);
   if (     _len > 15 && name[_len - 2] == '-'
         && name[_len - 1] >= '2' && name[_len - 1] <= '0' + CLOUD_SYNC_BACKUP_NAMES)
      _len -= 2;
   if (_len < 15 || name[_len - 14] != '-' || name[_len - 7] != '-')
      return false;
   for (i = _len - 13; i < _len; i++)
      if (i != _len - 7 && (name[i] < '0' || name[i] > '9'))
         return false;
   return true;
}

/* The 16 bytes of an MD5 as 32 hex digits into @s (33 bytes). */
static INLINE void cloud_sync_md5_hex(char *s, const unsigned char *digest)
{
   static const char hex[] = "0123456789abcdef";
   unsigned          i;
   for (i = 0; i < 16; i++)
   {
      s[i * 2]     = hex[digest[i] >> 4];
      s[i * 2 + 1] = hex[digest[i] & 15];
   }
   s[32] = '\0';
}

/* A version for a share, which names none of its own: the file's MD5,
 * then its size and when it was written, as the share has them. */

/* That of the file of @v->md5, into @v->etag. */
static INLINE void cloud_sync_stat_version(cloud_sync_version_t *v,
      uint64_t size, uint64_t mtime, uint32_t nsec)
{
   v->known = true;
   snprintf(v->etag, sizeof(v->etag), "%s:%" PRIu64 ":%" PRIu64 ".%09u",
         v->md5, size, mtime, (unsigned)nsec);
}

/* Whether a file has the size and time of that version. It can be another
 * still: a time in whole seconds does not tell two writes apart. */
static INLINE bool cloud_sync_stat_alike(const cloud_sync_version_t *v,
      uint64_t size, uint64_t mtime, uint32_t nsec)
{
   char s[64];
   snprintf(s, sizeof(s), ":%" PRIu64 ":%" PRIu64 ".%09u",
         size, mtime, (unsigned)nsec);
   return strlen(v->etag) > 32 && !strcmp(v->etag + 32, s);
}

/* Whether a file is still that version by size and time alone. Not that
 * it is another when not: a time can change by itself, and one in whole
 * seconds does not tell two writes apart. Then its MD5, the first 32 of
 * @v->etag, does. */
static INLINE bool cloud_sync_stat_same(const cloud_sync_version_t *v,
      uint64_t size, uint64_t mtime, uint32_t nsec)
{
   return nsec && cloud_sync_stat_alike(v, size, mtime, nsec);
}

typedef struct
{
   const cloud_sync_driver_t *driver;
} cloud_sync_driver_state_t;

cloud_sync_driver_state_t *cloud_sync_state_get_ptr(void);

/* Whether the driver finds a file in the place of a new one itself
 * (CLOUD_SYNC_DRIVER_FLG_FINDS): the server need not be asked first. */
bool cloud_sync_finds(void);

/* cloud_sync_driver_t::transfers, of the driver in use */
int cloud_sync_transfers(void);

/* For a driver that tells (CLOUD_SYNC_DRIVER_FLG_TELLS), before it calls
 * back: a call failed for having waited all there is to wait
 * (http_transfer_data_t::silent), or it failed by the server's word. */
void cloud_sync_silent(void);
void cloud_sync_heard(void);

/* For a driver that blocks, in between two tries of its own: waits @ms.
 * False when RetroArch is closing, and nobody waits for the call. */
bool cloud_sync_wait(unsigned ms);

/* What there is to tell the user about the server */
enum cloud_sync_server
{
   CLOUD_SYNC_SERVER_OK = 0,
   CLOUD_SYNC_SERVER_WAITS,   /* it is gone, and the sync waits for it */
   CLOUD_SYNC_SERVER_LOST     /* it did not come back, or never was there */
};

/* As it is, or was as the last sync ended. */
enum cloud_sync_server cloud_sync_server_status(void);

/* For a driver that blocks; for others it follows from what they tell. */
void cloud_sync_server_is(enum cloud_sync_server status);

extern cloud_sync_driver_t cloud_sync_webdav;
#ifdef HAVE_SSL
extern cloud_sync_driver_t cloud_sync_google_drive;
#endif
#ifdef HAVE_S3
extern cloud_sync_driver_t cloud_sync_s3;
#endif
#ifdef HAVE_ICLOUD
extern cloud_sync_driver_t cloud_sync_icloud;
#endif
#ifdef HAVE_ICLOUD_DRIVE
extern cloud_sync_driver_t cloud_sync_icloud_drive;
#endif
#ifdef HAVE_SMBCLIENT
extern cloud_sync_driver_t cloud_sync_smb;
#endif
#ifdef HAVE_NFSCLIENT
extern cloud_sync_driver_t cloud_sync_nfs;
#endif

extern const cloud_sync_driver_t *cloud_sync_drivers[];

/**
 * config_get_cloud_sync_driver_options:
 *
 * Get an enumerated list of all cloud_sync driver names, separated by '|'.
 *
 * Returns: string listing of all cloud_sync driver names, separated by '|'.
 **/
const char* config_get_cloud_sync_driver_options(void);

void cloud_sync_find_driver(const char *drv, const char *prefix,
      bool verbosity_enabled);

/**
 * cloud_sync_capture:
 *
 * Main thread, before the sync's task is pushed and with no other sync
 * running: the calls below go to the driver now selected until the next
 * capture, and it copies the settings they will read.
 **/
void cloud_sync_capture(void);

bool cloud_sync_begin(cloud_sync_complete_handler_t cb, void *user_data);
bool cloud_sync_end(cloud_sync_complete_handler_t cb, void *user_data);

bool cloud_sync_read(const char *path, const char *file, cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data);
bool cloud_sync_update(const char *path, RFILE *file, cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data);
bool cloud_sync_free(const char *path, cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data);
/* False where the driver cannot list what the server has */
bool cloud_sync_list(const char *file, cloud_sync_complete_handler_t cb, void *user_data);

/**
 * cloud_sync_poll:
 *
 * @within : asked after each handler whether there is time for another;
 *           NULL runs every finished one. task_nbio_slice_within_budget
 *           has this shape.
 * @budget : passed to @within.
 *
 * Runs the completion handlers of calls a blocking driver finished on
 * its worker, on the calling thread, in the order the calls were made:
 * always the oldest one, then more while @within allows; the rest wait
 * for the next poll. The caller of cloud_sync_begin() and friends calls
 * this each time it runs; it returns at once when nothing has finished.
 **/
typedef bool (*cloud_sync_poll_budget_t)(void *budget, size_t avail,
      size_t len);
void cloud_sync_poll(cloud_sync_poll_budget_t within, void *budget);

/**
 * cloud_sync_wake_set:
 * @ident : task::ident of the task that calls cloud_sync_poll().
 *
 * A blocking driver's finished call wakes that task with
 * task_queue_wake(), so it can park between polls.
 **/
void cloud_sync_wake_set(uint32_t ident);

/**
 * cloud_sync_deinit:
 * @timeout_ms : longest wait for a call already running on the worker
 *
 * On exit, once the task queue is drained: drops the calls a blocking
 * driver has not started, without running their handlers, and waits
 * up to @timeout_ms for the one under way so no driver code runs while
 * the frontend is torn down. A call still blocked past the bound is
 * left to finish on its own; the worker then frees its result and closes
 * its file without running the handler, and a sync begun afterwards
 * never sees it.
 **/
void cloud_sync_deinit(unsigned timeout_ms);

RETRO_END_DECLS

#endif
