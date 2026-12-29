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
#include <retro_timers.h>
#include <features/features_cpu.h>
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
   bool gone;      /* it could not be connected to again */
} smb_sync_state_t;

static smb_sync_state_t smb_st = {0};

static cloud_sync_tmp_t smb_tmp;

/* A large upload that is not all there */
static cloud_sync_sent_t smb_sent;

/* The lock on the save being replaced or removed, while there is one */
static char smb_lock_path[PATH_MAX_LENGTH];
static bool smb_locked;
#ifdef SMB2_HAVE_MKDIR_HELD
static struct smb2fh *smb_lock_held;
/* What it was as it was made. The server removes it as the connection
 * goes, but not when it went itself: one that is still this is left over. */
static struct smb2_stat_64 smb_lock_was;
static bool smb_lock_known;
#else
/* and when it was asked for, for one that the connection was lost with */
static retro_time_t smb_locked_at;
static bool smb_lock_left;
#endif
/* making it got no answer */
static bool smb_lock_unsure;

/* The paths of an upload or a delete, off the stack */
static char smb_paths[3][PATH_MAX_LENGTH];

/* The settings, as cloud_sync_capture() found them. */
static struct
{
   char server[256];
   char share[256];
   char subdir[PATH_MAX_LENGTH];
   char note[PATH_MAX_LENGTH];  /* of smb_tmp */
   char sent_note[PATH_MAX_LENGTH]; /* and smb_sent */
#ifndef SMB2_HAVE_MKDIR_HELD
   char lock_note[PATH_MAX_LENGTH];
#endif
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

#ifdef HAVE_RETROSMB
#define smb_active(ctx) smb2_context_active(ctx)
#else
#define smb_active(ctx) ((intptr_t)smb2_get_fd(ctx) != -1)
#endif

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

/* Recursively ensure all directories in `path` exist: the last one, which
 * is there or has its parent more often than not, and if that will not do
 * each '/'-separated segment, calling smb2_mkdir() for each.
 * Ignores "already exists" errors. */
static bool smb_sync_ensure_dir(struct smb2_context *ctx, const char *path)
{
   char buf[PATH_MAX_LENGTH];
   char *p;
   int rc = smb2_mkdir(ctx, path);

   if (rc >= 0 || rc == -EEXIST)
      return true;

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

static bool smb_lost(void)
{
   return !smb_st.ctx || !smb_active(smb_st.ctx);
}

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
   fill_pathname_join_special(smb_set.sent_note,
         settings->paths.directory_core_assets, "cloud_sync_smb.part",
         sizeof(smb_set.sent_note));
#ifndef SMB2_HAVE_MKDIR_HELD
   fill_pathname_join_special(smb_set.lock_note,
         settings->paths.directory_core_assets, "cloud_sync_smb.lock",
         sizeof(smb_set.lock_note));
#endif
}

static int smb_lock_make(const char *path)
{
#ifdef SMB2_HAVE_MKDIR_HELD
   int rc;
   /* a probe, or a lock */
   if (!smb_lock_held && path == smb_lock_path)
   {
      smb_lock_held  = smb2_mkdir_held(smb_st.ctx, path, &smb_lock_was, &rc);
      smb_lock_known = smb_lock_held != NULL;
      if (smb_lock_held)
         return 1;
   }
   else
      rc = smb2_mkdir(smb_st.ctx, path);
#else
   int rc;
   if (path == smb_lock_path)
      smb_locked_at = cpu_features_get_time_usec();
   rc = smb2_mkdir(smb_st.ctx, path);
#endif
   if (path == smb_lock_path && smb_lost())
      smb_lock_unsure = true;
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
   int  rc   = 0;
   bool ours = smb_lock_unsure;
   smb_lock_unsure = false;
   if (cloud_sync_lock_path(smb_lock_path, sizeof(smb_lock_path), smb_path))
      rc  = cloud_sync_lock(&smb_lock_dirs, &smb_tmp, smb_lock_path,
            probe, PATH_MAX_LENGTH, ours);
   if (rc < 0)
      RARCH_ERR(SMBPFX "Another device is at '%s'\n", smb_path);
   smb_locked = rc > 0;
#ifndef SMB2_HAVE_MKDIR_HELD
   if (smb_locked)
      cloud_sync_lock_note(smb_set.lock_note, smb_lock_path);
#endif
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
   /* First: a note without a lock could come to be of another's */
   filestream_delete(smb_set.lock_note);
   if (!smb_lost())
      smb_lock_remove(smb_lock_path);
   smb_lock_left = smb_lost();
#endif
}

/* Removes an upload's temporary file */
static void smb_drop_tmp(const char *tmp_path)
{
   int rc = smb2_unlink(smb_st.ctx, tmp_path);
   if (rc >= 0 || -rc == ENOENT)
   {
      smb_tmp.left = false;
      if (string_is_equal(smb_sent.path, tmp_path))
         cloud_sync_sent_clear(&smb_sent, smb_set.sent_note);
   }
}

/* A connection as the settings have it, or NULL. @previous is the session
 * that was lost, or 0. @how says why there is none. */
static struct smb2_context *smb_connect(uint64_t previous,
      const cloud_sync_lost_t *l, enum cloud_sync_lost_how *how)
{
   int rc;
   const char          *user = *smb_set.user ? smb_set.user : NULL;
   struct smb2_context *ctx  = smb_ctx_new();
   *how = CLOUD_SYNC_LOST_TOLD;
   if (!ctx)
   {
      RARCH_ERR(SMBPFX "Failed to create SMB context\n");
      return NULL;
   }

   if (user)
      smb2_set_user(ctx, user);
   if (*smb_set.password)
      smb2_set_password(ctx, smb_set.password);
   if (*smb_set.workgroup)
      smb2_set_domain(ctx, smb_set.workgroup);
   if (smb_set.timeout > 0)
      smb2_set_timeout(ctx, (int)smb_set.timeout);
#ifdef SMB2_HAVE_OPEN_READ
   /* Files are read whole, in pieces of the size that is wanted */
   smb2_set_readahead(ctx, 0);
#endif
   smb2_set_security_mode(ctx, SMB2_NEGOTIATE_SIGNING_ENABLED);
   smb2_set_authentication(ctx, (int)smb_set.auth_mode);
#ifdef SMB2_HAVE_PREVIOUS
   smb2_set_previous(ctx, previous);
#else
   (void)previous;
#endif

   RARCH_LOG(SMBPFX "Connecting to %s/%s as %s\n",
         smb_set.server, smb_set.share, user ? user : "(anonymous)");

   if ((rc = smb2_connect_share(ctx, smb_set.server, smb_set.share, user)) < 0)
   {
      RARCH_ERR(SMBPFX "Connect failed: %s\n", smb2_get_error(ctx));
#ifdef SMB2_HAVE_WAS_CUT
      if (smb2_was_cut(ctx))
         *how = CLOUD_SYNC_LOST_CUT;
      else if (!smb2_was_told(ctx))
         *how = CLOUD_SYNC_LOST_OFF;
#else
      /* libsmb2 has no other word for a socket it can no longer read: what
       * a server says, and what connecting does, come with a code */
      if (rc == -1 && !smb2_get_nterror(ctx))
         *how = CLOUD_SYNC_LOST_CUT;
      /* which of the two is not said; it was let in before */
      else if (l->known)
         *how = CLOUD_SYNC_LOST_OFF;
#endif
      if (cloud_sync_lost_silent(l, smb_set.timeout))
         *how = CLOUD_SYNC_LOST_SILENT;
      smb_ctx_free(ctx);
      return NULL;
   }
   return ctx;
}

/* Whether to go about a file once more: not when it was another device's,
 * since @v no longer says which was meant */
static bool smb_again(unsigned tries, const cloud_sync_version_t *v)
{
   return !tries || (tries < 2 && smb_lost() && !(v && v->refused));
}

/* Before each file: true with a connection, which is another one if that
 * was lost. One that cannot be had is not asked for again in this sync. */
static bool smb_ready(void)
{
   cloud_sync_lost_t        l;
   enum cloud_sync_lost_how how;
   uint64_t                 previous = 0;
   if (!smb_lost())
      return true;
   if (smb_st.gone)
      return false;
   RARCH_WARN(SMBPFX "Connection lost, connecting again\n");
   if (smb_st.ctx)
   {
#ifdef SMB2_HAVE_PREVIOUS
      previous = smb2_get_session(smb_st.ctx);
#endif
      smb_ctx_free(smb_st.ctx);
   }
   cloud_sync_lost_init(&l, true);
   while (!(smb_st.ctx = smb_connect(previous, &l, &how)))
   {
      if (!cloud_sync_lost_again(&l, how))
      {
         smb_st.gone = true;
         return false;
      }
   }
   cloud_sync_server_is(CLOUD_SYNC_SERVER_OK);
#ifdef SMB2_HAVE_MKDIR_HELD
   if (smb_lock_known)
   {
      struct smb2_stat_64 st;
      if (     smb2_stat(smb_st.ctx, smb_lock_path, &st) >= 0
            && st.smb2_mtime      == smb_lock_was.smb2_mtime
            && st.smb2_mtime_nsec == smb_lock_was.smb2_mtime_nsec)
         smb_lock_remove(smb_lock_path);
   }
   smb_lock_known = false;
#else
   if (smb_lock_left && cloud_sync_lock_left(smb_locked_at))
      smb_lock_remove(smb_lock_path);
   smb_lock_left = false;
#endif
   return true;
}

static bool smb_sync_begin(cloud_sync_complete_handler_t cb, void *user_data)
{
   const char              *subdir = smb_set.subdir;
   cloud_sync_lost_t        l;
   enum cloud_sync_lost_how how;

   if (!*smb_set.server || !*smb_set.share)
   {
      RARCH_ERR(SMBPFX "Server address and share must be configured\n");
      cb(user_data, NULL, false, NULL);
      return true;
   }

   smb_st.gone    = false;
#ifdef SMB2_HAVE_MKDIR_HELD
   smb_lock_known = false;
#endif
   smb_st.no_copy = false;

   /* Build cloud sync subdir: {smb_client_subdir}/cloud_sync */
   smb_st.subdir[0] = '\0';
   {
      size_t _len = 0;
      size_t sz   = sizeof(smb_st.subdir);
      if (*subdir)
      {
         _len  = strlcpy(smb_st.subdir, subdir, sz);
         if (_len < sz)
            _len += strlcpy_lit(smb_st.subdir + _len, "/", sz - _len);
      }
      if (_len < sz)
         strlcpy_lit(smb_st.subdir + _len, "cloud_sync", sz - _len);
   }

   /* Connect, and ensure subdir exists */
   cloud_sync_lost_init(&l, false);
   for (;;)
   {
      if ((smb_st.ctx = smb_connect(0, &l, &how)))
      {
         if (smb_sync_ensure_dir(smb_st.ctx, smb_st.subdir))
            break;
         RARCH_ERR(SMBPFX "Failed to create subdir '%s'\n", smb_st.subdir);
         how = smb_lost() ? CLOUD_SYNC_LOST_CUT : CLOUD_SYNC_LOST_TOLD;
         if (how == CLOUD_SYNC_LOST_TOLD)
            smb2_disconnect_share(smb_st.ctx);
         else if (cloud_sync_lost_silent(&l, smb_set.timeout))
            how = CLOUD_SYNC_LOST_SILENT;
         smb_ctx_free(smb_st.ctx);
         smb_st.ctx = NULL;
      }
      if (!cloud_sync_lost_again(&l, how))
      {
         cb(user_data, NULL, false, NULL);
         return true;
      }
      RARCH_WARN(SMBPFX "Connection lost, connecting again\n");
   }
   cloud_sync_server_is(CLOUD_SYNC_SERVER_OK);

   cloud_sync_tmp_init(&smb_tmp);
   cloud_sync_sent_read(&smb_sent, smb_set.sent_note);
   if (cloud_sync_tmp_noted(&smb_tmp, smb_set.note))
   {
      if (string_is_equal(smb_sent.path, smb_tmp.path))
         smb_tmp.left = false;
      else
         smb_drop_tmp(smb_tmp.path);
      cloud_sync_tmp_settle(&smb_tmp, smb_set.note);
   }
#ifndef SMB2_HAVE_MKDIR_HELD
   if (cloud_sync_lock_noted(smb_set.lock_note, smb_lock_path, sizeof(smb_lock_path)))
      smb_lock_remove(smb_lock_path);
#endif

   RARCH_LOG(SMBPFX "Connected successfully\n");
   cb(user_data, NULL, true, NULL);
   return true;
}

static bool smb_sync_end(cloud_sync_complete_handler_t cb, void *user_data)
{
   if (smb_st.ctx)
   {
      /* The save is no longer to be sent */
      if (*smb_sent.path && !smb_sent.used && !smb_lost())
         smb_drop_tmp(smb_sent.path);
      smb2_disconnect_share(smb_st.ctx);
      smb_ctx_free(smb_st.ctx);
      smb_st.ctx = NULL;
   }
   cloud_sync_tmp_settle(&smb_tmp, smb_set.note);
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
 * @data what came along of it already, if any is to (@along). NULL with
 * *@rc why. */
static struct smb2fh *smb_open_read(const char *smb_path, bool along,
      struct smb2_stat_64 *st, const uint8_t **data, size_t *len, int *rc)
{
   struct smb2fh *fh = NULL;
#ifdef SMB2_HAVE_OPEN_READ
   if (along)
      return smb2_open_read(smb_st.ctx, smb_path, st, data, len, rc);
#endif
   *data             = NULL;
   *len              = 0;
   if (     (*rc = smb2_stat(smb_st.ctx, smb_path, st)) >= 0
         && !(fh = smb2_open(smb_st.ctx, smb_path, O_RDONLY)))
      *rc = -EIO;
   return fh;
}

static void smb_close_read(struct smb2fh *fh)
{
#ifdef SMB2_HAVE_OPEN_READ
   smb2_close_later(smb_st.ctx, fh);
#else
   smb2_close(smb_st.ctx, fh);
#endif
}

/* One try at it: @part is the local copy, and goes on from where it is.
 * *@none where there is no file, which is as good */
static bool smb_read_once(const char *path, const char *file,
      cloud_sync_version_t *version, cloud_sync_part_t *part, bool *none)
{
   char *smb_path = smb_paths[0];
   struct smb2_stat_64 st;
   struct smb2fh *fh;
   const uint8_t *data;
   size_t len;
   uint8_t *buf       = NULL;
   uint32_t chunk;
   bool along;
   bool ok            = true;
   int rc;

   /* Its first 1 MiB is of no use to one that goes on */
   along = !part->cut && !(version && version->keep && path_is_valid(file));
   smb_sync_build_path(smb_path, PATH_MAX_LENGTH, smb_st.subdir, path);

   fh = smb_open_read(smb_path, along, &st, &data, &len, &rc);
   /* An upload cut off between its two renames left the old one */
   if (!fh && -rc == ENOENT && smb_settle_replaced(smb_path, true))
      fh = smb_open_read(smb_path, along, &st, &data, &len, &rc);
   if (!fh)
   {
      if (-rc == ENOENT)
      {
         /* File doesn't exist on server — that's a valid "success" */
         RARCH_DBG(SMBPFX "File not found: %s\n", smb_path);
         if (version)
            version->known = true;
         *none = true;
         return true;
      }
      RARCH_ERR(SMBPFX "Failed to open '%s': %s\n",
            smb_path, smb2_get_error(smb_st.ctx));
      return false;
   }

   /* Each read goes to the local file as it arrives, through one
    * buffer the size of a read, rather than the whole file gathered
    * in memory first -- at whatever size the server reported. What came
    * with the opening needs none. */
   if (!cloud_sync_part_begin(part, file, version, st.smb2_size, st.smb2_mtime,
            (uint32_t)st.smb2_mtime_nsec))
   {
      RARCH_ERR(SMBPFX "Failed to open local file '%s'\n", file);
      smb_close_read(fh);
      return false;
   }

   if (part->at)
   {
      RARCH_LOG(SMBPFX "'%s' goes on from %u of %u bytes\n", smb_path,
            (unsigned)part->at, (unsigned)part->size);
      if (smb2_lseek(smb_st.ctx, fh, (int64_t)part->at, SEEK_SET, NULL) < 0)
         ok = false;
   }
   else if (len)
   {
      if (len > part->size)
         len = (size_t)part->size;
      ok = cloud_sync_part_add(part, data, len);
   }

   chunk = part->cut ? CLOUD_SYNC_PART_PIECE : smb2_get_max_read_size(smb_st.ctx);
   if ((uint64_t)chunk > part->size - part->at)
      chunk = (uint32_t)(part->size - part->at);
   if (ok && chunk && !(buf = (uint8_t *)malloc(chunk)))
      ok = false;

   while (ok && part->at < part->size)
   {
      uint32_t to_read = (uint32_t)((part->size - part->at) < chunk
            ? (part->size - part->at) : chunk);
      int n = smb2_read(smb_st.ctx, fh, buf, to_read);
      if (n < 0)
         RARCH_ERR(SMBPFX "Read error on '%s': %s\n",
               smb_path, smb2_get_error(smb_st.ctx));
      else if (n == 0)
         RARCH_ERR(SMBPFX "'%s' ended after %u of %u bytes\n",
               smb_path, (unsigned)part->at, (unsigned)part->size);
      ok = n > 0 && cloud_sync_part_add(part, buf, (size_t)n);
   }

   free(buf);
   smb_close_read(fh);

   if (part->bad)
      RARCH_ERR(SMBPFX "Failed to write local file '%s'\n", file);
   if (!ok)
      return false;
   smb_version_hashed(version, &part->md5);
   if (version)
      cloud_sync_stat_version(version, st.smb2_size, st.smb2_mtime,
            (uint32_t)st.smb2_mtime_nsec);

   RARCH_DBG(SMBPFX "Read %s (%u bytes)\n", smb_path, (unsigned)part->at);
   return true;
}

static bool smb_read(const char *path, const char *file,
      cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data)
{
   cloud_sync_part_t part;
   unsigned tries = 0;
   bool     none  = false;
   bool     ok    = false;
   memset(&part, 0, sizeof(part));
   while (!ok && !part.bad && smb_again(tries, version) && smb_ready())
   {
      ok    = smb_read_once(path, file, version, &part, &none);
      tries = cloud_sync_part_cut(&part, tries + 1);
   }
   if (!ok || none)
      cloud_sync_part_drop(&part, file, none ? NULL : version);
   else
      filestream_seek(part.file, 0, SEEK_SET);
   cb(user_data, path, ok, part.file);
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
/* The @size bytes of @rfile, from @at on, into @fh, read from the disk to
 * where they are sent from, and several pieces under way at a time. With a
 * @key what is there of the file at @path is noted as it goes. 0, -1 when that did
 * not do and all is to be written again, or -2 when there is no use. */
static int smb_write_ahead(struct smb2fh *fh, RFILE *rfile, uint64_t size,
      uint64_t at, const char *key, const char *path, MD5_CTX *md5)
{
   uint64_t left = size - at;
   int      rc;
   cloud_sync_sent_begin(&smb_sent, at);
   while (left)
   {
      size_t   n  = left == (size_t)left ? (size_t)left : (size_t)1 << 30;
      uint8_t *to;
      if (n > smb_sent.piece)
         n = smb_sent.piece;
      if (key && left < size - at && cloud_sync_sent_due(&smb_sent, path, size - left))
      {
         if ((rc = smb2_write_wait(smb_st.ctx)) != 0)
            return rc;
         if (smb2_fsync(smb_st.ctx, fh) == 0)
            cloud_sync_sent_note(&smb_sent, smb_set.sent_note, key, path,
                  size - left, md5);
         else if (smb_lost())
            return -2;
      }
      to = smb2_write_place(smb_st.ctx, fh, &n);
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
 * one already. With a @key it is one that can be gone on with, and may be. */
static bool smb_write_file(const char *smb_path, const char *key, RFILE *rfile,
      uint64_t size, MD5_CTX *md5, struct smb2_stat_64 *sent,
      bool tail, bool *opened)
{
   uint64_t       offset = 0;
   uint32_t       chunk  = smb2_get_max_write_size(smb_st.ctx);
   uint8_t       *buf    = NULL;
   int            rc;
   struct smb2fh *fh;

   *opened = true;
   if (key && string_is_equal(smb_sent.path, smb_path))
   {
      if (     smb_sent.at < size
            && cloud_sync_sent_same(&smb_sent, rfile, md5)
            && (fh = smb2_open(smb_st.ctx, smb_path, O_WRONLY)))
      {
         /* what came after may be there in part */
         if (     smb2_lseek(smb_st.ctx, fh, 0, SEEK_END, NULL) >= (int64_t)smb_sent.at
               && smb2_ftruncate(smb_st.ctx, fh, smb_sent.at) >= 0
               && smb2_lseek(smb_st.ctx, fh, (int64_t)smb_sent.at, SEEK_SET, NULL) >= 0)
         {
            offset = smb_sent.at;
            RARCH_LOG(SMBPFX "'%s' goes on from %u of %u bytes\n", key,
                  (unsigned)offset, (unsigned)size);
            goto write;
         }
         smb2_close(smb_st.ctx, fh);
      }
      if (smb_lost())
         return false;
      cloud_sync_sent_clear(&smb_sent, smb_set.sent_note);
      tail = true;
   }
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

write:
#ifdef SMB2_HAVE_WRITE_PLACE
   switch (smb_write_ahead(fh, rfile, size, offset, key, smb_path, md5))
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
         offset = 0;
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

/* What is known of an upload that is taking the old file's place */
typedef struct
{
   struct smb2_stat_64 sent;   /* what the new file is */
   MD5_CTX md5;                /* of it */
   bool keep_old;
   bool replacing;             /* it may be in place */
   bool copied;                /* smb_paths[2] is a copy of the old one */
   bool moved;                 /* the old one may be there */
} smb_replace_t;

/* The new file is in place */
static void smb_update_done(const char *path, cloud_sync_version_t *version,
      smb_replace_t *r)
{
   smb_tmp.left = false;

   /* One that is left by an upload cut off goes with the save, in
    * smb_free() */
   if (r->moved && !r->keep_old)
      smb_settle_replaced(smb_paths[0], false);

   RARCH_DBG(SMBPFX "Updated %s (%u bytes)\n",
         smb_paths[0], (unsigned)r->sent.smb2_size);
   smb_version_hashed(version, &r->md5);
   if (version)
      cloud_sync_stat_version(version, r->sent.smb2_size, r->sent.smb2_mtime,
            (uint32_t)r->sent.smb2_mtime_nsec);
}

/* It was refused, that is, when there still is a connection */
static void smb_not_replacing(smb_replace_t *r)
{
   if (!smb_lost())
      r->replacing = false;
}

/* An upload whose connection was lost while it took the old file's place:
 * how far that got. True when it is in place: its own name is this sync's
 * alone, and nothing but the rename takes it away. Else the share is put
 * back to how it was, for all of it to be done again. */
static bool smb_update_landed(const char *path, cloud_sync_version_t *version,
      smb_replace_t *r)
{
   struct smb2_stat_64 st;
   int rc = smb2_stat(smb_st.ctx, smb_paths[1], &st);
   if (-rc == ENOENT && r->replacing)
   {
      smb_update_done(path, version, r);
      return true;
   }
   if (rc >= 0 || -rc == ENOENT)
   {
      if (r->moved && smb2_stat(smb_st.ctx, smb_paths[0], &st) == -ENOENT)
         smb2_rename(smb_st.ctx, smb_paths[2], smb_paths[0]);
      else if (r->copied)
         smb2_unlink(smb_st.ctx, smb_paths[2]);
   }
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
      cloud_sync_version_t *version, smb_replace_t *r)
{
   /* Three paths are more than a frame is to hold; the driver makes one
    * call at a time */
   char *smb_path    = smb_paths[0];
   char *tmp_path    = smb_paths[1];
   char *backup_path = smb_paths[2];
   const char *key   = NULL;
   struct smb2_stat_64 st;
   bool had_old;
   bool in_place = false;
   bool tail;
   bool opened;
   bool ok;
   int rc;
   int64_t file_size;

   smb_sync_build_path(smb_path, PATH_MAX_LENGTH, smb_st.subdir, path);
   file_size = filestream_get_size(rfile);
   if (file_size < 0)
   {
      RARCH_ERR(SMBPFX "Could not read local file for '%s'\n", smb_path);
      return false;
   }
   if (file_size > CLOUD_SYNC_SENT_LARGE)
   {
      key = path;
      /* One of another save, that did not get here: only one is noted */
      if (*smb_sent.path && !string_is_equal(smb_sent.key, key))
         smb_drop_tmp(smb_sent.path);
      smb_sent.used = true;
   }
   if (key && *smb_sent.path && string_is_equal(smb_sent.key, key))
      strlcpy(tmp_path, smb_sent.path, PATH_MAX_LENGTH);
   else if (!cloud_sync_tmp_path(&smb_tmp, tmp_path, PATH_MAX_LENGTH, smb_path))
   {
      RARCH_ERR(SMBPFX "Path too long for '%s'\n", path);
      return false;
   }

   /* One that could not be removed from another directory: once more,
    * while it is still noted */
   if (smb_tmp.left && !string_is_equal(smb_tmp.path, tmp_path))
      smb_drop_tmp(smb_tmp.path);
   tail = smb_tmp.left;
   cloud_sync_tmp_note(&smb_tmp, smb_set.note, tmp_path);

   ok = smb_write_file(tmp_path, key, rfile, (uint64_t)file_size, &r->md5, &r->sent,
         tail, &opened);
   /* Its directory is there more often than not, and is not asked for
    * before */
   if (!ok && !opened)
   {
      if (!smb_sync_ensure_parent_dir(smb_st.ctx, smb_path))
         RARCH_ERR(SMBPFX "Failed to create parent dirs for '%s'\n", smb_path);
      else
         ok = smb_write_file(tmp_path, key, rfile, (uint64_t)file_size, &r->md5, &r->sent,
               tail, &opened);
      if (!ok && !opened)
         RARCH_ERR(SMBPFX "Failed to open '%s' for writing: %s\n",
               tmp_path, smb2_get_error(smb_st.ctx));
   }
   if (!ok)
   {
      smb_drop_tmp(tmp_path);
      return false;
   }

   if (key)
      cloud_sync_sent_clear(&smb_sent, smb_set.sent_note);

   /* As it will be once renamed */
   if (r->sent.smb2_size != (uint64_t)file_size)
   {
      RARCH_ERR(SMBPFX "'%s' is not as it was written\n", tmp_path);
      smb_drop_tmp(tmp_path);
      return false;
   }

   /* One that is not to be there yet needs none: the rename then replaces
    * nothing */
   if (     !(version && version->known && !*version->etag)
         && !smb_lock(smb_path, backup_path))
   {
      smb_drop_tmp(tmp_path);
      return false;
   }

   /* That there is none the rename finds out itself */
   if (version && version->known && !*version->etag)
      had_old = false;
   else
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
         return false;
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
         return false;
      }
   }
   r->keep_old = had_old
           && !smb_set.destructive
           && !string_is_equal(path, CLOUD_SYNC_SERVER_MANIFEST);

#ifdef SMB2_HAVE_RENAME_OVER
   r->replacing = true;
   if (r->keep_old && !smb_st.no_copy)
   {
      struct smb2_stat_64 now;
      if ((rc = smb_make_backup(backup_path, PATH_MAX_LENGTH, smb_path,
                  smb2_copy)) == -ENOSYS)
         smb_st.no_copy = true;
      else if (rc >= 0)
         r->copied = true;
      /* Without a lock another device can have been there while the copy
       * was made; then its own is set aside below, and not this one
       * replaced */
      if (rc >= 0 && smb_locked)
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
            smb_not_replacing(r);
            smb2_unlink(smb_st.ctx, backup_path);
            smb_drop_tmp(tmp_path);
            return false;
         }
      }
      if (rc >= 0)
      {
         if (in_place)
            in_place = smb2_rename_over(smb_st.ctx, tmp_path, smb_path) >= 0;
         if (in_place)
            RARCH_DBG(SMBPFX "Backed up %s -> %s\n", smb_path, backup_path);
         else
         {
            smb2_unlink(smb_st.ctx, backup_path);
            /* no answer: which it is now is seen to once there is one */
            if (smb_lost())
               return false;
            r->copied = false;
         }
      }
   }
   else if (had_old && !r->keep_old)
      in_place = smb2_rename_over(smb_st.ctx, tmp_path, smb_path) >= 0;
   if (smb_lost())
      return false;
#else
   r->replacing = true;
#endif

   if (had_old && !in_place)
   {
      r->moved = true;
      if (r->keep_old)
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
         smb_not_replacing(r);
         smb_drop_tmp(tmp_path);
         return false;
      }
      if (r->keep_old)
         RARCH_DBG(SMBPFX "Backed up %s -> %s\n", smb_path, backup_path);
   }

   if (!in_place && (rc = smb2_rename(smb_st.ctx, tmp_path, smb_path)) < 0)
   {
      RARCH_ERR(SMBPFX "Rename '%s' -> '%s' failed: %s\n",
            tmp_path, smb_path, smb2_get_error(smb_st.ctx));
      smb_not_replacing(r);
      /* Another device's is there since */
      if (rc == -EEXIST && version && version->known)
         smb_refuse(version, smb_path);
      /* The old one back, or gone where another's is there and it is
       * not to be kept: set aside, it would come back later on */
      if (had_old && smb2_rename(smb_st.ctx, backup_path, smb_path) == -EEXIST
            && !r->keep_old)
         smb2_unlink(smb_st.ctx, backup_path);
      smb_drop_tmp(tmp_path);
      return false;
   }

   smb_update_done(path, version, r);
   return true;
}

static bool smb_free_locked(const char *path,
      cloud_sync_version_t *version)
{
   char *smb_path = smb_paths[0];
   struct smb2_stat_64 st;
   int rc;

   smb_sync_build_path(smb_path, PATH_MAX_LENGTH, smb_st.subdir, path);

   /* What it is once no other device is at it */
   if (     version && version->known && *version->etag
         && !smb_lock(smb_path, smb_paths[1]))
      return false;

   /* Check if file exists */
   rc = smb2_stat(smb_st.ctx, smb_path, &st);
   /* What an upload cut off has set aside is this file too: left there,
    * the next read would bring it back */
   if (-rc == ENOENT && smb_settle_replaced(smb_path, true))
      rc = smb2_stat(smb_st.ctx, smb_path, &st);
   if (rc < 0)
   {
      /* Already gone — success */
      if (-rc == ENOENT)
         return true;
      RARCH_ERR(SMBPFX "Stat '%s' failed: %s\n",
            smb_path, smb2_get_error(smb_st.ctx));
      return false;
   }

   if (version && version->known && *version->etag
         && (rc = smb_is_version(smb_path, &st, version)) != 1)
   {
      if (!rc)
         smb_refuse(version, smb_path);
      return false;
   }

   if (smb_set.destructive)
   {
      rc = smb2_unlink(smb_st.ctx, smb_path);
      if (rc < 0)
      {
         RARCH_ERR(SMBPFX "Delete '%s' failed: %s\n",
               smb_path, smb2_get_error(smb_st.ctx));
         return false;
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
         return false;
      }
      RARCH_DBG(SMBPFX "Backed up %s -> %s\n", smb_path, new_path);
   }
   /* Set aside by an upload cut off, it would come back as this one */
   smb_settle_replaced(smb_path, false);

   return true;
}

static bool smb_update(const char *path, RFILE *rfile,
      cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data)
{
   unsigned      tries;
   smb_replace_t r;
   bool          ok = false;
   memset(&r, 0, sizeof(r));
   smb_lock_unsure = false;
   smb_sent.cut    = false;
   smb_sent.from   = smb_sent.at;
   for (tries = 0; tries < 2 && smb_ready(); tries = cloud_sync_sent_cut(&smb_sent, tries + 1))
   {
      memset(&r, 0, sizeof(r));
      ok = smb_update_locked(path, rfile, version, &r);
      smb_unlock();
      if (ok || !smb_lost() || (version && version->refused))
         break;
      if (     (r.replacing || r.copied || r.moved) && smb_ready()
            && (ok = smb_update_landed(path, version, &r)))
         break;
   }
   /* Lost with nothing but that to do */
   if (ok && smb_lost() && smb_ready() && r.moved && !r.keep_old)
      smb_settle_replaced(smb_paths[0], false);
   /* The next sync is to go on with it: the others have another name */
   if (!ok && *smb_sent.path && string_is_equal(smb_sent.path, smb_tmp.path))
   {
      smb_tmp.left = false;
      cloud_sync_tmp_settle(&smb_tmp, smb_set.note);
      cloud_sync_tmp_init(&smb_tmp);
   }
   cb(user_data, path, ok, rfile);
   return true;
}

static bool smb_free(const char *path,
      cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data)
{
   unsigned tries;
   bool     ok = false;
   for (tries = 0; !ok && smb_again(tries, version) && smb_ready(); tries++)
   {
      if (!tries)
         smb_lock_unsure = false;
      ok = smb_free_locked(path, version);
      smb_unlock();
   }
   /* Lost with nothing but that to do */
   if (ok && smb_lost() && smb_ready())
      smb_settle_replaced(smb_paths[0], false);
   cb(user_data, path, ok, NULL);
   return true;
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
static bool smb_list_once(const char *file, RFILE **list)
{
   /* The directory on the share, and an entry's name relative to the
    * sync's: two paths are more than a frame is to hold */
   char   *path  = (char*)malloc(2 * PATH_MAX_LENGTH);
   char   *rel   = path ? path + PATH_MAX_LENGTH : NULL;
   char  **dirs  = NULL;
   size_t  count = 0, cap = 0, at;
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
      /* an end that is only that of the connection */
#ifdef SMB2_HAVE_DIR_ENDED
      if (ok && !smb2_dir_ended(dir))
#else
      if (smb_lost())
#endif
      {
         RARCH_ERR(SMBPFX "Could not list '%s': %s\n", path, smb2_get_error(smb_st.ctx));
         ok = false;
      }
      smb2_closedir(smb_st.ctx, dir);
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
   free(path);
   return ok;
}

static bool smb_list(const char *file, cloud_sync_complete_handler_t cb,
      void *user_data)
{
   unsigned tries;
   RFILE   *list = NULL;
   bool     ok   = false;
   for (tries = 0; !ok && smb_again(tries, NULL) && smb_ready(); tries++)
      ok = smb_list_once(file, &list);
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
   smb_list,
   16 /* they wait for one worker */
};
