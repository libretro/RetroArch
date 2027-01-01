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

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <compat/strl.h>
#include <net/net_compat.h>
#include <net/net_nfs3.h>
#include <retro_miscellaneous.h>
#include <features/features_cpu.h>
#include <retro_timers.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>
#include <file/file_path.h>
#include <time/rtime.h>
#include <lrc_hash.h>

#include "../cloud_sync_driver.h"
#include "../cloud_sync_share.h"
#include "../../configuration.h"
#include "../../verbosity.h"

#define NFSPFX "[NFS] "

/* Downloads land in <file>.rafetching and are renamed over the local
 * file only once complete; uploads land in a file of the sync's own on
 * the server (cloud_sync_share.h) and are renamed into place the same
 * way. */
#define NFS_LOCAL_TMP_SUFFIX  ".rafetching"
/* More directories than a sync's could hold is an export that leads in
 * circles */
#define NFS_LIST_DIRS 8192
/* What a large download asks for at a time */
#define NFS_READ_CHUNK (1024 * 1024)

/* Per-session scratch, allocated once in begin: path buffers and the
 * transfer buffer stay off the task thread's stack and out of the
 * per-file path. */
typedef struct
{
   uint8_t io[64 * 1024];
   char base[PATH_MAX_LENGTH];      /* <subdir>/cloud_sync */
   char remote[PATH_MAX_LENGTH];    /* the file on the server */
   char tmp[PATH_MAX_LENGTH];       /* the upload, beside <remote> */
   char backup[PATH_MAX_LENGTH];    /* <remote>-<yymmdd-hhmmss>[-n] */
   char dir[PATH_MAX_LENGTH];       /* directories made on the way */
   char local_tmp[PATH_MAX_LENGTH]; /* <file>.rafetching */
   cloud_sync_tmp_t upload;         /* the name of <tmp> */
   cloud_sync_sent_t sent;          /* a large one, not all there */
   bool no_links;                   /* the server makes none */
   bool no_same;                    /* nor looks before it replaces */
   bool gone;                       /* the server, for this sync */
   bool locked;
   bool lock_unsure;                /* making it got no answer */
   bool lock_left;                  /* nor did removing it */
   retro_time_t locked_at;          /* when it was asked for */
   char lock[PATH_MAX_LENGTH];      /* on the save at <remote> */
} nfs_sync_scratch_t;

typedef struct
{
   struct rnfs_ctx *ctx;
   nfs_sync_scratch_t *s;
} nfs_sync_state_t;

static nfs_sync_state_t nfs_st;

/* The settings, as cloud_sync_capture() found them. */
static struct
{
   char server[256];
   char export_path[PATH_MAX_LENGTH];
   char subdir[PATH_MAX_LENGTH];
   char note[PATH_MAX_LENGTH];      /* of an upload under way */
   char sent_note[PATH_MAX_LENGTH]; /* of one that is not all there */
   char lock_note[PATH_MAX_LENGTH]; /* and of a lock */
   unsigned timeout;
   unsigned port;
   unsigned mount_port;
   unsigned version;
   bool destructive;
} nfs_set;

static void nfs_sync_capture(void)
{
   settings_t *settings = config_get_ptr();
   strlcpy(nfs_set.server, settings->arrays.nfs_server,
         sizeof(nfs_set.server));
   strlcpy(nfs_set.export_path, settings->arrays.nfs_export,
         sizeof(nfs_set.export_path));
   strlcpy(nfs_set.subdir,
         string_is_empty(settings->arrays.cloud_sync_nfs_subdir)
         ? settings->arrays.nfs_subdir : settings->arrays.cloud_sync_nfs_subdir,
         sizeof(nfs_set.subdir));
   nfs_set.timeout     = settings->uints.nfs_timeout;
   nfs_set.port        = settings->uints.nfs_port;
   nfs_set.mount_port  = settings->uints.nfs_mount_port;
   nfs_set.version     = settings->uints.nfs_version;
   nfs_set.destructive = settings->bools.cloud_sync_destructive;
   fill_pathname_join_special(nfs_set.note,
         settings->paths.directory_core_assets, "cloud_sync_nfs.upload",
         sizeof(nfs_set.note));
   fill_pathname_join_special(nfs_set.sent_note,
         settings->paths.directory_core_assets, "cloud_sync_nfs.part",
         sizeof(nfs_set.sent_note));
   fill_pathname_join_special(nfs_set.lock_note,
         settings->paths.directory_core_assets, "cloud_sync_nfs.lock",
         sizeof(nfs_set.lock_note));
}

/* A request got no answer: true when the server gives one again. One that
 * does not is not asked again in this sync. */
static bool nfs_back(struct rnfs_ctx *ctx, nfs_sync_scratch_t *s)
{
   struct rnfs_stat  st;
   cloud_sync_lost_t l;
   RARCH_WARN(NFSPFX "Connection lost, connecting again\n");
   cloud_sync_lost_init(&l, true);
   while (  rnfs_stat(ctx, s->base, &st) != 0
         && rnfs_get_status(ctx) == RNFS_STATUS_NONE)
   {
      if (!cloud_sync_lost_again(&l, CLOUD_SYNC_LOST_OFF))
      {
         RARCH_ERR(NFSPFX "Connect failed: %s\n", rnfs_get_error(ctx));
         s->gone = true;
         return false;
      }
   }
   cloud_sync_server_is(CLOUD_SYNC_SERVER_OK);
   if (s->lock_left && cloud_sync_lock_left(s->locked_at))
      rnfs_rmdir(ctx, s->lock);
   s->lock_left = false;
   return true;
}

/* What was done with a file failed: whether to go about it once more. Not
 * when all was answered, or when it was another device's, since @v no
 * longer says which was meant. @before is rnfs_get_unanswered()'s. */
static bool nfs_again(struct rnfs_ctx *ctx, nfs_sync_scratch_t *s,
      unsigned before, const cloud_sync_version_t *v)
{
   return rnfs_get_unanswered(ctx) != before && !(v && v->refused)
      && nfs_back(ctx, s);
}

/* Removes an upload's temporary file */
static void nfs_drop_tmp(struct rnfs_ctx *ctx, nfs_sync_scratch_t *s,
      const char *path)
{
   if (     rnfs_unlink(ctx, path) == 0
         || rnfs_get_status(ctx) == RNFS_STATUS_NOENT)
   {
      s->upload.left = false;
      if (string_is_equal(s->sent.path, path))
         cloud_sync_sent_clear(&s->sent, nfs_set.sent_note);
   }
}

/* @a/@b into @s; false when it does not fit, so a truncated name is
 * never used. */
static bool nfs_sync_join(char *s, size_t len, const char *a, const char *b)
{
   size_t _len = strlcpy(s, a, len);
   if (_len + 1 >= len)
      return false;
   s[_len++] = '/';
   while (*b == '/')
      b++;
   return strlcpy(s + _len, b, len - _len) < len - _len;
}

static bool nfs_sync_suffix(char *s, size_t len, const char *a,
      const char *suffix)
{
   size_t _len = strlcpy(s, a, len);
   return _len < len && strlcpy(s + _len, suffix, len - _len) < len - _len;
}

/* Makes each missing directory along @buf, which is edited in place
 * while it runs and left as it was. A directory another client makes
 * between the lookup and MKDIR is accepted. */
static bool nfs_sync_mkdirs(struct rnfs_ctx *ctx, char *buf)
{
   char *p;
   for (p = buf; ; p++)
   {
      struct rnfs_stat st;
      char saved;
      bool ok = true;

      if (*p != '/' && *p != '\0')
         continue;
      saved = *p;
      *p    = '\0';
      if (buf[0])
      {
         if (rnfs_stat(ctx, buf, &st) == 0)
            ok = st.is_dir != 0;
         else if (rnfs_get_status(ctx) == RNFS_STATUS_NOENT)
            ok = rnfs_mkdir(ctx, buf) == 0
               || (rnfs_stat(ctx, buf, &st) == 0 && st.is_dir);
         else
            ok = false;
         if (!ok)
            RARCH_ERR(NFSPFX "Could not make directory '%s': %s\n",
                  buf, rnfs_get_error(ctx));
      }
      *p = saved;
      if (!ok)
         return false;
      if (!saved)
         break;
   }
   return true;
}

/* Makes the directory @remote goes in, which was not there: in one that is,
 * more often than not. */
static bool nfs_sync_parent_dir(struct rnfs_ctx *ctx, const char *remote,
      char *dir, size_t len)
{
   char *slash;

   if (strlcpy(dir, remote, len) >= len)
      return false;
   if (!(slash = strrchr(dir, '/')))
      return true;
   *slash = '\0';
   if (     rnfs_mkdir(ctx, dir) == 0
         || rnfs_get_status(ctx) == RNFS_STATUS_EXIST)
      return true;
   if (rnfs_get_status(ctx) != RNFS_STATUS_NOENT)
      return false;
   return nfs_sync_mkdirs(ctx, dir);
}

/* <remote>-<yymmdd-hhmmss> into @s, for the copy a non-destructive
 * replace or delete keeps. Its length, or 0 when it does not fit with a
 * number after it. */
static size_t nfs_sync_backup_base(char *s, size_t len, const char *remote)
{
   char      ts[24];
   struct tm tm_buf;
   time_t    t;
   size_t    _len;

   time(&t);
   rtime_localtime(&t, &tm_buf);
   if (!strftime(ts, sizeof(ts), "-%y%m%d-%H%M%S", &tm_buf))
      return 0;
   if (     (_len = strlcpy(s, remote, len)) >= len
         || (_len += strlcpy(s + _len, ts, len - _len)) + 3 > len)
      return 0;
   return _len;
}

/* The @n'th name within the second: as it is, then -2 and up */
static void nfs_sync_backup_number(char *s, size_t _len, unsigned n)
{
   if (n < 2)
      return;
   s[_len]     = '-';
   s[_len + 1] = (char)('0' + n);
   s[_len + 2] = '\0';
}

/* A free name for the copy of @remote. False when none is free or the
 * server does not answer. */
static bool nfs_sync_backup_name(struct rnfs_ctx *ctx, char *s, size_t len,
      const char *remote)
{
   size_t   _len = nfs_sync_backup_base(s, len, remote);
   unsigned n;
   for (n = 1; _len && n <= CLOUD_SYNC_BACKUP_NAMES; n++)
   {
      struct rnfs_stat st;
      nfs_sync_backup_number(s, _len, n);
      if (rnfs_stat(ctx, s, &st) != 0)
         return rnfs_get_status(ctx) == RNFS_STATUS_NOENT;
   }
   return false;
}

/* A link of @from as @to: 1 when made, 0 when there are no links to be
 * had, -1 when the name is taken or the server does not say. */
static int nfs_sync_link(struct rnfs_ctx *ctx, nfs_sync_scratch_t *s,
      const char *from, const char *to)
{
   if (s->no_links)
      return 0;
   if (rnfs_link(ctx, from, to) == 0)
      return 1;
   switch (rnfs_get_status(ctx))
   {
      case RNFS_STATUS_EXIST:
      case RNFS_STATUS_NOENT:
      case RNFS_STATUS_NONE:
         return -1;
   }
   /* Not asked again in this sync */
   RARCH_DBG(NFSPFX "No hard links here: %s\n", rnfs_get_error(ctx));
   s->no_links = true;
   return 0;
}

/* The file at s->remote under the name of its copy as well, s->backup:
 * it is there all along until the new one replaces it. As
 * nfs_sync_link(). */
static int nfs_sync_link_backup(struct rnfs_ctx *ctx, nfs_sync_scratch_t *s)
{
   size_t   _len = nfs_sync_backup_base(s->backup, sizeof(s->backup), s->remote);
   unsigned n;
   for (n = 1; _len && n <= CLOUD_SYNC_BACKUP_NAMES; n++)
   {
      int rc;
      nfs_sync_backup_number(s->backup, _len, n);
      if (     (rc = nfs_sync_link(ctx, s, s->remote, s->backup)) >= 0
            || rnfs_get_status(ctx) != RNFS_STATUS_EXIST)
         return rc;
   }
   return -1;
}

/* s->tmp as s->remote, where there is to be none. As nfs_sync_link(). */
static int nfs_sync_place_new(struct rnfs_ctx *ctx, nfs_sync_scratch_t *s)
{
   int rc = s->no_links ? 1 : rnfs_place_new(ctx, s->tmp, s->remote);
   if (rc == 0)
      s->upload.left = false;
   else if (rc < 0)
      return -1;
   else
   {
      if (rc == 1 && (rc = nfs_sync_link(ctx, s, s->tmp, s->remote)) <= 0)
         return rc;
      nfs_drop_tmp(ctx, s, s->tmp);
   }
   return 1;
}

static bool nfs_sync_begin(cloud_sync_complete_handler_t cb,
      void *user_data)
{
   const char         *server   = nfs_set.server;
   const char         *export_path = nfs_set.export_path;
   const char         *subdir   = nfs_set.subdir;
   nfs_sync_scratch_t *s        = NULL;
   struct rnfs_ctx    *ctx      = NULL;
   size_t              _len     = 0;
   cloud_sync_lost_t   l;

   if (string_is_empty(server) || string_is_empty(export_path))
   {
      RARCH_ERR(NFSPFX "Server address and export must be configured\n");
      goto fail;
   }
   network_init();
   if (     !(s   = (nfs_sync_scratch_t*)malloc(sizeof(*s)))
         || !(ctx = rnfs_new()))
      goto fail;

   rnfs_set_timeout(ctx, nfs_set.timeout);
   rnfs_set_ports(ctx, (uint16_t)nfs_set.port,
         (uint16_t)nfs_set.mount_port);
   rnfs_set_version(ctx, nfs_set.version);
   /* Files are read whole, in pieces of the size that is wanted */
   rnfs_set_readahead(ctx, 0);

   /* <subdir>/cloud_sync with no empty components: leading,
    * trailing and repeated slashes in the setting are dropped */
   for (; subdir && *subdir; subdir++)
   {
      if (*subdir == '/' && (!_len || s->base[_len - 1] == '/'))
         continue;
      if (_len + 1 >= sizeof(s->base))
         break;
      s->base[_len++] = *subdir;
   }
   if (_len && s->base[_len - 1] != '/')
      s->base[_len++] = '/';
   if (     (subdir && *subdir)
         || strlcpy(s->base + _len, "cloud_sync", sizeof(s->base) - _len)
            >= sizeof(s->base) - _len)
   {
      RARCH_ERR(NFSPFX "NFS subdirectory is too long\n");
      goto fail;
   }
   cloud_sync_lost_init(&l, false);
   for (;;)
   {
      enum cloud_sync_lost_how how = CLOUD_SYNC_LOST_TOLD;
      unsigned before              = rnfs_get_unanswered(ctx);
      RARCH_LOG(NFSPFX "Connecting to %s:%s\n", server, export_path);
      if (rnfs_connect(ctx, server, export_path) != 0)
      {
         RARCH_ERR(NFSPFX "Connect failed: %s\n", rnfs_get_error(ctx));
         if (rnfs_get_status(ctx) == RNFS_STATUS_NONE)
            how = CLOUD_SYNC_LOST_OFF;
      }
      else
      {
         struct rnfs_stat st;
         strlcpy(s->dir, s->base, sizeof(s->dir));
         if (     (rnfs_stat(ctx, s->base, &st) == 0 && st.is_dir)
               || (rnfs_get_status(ctx) == RNFS_STATUS_NOENT
                  && nfs_sync_mkdirs(ctx, s->dir)))
            break;
         RARCH_ERR(NFSPFX "No directory '%s': %s\n",
               s->base, rnfs_get_error(ctx));
      }
      /* and after that one that cannot be connected to counts too */
      if (rnfs_get_unanswered(ctx) != before)
         how = l.tries ? CLOUD_SYNC_LOST_OFF : CLOUD_SYNC_LOST_CUT;
      if (     how != CLOUD_SYNC_LOST_TOLD
            && cloud_sync_lost_silent(&l, nfs_set.timeout))
         how = CLOUD_SYNC_LOST_SILENT;
      if (!cloud_sync_lost_again(&l, how))
         goto fail;
      RARCH_WARN(NFSPFX "Connection lost, connecting again\n");
   }
   cloud_sync_server_is(CLOUD_SYNC_SERVER_OK);

   s->no_links = false;
   s->no_same  = false;
   s->locked   = false;
   s->gone     = false;
   s->lock_unsure = false;
   s->lock_left   = false;
   cloud_sync_tmp_init(&s->upload);
   cloud_sync_sent_read(&s->sent, nfs_set.sent_note);
   if (cloud_sync_tmp_noted(&s->upload, nfs_set.note))
   {
      if (string_is_equal(s->sent.path, s->upload.path))
         s->upload.left = false;
      else
         nfs_drop_tmp(ctx, s, s->upload.path);
      cloud_sync_tmp_settle(&s->upload, nfs_set.note);
   }
   if (cloud_sync_lock_noted(nfs_set.lock_note, s->lock, sizeof(s->lock)))
      rnfs_rmdir(ctx, s->lock);

   nfs_st.ctx = ctx;
   nfs_st.s   = s;
   RARCH_LOG(NFSPFX "Connected successfully\n");
   cb(user_data, NULL, true, NULL);
   return true;

fail:
   if (ctx)
      rnfs_free(ctx);
   free(s);
   cb(user_data, NULL, false, NULL);
   return true;
}

static bool nfs_sync_end(cloud_sync_complete_handler_t cb, void *user_data)
{
   /* The save is no longer to be sent */
   if (     nfs_st.ctx && nfs_st.s && !nfs_st.s->gone
         && *nfs_st.s->sent.path && !nfs_st.s->sent.used)
      nfs_drop_tmp(nfs_st.ctx, nfs_st.s, nfs_st.s->sent.path);
   if (nfs_st.ctx)
      rnfs_free(nfs_st.ctx);
   if (nfs_st.s)
      cloud_sync_tmp_settle(&nfs_st.s->upload, nfs_set.note);
   free(nfs_st.s);
   nfs_st.ctx = NULL;
   nfs_st.s   = NULL;
   cb(user_data, NULL, true, NULL);
   return true;
}

/* The MD5 of what went over, for the caller to have */
static void nfs_version_hashed(cloud_sync_version_t *v, MD5_CTX *md5)
{
   unsigned char digest[16];
   if (!v)
      return;
   MD5_Final(digest, md5);
   cloud_sync_md5_hex(v->md5, digest);
}

/* Whether the file at @path, @st, is the one of @v: 1 or 0, or -1 when that
 * cannot be told. */
static int nfs_is_version(struct rnfs_ctx *ctx, uint8_t *buf, size_t len,
      const char *path, const struct rnfs_stat *st,
      const cloud_sync_version_t *v)
{
   MD5_CTX           md5;
   unsigned char     digest[16];
   char              hex[33];
   int64_t           count = 0;
   const uint8_t    *data;
   size_t            got;
   uint64_t          left;
   struct rnfs_stat  now;
   struct rnfs_file *remote;

   if (cloud_sync_stat_same(v, st->size, st->mtime, st->mtime_nsec))
      return 1;
   if (!(remote = rnfs_open_read(ctx, path, &now, &data, &got)))
   {
      RARCH_ERR(NFSPFX "Open '%s' failed: %s\n", path, rnfs_get_error(ctx));
      return -1;
   }
   MD5_Init(&md5);
   if (got > now.size)
      got = (size_t)now.size;
   if (got)
      MD5_Update(&md5, data, (unsigned long)got);
   /* Its end is known, and not asked for */
   for (left = now.size - got; left; left -= (uint64_t)count)
   {
      if ((count = rnfs_read(ctx, remote, buf,
                  left < len ? (size_t)left : len)) <= 0)
         break;
      MD5_Update(&md5, buf, (unsigned long)count);
   }
   if (count < 0)
      RARCH_ERR(NFSPFX "Read '%s' failed: %s\n", path, rnfs_get_error(ctx));
   rnfs_close(ctx, remote);
   if (count < 0)
      return -1;
   MD5_Final(digest, &md5);
   cloud_sync_md5_hex(hex, digest);
   return !strncmp(v->etag, hex, 32);
}

/* The file there is another than the one meant, or there is one, or none */
static void nfs_refuse(cloud_sync_version_t *v, const char *path)
{
   RARCH_LOG(NFSPFX "'%s' is not the one the manifest has\n", path);
   v->known   = false;
   v->etag[0] = '\0';
   v->refused = true;
}

static int nfs_lock_make(const char *path)
{
   if (path == nfs_st.s->lock)
      nfs_st.s->locked_at = cpu_features_get_time_usec();
   if (rnfs_mkdir(nfs_st.ctx, path) == 0)
      return 1;
   if (path == nfs_st.s->lock && rnfs_get_status(nfs_st.ctx) == RNFS_STATUS_NONE)
      nfs_st.s->lock_unsure = true;
   return rnfs_get_status(nfs_st.ctx) == RNFS_STATUS_EXIST ? -1 : 0;
}

static void nfs_lock_remove(const char *path)
{
   /* once more without an answer: left there it is in the way of all */
   cloud_sync_lost_t l;
   cloud_sync_lost_init(&l, true);
   if (     rnfs_rmdir(nfs_st.ctx, path) == 0
         || rnfs_get_status(nfs_st.ctx) != RNFS_STATUS_NONE)
      return;
   if (     !cloud_sync_lost_silent(&l, nfs_set.timeout)
         && (  rnfs_rmdir(nfs_st.ctx, path) == 0
            || rnfs_get_status(nfs_st.ctx) != RNFS_STATUS_NONE))
      return;
   /* or for nfs_back() to do */
   if (path == nfs_st.s->lock)
      nfs_st.s->lock_left = true;
}

static bool nfs_lock_made(const char *path, uint64_t *when)
{
   struct rnfs_stat st;
   if (rnfs_stat(nfs_st.ctx, path, &st) != 0)
      return false;
   *when = st.mtime;
   return true;
}

static const cloud_sync_lock_t nfs_lock_dirs = {
   nfs_lock_make, nfs_lock_remove, nfs_lock_made
};

/* False when another device has it, and does not let go, or there is no
 * answer */
static bool nfs_lock(nfs_sync_scratch_t *s)
{
   int  rc   = 0;
   bool ours = s->lock_unsure;
   s->lock_unsure = false;
   if (cloud_sync_lock_path(s->lock, sizeof(s->lock), s->remote))
      rc  = cloud_sync_lock(&nfs_lock_dirs, &s->upload, s->lock,
            s->backup, sizeof(s->backup), ours);
   if (s->lock_unsure)
      return false;
   if (rc < 0)
      RARCH_ERR(NFSPFX "Another device is at '%s'\n", s->remote);
   if ((s->locked = rc > 0))
      cloud_sync_lock_note(nfs_set.lock_note, s->lock);
   return rc >= 0;
}

static void nfs_unlock(nfs_sync_scratch_t *s)
{
   if (s->locked)
   {
      /* First: a note without a lock could come to be of another's */
      filestream_delete(nfs_set.lock_note);
      nfs_lock_remove(s->lock);
   }
   s->locked = false;
}

/* s->tmp in the place of s->remote, or with no @replace nothing, if that is
 * still @st; with @keep, that as a copy beside it. As rnfs_replace_same(). */
static int nfs_if_same(struct rnfs_ctx *ctx, nfs_sync_scratch_t *s,
      const struct rnfs_stat *st, bool replace, bool keep)
{
   unsigned n;
   int      rc   = 1;
   size_t   _len = keep ? nfs_sync_backup_base(s->backup, sizeof(s->backup),
         s->remote) : 1;
   if (s->no_same || (replace && keep && s->no_links))
      return 1;
   if (!_len || !cloud_sync_lock_path(s->lock, sizeof(s->lock), s->remote))
      return 1;
   for (n = 1; n <= CLOUD_SYNC_BACKUP_NAMES; n++)
   {
      struct rnfs_stat there;
      if (keep)
         nfs_sync_backup_number(s->backup, _len, n);
      /* the rename to it would replace one of that name */
      if (keep && !replace && rnfs_stat(ctx, s->backup, &there) == 0)
         continue;
      rc = replace
         ? rnfs_replace_same(ctx, s->tmp, s->remote, keep ? s->backup : NULL,
               s->lock, st)
         : rnfs_remove_same(ctx, s->remote, keep ? s->backup : NULL,
               s->lock, st);
      if (rc > 0)
         s->no_same = true;
      else if (rc < 0 && rnfs_get_status(ctx) == RNFS_STATUS_NONE)
         s->lock_unsure = true;
      /* another device's, which is waited for as any lock is */
      else if (rc < 0 && rnfs_get_status(ctx) == RNFS_STATUS_LOCKED)
         return 1;
      if (rc >= 0 || !keep || rnfs_get_status(ctx) != RNFS_STATUS_EXIST)
         return rc;
   }
   return -1;
}

/* One try at it, @part going on from where it is, at @to. *@none where
 * the server answered that the file is not there. */
static bool nfs_read_once(const char *path, const char *to,
      cloud_sync_version_t *version, cloud_sync_part_t *part, bool *none)
{
   nfs_sync_scratch_t *s      = nfs_st.s;
   struct rnfs_ctx    *ctx    = nfs_st.ctx;
   struct rnfs_file   *remote = NULL;
   uint8_t            *buf    = NULL;
   uint8_t            *into;
   const uint8_t      *data;
   size_t              len;
   size_t              chunk;
   bool                ok     = true;
   struct rnfs_stat    st;

   if (!(remote = rnfs_open_read(ctx, s->remote, &st, &data, &len)))
   {
      if (rnfs_get_status(ctx) == RNFS_STATUS_NOENT)
      {
         if (version)
            version->known = true;
         *none = true;
         return true;
      }
      RARCH_ERR(NFSPFX "Open '%s' failed: %s\n",
            s->remote, rnfs_get_error(ctx));
      return false;
   }
   if (!cloud_sync_part_begin(part, to, version, st.size, st.mtime, st.mtime_nsec))
   {
      RARCH_ERR(NFSPFX "Could not create '%s'\n", to);
      rnfs_close(ctx, remote);
      return false;
   }
   if (part->at)
   {
      RARCH_LOG(NFSPFX "'%s' goes on from %u of %u bytes\n", path,
            (unsigned)part->at, (unsigned)part->size);
      if (rnfs_seek(ctx, remote, (int64_t)part->at, SEEK_SET) < 0)
         ok = false;
   }
   else if (len)
      ok = cloud_sync_part_add(part, data, len > st.size ? (size_t)st.size : len);
   /* A large one goes on in pieces that take several requests, for them to
    * be under way together */
   into  = s->io;
   chunk = sizeof(s->io);
   if (ok && !part->cut && st.size - part->at > chunk)
   {
      size_t large = st.size - part->at < NFS_READ_CHUNK
         ? (size_t)(st.size - part->at) : NFS_READ_CHUNK;
      if ((buf = (uint8_t*)malloc(large)))
      {
         into  = buf;
         chunk = large;
      }
   }
   while (ok && part->at < st.size)
   {
      int64_t count = rnfs_read(ctx, remote, into,
            st.size - part->at < chunk ? (size_t)(st.size - part->at) : chunk);
      if (count < 0)
         RARCH_ERR(NFSPFX "Read '%s' failed: %s\n",
               s->remote, rnfs_get_error(ctx));
      else if (!count)
         RARCH_ERR(NFSPFX "'%s' ended before its end\n", s->remote);
      ok = count > 0 && cloud_sync_part_add(part, into, (size_t)count);
   }
   free(buf);
   rnfs_close(ctx, remote);
   if (part->bad)
      RARCH_ERR(NFSPFX "Could not write '%s'\n", to);
   if (ok && version)
   {
      nfs_version_hashed(version, &part->md5);
      cloud_sync_stat_version(version, st.size, st.mtime, st.mtime_nsec);
   }
   return ok;
}

/* The local file is replaced only by a complete download: it is
 * written beside it and renamed over it, so a failure at any point
 * leaves the local file as it was. One that is to keep what it gets has
 * a file for that already. Success with no file means the server answered
 * that the file is not there. */
static bool nfs_read(const char *path, const char *file,
      cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data)
{
   nfs_sync_scratch_t *s     = nfs_st.s;
   const char         *to    = file;
   RFILE              *local = NULL;
   bool                none  = false;
   bool                ok    = false;
   unsigned            tries = 0;
   cloud_sync_part_t   part;

   memset(&part, 0, sizeof(part));
   if (!version || !version->keep)
      to = s->local_tmp;
   if (     !nfs_sync_join(s->remote, sizeof(s->remote), s->base, path)
         || (to != file && !nfs_sync_suffix(s->local_tmp, sizeof(s->local_tmp),
               file, NFS_LOCAL_TMP_SUFFIX)))
   {
      RARCH_ERR(NFSPFX "Path too long for '%s'\n", path);
      s = NULL;
   }
   while (s && tries < 2 && !s->gone)
   {
      unsigned before = rnfs_get_unanswered(nfs_st.ctx);
      if (     (ok = nfs_read_once(path, to, version, &part, &none))
            || part.bad || !nfs_again(nfs_st.ctx, s, before, version))
         break;
      tries = cloud_sync_part_cut(&part, tries + 1);
   }
   if (!ok || none)
      cloud_sync_part_drop(&part, to, none ? NULL : version);
   else if (filestream_close(part.file) != 0)
   {
      filestream_delete(to);
      ok = false;
   }
   else if (to != file && filestream_rename(to, file) != 0)
   {
      RARCH_ERR(NFSPFX "Could not replace '%s'\n", file);
      filestream_delete(to);
      ok = false;
   }
   else
      ok = (local = filestream_open(file, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)) != NULL;
   cb(user_data, path, ok, local);
   return true;
}

/* The @size bytes of @local, from @at on, into @remote, read from the disk
 * to where they are sent from, and several pieces under way at a time. With
 * a @key what is there of the file at @path is noted as it goes: the server
 * answers a write once that is on its disk. False when that did not do, and
 * all since is to be written again. */
static bool nfs_write_ahead(struct rnfs_ctx *ctx, struct rnfs_file *remote,
      RFILE *local, uint64_t size, uint64_t at, const char *key,
      const char *path, MD5_CTX *md5)
{
   cloud_sync_sent_t *sent = &nfs_st.s->sent;
   uint64_t           left = size - at;
   cloud_sync_sent_begin(sent, at);
   while (left)
   {
      size_t   n  = left == (size_t)left ? (size_t)left : (size_t)1 << 30;
      uint8_t *to;
      if (n > sent->piece)
         n = sent->piece;
      if (key && left < size - at && cloud_sync_sent_due(sent, path, size - left))
      {
         if (rnfs_write_wait(ctx, remote) != 0)
            return false;
         cloud_sync_sent_note(sent, nfs_set.sent_note, key, path, size - left, md5);
      }
      to = rnfs_write_place(ctx, remote, &n);
      if (!to || filestream_read(local, to, (int64_t)n) != (int64_t)n)
         break;
      MD5_Update(md5, to, (unsigned long)n);
      if (rnfs_write_send(ctx, remote, n) != 0)
         break;
      left -= n;
   }
   return rnfs_write_wait(ctx, remote) == 0 && !left;
}

/* Writes @local to a new remote file at @path, and has what it is then in
 * @sent. A small one goes in one request, read into it from the disk,
 * where the server takes that; others through @buf. *@opened says whether
 * the file could be made. With a @key it is one that can be gone on with,
 * and may be. */
static bool nfs_write_file(struct rnfs_ctx *ctx, uint8_t *buf, size_t len,
      const char *path, const char *key, RFILE *local, MD5_CTX *md5, struct rnfs_stat *sent,
      bool *opened)
{
   struct rnfs_file *remote;
   uint8_t          *to;
   int64_t           size  = filestream_get_size(local);
   int64_t           count = 0;
   int               rc;
   bool              ok    = true;
   cloud_sync_sent_t *part = &nfs_st.s->sent;
   uint64_t          at    = 0;

   *opened = true;
   if (key && string_is_equal(part->path, path))
   {
      struct rnfs_stat st;
      bool same = part->at < (uint64_t)size
            && cloud_sync_sent_same(part, local, md5);
      if (     same
            && rnfs_stat(ctx, path, &st) == 0 && st.size >= part->at
            && (remote = rnfs_open(ctx, path, RNFS_O_WRONLY)))
      {
         /* what came after may be there in part */
         if (     rnfs_ftruncate(ctx, remote, part->at) == 0
               && rnfs_seek(ctx, remote, (int64_t)part->at, 0) >= 0)
         {
            at = part->at;
            RARCH_LOG(NFSPFX "'%s' goes on from %u of %u bytes\n", key,
                  (unsigned)at, (unsigned)size);
            goto write;
         }
         rnfs_close(ctx, remote);
      }
      if (same && rnfs_get_status(ctx) == RNFS_STATUS_NONE)
         return false;
      cloud_sync_sent_clear(part, nfs_set.sent_note);
   }
   MD5_Init(md5);
   if (filestream_seek(local, 0, RETRO_VFS_SEEK_POSITION_START) != 0)
      return false;
   if (     size >= 0 && size <= RNFS_PUT_MAX
         && (to = rnfs_put_begin(ctx, path, (size_t)size)))
   {
      if (filestream_read(local, to, size) != size)
         return false;
      MD5_Update(md5, to, (unsigned long)size);
      if ((rc = rnfs_put_end(ctx, sent)) == 0)
         return true;
      *opened = false;
      if (rc < 0)
         return false;
      /* not this server: as the large ones */
      MD5_Init(md5);
      if (filestream_seek(local, 0, RETRO_VFS_SEEK_POSITION_START) != 0)
         return false;
   }

   if (!(remote = rnfs_open(ctx, path,
               RNFS_O_WRONLY | RNFS_O_CREAT | RNFS_O_TRUNC)))
   {
      *opened = false;
      return false;
   }
   *opened = true;
write:
   if (size > 0 && !nfs_write_ahead(ctx, remote, local, (uint64_t)size, at,
            key, path, md5))
   {
      /* from its start, or where it is known to be, one after the other */
      at = key && string_is_equal(part->path, path)
         && cloud_sync_sent_same(part, local, md5) ? part->at : 0;
      if (!at)
         MD5_Init(md5);
      ok = rnfs_seek(ctx, remote, (int64_t)at, 0) >= 0
         && filestream_seek(local, (int64_t)at, RETRO_VFS_SEEK_POSITION_START) == 0;
   }
   else
      at = size > 0 ? (uint64_t)size : 0;
   while (ok && (count = filestream_read(local, buf, len)) > 0)
   {
      int64_t offset = 0;
      MD5_Update(md5, buf, (unsigned long)count);
      while (offset < count)
      {
         int64_t written = rnfs_write(ctx, remote, buf + offset,
               (size_t)(count - offset));
         if (written <= 0)
         {
            ok = false;
            break;
         }
         offset += written;
      }
      at += (uint64_t)count;
      if (ok && key && at < (uint64_t)size && cloud_sync_sent_due(part, path, at))
         cloud_sync_sent_note(part, nfs_set.sent_note, key, path, at, md5);
   }
   if (count < 0)
      ok = false;
   if ((rc = rnfs_close_stat(ctx, remote, sent)) < 0)
      ok = false;
   return ok && (rc == 0 || rnfs_stat(ctx, path, sent) == 0);
}

/* What is known of an upload that is taking the old file's place */
typedef struct
{
   struct rnfs_stat sent;   /* what the new file is */
   MD5_CTX md5;             /* of it */
   bool replacing;          /* it may be in place */
   bool absent;             /* there was none */
   bool moved;              /* the old one may be at s->backup */
} nfs_replace_t;

static bool nfs_stat_same(const struct rnfs_stat *a, const struct rnfs_stat *b)
{
   return a->size == b->size && a->mtime == b->mtime
      && a->mtime_nsec == b->mtime_nsec && a->is_dir == b->is_dir;
}

/* The new file is in place */
static void nfs_update_done(cloud_sync_version_t *version, nfs_replace_t *r)
{
   nfs_version_hashed(version, &r->md5);
   if (version)
      cloud_sync_stat_version(version, r->sent.size, r->sent.mtime,
            r->sent.mtime_nsec);
}

/* An upload that got no answer as it took the old file's place: how far
 * that got. True when it is in place: its own name is this sync's alone,
 * and nothing but the rename takes it away, or the save is a second name of
 * it. Else the export is put back to how it was, for all of it to be done
 * again. */
static bool nfs_update_landed(struct rnfs_ctx *ctx, nfs_sync_scratch_t *s,
      cloud_sync_version_t *version, nfs_replace_t *r)
{
   struct rnfs_stat st, there;
   int              rc;
   if (rnfs_stat(ctx, s->tmp, &st) != 0)
   {
      if (rnfs_get_status(ctx) != RNFS_STATUS_NOENT)
         return false;
      s->upload.left = false;
      nfs_update_done(version, r);
      return true;
   }
   rc = rnfs_stat(ctx, s->remote, &st);
   if (r->absent && rc == 0 && nfs_stat_same(&st, &r->sent))
   {
      nfs_drop_tmp(ctx, s, s->tmp);
      nfs_update_done(version, r);
      return true;
   }
   if (r->moved)
   {
      if (rc != 0 && rnfs_get_status(ctx) == RNFS_STATUS_NOENT)
         rnfs_rename(ctx, s->backup, s->remote);
   }
   /* a second name of the old one, or a copy that is the same */
   else if (rc == 0 && s->backup[0]
         && rnfs_stat(ctx, s->backup, &there) == 0 && nfs_stat_same(&st, &there))
      rnfs_unlink(ctx, s->backup);
   nfs_drop_tmp(ctx, s, s->tmp);
   return false;
}

/* The upload is written to a file beside <path> and renamed over it,
 * which RENAME does in one step. With destructive sync off the copy
 * being replaced is first given a backup name as well, by a hard link,
 * so that there is no moment without a file at <path>. One that is not
 * to be there yet is put there by a link too, which does not replace
 * another device's. Where the server makes no links, the old copy is
 * renamed instead, and put back if the final rename fails. Whenever the
 * server's answer is missing the upload fails rather than skip the
 * backup. */
static bool nfs_update_once(const char *path, RFILE *rfile,
      cloud_sync_version_t *version, nfs_replace_t *r)
{
   nfs_sync_scratch_t *s        = nfs_st.s;
   struct rnfs_ctx    *ctx      = nfs_st.ctx;
   const char         *key      = NULL;
   bool                opened;
   bool                ok;
   int                 linked    = 0;
   bool                known     = version && version->known;
   bool                looked;
   bool                keep_old  = !nfs_set.destructive
         && !string_is_equal(path, CLOUD_SYNC_SERVER_MANIFEST);
   struct rnfs_stat    st;

   if (filestream_get_size(rfile) > CLOUD_SYNC_SENT_LARGE)
   {
      key = path;
      /* One of another save, that did not get here: only one is noted */
      if (*s->sent.path && !string_is_equal(s->sent.key, key))
         nfs_drop_tmp(ctx, s, s->sent.path);
      s->sent.used = true;
   }
   if (     !nfs_sync_join(s->remote, sizeof(s->remote), s->base, path)
         || !cloud_sync_tmp_path(&s->upload, s->tmp, sizeof(s->tmp),
               s->remote))
   {
      RARCH_ERR(NFSPFX "Path too long for '%s'\n", path);
      return false;
   }
   if (key && *s->sent.path && string_is_equal(s->sent.key, key))
      strlcpy(s->tmp, s->sent.path, sizeof(s->tmp));
   /* One that could not be removed: once more, while it is still noted.
    * It is not written over: it can be a save's other name. */
   if (s->upload.left && !string_is_equal(s->upload.path, s->sent.path))
      nfs_drop_tmp(ctx, s, s->upload.path);
   if (     s->upload.left && string_is_equal(s->upload.path, s->tmp)
         && !string_is_equal(s->tmp, s->sent.path))
   {
      RARCH_ERR(NFSPFX "Could not remove '%s': %s\n",
            s->tmp, rnfs_get_error(ctx));
      return false;
   }
   cloud_sync_tmp_note(&s->upload, nfs_set.note, s->tmp);

   ok = nfs_write_file(ctx, s->io, sizeof(s->io), s->tmp, key, rfile, &r->md5,
         &r->sent, &opened);
   /* Its directory is there more often than not, and is not asked for
    * before */
   if (!ok && !opened && rnfs_get_status(ctx) == RNFS_STATUS_NOENT)
      ok = nfs_sync_parent_dir(ctx, s->remote, s->dir, sizeof(s->dir))
         && nfs_write_file(ctx, s->io, sizeof(s->io), s->tmp, key, rfile, &r->md5,
         &r->sent, &opened);
   if (!ok)
   {
      RARCH_ERR(NFSPFX "Write '%s' failed: %s\n",
            s->tmp, rnfs_get_error(ctx));
      /* What is there is gone on with */
      if (     rnfs_get_status(ctx) == RNFS_STATUS_NONE
            && string_is_equal(s->tmp, s->sent.path))
         return false;
      goto fail;
   }
   if (key)
      cloud_sync_sent_clear(&s->sent, nfs_set.sent_note);

   /* As it will be once renamed */
   if (r->sent.size != (uint64_t)filestream_tell(rfile))
   {
      RARCH_ERR(NFSPFX "'%s' is not as it was written\n", s->tmp);
      goto fail;
   }

   s->backup[0] = '\0';
   r->replacing = true;
again:
   /* Over NFSv4 the server looks again as it replaces it. Else there is a
    * lock, but for one that is not to be there yet: the link then replaces
    * nothing. */
   if (     (keep_old || known) && !(known && !*version->etag)
         && !s->locked
         && (rnfs_get_version(ctx) != 4 || s->no_same || (keep_old && s->no_links))
         && !nfs_lock(s))
      goto fail;

   /* That there is none the link finds out itself */
   looked    = !(known && !*version->etag) || s->no_links;
   r->absent = !looked;
   if (looked && (keep_old || known))
   {
      if (rnfs_stat(ctx, s->remote, &st) == 0)
      {
         if (known)
         {
            int is = *version->etag ? nfs_is_version(ctx, s->io,
                  sizeof(s->io), s->remote, &st, version) : 0;
            if (!is)
               nfs_refuse(version, s->remote);
            if (is != 1)
               goto fail;
         }
         if (!s->locked)
         {
            int rc = nfs_if_same(ctx, s, &st, true, keep_old);
            if (rc == 0)
            {
               s->upload.left = false;
               goto placed;
            }
            if (rc < 0)
            {
               uint32_t status = rnfs_get_status(ctx);
               RARCH_ERR(NFSPFX "Could not replace '%s': %s\n",
                     s->remote, rnfs_get_error(ctx));
               /* Another device has been there since */
               if (known && (status == RNFS_STATUS_NOT_SAME
                        || status == RNFS_STATUS_NOENT))
                  nfs_refuse(version, s->remote);
               goto fail;
            }
            /* Not here: with a lock, and what it is by then */
            if (!nfs_lock(s))
               goto fail;
            if (s->locked)
               goto again;
         }
         if (keep_old && !(linked = nfs_sync_link_backup(ctx, s)))
         {
            if (     !nfs_sync_backup_name(ctx, s->backup, sizeof(s->backup),
                        s->remote)
                  || !(r->moved = true)
                  || rnfs_rename(ctx, s->remote, s->backup) != 0)
            {
               RARCH_ERR(NFSPFX "Could not keep the old '%s': %s\n",
                     s->remote, rnfs_get_error(ctx));
               goto fail;
            }
         }
         if (linked < 0)
         {
            RARCH_ERR(NFSPFX "Could not keep the old '%s': %s\n",
                  s->remote, rnfs_get_error(ctx));
            goto fail;
         }
      }
      else if (rnfs_get_status(ctx) != RNFS_STATUS_NOENT)
      {
         RARCH_ERR(NFSPFX "Stat '%s' failed: %s\n",
               s->remote, rnfs_get_error(ctx));
         goto fail;
      }
      else if (known && *version->etag)
      {
         nfs_refuse(version, s->remote);
         goto fail;
      }
      else
         r->absent = true;
   }

   if (r->absent && (linked = nfs_sync_place_new(ctx, s)))
   {
      if (linked < 0)
      {
         RARCH_ERR(NFSPFX "Could not link '%s' as '%s': %s\n",
               s->tmp, s->remote, rnfs_get_error(ctx));
         /* Another device's is there since */
         if (known && rnfs_get_status(ctx) == RNFS_STATUS_EXIST)
            nfs_refuse(version, s->remote);
         goto fail;
      }
   }
   else if (!looked)
      goto again;
   else if (rnfs_rename(ctx, s->tmp, s->remote) != 0)
   {
      RARCH_ERR(NFSPFX "Rename '%s' -> '%s' failed: %s\n",
            s->tmp, s->remote, rnfs_get_error(ctx));
      /* The old one's own name again, or no longer a second one. That
       * only after the server said no: a rename it did not answer may
       * have been made, and then this is the one copy. */
      if (rnfs_get_status(ctx) == RNFS_STATUS_NONE)
         goto fail;
      if (r->moved)
         rnfs_rename(ctx, s->backup, s->remote);
      else if (linked > 0)
         rnfs_unlink(ctx, s->backup);
      goto fail;
   }
   else
      s->upload.left = false;
placed:
   nfs_unlock(s);
   nfs_update_done(version, r);
   return true;

fail:
   /* Without an answer the upload's file is what tells how far that got */
   if (r->replacing && rnfs_get_status(ctx) != RNFS_STATUS_NONE)
      r->replacing = false;
   nfs_unlock(s);
   if (!r->replacing)
      nfs_drop_tmp(ctx, s, s->tmp);
   return false;
}

static bool nfs_update(const char *path, RFILE *rfile,
      cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data)
{
   nfs_sync_scratch_t *s   = nfs_st.s;
   struct rnfs_ctx    *ctx = nfs_st.ctx;
   bool                ok  = false;
   unsigned            tries;
   s->lock_unsure = false;
   s->sent.cut    = false;
   s->sent.from   = s->sent.at;
   for (tries = 0; tries < 2 && !s->gone; tries = cloud_sync_sent_cut(&s->sent, tries + 1))
   {
      nfs_replace_t r;
      unsigned      before = rnfs_get_unanswered(ctx);
      bool          again  = false;
      memset(&r, 0, sizeof(r));
      if (!(ok = nfs_update_once(path, rfile, version, &r)))
      {
         again = nfs_again(ctx, s, before, version);
         if (r.replacing && !s->gone)
            ok = nfs_update_landed(ctx, s, version, &r);
      }
      /* its other name, when that got no answer */
      if (ok && s->upload.left && rnfs_get_unanswered(ctx) != before)
         nfs_drop_tmp(ctx, s, s->tmp);
      if (ok || !again)
         break;
   }
   if (s->lock_left && !s->gone)
      nfs_back(ctx, s);
   /* The next sync is to go on with it: the others have another name */
   if (!ok && *s->sent.path && string_is_equal(s->sent.path, s->upload.path))
   {
      s->upload.left = false;
      cloud_sync_tmp_settle(&s->upload, nfs_set.note);
      cloud_sync_tmp_init(&s->upload);
   }
   cb(user_data, path, ok, rfile);
   return true;
}

/* A file the server answers is not there counts as removed. With
 * destructive sync off the file is renamed to a backup name instead. */
static bool nfs_free_once(const char *path, cloud_sync_version_t *version)
{
   nfs_sync_scratch_t *s        = nfs_st.s;
   struct rnfs_ctx    *ctx      = nfs_st.ctx;
   bool                check    = version && version->known && *version->etag;
   struct rnfs_stat    st;
   int                 rc       = 0;

   if (!nfs_sync_join(s->remote, sizeof(s->remote), s->base, path))
   {
      RARCH_ERR(NFSPFX "Path too long for '%s'\n", path);
      return false;
   }
again:
   if (     check && !s->locked && (rnfs_get_version(ctx) != 4 || s->no_same)
         && !nfs_lock(s))
   {
      return false;
   }
   if (check || !nfs_set.destructive)
      rc = rnfs_stat(ctx, s->remote, &st);
   if (rc == 0 && check)
   {
      int is = nfs_is_version(ctx, s->io, sizeof(s->io), s->remote,
            &st, version);
      if (is != 1)
      {
         if (!is)
            nfs_refuse(version, s->remote);
         nfs_unlock(s);
         return false;
      }
      if (!s->locked && !s->no_same)
      {
         rc = nfs_if_same(ctx, s, &st, false, !nfs_set.destructive);
         if (rc > 0)
         {
            /* Not here: with a lock, and what it is by then */
            if (!nfs_lock(s))
            {
               return false;
            }
            rc = 0;
            if (s->locked)
               goto again;
         }
         else
         {
            if (rc < 0 && rnfs_get_status(ctx) == RNFS_STATUS_NOT_SAME)
               nfs_refuse(version, s->remote);
            goto done;
         }
      }
   }
   if (rc == 0)
   {
      if (nfs_set.destructive)
         rc = rnfs_unlink(ctx, s->remote);
      else
         rc = nfs_sync_backup_name(ctx, s->backup, sizeof(s->backup), s->remote)
            ? rnfs_rename(ctx, s->remote, s->backup) : -1;
   }
done:
   if (rc != 0 && rnfs_get_status(ctx) == RNFS_STATUS_NOENT)
      rc = 0;
   nfs_unlock(s);
   if (rc != 0)
      RARCH_ERR(NFSPFX "Could not remove '%s': %s\n",
            s->remote, rnfs_get_error(ctx));
   return rc == 0;
}

static bool nfs_free(const char *path,
      cloud_sync_version_t *version, cloud_sync_complete_handler_t cb,
      void *user_data)
{
   nfs_sync_scratch_t *s  = nfs_st.s;
   bool                ok = false;
   unsigned            tries;
   s->lock_unsure = false;
   for (tries = 0; tries < 2 && !s->gone; tries++)
   {
      unsigned before = rnfs_get_unanswered(nfs_st.ctx);
      if (     (ok = nfs_free_once(path, version))
            || !nfs_again(nfs_st.ctx, s, before, version))
         break;
   }
   if (s->lock_left && !s->gone)
      nfs_back(nfs_st.ctx, s);
   cb(user_data, path, ok, NULL);
   return true;
}

/* One more directory for nfs_list() to read, relative and ending in a
 * slash. */
static bool nfs_list_push(char ***dirs, size_t *count, size_t *cap, const char *dir)
{
   if (*count == *cap)
   {
      size_t  n    = *cap ? *cap * 2 : 16;
      char  **more = n <= NFS_LIST_DIRS ? (char**)realloc(*dirs, n * sizeof(*more)) : NULL;
      if (!more)
         return false;
      *dirs = more;
      *cap  = n;
   }
   if (!((*dirs)[*count] = strdup(dir)))
      return false;
   (*count)++;
   return true;
}

/* A walk of the export's directories under the sync's own, for the files
 * in them: the manifest, the copies kept of files replaced or deleted
 * and what an upload has not finished are none of the sync's. */
static bool nfs_list_once(const char *file, RFILE **list)
{
   nfs_sync_scratch_t *s     = nfs_st.s;
   struct rnfs_ctx    *ctx   = nfs_st.ctx;
   char              **dirs  = NULL;
   size_t              count = 0, cap = 0, at;
   RFILE              *out   = filestream_open(file, RETRO_VFS_FILE_ACCESS_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   bool                ok    = out && nfs_list_push(&dirs, &count, &cap, "");

   for (at = 0; ok && at < count; at++)
   {
      struct rnfs_dir          *dir;
      const struct rnfs_dirent *ent;
      size_t                    _len;

      /* s->remote is the directory, s->tmp an entry's name relative to
       * the sync's */
      if (!nfs_sync_join(s->remote, sizeof(s->remote), s->base, dirs[at]))
      {
         ok = false;
         break;
      }
      _len = strlen(s->remote);
      while (_len > 1 && s->remote[_len - 1] == '/')
         s->remote[--_len] = '\0';
      if (!(dir = rnfs_opendir(ctx, s->remote)))
      {
         /* No directory of the sync's yet: no files */
         if (!at && rnfs_get_status(ctx) == RNFS_STATUS_NOENT)
            break;
         RARCH_ERR(NFSPFX "Could not list '%s': %s\n", s->remote, rnfs_get_error(ctx));
         ok = false;
         break;
      }
      while (ok && (ent = rnfs_readdir(ctx, dir)))
      {
         const char *name = ent->name;
         if (     !*name || string_is_equal(name, ".") || string_is_equal(name, "..")
               || strchr(name, '\t') || strchr(name, '\n'))
            continue;
         _len = strlcpy(s->tmp, dirs[at], sizeof(s->tmp));
         if (_len + strlen(name) + 2 >= sizeof(s->tmp))
            ok = false;
         else if (ent->st.is_dir && string_ends_with(name, CLOUD_SYNC_TMP_SUFFIX))
            continue; /* a lock */
         else if (ent->st.is_dir)
         {
            _len          += strlcpy(s->tmp + _len, name, sizeof(s->tmp) - _len);
            s->tmp[_len++] = '/';
            s->tmp[_len]   = '\0';
            ok             = nfs_list_push(&dirs, &count, &cap, s->tmp);
         }
         else if (     !(!at && string_is_equal(name, CLOUD_SYNC_SERVER_MANIFEST))
                    && !string_ends_with(name, CLOUD_SYNC_TMP_SUFFIX)
                    && !cloud_sync_backup_name(name))
         {
            _len          += strlcpy(s->tmp + _len, name, sizeof(s->tmp) - _len);
            s->tmp[_len++] = '\n';
            ok             = filestream_write(out, s->tmp, (int64_t)_len) == (int64_t)_len;
         }
      }
      /* No more, but not because that was all */
      if (ok && !rnfs_dir_ended(dir))
      {
         RARCH_ERR(NFSPFX "Could not list '%s': %s\n", s->remote, rnfs_get_error(ctx));
         ok = false;
      }
      rnfs_closedir(ctx, dir);
   }

   if (out)
   {
      int64_t len = filestream_tell(out);
      if (filestream_close(out) != 0)
         ok = false;
      if (ok && len > 0 && !(*list = filestream_open(file, RETRO_VFS_FILE_ACCESS_READ,
                  RETRO_VFS_FILE_ACCESS_HINT_NONE)))
         ok = false;
      if (!*list)
         filestream_delete(file);
   }
   for (at = 0; at < count; at++)
      free(dirs[at]);
   free(dirs);
   return ok;
}

static bool nfs_list(const char *file, cloud_sync_complete_handler_t cb,
      void *user_data)
{
   nfs_sync_scratch_t *s    = nfs_st.s;
   RFILE              *list = NULL;
   bool                ok   = false;
   unsigned            tries;
   for (tries = 0; tries < 2 && !s->gone; tries++)
   {
      unsigned before = rnfs_get_unanswered(nfs_st.ctx);
      if (     (ok = nfs_list_once(file, &list))
            || !nfs_again(nfs_st.ctx, s, before, NULL))
         break;
   }
   cb(user_data, NULL, ok, list);
   return true;
}

cloud_sync_driver_t cloud_sync_nfs = {
   nfs_sync_begin,
   nfs_sync_end,
   nfs_read,
   nfs_update,
   nfs_free,
   "nfs",
   CLOUD_SYNC_DRIVER_FLG_BLOCKING | CLOUD_SYNC_DRIVER_FLG_VERSIONS
      | CLOUD_SYNC_DRIVER_FLG_HASHES,
   nfs_sync_capture,
   nfs_list,
   16 /* they wait for one worker */
};
