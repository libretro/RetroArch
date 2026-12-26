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

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef HAVE_RETROSMB
#include <net/net_smb2_compat.h>
#else
#include <smb2/smb2.h>
#include <smb2/libsmb2.h>
#endif

#include <retro_miscellaneous.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>
#include <file/file_path.h>
#include <time/rtime.h>
#include <lrc_hash.h>

#include "../cloud_sync_driver.h"
#include "../cloud_sync_share.h"
#include "../../configuration.h"
#include "../../libretro-common/vfs/vfs_implementation_smb.h"
#include "../../verbosity.h"
#include <compat/strl.h>

#define SMBPFX "[SMB] "

/* ========== State ========== */

typedef struct
{
   struct smb2_context *ctx;
   char subdir[PATH_MAX_LENGTH];
   bool no_copy;   /* the server makes no copies */
} smb_sync_state_t;

static smb_sync_state_t smb_st = {0};

static cloud_sync_tmp_t smb_tmp;

/* The lock on the save being replaced or removed, while there is one */
static char smb_lock_path[PATH_MAX_LENGTH];
static bool smb_locked;
#ifdef SMB2_HAVE_MKDIR_HELD
static struct smb2fh *smb_lock_held;
#endif

/* The paths of an upload or a delete, off the stack */
static char smb_paths[3][PATH_MAX_LENGTH];

/* The settings, as cloud_sync_capture() found them. */
static struct
{
   char server[256];
   char share[256];
   char subdir[PATH_MAX_LENGTH];
   char note[PATH_MAX_LENGTH];  /* of smb_tmp */
   char user[128];
   char password[128];
   char workgroup[64];
   unsigned auth_mode;
   unsigned timeout;
   bool destructive;
} smb_set;

/* More directories than a sync's could hold is a share that leads in
 * circles */
#define SMB_LIST_DIRS 8192

/* ========== Helpers ========== */

/* Build an SMB-relative path: {subdir}/{path}.
 * libsmb2 paths must NOT have a leading '/'. */
static void smb_sync_build_path(char *dest, size_t dest_size,
      const char *subdir, const char *path)
{
   size_t _len = 0;

   dest[0] = '\0';

   if (subdir && *subdir)
   {
      _len = strlcpy(dest, subdir, dest_size);
      if (_len > 0 && _len < dest_size && dest[_len - 1] != '/')
      {
         dest[_len++] = '/';
         dest[_len  ] = '\0';
      }
   }

   if (path)
   {
      while (*path == '/')
         path++;
      if (_len < dest_size)
         strlcpy(dest + _len, path, dest_size - _len);
   }
}

/* Recursively ensure all directories in `path` exist.
 * Walks each '/'-separated segment, calling smb2_mkdir() for each.
 * Ignores "already exists" errors. */
static bool smb_sync_ensure_dir(struct smb2_context *ctx, const char *path)
{
   char buf[PATH_MAX_LENGTH];
   char *p;
   int rc;

   strlcpy(buf, path, sizeof(buf));

   for (p = buf; *p; p++)
   {
      if (*p != '/')
         continue;

      *p = '\0';
      if (buf[0])
      {
         rc = smb2_mkdir(ctx, buf);
         if (rc < 0 && rc != -EEXIST)
         {
            RARCH_ERR(SMBPFX "mkdir '%s' failed: %s\n",
                  buf, smb2_get_error(ctx));
            return false;
         }
      }
      *p = '/';
   }

   /* Final segment (if path doesn't end with '/') */
   if (buf[0])
   {
      rc = smb2_mkdir(ctx, buf);
      if (rc < 0 && rc != -EEXIST)
      {
         RARCH_ERR(SMBPFX "mkdir '%s' failed: %s\n",
               buf, smb2_get_error(ctx));
         return false;
      }
   }

   return true;
}

/* Ensure parent directories of `path` exist.
 * E.g., for "saves/snes/game.srm", ensures "saves/" and "saves/snes/" exist. */
static bool smb_sync_ensure_parent_dir(struct smb2_context *ctx, const char *path)
{
   char dir[PATH_MAX_LENGTH];
   char *last_slash;

   strlcpy(dir, path, sizeof(dir));
   last_slash = strrchr(dir, '/');
   if (!last_slash)
      return true; /* no parent directory */

   *last_slash = '\0';
   return smb_sync_ensure_dir(ctx, dir);
}

/* ========== Driver functions ========== */

static void smb_sync_capture(void)
{
   settings_t *settings = config_get_ptr();
   strlcpy(smb_set.server, settings->arrays.smb_client_server_address,
         sizeof(smb_set.server));
   strlcpy(smb_set.share, settings->arrays.smb_client_share,
         sizeof(smb_set.share));
   strlcpy(smb_set.subdir, settings->arrays.smb_client_subdir,
         sizeof(smb_set.subdir));
   strlcpy(smb_set.user, settings->arrays.smb_client_username,
         sizeof(smb_set.user));
   strlcpy(smb_set.password, settings->arrays.smb_client_password,
         sizeof(smb_set.password));
   strlcpy(smb_set.workgroup, settings->arrays.smb_client_workgroup,
         sizeof(smb_set.workgroup));
   smb_set.auth_mode   = settings->uints.smb_client_auth_mode;
   smb_set.timeout     = settings->uints.smb_client_timeout;
   smb_set.destructive = settings->bools.cloud_sync_destructive;
   fill_pathname_join_special(smb_set.note,
         settings->paths.directory_core_assets, "cloud_sync_smb.upload",
         sizeof(smb_set.note));
}

static int smb_lock_make(const char *path)
{
#ifdef SMB2_HAVE_MKDIR_HELD
   int rc;
   /* a probe, or a lock */
   if (!smb_lock_held && path == smb_lock_path)
   {
      if ((smb_lock_held = smb2_mkdir_held(smb_st.ctx, path, &rc)))
         return 1;
   }
   else
      rc = smb2_mkdir(smb_st.ctx, path);
#else
   int rc = smb2_mkdir(smb_st.ctx, path);
#endif
   return rc >= 0 ? 1 : rc == -EEXIST ? -1 : 0;
}

static void smb_lock_remove(const char *path)
{
   smb2_rmdir(smb_st.ctx, path);
}

static bool smb_lock_made(const char *path, uint64_t *when)
{
   struct smb2_stat_64 st;
   if (smb2_stat(smb_st.ctx, path, &st) < 0)
      return false;
   *when = st.smb2_mtime;
   return true;
}

static const cloud_sync_lock_t smb_lock_dirs = {
   smb_lock_make, smb_lock_remove, smb_lock_made
};

/* False when another device has it, and does not let go */
static bool smb_lock(const char *smb_path, char *probe)
{
   int rc = 0;
   if (cloud_sync_lock_path(smb_lock_path, sizeof(smb_lock_path), smb_path))
      rc  = cloud_sync_lock(&smb_lock_dirs, &smb_tmp, smb_lock_path,
            probe, PATH_MAX_LENGTH);
   if (rc < 0)
      RARCH_ERR(SMBPFX "Another device is at '%s'\n", smb_path);
   smb_locked = rc > 0;
   return rc >= 0;
}

static void smb_unlock(void)
{
   if (!smb_locked)
      return;
   smb_locked    = false;
#ifdef SMB2_HAVE_MKDIR_HELD
   smb2_close_later(smb_st.ctx, smb_lock_held);
   smb_lock_held = NULL;
#else
   smb_lock_remove(smb_lock_path);
#endif
}

/* Removes an upload's temporary file */
static void smb_drop_tmp(const char *tmp_path)
{
   int rc = smb2_unlink(smb_st.ctx, tmp_path);
   if (rc >= 0 || -rc == ENOENT)
      smb_tmp.left = false;
}

static bool smb_sync_begin(cloud_sync_complete_handler_t cb, void *user_data)
{
   const char *server   = smb_set.server;
   const char *share    = smb_set.share;
   const char *user     = smb_set.user;
   const char *password = smb_set.password;
   const char *workgroup = smb_set.workgroup;
   const char *subdir   = smb_set.subdir;
   unsigned auth_mode   = smb_set.auth_mode;
   unsigned timeout     = smb_set.timeout;
   struct smb2_context *ctx;
   int rc;

   if ((!server || !*server) || (!share || !*share))
   {
      RARCH_ERR(SMBPFX "Server address and share must be configured\n");
      cb(user_data, NULL, false, NULL);
      return true;
   }

   ctx = smb_ctx_new();
   if (!ctx)
   {
      RARCH_ERR(SMBPFX "Failed to create SMB context\n");
      cb(user_data, NULL, false, NULL);
      return true;
   }

   if (user && *user)
      smb2_set_user(ctx, user);
   if (password && *password)
      smb2_set_password(ctx, password);
   if (workgroup && *workgroup)
      smb2_set_domain(ctx, workgroup);
   if (timeout > 0)
      smb2_set_timeout(ctx, (int)timeout);
   smb2_set_security_mode(ctx, SMB2_NEGOTIATE_SIGNING_ENABLED);
   smb2_set_authentication(ctx, (int)auth_mode);

   RARCH_LOG(SMBPFX "Connecting to %s/%s as %s\n",
         server, share, (!user || !*user) ? "(anonymous)" : user);

   rc = smb2_connect_share(ctx, server, share,
         (!user || !*user) ? NULL : user);
   if (rc < 0)
   {
      RARCH_ERR(SMBPFX "Connect failed: %s\n", smb2_get_error(ctx));
      smb_ctx_free(ctx);
      cb(user_data, NULL, false, NULL);
      return true;
   }

   smb_st.ctx     = ctx;
   smb_st.no_copy = false;

   /* Build cloud sync subdir: {smb_client_subdir}/cloud_sync */
   smb_st.subdir[0] = '\0';
   {
      size_t _len = 0;
      size_t sz   = sizeof(smb_st.subdir);
      if (subdir && *subdir)
      {
         _len  = strlcpy(smb_st.subdir, subdir, sz);
         if (_len < sz)
            _len += strlcpy_lit(smb_st.subdir + _len, "/", sz - _len);
      }
      if (_len < sz)
         strlcpy_lit(smb_st.subdir + _len, "cloud_sync", sz - _len);
   }

   /* Ensure subdir exists */
   {
      if (!smb_sync_ensure_dir(ctx, smb_st.subdir))
      {
         RARCH_ERR(SMBPFX "Failed to create subdir '%s'\n", smb_st.subdir);
         smb2_disconnect_share(ctx);
         smb_ctx_free(ctx);
         smb_st.ctx = NULL;
         cb(user_data, NULL, false, NULL);
         return true;
      }
   }

   cloud_sync_tmp_init(&smb_tmp);
   if (cloud_sync_tmp_noted(&smb_tmp, smb_set.note))
   {
      smb_drop_tmp(smb_tmp.path);
      cloud_sync_tmp_settle(&smb_tmp, smb_set.note);
   }

   RARCH_LOG(SMBPFX "Connected successfully\n");
   cb(user_data, NULL, true, NULL);
   return true;
}

static bool smb_sync_end(cloud_sync_complete_handler_t cb, void *user_data)
{
   if (smb_st.ctx)
   {
      smb2_disconnect_share(smb_st.ctx);
      smb_ctx_free(smb_st.ctx);
      smb_st.ctx = NULL;
      cloud_sync_tmp_settle(&smb_tmp, smb_set.note);
   }
   smb_st.subdir[0] = '\0';

   cb(user_data, NULL, true, NULL);
   return true;
}

/* Where smb_update() has the old file while the new one takes its place */
static void smb_replaced_path(char *s, size_t len, const char *smb_path)
{
   strlcpy(s, smb_path, len);
   strlcat(s, ".rareplaced", len);
}

/* Removes the copy at @smb_path's .rareplaced name, or with @restore
 * puts it back at @smb_path.  True if there was one. */
static bool smb_settle_replaced(const char *smb_path, bool restore)
{
   char old_path[PATH_MAX_LENGTH];
   smb_replaced_path(old_path, sizeof(old_path), smb_path);
   if (restore)
      return smb2_rename(smb_st.ctx, old_path, smb_path) >= 0;
   return smb2_unlink(smb_st.ctx, old_path) >= 0;
}

/* The MD5 of what went over, for the caller to have */
static void smb_version_hashed(cloud_sync_version_t *v, MD5_CTX *md5)
{
   unsigned char digest[16];
   if (!v)
      return;
   MD5_Final(digest, md5);
   cloud_sync_md5_hex(v->md5, digest);
}

/* Whether the file at @smb_path, @st, is the one of @v: 1 or 0, or -1 when
 * that cannot be told. */
static int smb_is_version(const char *smb_path,
      const struct smb2_stat_64 *st, const cloud_sync_version_t *v)
{
   MD5_CTX        md5;
   unsigned char  digest[16];
   char           hex[33];
   struct smb2fh *fh;
   uint32_t       chunk = smb2_get_max_read_size(smb_st.ctx);
   uint8_t       *buf   = NULL;
   int            n     = -1;

   if (cloud_sync_stat_same(v, st->smb2_size, st->smb2_mtime,
            (uint32_t)st->smb2_mtime_nsec))
      return 1;
   if (!(fh = smb2_open(smb_st.ctx, smb_path, O_RDONLY)))
   {
      RARCH_ERR(SMBPFX "Failed to open '%s': %s\n",
            smb_path, smb2_get_error(smb_st.ctx));
      return -1;
   }
   if ((uint64_t)chunk > st->smb2_size)
      chunk = (uint32_t)st->smb2_size + 1;
   MD5_Init(&md5);
   if ((buf = (uint8_t*)malloc(chunk)))
      while ((n = smb2_read(smb_st.ctx, fh, buf, chunk)) > 0)
         MD5_Update(&md5, buf, (unsigned long)n);
   free(buf);
   smb2_close(smb_st.ctx, fh);
   if (n < 0)
   {
      RARCH_ERR(SMBPFX "Read error on '%s': %s\n",
            smb_path, smb2_get_error(smb_st.ctx));
      return -1;
   }
   MD5_Final(digest, &md5);
   cloud_sync_md5_hex(hex, digest);
   return !strncmp(v->etag, hex, 32);
}

/* The file there is another than the one meant, or there is one, or none */
static void smb_refuse(cloud_sync_version_t *v, const char *smb_path)
{
   RARCH_LOG(SMBPFX "'%s' is not the one the manifest has\n", smb_path);
   v->known   = false;
   v->etag[0] = '\0';
   v->refused = true;
}

/* Opens the file at @smb_path to read it: what it is into @st, and into
 * @data what came along of it already. NULL with *@rc why. */
static struct smb2fh *smb_open_read(const char *smb_path,
      struct smb2_stat_64 *st, const uint8_t **data, size_t *len, int *rc)
{
#ifdef SMB2_HAVE_OPEN_READ
   return smb2_open_read(smb_st.ctx, smb_path, st, data, len, rc);
#else
   struct smb2fh *fh = NULL;
   *data             = NULL;
   *len              = 0;
   if (     (*rc = smb2_stat(smb_st.ctx, smb_path, st)) >= 0
         && !(fh = smb2_open(smb_st.ctx, smb_path, O_RDONLY)))
      *rc = -EIO;
   return fh;
#endif
}

static void smb_close_read(struct smb2fh *fh)
{
#ifdef SMB2_HAVE_OPEN_READ
   smb2_close_later(smb_st.ctx, fh);
#else
   smb2_close(smb_st.ctx, fh);
#endif
}

static bool smb_read(const char *path, const char *file,
      cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data)
{
   char *smb_path = smb_paths[0];
   struct smb2_stat_64 st;
   struct smb2fh *fh;
   const uint8_t *data;
   size_t len;
   uint8_t *buf       = NULL;
   uint64_t file_size = 0;
   uint64_t offset    = 0;
   uint32_t chunk;
   RFILE *rfile       = NULL;
   bool failed        = false;
   int rc;
   MD5_CTX md5;

   smb_sync_build_path(smb_path, PATH_MAX_LENGTH, smb_st.subdir, path);

   fh = smb_open_read(smb_path, &st, &data, &len, &rc);
   /* An upload cut off between its two renames left the old one */
   if (!fh && -rc == ENOENT && smb_settle_replaced(smb_path, true))
      fh = smb_open_read(smb_path, &st, &data, &len, &rc);
   if (!fh)
   {
      if (-rc == ENOENT)
      {
         /* File doesn't exist on server — that's a valid "success" */
         RARCH_DBG(SMBPFX "File not found: %s\n", smb_path);
         if (version)
            version->known = true;
         cb(user_data, path, true, NULL);
         return true;
      }
      RARCH_ERR(SMBPFX "Failed to open '%s': %s\n",
            smb_path, smb2_get_error(smb_st.ctx));
      cb(user_data, path, false, NULL);
      return true;
   }

   file_size = st.smb2_size;
   if (len > file_size)
      len = (size_t)file_size;

   /* Each read goes to the local file as it arrives, through one
    * buffer the size of a read, rather than the whole file gathered
    * in memory first -- at whatever size the server reported. What came
    * with the opening needs none. */
   rfile = filestream_open(file, RETRO_VFS_FILE_ACCESS_READ_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
   if (!rfile)
   {
      RARCH_ERR(SMBPFX "Failed to open local file '%s'\n", file);
      smb_close_read(fh);
      cb(user_data, path, false, NULL);
      return true;
   }

   /* Hashed as it comes, for a caller that would read it back to */
   MD5_Init(&md5);
   if (len)
   {
      if (filestream_write(rfile, data, (int64_t)len) != (int64_t)len)
      {
         RARCH_ERR(SMBPFX "Failed to write local file '%s'\n", file);
         failed = true;
      }
      MD5_Update(&md5, data, (unsigned long)len);
      offset = len;
   }

   chunk = smb2_get_max_read_size(smb_st.ctx);
   if ((uint64_t)chunk > file_size - offset)
      chunk = (uint32_t)(file_size - offset);
   if (!failed && chunk && !(buf = (uint8_t *)malloc(chunk)))
      failed = true;

   while (!failed && offset < file_size)
   {
      uint32_t to_read = (uint32_t)((file_size - offset) < chunk
            ? (file_size - offset) : chunk);
      int n = smb2_read(smb_st.ctx, fh, buf, to_read);
      if (n < 0)
      {
         RARCH_ERR(SMBPFX "Read error on '%s': %s\n",
               smb_path, smb2_get_error(smb_st.ctx));
         failed = true;
         break;
      }
      if (n == 0)
         break; /* EOF */
      if (filestream_write(rfile, buf, n) != n)
      {
         RARCH_ERR(SMBPFX "Failed to write local file '%s'\n", file);
         failed = true;
         break;
      }
      MD5_Update(&md5, buf, (unsigned long)n);
      offset += (uint32_t)n;
   }

   free(buf);
   smb_close_read(fh);

   if (!failed && offset < file_size)
   {
      RARCH_ERR(SMBPFX "'%s' ended after %u of %u bytes\n",
            smb_path, (unsigned)offset, (unsigned)file_size);
      failed = true;
   }
   if (failed)
   {
      filestream_close(rfile);
      cb(user_data, path, false, NULL);
      return true;
   }
   filestream_seek(rfile, 0, SEEK_SET);
   smb_version_hashed(version, &md5);
   if (version)
      cloud_sync_stat_version(version, st.smb2_size, st.smb2_mtime,
            (uint32_t)st.smb2_mtime_nsec);

   RARCH_DBG(SMBPFX "Read %s (%u bytes)\n", smb_path, (unsigned)offset);
   cb(user_data, path, true, rfile);
   return true;
}

typedef int (*smb_two_paths_t)(struct smb2_context *ctx, const char *from,
      const char *to);

/* Renames @smb_path to <smb_path>-<yymmdd-hhmmss>, beside it, into @s:
 * where a non-destructive delete has always put the copy it keeps. Or
 * copies it, @make being either. The server refuses a name that is
 * taken, and the next is tried. Returns the result of @make. */
static int smb_make_backup(char *s, size_t len, const char *smb_path,
      smb_two_paths_t make)
{
   time_t    t;
   struct tm tm_buf;
   char      ts[32];
   size_t    _len;
   unsigned  n  = 1;
   int       rc = -ENAMETOOLONG;

   time(&t);
   rtime_localtime(&t, &tm_buf);
   snprintf(ts, sizeof(ts), "-%02d%02d%02d-%02d%02d%02d",
         tm_buf.tm_year % 100, tm_buf.tm_mon + 1, tm_buf.tm_mday,
         tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec);
   strlcpy(s, smb_path, len);
   if ((_len = strlcat(s, ts, len)) + 2 >= len)
      return rc;
   while ((rc = make(smb_st.ctx, smb_path, s)) == -EEXIST
         && ++n <= CLOUD_SYNC_BACKUP_NAMES)
      snprintf(s + _len, len - _len, "-%u", n);
   return rc;
}

#ifdef SMB2_HAVE_WRITE_PLACE
/* The @size bytes of @rfile into @fh, read from the disk to where they are
 * sent from, and several pieces under way at a time. 0, -1 when that did
 * not do and all is to be written again, or -2 when there is no use. */
static int smb_write_ahead(struct smb2fh *fh, RFILE *rfile, uint64_t size,
      MD5_CTX *md5)
{
   uint64_t left = size;
   int      rc;
   while (left)
   {
      size_t   n  = left == (size_t)left ? (size_t)left : (size_t)1 << 30;
      uint8_t *to = smb2_write_place(smb_st.ctx, fh, &n);
      if (!to || filestream_read(rfile, to, (int64_t)n) != (int64_t)n)
         break;
      MD5_Update(md5, to, (unsigned long)n);
      if (smb2_write_send(smb_st.ctx, fh, n) != 0)
         break;
      left -= n;
   }
   rc = smb2_write_wait(smb_st.ctx);
   return !rc && left ? -1 : rc;
}
#endif

/* Write the @size bytes of @rfile to a new remote file at @smb_path, and
 * have what it is then in @sent. A small one goes in one message, read
 * into it from the disk, and others in several; over libsmb2, through one
 * buffer the size of a write.
 * *@opened says whether the file could be made; @tail that there may be
 * one already. */
static bool smb_write_file(const char *smb_path, RFILE *rfile,
      uint64_t size, MD5_CTX *md5, struct smb2_stat_64 *sent,
      bool tail, bool *opened)
{
   uint64_t       offset = 0;
   uint32_t       chunk  = smb2_get_max_write_size(smb_st.ctx);
   uint8_t       *buf    = NULL;
   int            rc;
   struct smb2fh *fh;

   *opened = true;
   MD5_Init(md5);
   if (filestream_seek(rfile, 0, SEEK_SET) < 0)
      goto unread;
#ifdef SMB2_HAVE_PUT
   if (     size == (size_t)size
         && (buf = smb2_put_begin(smb_st.ctx, smb_path, (size_t)size)))
   {
      if (filestream_read(rfile, buf, (int64_t)size) != (int64_t)size)
         goto unread;
      MD5_Update(md5, buf, (unsigned long)size);
      buf = NULL;
      switch (rc = smb2_put_end(smb_st.ctx, sent))
      {
         case 0:
            return true;
         case 1:
            return smb2_stat(smb_st.ctx, smb_path, sent) >= 0;
         case -ENOENT:
            *opened = false;
            return false;
         case -ENOSYS:
            break;
         default:
            RARCH_ERR(SMBPFX "Write error on '%s': %s\n",
                  smb_path, smb2_get_error(smb_st.ctx));
            return false;
      }
      /* not this server: as the large ones */
      MD5_Init(md5);
      if (filestream_seek(rfile, 0, SEEK_SET) < 0)
         goto unread;
   }
#endif

   if (!(fh = smb2_open(smb_st.ctx, smb_path, O_WRONLY | O_CREAT | O_TRUNC)))
   {
      *opened = false;
      return false;
   }

   /* O_TRUNC is not honoured by every server */
   if (tail)
      smb2_ftruncate(smb_st.ctx, fh, 0);

#ifdef SMB2_HAVE_WRITE_PLACE
   switch (smb_write_ahead(fh, rfile, size, md5))
   {
      case 0:
         offset = size;
         break;
      case -2:
         RARCH_ERR(SMBPFX "Write error on '%s': %s\n",
               smb_path, smb2_get_error(smb_st.ctx));
         smb2_close(smb_st.ctx, fh);
         return false;
      default:
         /* from its start, one after the other */
         MD5_Init(md5);
         smb2_lseek(smb_st.ctx, fh, 0, SEEK_SET, NULL);
         if (filestream_seek(rfile, 0, SEEK_SET) < 0)
         {
            smb2_close(smb_st.ctx, fh);
            goto unread;
         }
         break;
   }
#endif

   if ((uint64_t)chunk > size)
      chunk = (uint32_t)size;
   if (offset < size && (!chunk || !(buf = (uint8_t *)malloc(chunk))))
   {
      smb2_close(smb_st.ctx, fh);
      goto unread;
   }

   while (offset < size)
   {
      uint32_t done     = 0;
      uint32_t to_write = (uint32_t)((size - offset) < chunk
            ? (size - offset) : chunk);
      if (filestream_read(rfile, buf, to_write) != (int64_t)to_write)
      {
         RARCH_ERR(SMBPFX "Could not read local file for '%s'\n", smb_path);
         break;
      }
      MD5_Update(md5, buf, (unsigned long)to_write);
      while (done < to_write)
      {
         int n = smb2_write(smb_st.ctx, fh, buf + done, to_write - done);
         /* 0 would loop here forever. */
         if (n <= 0)
         {
            RARCH_ERR(SMBPFX "Write error on '%s': %s\n",
                  smb_path, smb2_get_error(smb_st.ctx));
            break;
         }
         done += (uint32_t)n;
      }
      if (done < to_write)
         break;
      offset += to_write;
   }
   free(buf);

   if (offset < size)
   {
      smb2_close(smb_st.ctx, fh);
      return false;
   }
#ifdef SMB2_HAVE_PUT
   rc = smb2_close_stat(smb_st.ctx, fh, sent);
#else
   if ((rc = smb2_close(smb_st.ctx, fh)) >= 0)
      rc = 1;
#endif
   if (rc < 0)
   {
      RARCH_ERR(SMBPFX "Could not finish '%s': %s\n",
            smb_path, smb2_get_error(smb_st.ctx));
      return false;
   }
   return rc == 0 || smb2_stat(smb_st.ctx, smb_path, sent) >= 0;

unread:
   RARCH_ERR(SMBPFX "Could not read local file for '%s'\n", smb_path);
   return false;
}

/* The upload goes to a temporary file first and is renamed into place
 * once it is complete.  The old code opened the file itself, truncated
 * it and wrote: a write that failed part way left the server holding a
 * truncated save.
 *
 * The rename replaces the old file, in one step.  With destructive sync
 * off, the server first makes a copy of it, <path>-<yymmdd-hhmmss>, as a
 * non-destructive delete keeps, so an upload no longer destroys the
 * server's copy either.  Where that cannot be - libsmb2 has neither, not
 * every server makes copies, and one may refuse to replace a file that is
 * open - the old one is renamed first: to that name, or to
 * <path>.rareplaced until the new one is there, and is then removed.  If
 * the final rename fails, the old file is put back.
 * The server manifest is rewritten every sync and is never kept. */
static bool smb_update_locked(const char *path, RFILE *rfile,
      cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data)
{
   /* Three paths are more than a frame is to hold; the driver makes one
    * call at a time */
   char *smb_path    = smb_paths[0];
   char *tmp_path    = smb_paths[1];
   char *backup_path = smb_paths[2];
   struct smb2_stat_64 st;
   struct smb2_stat_64 sent;
   bool keep_old;
   bool had_old;
   bool in_place = false;
   bool tail;
   bool opened;
   bool ok;
   int rc;
   int64_t file_size;
   MD5_CTX md5;

   smb_sync_build_path(smb_path, PATH_MAX_LENGTH, smb_st.subdir, path);
   if (!cloud_sync_tmp_path(&smb_tmp, tmp_path, PATH_MAX_LENGTH, smb_path))
   {
      RARCH_ERR(SMBPFX "Path too long for '%s'\n", path);
      cb(user_data, path, false, rfile);
      return true;
   }

   file_size = filestream_get_size(rfile);
   if (file_size < 0)
   {
      RARCH_ERR(SMBPFX "Could not read local file for '%s'\n", smb_path);
      cb(user_data, path, false, rfile);
      return true;
   }

   /* One that could not be removed from another directory: once more,
    * while it is still noted */
   if (smb_tmp.left && !string_is_equal(smb_tmp.path, tmp_path))
      smb_drop_tmp(smb_tmp.path);
   tail = smb_tmp.left;
   cloud_sync_tmp_note(&smb_tmp, smb_set.note, tmp_path);

   ok = smb_write_file(tmp_path, rfile, (uint64_t)file_size, &md5, &sent,
         tail, &opened);
   /* Its directory is there more often than not, and is not asked for
    * before */
   if (!ok && !opened)
   {
      if (!smb_sync_ensure_parent_dir(smb_st.ctx, smb_path))
         RARCH_ERR(SMBPFX "Failed to create parent dirs for '%s'\n", smb_path);
      else
         ok = smb_write_file(tmp_path, rfile, (uint64_t)file_size, &md5, &sent,
               tail, &opened);
      if (!ok && !opened)
         RARCH_ERR(SMBPFX "Failed to open '%s' for writing: %s\n",
               tmp_path, smb2_get_error(smb_st.ctx));
   }
   if (!ok)
   {
      smb_drop_tmp(tmp_path);
      cb(user_data, path, false, rfile);
      return true;
   }

   /* As it will be once renamed */
   if (sent.smb2_size != (uint64_t)file_size)
   {
      RARCH_ERR(SMBPFX "'%s' is not as it was written\n", tmp_path);
      smb_drop_tmp(tmp_path);
      cb(user_data, path, false, rfile);
      return true;
   }

   /* One that is not to be there yet needs none: the rename then replaces
    * nothing */
   if (     !(version && version->known && !*version->etag)
         && !smb_lock(smb_path, backup_path))
   {
      smb_drop_tmp(tmp_path);
      cb(user_data, path, false, rfile);
      return true;
   }

   {
      rc = smb2_stat(smb_st.ctx, smb_path, &st);
      /* The one meant may be where an upload cut off has set it aside */
      if (     -rc == ENOENT && version && version->known && *version->etag
            && smb_settle_replaced(smb_path, true))
         rc = smb2_stat(smb_st.ctx, smb_path, &st);
      had_old = rc >= 0;
      /* No answer is not an answer that it is not there */
      if (rc < 0 && -rc != ENOENT)
      {
         RARCH_ERR(SMBPFX "Stat '%s' failed: %s\n",
               smb_path, smb2_get_error(smb_st.ctx));
         smb_drop_tmp(tmp_path);
         cb(user_data, path, false, rfile);
         return true;
      }
   }
   if (version && version->known)
   {
      int is = had_old == (*version->etag != '\0');
      if (is && had_old)
         is = smb_is_version(smb_path, &st, version);
      if (is != 1)
      {
         if (!is)
            smb_refuse(version, smb_path);
         smb_drop_tmp(tmp_path);
         cb(user_data, path, false, rfile);
         return true;
      }
   }
   keep_old = had_old
           && !smb_set.destructive
           && !string_is_equal(path, CLOUD_SYNC_SERVER_MANIFEST);

#ifdef SMB2_HAVE_RENAME_OVER
   if (keep_old && !smb_st.no_copy)
   {
      struct smb2_stat_64 now;
      if ((rc = smb_make_backup(backup_path, PATH_MAX_LENGTH, smb_path,
                  smb2_copy)) == -ENOSYS)
         smb_st.no_copy = true;
      /* Without a lock another device can have been there while the copy
       * was made; then its own is set aside below, and not this one
       * replaced */
      else if (rc >= 0 && smb_locked)
         in_place = true;
      else if (rc >= 0)
      {
         rc       = smb2_stat(smb_st.ctx, smb_path, &now);
         in_place = rc >= 0
            && now.smb2_size       == st.smb2_size
            && now.smb2_mtime      == st.smb2_mtime
            && now.smb2_mtime_nsec == st.smb2_mtime_nsec;
         if (!in_place && ((version && version->known) || rc < 0))
         {
            /* No answer is not an answer that it is another */
            if (version && version->known && (rc >= 0 || -rc == ENOENT))
               smb_refuse(version, smb_path);
            smb2_unlink(smb_st.ctx, backup_path);
            smb_drop_tmp(tmp_path);
            cb(user_data, path, false, rfile);
            return true;
         }
      }
      if (rc >= 0)
      {
         if (in_place)
            in_place = smb2_rename_over(smb_st.ctx, tmp_path, smb_path) >= 0;
         if (in_place)
            RARCH_DBG(SMBPFX "Backed up %s -> %s\n", smb_path, backup_path);
         else
            smb2_unlink(smb_st.ctx, backup_path);
      }
   }
   else if (had_old && !keep_old)
      in_place = smb2_rename_over(smb_st.ctx, tmp_path, smb_path) >= 0;
#endif

   if (had_old && !in_place)
   {
      if (keep_old)
         rc = smb_make_backup(backup_path, PATH_MAX_LENGTH, smb_path, smb2_rename);
      else
      {
         smb_replaced_path(backup_path, PATH_MAX_LENGTH, smb_path);
         /* left by an upload that got no further */
         smb2_unlink(smb_st.ctx, backup_path);
         rc = smb2_rename(smb_st.ctx, smb_path, backup_path);
      }
      if (rc < 0)
      {
         RARCH_ERR(SMBPFX "Not replacing '%s': could not move the old copy: %s\n",
               smb_path, smb2_get_error(smb_st.ctx));
         smb_drop_tmp(tmp_path);
         cb(user_data, path, false, rfile);
         return true;
      }
      if (keep_old)
         RARCH_DBG(SMBPFX "Backed up %s -> %s\n", smb_path, backup_path);
   }

   if (!in_place && (rc = smb2_rename(smb_st.ctx, tmp_path, smb_path)) < 0)
   {
      RARCH_ERR(SMBPFX "Rename '%s' -> '%s' failed: %s\n",
            tmp_path, smb_path, smb2_get_error(smb_st.ctx));
      /* Another device's is there since */
      if (rc == -EEXIST && version && version->known)
         smb_refuse(version, smb_path);
      /* The old one back, or gone where another's is there and it is
       * not to be kept: set aside, it would come back later on */
      if (had_old && smb2_rename(smb_st.ctx, backup_path, smb_path) == -EEXIST
            && !keep_old)
         smb2_unlink(smb_st.ctx, backup_path);
      smb_drop_tmp(tmp_path);
      cb(user_data, path, false, rfile);
      return true;
   }

   smb_tmp.left = false;

   /* One that is left by an upload cut off goes with the save, in
    * smb_free() */
   if (had_old && !keep_old && !in_place)
      smb_settle_replaced(smb_path, false);

   RARCH_DBG(SMBPFX "Updated %s (%u bytes)\n",
         smb_path, (unsigned)file_size);
   smb_version_hashed(version, &md5);
   if (version)
      cloud_sync_stat_version(version, sent.smb2_size, sent.smb2_mtime,
            (uint32_t)sent.smb2_mtime_nsec);
   cb(user_data, path, true, rfile);
   return true;
}

static bool smb_free_locked(const char *path,
      cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data)
{
   char *smb_path = smb_paths[0];
   struct smb2_stat_64 st;
   int rc;

   smb_sync_build_path(smb_path, PATH_MAX_LENGTH, smb_st.subdir, path);

   /* Check if file exists */
   rc = smb2_stat(smb_st.ctx, smb_path, &st);
   /* What an upload cut off has set aside is this file too: left there,
    * the next read would bring it back */
   if (-rc == ENOENT && smb_settle_replaced(smb_path, true))
      rc = smb2_stat(smb_st.ctx, smb_path, &st);
   if (rc < 0)
   {
      if (-rc == ENOENT)
      {
         /* Already gone — success */
         cb(user_data, path, true, NULL);
         return true;
      }
      RARCH_ERR(SMBPFX "Stat '%s' failed: %s\n",
            smb_path, smb2_get_error(smb_st.ctx));
      cb(user_data, path, false, NULL);
      return true;
   }

   if (version && version->known && *version->etag)
   {
      /* What it is once no other device is at it */
      if (!smb_lock(smb_path, smb_paths[1]))
      {
         cb(user_data, path, false, NULL);
         return true;
      }
      if (     smb_locked
            && (rc = smb2_stat(smb_st.ctx, smb_path, &st)) < 0)
      {
         if (-rc == ENOENT)
            smb_refuse(version, smb_path);
         cb(user_data, path, false, NULL);
         return true;
      }
   }
   if (version && version->known && *version->etag
         && (rc = smb_is_version(smb_path, &st, version)) != 1)
   {
      if (!rc)
         smb_refuse(version, smb_path);
      cb(user_data, path, false, NULL);
      return true;
   }

   if (smb_set.destructive)
   {
      rc = smb2_unlink(smb_st.ctx, smb_path);
      if (rc < 0)
      {
         RARCH_ERR(SMBPFX "Delete '%s' failed: %s\n",
               smb_path, smb2_get_error(smb_st.ctx));
         cb(user_data, path, false, NULL);
         return true;
      }
      RARCH_DBG(SMBPFX "Deleted %s\n", smb_path);
   }
   else
   {
      /* Non-destructive: rename with timestamp */
      char *new_path = smb_paths[1];
      if ((rc = smb_make_backup(new_path, PATH_MAX_LENGTH, smb_path, smb2_rename)) < 0)
      {
         RARCH_ERR(SMBPFX "Rename '%s' -> '%s' failed: %s\n",
               smb_path, new_path, smb2_get_error(smb_st.ctx));
         cb(user_data, path, false, NULL);
         return true;
      }
      RARCH_DBG(SMBPFX "Backed up %s -> %s\n", smb_path, new_path);
   }
   /* Set aside by an upload cut off, it would come back as this one */
   smb_settle_replaced(smb_path, false);

   cb(user_data, path, true, NULL);
   return true;
}

static bool smb_update(const char *path, RFILE *rfile,
      cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data)
{
   bool ret = smb_update_locked(path, rfile, version, cb, user_data);
   smb_unlock();
   return ret;
}

static bool smb_free(const char *path,
      cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data)
{
   bool ret = smb_free_locked(path, version, cb, user_data);
   smb_unlock();
   return ret;
}

/* One more directory for smb_list() to read, relative and ending in a
 * slash. */
static bool smb_list_push(char ***dirs, size_t *count, size_t *cap, const char *dir)
{
   if (*count == *cap)
   {
      size_t  n    = *cap ? *cap * 2 : 16;
      char  **more = n <= SMB_LIST_DIRS ? (char**)realloc(*dirs, n * sizeof(*more)) : NULL;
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

/* A walk of the share's directories under the sync's own, for the files
 * in them: the manifest, the copies kept of files replaced or deleted
 * and what an upload has not finished are none of the sync's. */
static bool smb_list(const char *file, cloud_sync_complete_handler_t cb,
      void *user_data)
{
   /* The directory on the share, and an entry's name relative to the
    * sync's: two paths are more than a frame is to hold */
   char   *path  = (char*)malloc(2 * PATH_MAX_LENGTH);
   char   *rel   = path ? path + PATH_MAX_LENGTH : NULL;
   char  **dirs  = NULL;
   size_t  count = 0, cap = 0, at;
   RFILE  *list  = NULL;
   RFILE  *out   = path ? filestream_open(file, RETRO_VFS_FILE_ACCESS_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_NONE) : NULL;
   bool    ok    = out && smb_list_push(&dirs, &count, &cap, "");

   for (at = 0; ok && at < count; at++)
   {
      struct smb2dir    *dir;
      struct smb2dirent *ent;
      size_t             _len;

      smb_sync_build_path(path, PATH_MAX_LENGTH, smb_st.subdir, dirs[at]);
      _len = strlen(path);
      while (_len && path[_len - 1] == '/')
         path[--_len] = '\0';
      if (!(dir = smb2_opendir(smb_st.ctx, path)))
      {
         struct smb2_stat_64 st;
         /* No directory of the sync's yet: no files */
         if (!at && smb2_stat(smb_st.ctx, path, &st) == -ENOENT)
            break;
         RARCH_ERR(SMBPFX "Could not list '%s': %s\n", path, smb2_get_error(smb_st.ctx));
         ok = false;
         break;
      }
      while (ok && (ent = smb2_readdir(smb_st.ctx, dir)))
      {
         const char *name = ent->name;
         if (     !name || !*name || string_is_equal(name, ".") || string_is_equal(name, "..")
               || strchr(name, '\t') || strchr(name, '\n'))
            continue;
         _len = strlcpy(rel, dirs[at], PATH_MAX_LENGTH);
         if (_len + strlen(name) + 2 >= PATH_MAX_LENGTH)
            ok = false;
         else if (     ent->st.smb2_type == SMB2_TYPE_DIRECTORY
                    && string_ends_with(name, CLOUD_SYNC_TMP_SUFFIX))
            continue; /* a lock */
         else if (ent->st.smb2_type == SMB2_TYPE_DIRECTORY)
         {
            _len       += strlcpy(rel + _len, name, PATH_MAX_LENGTH - _len);
            rel[_len++] = '/';
            rel[_len]   = '\0';
            ok          = smb_list_push(&dirs, &count, &cap, rel);
         }
         else if (     !(!at && string_is_equal(name, CLOUD_SYNC_SERVER_MANIFEST))
                    && !string_ends_with(name, ".rareplaced")
                    && !string_ends_with(name, CLOUD_SYNC_TMP_SUFFIX)
                    && !cloud_sync_backup_name(name))
         {
            _len       += strlcpy(rel + _len, name, PATH_MAX_LENGTH - _len);
            rel[_len++] = '\n';
            ok          = filestream_write(out, rel, (int64_t)_len) == (int64_t)_len;
         }
      }
      smb2_closedir(smb_st.ctx, dir);
   }

   if (out)
   {
      int64_t len = filestream_tell(out);
      if (filestream_close(out) != 0)
         ok = false;
      if (ok && len > 0 && !(list = filestream_open(file, RETRO_VFS_FILE_ACCESS_READ,
                  RETRO_VFS_FILE_ACCESS_HINT_NONE)))
         ok = false;
      if (!list)
         filestream_delete(file);
   }
   for (at = 0; at < count; at++)
      free(dirs[at]);
   free(dirs);
   free(path);
   cb(user_data, NULL, ok, list);
   return true;
}

/* ========== Registration ========== */

cloud_sync_driver_t cloud_sync_smb = {
   smb_sync_begin,
   smb_sync_end,
   smb_read,
   smb_update,
   smb_free,
   "smb",
   CLOUD_SYNC_DRIVER_FLG_BLOCKING | CLOUD_SYNC_DRIVER_FLG_VERSIONS
      | CLOUD_SYNC_DRIVER_FLG_HASHES,
   smb_sync_capture,
   smb_list
};
