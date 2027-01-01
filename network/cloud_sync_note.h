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

#ifndef __CLOUD_SYNC_NOTE__H
#define __CLOUD_SYNC_NOTE__H

/* For the drivers whose server keeps what it got of an upload that was cut
 * off, under a name that it gave it: a file on this device for each such
 * upload, for the next sync to go on with it.
 *
 *    <MD5 of the save> <its size>
 *    <the save>
 *    what the driver has to say, in lines
 *
 * The MD5 is what the caller has for the file (cloud_sync_version_t::have):
 * without it none is written. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <boolean.h>
#include <retro_inline.h>
#include <retro_dirent.h>
#include <retro_miscellaneous.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <lrc_hash.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "cloud_sync_driver.h"

#define CLOUD_SYNC_NOTE_SUFFIX ".part"
/* As long as a server may keep it (Google Drive), and an abandoned one is
 * paid for (S3) */
#define CLOUD_SYNC_NOTE_AGE    (7 * 24 * 60 * 60)

static INLINE bool cloud_sync_note_can(const cloud_sync_version_t *v)
{
   return v && strlen(v->have) == 32;
}

/* The note for the save @key on the server @where, in @dir: to be freed.
 * @prefix is the driver's. */
static INLINE char *cloud_sync_note_path(const char *dir, const char *prefix,
      const char *where, const char *key)
{
   unsigned char digest[16];
   char          hex[33];
   char          name[64];
   MD5_CTX       md5;
   size_t        len = strlen(dir) + sizeof(name) + 2;
   char         *s   = *dir ? (char*)malloc(len) : NULL;
   if (!s)
      return NULL;
   MD5_Init(&md5);
   MD5_Update(&md5, where, (unsigned long)strlen(where) + 1);
   MD5_Update(&md5, key,   (unsigned long)strlen(key));
   MD5_Final(digest, &md5);
   cloud_sync_md5_hex(hex, digest);
   snprintf(name, sizeof(name), "%s%.16s" CLOUD_SYNC_NOTE_SUFFIX, prefix, hex);
   fill_pathname_join_special(s, dir, name, len);
   return s;
}

static INLINE void cloud_sync_note_write(const char *path, const char *key,
      const char *have, int64_t size, const char *text)
{
   size_t len = strlen(key) + strlen(text) + 64;
   char  *s   = (char*)malloc(len);
   if (!s)
      return;
   snprintf(s, len, "%.32s %" PRId64 "\n%s\n%s", have, size, key, text);
   filestream_write_file_atomic(path, s, (int64_t)strlen(s));
   free(s);
}

/* The note at @path, to be freed, or NULL: @key is the save, and @text what
 * the driver had to say. *@same: of a file of that MD5 and size. */
static INLINE char *cloud_sync_note_read(const char *path, const char *have,
      int64_t size, const char **key, const char **text, bool *same)
{
   char    head[64];
   char   *s   = NULL;
   char   *k, *t;
   int64_t len = 0;
   if (     !path_is_valid(path)
         || !filestream_read_file(path, (void**)&s, &len) || !s)
      return NULL;
   if (!(k = strchr(s, '\n')) || !(t = strchr(k + 1, '\n')))
   {
      free(s);
      return NULL;
   }
   *k++  = '\0';
   *t++  = '\0';
   *key  = k;
   *text = t;
   snprintf(head, sizeof(head), "%.32s %" PRId64, have ? have : "", size);
   *same = !strcmp(s, head);
   return s;
}

/* Of the notes in @dir that begin with @prefix, those that no sync wrote to
 * for a week: @drop is told of each, and they go. */
static INLINE void cloud_sync_note_old(const char *dir, const char *prefix,
      void (*drop)(const char *key, const char *text))
{
   struct RDIR *rdir = *dir ? retro_opendir(dir) : NULL;
   if (!rdir)
      return;
   if (!retro_dirent_error(rdir))
      while (retro_readdir(rdir))
      {
         char        path[PATH_MAX_LENGTH];
         const char *key, *text;
         char       *s;
         bool        same;
         int64_t     when;
         const char *name = retro_dirent_get_name(rdir);
         if (     strncmp(name, prefix, strlen(prefix))
               || !string_ends_with(name, CLOUD_SYNC_NOTE_SUFFIX))
            continue;
         fill_pathname_join_special(path, dir, name, sizeof(path));
         if (     !path_get_mtime(path, &when)
               || when >= (int64_t)time(NULL) - CLOUD_SYNC_NOTE_AGE)
            continue;
         if (drop && (s = cloud_sync_note_read(path, NULL, 0, &key, &text, &same)))
         {
            drop(key, text);
            free(s);
         }
         filestream_delete(path);
      }
   retro_closedir(rdir);
}

/* The MD5 of the first @len bytes of @file, that far read, into @md5 and,
 * in hex, @hex */
static INLINE bool cloud_sync_note_md5(RFILE *file, size_t len, MD5_CTX *md5,
      char *hex)
{
   unsigned char digest[16];
   MD5_CTX       ctx;
   const size_t  size = 64 * 1024;
   uint8_t      *run  = (uint8_t*)malloc(size);
   MD5_Init(md5);
   if (!run || filestream_seek(file, 0, RETRO_VFS_SEEK_POSITION_START) < 0)
   {
      free(run);
      return false;
   }
   while (len)
   {
      size_t n = len < size ? len : size;
      if (filestream_read(file, run, (int64_t)n) != (int64_t)n)
         break;
      MD5_Update(md5, run, (unsigned long)n);
      len -= n;
   }
   free(run);
   ctx = *md5;
   MD5_Final(digest, &ctx);
   cloud_sync_md5_hex(hex, digest);
   return !len;
}

#endif
