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
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <boolean.h>
#include <retro_timers.h>
#include <retro_inline.h>
#include <retro_miscellaneous.h>
#include <compat/strl.h>
#include <features/features_cpu.h>
#include <lrc_hash.h>
#include <file/file_path.h>
#include <streams/file_stream.h>

#include "cloud_sync_driver.h"
#ifdef HAVE_CRYPTO
#include <crypto/kdf.h>
#endif

#define CLOUD_SYNC_TMP_SUFFIX ".rauploading"

/* A device that looks at a save and then replaces or removes it has a
 * directory beside it meanwhile, which only one can make: another's save
 * is not to come in between. It is there for a few requests, so one that
 * finds it waits this long, a tenth of a second at a time. */
#ifndef CLOUD_SYNC_LOCK_TRIES
#define CLOUD_SYNC_LOCK_TRIES 50
#define CLOUD_SYNC_LOCK_WAIT  100
#endif
/* One that is older than this, in seconds, by the server's clock, is of a
 * device that is gone */
#define CLOUD_SYNC_LOCK_STALE 60

typedef struct
{
   char path[PATH_MAX_LENGTH]; /* the last one noted, or empty */
   char name[32];
   bool left;                  /* it may be on the share still */
} cloud_sync_tmp_t;

/* A server that is lost is tried again for this long, a second apart: as
 * long as cloud_sync_driver.c waits for one. Without a thread for it that
 * is on the frame loop, and is kept short. */
#ifndef CLOUD_SYNC_LOST_USEC
#ifdef HAVE_THREADS
#define CLOUD_SYNC_LOST_USEC ((retro_time_t)30 * 1000000)
#else
#define CLOUD_SYNC_LOST_USEC ((retro_time_t)4 * 1000000)
#endif
#define CLOUD_SYNC_LOST_WAIT 1000
#endif

/* What became of a try to connect */
enum cloud_sync_lost_how
{
   CLOUD_SYNC_LOST_TOLD = 0,  /* the server says no */
   CLOUD_SYNC_LOST_CUT,       /* it was there, and the connection went */
   CLOUD_SYNC_LOST_OFF,       /* there was none to be had */
   CLOUD_SYNC_LOST_SILENT     /* nor an answer */
};

typedef struct
{
   retro_time_t start;
   retro_time_t from;   /* of this try */
   unsigned     tries;
   unsigned     told;   /* of those, by a server that is there */
   bool         known;  /* there was a connection in this sync */
} cloud_sync_lost_t;

static INLINE void cloud_sync_lost_init(cloud_sync_lost_t *l, bool known)
{
   memset(l, 0, sizeof(*l));
   l->start = l->from = cpu_features_get_time_usec();
   l->known = known;
}

/* Whether the try took so long that it was for want of an answer. @timeout
 * is a request's, in seconds, 0 for the default. */
static INLINE bool cloud_sync_lost_silent(const cloud_sync_lost_t *l, unsigned timeout)
{
   if (!timeout || timeout > 4)
      timeout = 4;
   return cpu_features_get_time_usec() - l->from >= (retro_time_t)timeout * 900000;
}

static INLINE bool cloud_sync_lost_more(cloud_sync_lost_t *l,
      enum cloud_sync_lost_how how)
{
   l->tries++;
   if (how == CLOUD_SYNC_LOST_TOLD || how == CLOUD_SYNC_LOST_CUT)
   {
      if (++l->told >= (l->known ? 5u : how == CLOUD_SYNC_LOST_CUT ? 3u : 1u))
         return false;
   }
   else if (how == CLOUD_SYNC_LOST_OFF && !l->known && l->tries == 1)
      return false;
   return cpu_features_get_time_usec() - l->start < CLOUD_SYNC_LOST_USEC;
}

/* After a try that failed: waits, and is true, for another. At the start of
 * a sync one that is off may well be so for good, and is not tried again
 * unless it was seen there. One that says no is not asked for long: that
 * may be about the password. Once there is a connection the caller says
 * so, cloud_sync_server_is(). */
static INLINE bool cloud_sync_lost_again(cloud_sync_lost_t *l,
      enum cloud_sync_lost_how how)
{
   bool ret = cloud_sync_lost_more(l, how);
   if (ret)
   {
      cloud_sync_server_is(CLOUD_SYNC_SERVER_WAITS);
      /* one that was cut at the start, at once */
      if (l->known || l->tries > 1)
         ret   = cloud_sync_wait(CLOUD_SYNC_LOST_WAIT);
      l->from  = cpu_features_get_time_usec();
   }
   if (!ret)
      cloud_sync_server_is(how == CLOUD_SYNC_LOST_TOLD
            ? CLOUD_SYNC_SERVER_OK : CLOUD_SYNC_SERVER_LOST);
   return ret;
}

/* A lock was left behind with a connection, asked for at @locked_at: true
 * when it can be removed. One so old that another device may have it by the
 * time that is done is waited out, for cloud_sync_lock() to take over. */
static INLINE bool cloud_sync_lock_left(retro_time_t locked_at)
{
   retro_time_t age = cpu_features_get_time_usec() - locked_at;
   if (age < (retro_time_t)CLOUD_SYNC_LOCK_STALE * 750000)
      return true;
   age = (retro_time_t)(CLOUD_SYNC_LOCK_STALE + 1) * 1000000 - age;
   if (age > 0)
      cloud_sync_wait((unsigned)(age / 1000));
   return false;
}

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

/* The lock for the save at @remote, into @s. It ends as an upload's file
 * does, for those that list the share to leave it alone, and is not longer
 * for a longer name. False when it does not fit. */
static INLINE bool cloud_sync_lock_path(char *s, size_t len, const char *remote)
{
   static const char hex[] = "0123456789abcdef";
   const char   *slash = strrchr(remote, '/');
   const char   *name  = slash ? slash + 1 : remote;
   size_t        _len  = (size_t)(name - remote);
   unsigned char digest[16];
   MD5_CTX       md5;
   unsigned      i;
   if (_len + STRLEN_CONST("lock-") + 16 + sizeof(CLOUD_SYNC_TMP_SUFFIX) > len)
      return false;
   MD5_Init(&md5);
   MD5_Update(&md5, name, (unsigned long)strlen(name));
   MD5_Final(digest, &md5);
   memcpy(s, remote, _len);
   _len += strlcpy(s + _len, "lock-", len - _len);
   for (i = 0; i < 8; i++)
   {
      s[_len++] = hex[digest[i] >> 4];
      s[_len++] = hex[digest[i] & 15];
   }
   strlcpy(s + _len, CLOUD_SYNC_TMP_SUFFIX, len - _len);
   return true;
}

/* A share's directories, for a lock to be one */
typedef struct
{
   /* 1 made, -1 there is one, 0 neither */
   int  (*make)(const char *path);
   void (*remove)(const char *path);
   /* when it was made; false when there is none */
   bool (*made)(const char *path, uint64_t *when);
} cloud_sync_lock_t;

/* Takes the lock at @path: 1, or -1 when another device has it, or 0 when
 * there is none to be had here, and things go on without. @probe, of @len,
 * is for a directory of this sync's own that tells the server's time. With
 * @ours, making it got no answer before: one that is there all the while
 * others only take for a few requests is that. */
static INLINE int cloud_sync_lock(const cloud_sync_lock_t *l,
      const cloud_sync_tmp_t *t, const char *path, char *probe, size_t len,
      bool ours)
{
   uint64_t first = 0, then;
   unsigned n;
   int      rc = 0;
   for (n = 0; n < CLOUD_SYNC_LOCK_TRIES; n++)
   {
      if ((rc = l->make(path)) >= 0)
         return rc;
      if (ours && !n && !l->made(path, &first))
         ours = false;
      retro_sleep(CLOUD_SYNC_LOCK_WAIT);
   }
   if (ours && l->made(path, &then) && then == first)
      l->remove(path);
   else
   {
      uint64_t now;
      size_t   _len = (size_t)(strrchr(path, '/') ? strrchr(path, '/') + 1 - path : 0);
      bool     told;
      if (_len + 4 + strlen(t->name) + 1 > len)
         return -1;
      memcpy(probe, path, _len);
      _len += strlcpy(probe + _len, "now-", len - _len);
      strlcpy(probe + _len, t->name, len - _len);
      if (l->make(probe) <= 0)
         return -1;
      told = l->made(probe, &now);
      l->remove(probe);
      if (!told)
         return -1;
      if (l->made(path, &then))
      {
         if (now < then + CLOUD_SYNC_LOCK_STALE)
            return -1;
         l->remove(path);
      }
   }
   return l->make(path);
}

/* The lock at @path is this device's, in the local file @note while it is:
 * a sync that is cut off leaves both. */
static INLINE void cloud_sync_lock_note(const char *note, const char *path)
{
   char   line[PATH_MAX_LENGTH + 24];
   size_t _len = (size_t)snprintf(line, sizeof(line), "%lu ", (unsigned long)time(NULL));
   if (strlcpy(line + _len, path, sizeof(line) - _len) < sizeof(line) - _len)
      filestream_write_file(note, line, (int64_t)strlen(line));
}

/* The lock an earlier sync noted, into @s, and the note goes. False when
 * there is none, or one so old that another device can have it by now. */
static INLINE bool cloud_sync_lock_noted(const char *note, char *s, size_t len)
{
   char          line[PATH_MAX_LENGTH + 24];
   char         *path  = NULL;
   int64_t       _len  = 0;
   unsigned long then, now = (unsigned long)time(NULL);
   RFILE        *f     = filestream_open(note, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (!f)
      return false;
   _len = filestream_read(f, line, sizeof(line) - 1);
   filestream_close(f);
   filestream_delete(note);
   line[_len > 0 ? _len : 0] = '\0';
   then = strtoul(line, &path, 10);
   if (     path == line || *path++ != ' ' || now < then
         || now - then >= CLOUD_SYNC_LOCK_STALE * 3 / 4)
      return false;
   /* Never a directory that is not a lock */
   _len = (int64_t)strlen(path);
   return _len > (int64_t)STRLEN_CONST(CLOUD_SYNC_TMP_SUFFIX)
      && !strcmp(path + _len - STRLEN_CONST(CLOUD_SYNC_TMP_SUFFIX), CLOUD_SYNC_TMP_SUFFIX)
      && !strncmp(strrchr(path, '/') ? strrchr(path, '/') + 1 : path,
            "lock-", STRLEN_CONST("lock-"))
      && strlcpy(s, path, len) < len;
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

/* A file on its way from the share, over as many connections as that takes,
 * and from one sync to the next: what there is of it goes on for as long as
 * the share's file is the same by size and time. */
#define CLOUD_SYNC_PART_LESS  4096        /* the end may not have been written */
#define CLOUD_SYNC_PART_PIECE (64 * 1024)

typedef struct
{
   RFILE   *file;    /* where @at is */
   uint64_t at;
   uint64_t from;    /* @at as this try began */
   uint64_t size;
   uint64_t mtime;
   uint32_t nsec;
   bool     bad;     /* the local file could not be written */
   bool     cut;     /* a try was: ask for no more than PART_PIECE at a time,
                        for a line that is not up for longer */
   MD5_CTX  md5;     /* of what there is */
} cloud_sync_part_t;

/* What an earlier sync left at @path into @p; false when there is nothing
 * of use */
static INLINE bool cloud_sync_part_left(cloud_sync_part_t *p, const char *path,
      const cloud_sync_version_t *v)
{
   uint8_t *buf;
   int64_t  left;
   int64_t  len = 0;

   if (     !v || !v->keep || !path_is_valid(path)
         || !cloud_sync_stat_alike(v, p->size, p->mtime, p->nsec)
         || !(p->file = filestream_open(path,
                 RETRO_VFS_FILE_ACCESS_READ_WRITE
               | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      return false;
   left = filestream_get_size(p->file) - CLOUD_SYNC_PART_LESS;
   if (     left > 0 && (uint64_t)left < p->size
         && (buf = (uint8_t*)malloc(CLOUD_SYNC_PART_PIECE)))
   {
      MD5_Init(&p->md5);
      while (len < left)
      {
         int64_t n = filestream_read(p->file, buf,
               left - len < CLOUD_SYNC_PART_PIECE ? left - len : CLOUD_SYNC_PART_PIECE);
         if (n <= 0)
            break;
         MD5_Update(&p->md5, buf, (unsigned long)n);
         len += n;
      }
      free(buf);
      if (     len == left
            && filestream_truncate(p->file, left) == 0
            && filestream_seek(p->file, left, RETRO_VFS_SEEK_POSITION_START) == 0)
      {
         p->at = (uint64_t)left;
         return true;
      }
   }
   filestream_close(p->file);
   p->file = NULL;
   return false;
}

/* For the file on the share, which is of @size and @mtime: @p->at is where
 * to go on. False when @path can not be written. */
static INLINE bool cloud_sync_part_begin(cloud_sync_part_t *p, const char *path,
      cloud_sync_version_t *v, uint64_t size, uint64_t mtime, uint32_t nsec)
{
   bool same = p->file && p->at <= size
         && p->size == size && p->mtime == mtime && p->nsec == nsec;
   p->size   = size;
   p->mtime  = mtime;
   p->nsec   = nsec;
   if (same || (!p->file && cloud_sync_part_left(p, path, v)))
   {
      if (v && p->at)
         v->resumed = true;
      p->from = p->at;
      return true;
   }
   if (p->file)
      filestream_close(p->file);
   p->at   = p->from = 0;
   p->file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
   p->bad  = !p->file;
   if (v)
      v->resumed = false;
   MD5_Init(&p->md5);
   return p->file != NULL;
}

static INLINE bool cloud_sync_part_add(cloud_sync_part_t *p,
      const uint8_t *data, size_t len)
{
   if (filestream_write(p->file, data, (int64_t)len) != (int64_t)len)
   {
      p->bad = true;
      return false;
   }
   MD5_Update(&p->md5, data, (unsigned long)len);
   p->at += len;
   return true;
}

/* After a try that failed, the @tries'th: how many to count, one only when
 * this brought a piece */
static INLINE unsigned cloud_sync_part_cut(cloud_sync_part_t *p, unsigned tries)
{
   if (p->at >= p->from + CLOUD_SYNC_PART_PIECE)
      tries = 1;
   p->from  = p->at;
   p->cut   = true;
   return tries;
}

/* It did not get here: what did stays at @path for a caller that keeps it */
static INLINE void cloud_sync_part_drop(cloud_sync_part_t *p, const char *path,
      const cloud_sync_version_t *v)
{
   if (!p->file)
      return;
   filestream_close(p->file);
   p->file = NULL;
   if (p->bad || !v || !v->keep)
      filestream_delete(path);
}

/* The other way: an upload's temporary file on the share, of which @at bytes
 * are known to be there. Every few seconds of a large one the driver waits
 * for the server to have written what it was sent, and notes that here and
 * in a local file, for the next connection, or the next sync, to go on
 * from. Once whole it is no longer noted: from there on it can become the
 * save itself. */
#ifndef CLOUD_SYNC_SENT_LARGE
#define CLOUD_SYNC_SENT_LARGE (256 * 1024)
#endif
#define CLOUD_SYNC_SENT_USEC ((retro_time_t)2 * 1000000)
#define CLOUD_SYNC_SENT_LATER_USEC ((retro_time_t)5 * 1000000) /* the next times */

typedef struct
{
   char         path[PATH_MAX_LENGTH]; /* the temporary file, or empty */
   char         key[PATH_MAX_LENGTH];  /* the save it is of */
   char         md5[33];               /* of the first @at bytes */
   uint64_t     at;
   uint64_t     from;                  /* @at as this try began */
   retro_time_t when;                  /* it was last noted, or begun */
   uint64_t     mark;                  /* where it was then */
   size_t       piece;                 /* to send at a time */
   bool         used;                  /* in this sync */
   bool         cut;                   /* as cloud_sync_part_t's */
} cloud_sync_sent_t;

static INLINE void cloud_sync_sent_clear(cloud_sync_sent_t *p, const char *note)
{
   if (*p->path)
      filestream_delete(note);
   p->path[0] = '\0';
   p->at      = p->from = 0;
}

/* What an earlier sync noted: "<at> <md5>", the save, the file */
static INLINE void cloud_sync_sent_read(cloud_sync_sent_t *p, const char *note)
{
   char   *path;
   char   *end;
   int64_t len = 0;
   char   *s   = NULL;
   memset(p, 0, sizeof(*p));
   if (!path_is_valid(note) || filestream_read_file(note, (void**)&s, &len) <= 0)
      return;
   if (     s && (end = strchr(s, '\n')) && end - s > 34 && end[-33] == ' '
         && (path = strchr(end + 1, '\n')))
   {
      size_t _len;
      *path++ = '\0';
      _len    = strcspn(path, "\r\n");
      /* Never a file that is not an upload's; and it ends with a line */
      if (     path[_len] == '\n'
            && _len > STRLEN_CONST(CLOUD_SYNC_TMP_SUFFIX) && _len < sizeof(p->path)
            && !strncmp(path + _len - STRLEN_CONST(CLOUD_SYNC_TMP_SUFFIX),
               CLOUD_SYNC_TMP_SUFFIX, STRLEN_CONST(CLOUD_SYNC_TMP_SUFFIX))
            && strlcpy(p->key, end + 1, sizeof(p->key)) < sizeof(p->key))
      {
         const char *c;
         memcpy(p->md5, end - 32, 32);
         for (c = s; *c >= '0' && *c <= '9' && p->at < ((uint64_t)1 << 56); c++)
            p->at = p->at * 10 + (uint64_t)(*c - '0');
         memcpy(p->path, path, _len);
         p->path[_len] = '\0';
      }
   }
   free(s);
   /* cut off as it was written: the upload's own note sees to the file */
   if (!*p->path)
      filestream_delete(note);
}

/* The first @at bytes of @p are there, with the @md5 of those. The file is
 * written no more than every CLOUD_SYNC_SENT_USEC. */
static INLINE void cloud_sync_sent_note(cloud_sync_sent_t *p, const char *note,
      const char *key, const char *path, uint64_t at, const MD5_CTX *md5)
{
   unsigned char digest[16];
   MD5_CTX       ctx = *md5;
   char          line[64];
   RFILE        *f;
   retro_time_t  now = cpu_features_get_time_usec();
   MD5_Final(digest, &ctx);
   cloud_sync_md5_hex(p->md5, digest);
   if (p->key != key)
      strlcpy(p->key, key, sizeof(p->key));
   if (p->path != path)
      strlcpy(p->path, path, sizeof(p->path));
   p->at = at;
   if (now - p->when < CLOUD_SYNC_SENT_USEC)
      return;
   /* Eight are under way together. More than the line takes in that time
    * and the wait for them is as much longer. */
   p->piece = (size_t)((at - p->mark) * (CLOUD_SYNC_SENT_USEC / 1000)
         / (uint64_t)((now - p->when) / 1000) / 8);
   if (p->piece < CLOUD_SYNC_PART_PIECE || p->cut)
      p->piece = CLOUD_SYNC_PART_PIECE;
   p->when  = now;
   p->mark  = at;
   if (!(f = filestream_open(note, RETRO_VFS_FILE_ACCESS_WRITE,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      return;
   snprintf(line, sizeof(line), "%" PRIu64 " %s\n", at, p->md5);
   filestream_write(f, line, (int64_t)strlen(line));
   filestream_write(f, p->key, (int64_t)strlen(p->key));
   filestream_write(f, "\n", 1);
   filestream_write(f, p->path, (int64_t)strlen(p->path));
   filestream_write(f, "\n", 1);
   filestream_close(f);
}

/* Writing begins, at @at */
static INLINE void cloud_sync_sent_begin(cloud_sync_sent_t *p, uint64_t at)
{
   p->when = cpu_features_get_time_usec();
   p->mark = at;
   if (p->piece < CLOUD_SYNC_PART_PIECE)
      p->piece = CLOUD_SYNC_PART_PIECE;
}

/* Whether it is time to see to what is there, with @at bytes sent: often on
 * a line that was cut, and may not be up for long */
static INLINE bool cloud_sync_sent_due(const cloud_sync_sent_t *p,
      const char *path, uint64_t at)
{
   if (p->cut)
      return at - (string_is_equal(p->path, path) ? p->at : 0)
         >= 2 * CLOUD_SYNC_PART_PIECE;
   return cpu_features_get_time_usec() - p->when
      >= (string_is_equal(p->path, path) ? CLOUD_SYNC_SENT_LATER_USEC : CLOUD_SYNC_SENT_USEC);
}

/* Whether @rfile still begins with what is there: it is at the byte after
 * then, and @md5 is of those before. Else both are at the start. */
static INLINE bool cloud_sync_sent_same(const cloud_sync_sent_t *p,
      RFILE *rfile, MD5_CTX *md5)
{
   uint8_t *buf;
   uint64_t left = p->at;
   MD5_Init(md5);
   if (left && (buf = (uint8_t*)malloc(CLOUD_SYNC_PART_PIECE)))
   {
      unsigned char digest[16];
      char          hex[33];
      MD5_CTX       ctx;
      if (filestream_seek(rfile, 0, RETRO_VFS_SEEK_POSITION_START) == 0)
         while (left)
         {
            int64_t n = filestream_read(rfile, buf, left < CLOUD_SYNC_PART_PIECE
                  ? (int64_t)left : CLOUD_SYNC_PART_PIECE);
            if (n <= 0)
               break;
            MD5_Update(md5, buf, (unsigned long)n);
            left -= (uint64_t)n;
         }
      free(buf);
      ctx = *md5;
      MD5_Final(digest, &ctx);
      cloud_sync_md5_hex(hex, digest);
      if (!left && !strcmp(hex, p->md5))
         return true;
      MD5_Init(md5);
   }
   filestream_seek(rfile, 0, RETRO_VFS_SEEK_POSITION_START);
   return false;
}

/* As cloud_sync_part_cut() */
static INLINE unsigned cloud_sync_sent_cut(cloud_sync_sent_t *p, unsigned tries)
{
   if (*p->path && p->at >= p->from + CLOUD_SYNC_PART_PIECE)
      tries = 1;
   p->from  = p->at;
   p->cut   = true;
   p->piece = CLOUD_SYNC_PART_PIECE;
   return tries;
}

#endif
