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

#ifndef __CLOUD_SYNC_SHARE_H
#define __CLOUD_SYNC_SHARE_H

/* The file an upload to a share (SMB, NFS) goes to before it is renamed
 * into place. It is in the same directory, and its name is the sync's
 * own: two devices uploading one save each write their own file, and
 * neither can put the other's, or half of each, in place.
 *
 * A name nobody else has is also one that nobody else would write over
 * or remove, so where it is is noted in a local file before it is made.
 * The note goes once no such file is left; one that a sync finds as it
 * begins is of an upload that was cut off, and what that left on the
 * share is removed. */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <boolean.h>
#include <retro_inline.h>
#include <retro_miscellaneous.h>
#include <compat/strl.h>
#include <features/features_cpu.h>
#include <lrc_hash.h>
#include <streams/file_stream.h>
#ifdef HAVE_CRYPTO
#include <crypto/kdf.h>
#endif

#define CLOUD_SYNC_TMP_SUFFIX ".rauploading"

typedef struct
{
   char path[PATH_MAX_LENGTH]; /* the last one noted, or empty */
   char name[32];
   bool left;                  /* it may be on the share still */
} cloud_sync_tmp_t;

/* A name for this sync */
static INLINE void cloud_sync_tmp_init(cloud_sync_tmp_t *t)
{
   static const char hex[] = "0123456789abcdef";
   struct
   {
      uint8_t             random[16];
      retro_time_t        usec;
      retro_perf_tick_t   ticks;
      time_t              now;
      const void         *at;
   } seed;
   unsigned char digest[16];
   MD5_CTX       md5;
   unsigned      i;

   memset(&seed, 0, sizeof(seed));
#ifdef HAVE_CRYPTO
   /* Without a random source, the clocks are to do */
   crypto_random_bytes(seed.random, sizeof(seed.random));
#endif
   seed.usec  = cpu_features_get_time_usec();
   seed.ticks = cpu_features_get_perf_counter();
   seed.at    = &seed;
   time(&seed.now);
   MD5_Init(&md5);
   MD5_Update(&md5, &seed, sizeof(seed));
   MD5_Final(digest, &md5);
   for (i = 0; i < 8; i++)
   {
      t->name[i * 2]     = hex[digest[i] >> 4];
      t->name[i * 2 + 1] = hex[digest[i] & 15];
   }
   strlcpy(t->name + 16, CLOUD_SYNC_TMP_SUFFIX, sizeof(t->name) - 16);
   t->path[0] = '\0';
   t->left    = false;
}

/* Where an upload of @remote goes first, into @s. False when that does
 * not fit. */
static INLINE bool cloud_sync_tmp_path(const cloud_sync_tmp_t *t,
      char *s, size_t len, const char *remote)
{
   const char *slash = strrchr(remote, '/');
   size_t      _len  = slash ? (size_t)(slash + 1 - remote) : 0;
   if (_len >= len)
      return false;
   memcpy(s, remote, _len);
   return strlcpy(s + _len, t->name, len - _len) < len - _len;
}

/* Before the file at @path is made. The note is written once for each
 * directory. An upload goes ahead without one that cannot be. */
static INLINE void cloud_sync_tmp_note(cloud_sync_tmp_t *t,
      const char *note, const char *path)
{
   if (strcmp(t->path, path))
   {
      strlcpy(t->path, path, sizeof(t->path));
      filestream_write_file(note, path, (int64_t)strlen(path));
   }
   t->left = true;
}

/* What an earlier sync noted, into t->path; false when it left nothing */
static INLINE bool cloud_sync_tmp_noted(cloud_sync_tmp_t *t, const char *note)
{
   int64_t len = 0;
   RFILE  *f   = filestream_open(note, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (!f)
      return false;
   len = filestream_read(f, t->path, sizeof(t->path) - 1);
   filestream_close(f);
   t->path[len > 0 ? len : 0] = '\0';
   /* Never a file that is not an upload's */
   if (     len <= (int64_t)STRLEN_CONST(CLOUD_SYNC_TMP_SUFFIX)
         || strcmp(t->path + len - STRLEN_CONST(CLOUD_SYNC_TMP_SUFFIX),
               CLOUD_SYNC_TMP_SUFFIX))
      t->path[0] = '\0';
   t->left = *t->path != '\0';
   return t->left;
}

/* The note goes, unless there is still a file to it */
static INLINE void cloud_sync_tmp_settle(cloud_sync_tmp_t *t, const char *note)
{
   if (t->left || !*t->path)
      return;
   filestream_delete(note);
   t->path[0] = '\0';
}

#endif
